#include "stdafx.h"
#include "IsolatedDesktop.h"

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WINDOWS

// IsolatedDesktop.cpp использует общие конвертеры из AddInNative.cpp.
// В тестовый исполняемый файл AddInNative.cpp не входит, поэтому даём
// минимальные определения здесь.
std::wstring MB2WC(const std::string& source)
{
	if (source.empty()) return std::wstring();
	const int size = MultiByteToWideChar(CP_UTF8, 0, source.data(),
		static_cast<int>(source.size()), nullptr, 0);
	std::wstring result(size, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, source.data(), static_cast<int>(source.size()),
		&result[0], size);
	return result;
}

std::string WC2MB(const std::wstring& source)
{
	if (source.empty()) return std::string();
	const int size = WideCharToMultiByte(CP_UTF8, 0, source.data(),
		static_cast<int>(source.size()), nullptr, 0, nullptr, nullptr);
	std::string result(size, '\0');
	WideCharToMultiByte(CP_UTF8, 0, source.data(), static_cast<int>(source.size()),
		&result[0], size, nullptr, nullptr);
	return result;
}

static JSON Parse(const std::string& text)
{
	try {
		return JSON::parse(text);
	}
	catch (const std::exception& error) {
		std::cerr << "Cannot parse JSON: " << error.what() << "\n" << text << "\n";
		std::exit(1);
	}
}

static void Require(bool condition, const char* message)
{
	if (condition) return;
	std::cerr << "FAILED: " << message << "\n";
	std::exit(1);
}

static bool WaitProcessGone(int64_t pid, int milliseconds)
{
	const auto deadline = std::chrono::steady_clock::now() +
		std::chrono::milliseconds(milliseconds);
	while (std::chrono::steady_clock::now() < deadline) {
		std::wstring name;
		if (!IsolatedDesktop::GetDesktopName(pid, name)) return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
	return false;
}

int main()
{
	IsolatedDesktop::AddRef();

	const std::wstring desktopName = L"IsolatedDesktopTest";
	JSON started = Parse(IsolatedDesktop::StartProcess(L"notepad.exe", L"Normal", desktopName));
	if (!started["ok"].get<bool>()) {
		std::cerr << "Start result: " << started.dump() << "\n";
	}
	Require(started["ok"].get<bool>(), "process must start on isolated desktop");
	Require(started["Isolated"].get<bool>(), "start result must report Isolated");
	Require(started["DesktopName"].get<std::string>().find("VanessaExt_") == 0,
		"desktop name must have VanessaExt_ prefix");

	const int64_t pid = started["ProcessId"].get<int64_t>();
	const std::string startTime = started["StartTime"].get<std::string>();
	Require(pid > 0, "PID must be positive");
	Require(!startTime.empty(), "StartTime must not be empty");

	std::wstring discovered;
	Require(IsolatedDesktop::GetDesktopName(pid, discovered),
		"desktop must be discoverable by PID without registry");
	Require(discovered == MB2WC(started["DesktopName"].get<std::string>()),
		"discovered desktop name must match start result");
	Require(IsolatedDesktop::IsIsolated(pid), "process must be reported as isolated");

	bool foundWindow = false;
	for (int attempt = 0; attempt < 100 && !foundWindow; ++attempt) {
		std::vector<HWND> windows;
		if (IsolatedDesktop::EnumProcessWindows(pid, windows)) {
			for (HWND window : windows) {
				if (::IsWindow(window)) {
					foundWindow = true;
					break;
				}
			}
		}
		if (!foundWindow) {
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
	}
	Require(foundWindow, "isolated process must have windows on its desktop");

	JSON session = Parse(IsolatedDesktop::GetSession(pid));
	Require(session["Isolated"].get<bool>(), "GetSession must report Isolated");
	JSON list = Parse(IsolatedDesktop::GetList());
	Require(list.is_array() && !list.empty(), "GetList must contain active session");

	JSON stopped = Parse(IsolatedDesktop::StopProcess(pid, MB2WC(startTime), false));
	Require(stopped["ok"].get<bool>(), "stop must succeed");
	Require(WaitProcessGone(pid, 7000), "process and session must be gone after stop");

	std::wstring afterStop;
	Require(!IsolatedDesktop::GetDesktopName(pid, afterStop),
		"stopped process must not be reported as isolated");

	// Освобождение компоненты завершает оставшиеся job objects.
	JSON second = Parse(IsolatedDesktop::StartProcess(L"notepad.exe",
		L"Normal", L"IsolatedDesktopTestShutdown"));
	Require(second["ok"].get<bool>(),
		"second process must start on isolated desktop");
	const int64_t secondPid = second["ProcessId"].get<int64_t>();
	IsolatedDesktop::Release();
	Require(WaitProcessGone(secondPid, 7000),
		"shutdown must terminate isolated process");
	return 0;
}

#else

int main()
{
	std::cout << "IsolatedDesktopTest is Windows-only\n";
	return 0;
}

#endif
