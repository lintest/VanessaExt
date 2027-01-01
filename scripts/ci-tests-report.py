#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""По-тестовый отчёт VanessaExt для GitHub Actions.

Зачем: без этого от прогона оставались бы только сырые артефакты. Скрипт собирает
из машинного отчёта JUnit XML (его понимают любые CI-просмотрщики) и
markdown-таблицу для GITHUB_STEP_SUMMARY — чтобы итог «30 из 30» был виден
прямо на странице прогона.

Два источника:
  * appveyor — tests-report.json, который пишет scripts/ci-results-stub.py
    во время прогона автотестов в клиенте 1С. Имя формата — по протоколу,
    который реализует форма Example/Forms/AutotestRun (AppVeyor API); к CI
    это отношения не имеет;
  * junit — файл, который создаёт `ctest --output-junit` для C++ юнит-тестов.

Запуск:
    python3 scripts/ci-tests-report.py --format appveyor \
        --input tests-report.json --junit junit-1c.xml \
        --summary tests-summary.md --title "Автотесты 1С (Linux)"
    python3 scripts/ci-tests-report.py --format junit \
        --input ctest-junit.xml --summary ctest-summary.md \
        --title "C++ юнит-тесты (Linux)"

Код возврата всегда 0: шаги с отчётом выполняются с `if: always()`, и их
задача — показать факт, а не замаскировать настоящую причину падения. Если
входного файла нет, в сводку пишется явное «отчёт не найден».
"""

import argparse
import json
import os
import sys
import xml.etree.ElementTree as ET

PASSED = {"passed", "pass", "success", "succeeded"}
FAILED = {"failed", "fail", "failure", "error", "errored"}
SKIPPED = {"ignored", "skipped", "notexecuted", "pending", "disabled"}


def classify(outcome):
    """Нормализовать исход к одному из passed/failed/skipped."""
    value = (outcome or "").strip().lower()
    if value in FAILED:
        return "failed"
    if value in SKIPPED:
        return "skipped"
    return "passed"


def human_duration(seconds):
    """Длительность в формате AppVeyor: миллисекунды, секунды, минуты."""
    seconds = max(float(seconds or 0), 0.0)
    milliseconds = int(round(seconds * 1000))
    if milliseconds < 1000:
        return "%d мс" % milliseconds
    if seconds < 60:
        return ("%.1f с" % seconds).replace(".", ",")
    minutes = int(seconds // 60)
    return "%d мин %d с" % (minutes, int(seconds % 60))


def escape_markdown(text):
    return str(text).replace("|", "\\|").replace("\r", " ").replace("\n", " ")


def load_appveyor(path):
    """Прочитать tests-report.json и привести к общему виду.

    Формат пишет scripts/ci-results-stub.py:
        {"tests": [{"testName", "outcome", "durationMilliseconds", ...}],
         "messages": [{"category", "message", "details"}]}
    """
    with open(path, encoding="utf-8") as handle:
        report = json.load(handle)

    tests = []
    for item in report.get("tests") or []:
        tests.append({
            "name": item.get("testName") or item.get("name") or "?",
            "classname": item.get("className") or item.get("suiteName") or "",
            "status": classify(item.get("outcome")),
            "outcome": item.get("outcome") or "",
            "seconds": float(item.get("durationMilliseconds") or 0) / 1000.0,
            "message": item.get("ErrorMessage") or "",
        })

    messages = []
    for item in report.get("messages") or []:
        text = item.get("message") or ""
        details = item.get("details") or ""
        if details:
            text = "%s\n%s" % (text, details)
        messages.append("[%s] %s" % (item.get("category") or "?", text))

    return tests, messages


def load_junit(path):
    """Прочитать JUnit XML, созданный ctest --output-junit."""
    root = ET.parse(path).getroot()
    suites = root.findall("testsuite") if root.tag == "testsuites" else [root]

    tests = []
    for suite in suites:
        for case in suite.findall("testcase"):
            failure = case.find("failure")
            error = case.find("error")
            skipped = case.find("skipped")
            if failure is not None or error is not None:
                status = "failed"
                node = failure if failure is not None else error
                message = node.get("message") or (node.text or "")
            elif skipped is not None:
                status = "skipped"
                message = skipped.get("message") or ""
            else:
                status = "passed"
                message = ""
            tests.append({
                "name": case.get("name") or "?",
                "classname": case.get("classname") or suite.get("name") or "",
                "status": status,
                "outcome": status,
                "seconds": float(case.get("time") or 0),
                "message": message,
            })
    return tests, []


def write_junit(tests, messages, path, title):
    """Записать JUnit XML: его можно отдать любому CI-просмотрщику."""
    failures = sum(1 for test in tests if test["status"] == "failed")
    skipped = sum(1 for test in tests if test["status"] == "skipped")
    total_time = sum(test["seconds"] for test in tests)

    root = ET.Element("testsuites")
    suite = ET.SubElement(root, "testsuite", {
        "name": title,
        "tests": str(len(tests)),
        "failures": str(failures),
        "errors": "0",
        "skipped": str(skipped),
        "time": "%.3f" % total_time,
    })
    for test in tests:
        case = ET.SubElement(suite, "testcase", {
            "classname": test["classname"] or title,
            "name": test["name"],
            "time": "%.3f" % test["seconds"],
        })
        if test["status"] == "failed":
            node = ET.SubElement(case, "failure", {
                "message": (test["message"] or "тест не пройден").splitlines()[0][:500],
            })
            node.text = test["message"]
        elif test["status"] == "skipped":
            ET.SubElement(case, "skipped", {"message": test["message"] or "пропущен"})

    if messages:
        system_out = ET.SubElement(suite, "system-out")
        system_out.text = "\n".join(messages)

    directory = os.path.dirname(os.path.abspath(path))
    os.makedirs(directory, exist_ok=True)
    ET.ElementTree(root).write(path, encoding="utf-8", xml_declaration=True)


def write_summary(tests, messages, path, title):
    """Записать markdown-таблицу для GITHUB_STEP_SUMMARY."""
    failures = sum(1 for test in tests if test["status"] == "failed")
    skipped = sum(1 for test in tests if test["status"] == "skipped")
    marks = {"passed": "✅", "failed": "❌", "skipped": "⏭"}

    lines = ["### %s" % title, ""]
    if not tests:
        lines.append("_тесты не зарегистрированы или отчёт пуст_")
    else:
        lines.append("| Тест | Исход | Длительность |")
        lines.append("| --- | --- | --- |")
        for test in tests:
            lines.append("| %s | %s %s | %s |" % (
                escape_markdown(test["name"]),
                marks[test["status"]],
                escape_markdown(test["outcome"] or test["status"]),
                human_duration(test["seconds"])))
        lines.append("")
        lines.append("**Итого: %d, провалено: %d, пропущено: %d**" % (
            len(tests), failures, skipped))

    failed = [test for test in tests if test["status"] == "failed"]
    if failed:
        lines.append("")
        lines.append("<details><summary>Ошибки</summary>")
        lines.append("")
        for test in failed:
            lines.append("- **%s**: %s" % (
                escape_markdown(test["name"]),
                escape_markdown(test["message"] or "без описания")))
        lines.append("")
        lines.append("</details>")

    if messages:
        lines.append("")
        lines.append("<details><summary>Сообщения прогона (%d)</summary>" % len(messages))
        lines.append("")
        for message in messages:
            lines.append("- %s" % escape_markdown(message))
        lines.append("")
        lines.append("</details>")

    directory = os.path.dirname(os.path.abspath(path))
    os.makedirs(directory, exist_ok=True)
    with open(path, "w", encoding="utf-8") as handle:
        handle.write("\n".join(lines) + "\n")


def main():
    # На Windows консоль может быть в cp1252/cp866: русский текст в сводке
    # не должен ронять шаг из-за кодировки вывода.
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
        sys.stderr.reconfigure(encoding="utf-8", errors="replace")

    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--format", required=True, choices=("appveyor", "junit"),
                        help="источник отчёта: tests-report.json или JUnit XML")
    parser.add_argument("--input", required=True, help="входной файл отчёта")
    parser.add_argument("--title", required=True, help="заголовок сводки")
    parser.add_argument("--junit", help="куда записать JUnit XML (для --format appveyor)")
    parser.add_argument("--summary", help="куда записать markdown-сводку")
    args = parser.parse_args()

    tests, messages = [], []
    if not os.path.exists(args.input):
        print("::warning::отчёт не найден: %s" % args.input)
        if args.summary:
            directory = os.path.dirname(os.path.abspath(args.summary))
            os.makedirs(directory, exist_ok=True)
            with open(args.summary, "w", encoding="utf-8") as handle:
                handle.write("### %s\n\n_отчёт не найден: `%s`_\n" % (
                    args.title, args.input))
        return 0

    if args.format == "appveyor":
        tests, messages = load_appveyor(args.input)
    else:
        tests, messages = load_junit(args.input)

    if args.junit:
        write_junit(tests, messages, args.junit, args.title)
        print("JUnit: %s (%d тестов)" % (args.junit, len(tests)))
    if args.summary:
        write_summary(tests, messages, args.summary, args.title)
        print("сводка: %s" % args.summary)

    print("%s: тестов %d, провалено %d" % (
        args.title,
        len(tests),
        sum(1 for test in tests if test["status"] == "failed")))
    return 0


if __name__ == "__main__":
    sys.exit(main())
