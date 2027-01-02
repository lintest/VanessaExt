#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""По-тестовый отчёт VanessaExt для GitHub Actions.

Зачем: без этого от прогона оставались бы только сырые артефакты. Скрипт собирает
из машинного отчёта JUnit XML (его понимают любые CI-просмотрщики) и
markdown-таблицу для GITHUB_STEP_SUMMARY — чтобы итог «30 из 30» был виден
прямо на странице прогона.

Два источника:
  * jsonl — tests-report.jsonl, который форма Example/Forms/AppVeyor пишет
    прямо во время прогона автотестов в клиенте 1С (одна строка JSON на
    результат). Раньше это был HTTP-приёмник под протокол API AppVeyor, но
    такого API у GitHub Actions нет: по-тестовую картину здесь даёт JUnit XML
    плюс GITHUB_STEP_SUMMARY, оба строятся из этого файла;
  * junit — файл, который создаёт `ctest --output-junit` для C++ юнит-тестов.

Запуск:
    python3 scripts/ci-tests-report.py --format jsonl \
        --input tests-report.jsonl --junit junit-1c.xml \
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
RUNNING = {"running"}
SKIPPED = {"ignored", "skipped", "notexecuted", "pending", "disabled"}


def classify(outcome):
    """Нормализовать исход к одному из passed/failed/skipped.

    Running — это не «пройдено». Форма пишет outcome=Running на старте каждого
    теста и перезаписывает его на Passed/Failed в конце. Если запись осталась
    Running, тест не дошёл до конца: клиент упал в нативном коде, его снял
    таймаут шага или процесс прибили. Раньше такой исход считался passed,
    и прогон с аварийным завершением клиента (0xC0000005) выглядел зелёным.
    """
    value = (outcome or "").strip().lower()
    if value in PASSED:
        return "passed"
    if value in SKIPPED:
        return "skipped"
    return "failed"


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


def iter_records(path):
    """Развернуть входной файл в поток записей.

    Форма пишет отчёт через ЗаписатьJSON, а тот выдаёт объект в несколько строк
    с отступами, поэтому формат — не строгий JSON Lines, а поток JSON-объектов
    подряд (допустимы любые пробелы между ними). Разбираем его raw_decode,
    а не построчно: тогда разметка файла со стороны 1С может меняться, а
    читатель останется рабочим. Оборванная последняя запись (клиент убили
    в момент записи) отбрасывается — остальной отчёт сохраняется.

    Дополнительно понимается старый tests-report.json
    ({"tests": [...], "messages": [...]}), который писал удалённый приёмник:
    старые артефакты должны читаться.
    """
    with open(path, encoding="utf-8-sig") as handle:
        text = handle.read()

    decoder = json.JSONDecoder()
    index, length = 0, len(text)
    while index < length:
        while index < length and text[index] in " \t\r\n,":
            index += 1
        if index >= length:
            break
        try:
            item, end = decoder.raw_decode(text, index)
        except ValueError:
            break
        index = end
        if not isinstance(item, dict):
            continue
        if "tests" in item or "messages" in item:
            for sub in item.get("tests") or []:
                yield dict(sub, type=sub.get("type") or "test")
            for sub in item.get("messages") or []:
                yield dict(sub, type="message")
            continue
        yield item


def load_jsonl(path):
    """Прочитать отчёт прогона и свернуть записи по имени теста.

    На старте каждого теста пишется outcome=Running, в конце — Passed или
    Failed. В итог идёт последняя запись, порядок — по первому появлению:
    так же вёл себя AppVeyor, который обновлял запись по имени теста.
    """
    order = []
    by_name = {}
    messages = []

    for item in iter_records(path):
        kind = (item.get("type") or "").strip().lower()
        if kind == "message" or (not kind and "message" in item and "testName" not in item):
            text = item.get("message") or ""
            details = item.get("details") or ""
            if details:
                text = "%s\n%s" % (text, details)
            messages.append("[%s] %s" % (item.get("category") or "?", text))
            continue

        name = item.get("testName") or item.get("name") or "?"
        if name not in by_name:
            order.append(name)
        by_name[name] = {
            "name": name,
            "classname": item.get("className") or item.get("suiteName") or "",
            "status": classify(item.get("outcome")),
            "outcome": item.get("outcome") or "",
            "seconds": float(item.get("durationMilliseconds") or 0) / 1000.0,
            "message": item.get("ErrorMessage") or (
                "тест не завершился: в отчёте только outcome=%s" % (item.get("outcome") or "?")
                if (item.get("outcome") or "").strip().lower() not in PASSED | FAILED | SKIPPED
                else ""
            ),
        }

    return [by_name[name] for name in order], messages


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
    parser.add_argument("--format", required=True, choices=("jsonl", "appveyor", "junit"),
                        help="источник отчёта: tests-report.jsonl или JUnit XML "
                             "(appveyor — устаревшее имя того же формата jsonl)")
    parser.add_argument("--input", required=True, help="входной файл отчёта")
    parser.add_argument("--title", required=True, help="заголовок сводки")
    parser.add_argument("--junit", help="куда записать JUnit XML (для --format jsonl)")
    parser.add_argument("--summary", help="куда записать markdown-сводку")
    # Вердикт. Задаётся ожидаемым числом тестов: шаг CI судит о результате по
    # машинному отчёту, а не по success.txt и не по коду возврата клиента.
    # Клиент 1С может умереть с 0xC0000005 уже ПОСЛЕ прогона (разрушение
    # процесса при выходе), и корректный результат тестов при этом терялся бы.
    # Без --expect скрипт, как и раньше, только показывает факт и возвращает 0.
    parser.add_argument("--expect", type=int, default=None,
                        help="ожидаемое число тестов; задаёт вердикт шага")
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
        # Отчёта нет — тесты не выполнялись. Если вердикт запрошен, это провал:
        # иначе шаг позеленеет на пустом месте.
        if args.expect is not None:
            print("::error::%s: отчёт не найден, ожидалось тестов %d" % (
                args.title, args.expect))
            return 1
        return 0

    if args.format in ("jsonl", "appveyor"):
        tests, messages = load_jsonl(args.input)
    else:
        tests, messages = load_junit(args.input)

    if args.junit:
        write_junit(tests, messages, args.junit, args.title)
        print("JUnit: %s (%d тестов)" % (args.junit, len(tests)))
    if args.summary:
        write_summary(tests, messages, args.summary, args.title)
        print("сводка: %s" % args.summary)

    failed = sum(1 for test in tests if test["status"] == "failed")
    print("%s: тестов %d, провалено %d" % (args.title, len(tests), failed))

    if args.expect is None:
        return 0

    # Провал важнее недобора: он называет виновника, а не просто «мало тестов».
    if failed:
        names = ", ".join(test["name"] for test in tests if test["status"] == "failed")
        print("::error::%s: провалено %d из %d (%s)" % (
            args.title, failed, len(tests), names))
        return 1
    if len(tests) != args.expect:
        print("::error::%s: тестов %d, ожидалось %d — набор выполнен не полностью" % (
            args.title, len(tests), args.expect))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
