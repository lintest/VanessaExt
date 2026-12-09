#include "stdafx.h"

#ifdef _WINDOWS

#include "IsolatedDesktop.h"
#include "ProcessUtils.h"

#include <tlhelp32.h>

#include <atomic>
#include <chrono>
#include <cwchar>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <thread>
#include <utility>

namespace {

constexpr int kErrorOk = 0;
constexpr int kErrorDesktopCreate = 10;
constexpr int kErrorInteractiveSession = 11;
constexpr int kErrorJob = 12;
constexpr int kErrorDesktopNotFound = 13;
constexpr int kErrorDesktopBusy = 14;

const wchar_t* kDesktopPrefix = L"VanessaExt_";

// DESKTOP_ALL_ACCESS отсутствует в некоторых версиях SDK.
#ifndef DESKTOP_ALL_ACCESS
#define DESKTOP_ALL_ACCESS 0x000F01FF
#endif

struct Session {
	std::wstring name;
	HDESK desktop = nullptr;
	HANDLE job = nullptr;
	HANDLE wait = nullptr;
	DWORD pid = 0;
	std::string startTime;
};

std::mutex g_mutex;
std::map<std::wstring, std::shared_ptr<Session>> g_sessions;
std::atomic<int> g_counter{ 0 };
std::atomic<int> g_refs{ 0 };

std::string JsonError(int code, const std::string& message)
{
	JSON json;
	json["ok"] = false;
	json["error"] = message;
	json["errorCode"] = code;
	return json.dump();
}

// Ответ в формате ProcessUtils::StopProcess: WM_CLOSE отправлен, процесс жив.
std::string JsonStopRunning()
{
	JSON json;
	json["ok"] = true;
	json["AlreadyExited"] = false;
	json["ExitCode"] = nullptr;
	json["State"] = "Running";
	json["error"] = "";
	json["errorCode"] = kErrorOk;
	return json.dump();
}

bool IsVanessaDesktopName(const std::wstring& name)
{
	return name.compare(0, wcslen(kDesktopPrefix), kDesktopPrefix) == 0;
}

std::wstring SanitizeDesktopName(const std::wstring& value)
{
	std::wstring result;
	for (wchar_t ch : value) {
		if (ch == L'\\' || ch == L'/' || ch == L':' || ch == L'"' ||
			ch == L'*' || ch == L'?' || ch == L'<' || ch == L'>' ||
			ch == L'|' || ch < 0x20) {
			continue;
		}
		result.push_back(ch);
	}

	const size_t first = result.find_first_not_of(L" \t\r\n");
	const size_t last = result.find_last_not_of(L" \t\r\n");
	if (first == std::wstring::npos) result.clear();
	else result = result.substr(first, last - first + 1);

	if (result.empty()) return result;
	if (result.size() > 100) result.resize(100);
	if (!IsVanessaDesktopName(result)) result = kDesktopPrefix + result;
	return result;
}

std::wstring GenerateDesktopName()
{
	std::wstringstream stream;
	stream << kDesktopPrefix
		<< GetCurrentProcessId() << L"_"
		<< (++g_counter) << L"_"
		<< std::hex << GetTickCount();
	return stream.str();
}

bool CheckInteractiveSession(std::string& error)
{
	DWORD sessionId = 0;
	if (!ProcessIdToSessionId(GetCurrentProcessId(), &sessionId) || sessionId == 0) {
		error = "isolated_desktop_requires_interactive_session: session 0 is not supported";
		return false;
	}

	HWINSTA station = GetProcessWindowStation();
	if (!station) {
		error = "GetProcessWindowStation failed";
		return false;
	}

	WCHAR name[256] = {};
	DWORD needed = 0;
	if (!GetUserObjectInformationW(station, UOI_NAME, name, sizeof(name), &needed)) {
		error = "GetUserObjectInformation(UOI_NAME) failed";
		return false;
	}
	if (_wcsicmp(name, L"WinSta0") != 0) {
		error = "isolated_desktop_requires_interactive_session: current window station is not WinSta0";
		return false;
	}
	return true;
}

bool CreateSessionObjects(const std::wstring& name, std::shared_ptr<Session>& session,
	int& errorCode, std::string& error)
{
	HDESK desktop = CreateDesktopW(name.c_str(), nullptr, nullptr, 0,
		DESKTOP_ALL_ACCESS, nullptr);
	if (!desktop) {
		const DWORD lastError = GetLastError();
		errorCode = (lastError == ERROR_ALREADY_EXISTS) ? kErrorDesktopBusy : kErrorDesktopCreate;
		error = "CreateDesktopW failed: " + std::to_string(lastError);
		return false;
	}

	HANDLE job = CreateJobObjectW(nullptr, nullptr);
	if (!job) {
		const DWORD lastError = GetLastError();
		CloseDesktop(desktop);
		errorCode = kErrorJob;
		error = "CreateJobObject failed: " + std::to_string(lastError);
		return false;
	}

	JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
	limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
	if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation,
		&limits, sizeof(limits))) {
		const DWORD lastError = GetLastError();
		CloseHandle(job);
		CloseDesktop(desktop);
		errorCode = kErrorJob;
		error = "SetInformationJobObject failed: " + std::to_string(lastError);
		return false;
	}

	session = std::make_shared<Session>();
	session->name = name;
	session->desktop = desktop;
	session->job = job;
	return true;
}

void CloseSessionHandles(Session& session)
{
	if (session.job) {
		CloseHandle(session.job);
		session.job = nullptr;
	}
	if (session.wait) {
		CloseHandle(session.wait);
		session.wait = nullptr;
	}
	if (session.desktop) {
		CloseDesktop(session.desktop);
		session.desktop = nullptr;
	}
}

std::shared_ptr<Session> FindSessionByPid(DWORD pid)
{
	std::lock_guard<std::mutex> lock(g_mutex);
	for (const auto& item : g_sessions) {
		if (item.second->pid == pid) return item.second;
	}
	return nullptr;
}

void RemoveSession(const std::wstring& name)
{
	std::shared_ptr<Session> session;
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		auto it = g_sessions.find(name);
		if (it == g_sessions.end()) return;
		session = it->second;
		g_sessions.erase(it);
	}
	if (session) CloseSessionHandles(*session);
}

bool WaitSessionExit(const std::shared_ptr<Session>& session, DWORD milliseconds)
{
	if (!session) return false;
	if (!session->wait) {
		session->wait = OpenProcess(SYNCHRONIZE, FALSE, session->pid);
	}
	if (!session->wait) return false;
	return WaitForSingleObject(session->wait, milliseconds) == WAIT_OBJECT_0;
}

struct EnumDesktopWindowsContext {
	DWORD pid = 0;
	HWND mainWindow = nullptr;
	HWND anyWindow = nullptr;
};

BOOL CALLBACK EnumDesktopWindowsCallback(HWND window, LPARAM parameter)
{
	auto context = reinterpret_cast<EnumDesktopWindowsContext*>(parameter);
	DWORD pid = 0;
	GetWindowThreadProcessId(window, &pid);
	if (pid != context->pid) return TRUE;
	if (!context->anyWindow) context->anyWindow = window;

	if (IsWindowVisible(window) && GetWindow(window, GW_OWNER) == nullptr) {
		WCHAR className[256] = {};
		GetClassNameW(window, className, 256);
		if (wcscmp(className, L"V8TopLevelFrameSDI") == 0 ||
			wcscmp(className, L"V8TopLevelFrame") == 0 ||
			wcsncmp(className, L"V8Window", 8) == 0) {
			context->mainWindow = window;
			return FALSE;
		}
	}
	return TRUE;
}

HWND FindMainWindowOnDesktop(const std::wstring& desktopName, DWORD pid)
{
	HDESK desktop = OpenDesktopW(desktopName.c_str(), 0, FALSE,
		DESKTOP_ENUMERATE | DESKTOP_READOBJECTS);
	if (!desktop) return nullptr;

	EnumDesktopWindowsContext context;
	context.pid = pid;
	EnumDesktopWindows(desktop, EnumDesktopWindowsCallback,
		reinterpret_cast<LPARAM>(&context));
	CloseDesktop(desktop);
	return context.mainWindow ? context.mainWindow : context.anyWindow;
}

bool EnumWindowsOnDesktop(const std::wstring& desktopName, DWORD pid,
	std::vector<HWND>& windows)
{
	HDESK desktop = OpenDesktopW(desktopName.c_str(), 0, FALSE,
		DESKTOP_ENUMERATE | DESKTOP_READOBJECTS);
	if (!desktop) return false;

	std::vector<HWND> found;
	std::pair<DWORD, std::vector<HWND>*> context(pid, &found);
	EnumDesktopWindows(desktop, [](HWND window, LPARAM parameter) -> BOOL {
		auto pair = reinterpret_cast<std::pair<DWORD, std::vector<HWND>*>*>(parameter);
		DWORD pid = 0;
		GetWindowThreadProcessId(window, &pid);
		if (pid == pair->first) pair->second->push_back(window);
		return TRUE;
	}, reinterpret_cast<LPARAM>(&context));
	CloseDesktop(desktop);
	windows.swap(found);
	return true;
}

struct EnumDesktopsContext {
	DWORD pid = 0;
	std::wstring found;
};

BOOL CALLBACK EnumDesktopsCallback(LPWSTR name, LPARAM parameter)
{
	auto context = reinterpret_cast<EnumDesktopsContext*>(parameter);
	if (!name) return TRUE;
	if (_wcsicmp(name, L"Default") == 0 ||
		_wcsicmp(name, L"Winlogon") == 0 ||
		_wcsicmp(name, L"Disconnect") == 0) {
		return TRUE;
	}
	if (!IsVanessaDesktopName(name)) return TRUE;

	HDESK desktop = OpenDesktopW(name, 0, FALSE,
		DESKTOP_ENUMERATE | DESKTOP_READOBJECTS);
	if (!desktop) return TRUE;

	EnumDesktopWindowsContext windowsContext;
	windowsContext.pid = context->pid;
	EnumDesktopWindows(desktop, EnumDesktopWindowsCallback,
		reinterpret_cast<LPARAM>(&windowsContext));
	CloseDesktop(desktop);

	if (windowsContext.anyWindow) {
		context->found = name;
		return FALSE;
	}
	return TRUE;
}

bool DiscoverDesktopName(DWORD pid, std::wstring& name)
{
	bool foundAnyDesktop = false;
	HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
	if (snapshot != INVALID_HANDLE_VALUE) {
		THREADENTRY32 thread = {};
		thread.dwSize = sizeof(thread);
		if (Thread32First(snapshot, &thread)) {
			do {
				if (thread.th32OwnerProcessID != pid) continue;
				HDESK desktop = GetThreadDesktop(thread.th32ThreadID);
				if (!desktop) continue;

				WCHAR desktopName[256] = {};
				DWORD needed = 0;
				if (GetUserObjectInformationW(desktop, UOI_NAME, desktopName,
					sizeof(desktopName), &needed)) {
					foundAnyDesktop = true;
					if (IsVanessaDesktopName(desktopName)) {
						name = desktopName;
						CloseHandle(snapshot);
						return true;
					}
				}
			} while (Thread32Next(snapshot, &thread));
		}
		CloseHandle(snapshot);
	}

	// Для обычного процесса поток уже на Default; перебор desktop'ов не нужен.
	// EnumDesktops остаётся fallback только когда GetThreadDesktop недоступен.
	if (foundAnyDesktop) return false;

	EnumDesktopsContext context;
	context.pid = pid;
	EnumDesktopsW(GetProcessWindowStation(), EnumDesktopsCallback,
		reinterpret_cast<LPARAM>(&context));
	if (context.found.empty()) return false;
	name = context.found;
	return true;
}

std::string StartSuccessJson(const ProcessStartResult& result,
	const std::wstring& desktopName)
{
	JSON json;
	json["ok"] = true;
	json["ProcessId"] = result.pid;
	json["StartTime"] = result.startTime;
	json["StartTimeUTC"] = result.startTimeUtc;
	json["State"] = "Running";
	json["ProcessGroupId"] = 0;
	json["Isolated"] = true;
	json["DesktopName"] = WC2MB(desktopName);
	json["error"] = "";
	json["errorCode"] = kErrorOk;
	return json.dump();
}

std::string StartErrorJson(const ProcessStartResult& result,
	const std::wstring& desktopName)
{
	JSON json;
	json["ok"] = false;
	json["ProcessId"] = result.pid;
	json["StartTime"] = result.startTime;
	json["StartTimeUTC"] = result.startTimeUtc;
	json["State"] = result.immediateExit ? "Exited" : "Unknown";
	if (result.hasExitCode) json["ExitCode"] = result.exitCode;
	else json["ExitCode"] = nullptr;
	json["Isolated"] = true;
	json["DesktopName"] = WC2MB(desktopName);
	json["error"] = result.error;
	json["errorCode"] = result.errorCode;
	return json.dump();
}

} // namespace

namespace IsolatedDesktop {

std::string StartProcess(const std::wstring& command,
	const std::wstring& windowMode,
	const std::wstring& name)
{
	std::string error;
	if (!CheckInteractiveSession(error)) {
		return JsonError(kErrorInteractiveSession, error);
	}

	std::wstring desktopName = name.empty() ? GenerateDesktopName() : SanitizeDesktopName(name);
	if (desktopName.empty()) {
		return JsonError(kErrorDesktopCreate, "Empty desktop name after normalization");
	}

	std::shared_ptr<Session> session;
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		auto it = g_sessions.find(desktopName);
		if (it != g_sessions.end()) {
			if (it->second->pid != 0) {
				return JsonError(kErrorDesktopBusy, "Desktop is already in use");
			}
			session = it->second;
		}
	}

	bool created = false;
	if (!session) {
		int errorCode = kErrorDesktopCreate;
		if (!CreateSessionObjects(desktopName, session, errorCode, error)) {
			return JsonError(errorCode, error);
		}
		created = true;
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			auto it = g_sessions.find(desktopName);
			if (it != g_sessions.end()) {
				CloseSessionHandles(*session);
				return JsonError(kErrorDesktopBusy, "Desktop is already in use");
			}
			g_sessions[desktopName] = session;
		}
	}

	const std::wstring fullDesktopName = L"WinSta0\\" + desktopName;
	ProcessStartResult result;
	if (!ProcessUtils::StartProcessOnDesktop(command, windowMode,
		fullDesktopName, session->job, result)) {
		if (created) RemoveSession(desktopName);
		return StartErrorJson(result, desktopName);
	}

	session->pid = static_cast<DWORD>(result.pid);
	session->startTime = result.startTime;
	session->wait = OpenProcess(SYNCHRONIZE, FALSE, session->pid);
	return StartSuccessJson(result, desktopName);
}

std::string StopProcess(int64_t pid, const std::wstring& startTime, bool force)
{
	const DWORD processId = static_cast<DWORD>(pid);
	const std::wstring start = startTime;

	std::shared_ptr<Session> session = FindSessionByPid(processId);
	if (!session) {
		std::wstring desktopName;
		if (!force && GetDesktopName(pid, desktopName)) {
			HWND window = FindMainWindowOnDesktop(desktopName, processId);
			if (window && PostMessageW(window, WM_CLOSE, 0, 0)) {
				// Без job дожидаемся штатного закрытия, иначе следующий
				// ProcessUtils::StopProcess завершит процесс принудительно.
				HANDLE wait = OpenProcess(SYNCHRONIZE, FALSE, processId);
				if (wait) {
					const bool exited =
						WaitForSingleObject(wait, 5000) == WAIT_OBJECT_0;
					CloseHandle(wait);
					if (exited) {
						return ProcessUtils::StopProcess(pid, start, false);
					}
					return JsonStopRunning();
				}
			}
		}
		// Без job остаётся только штатная остановка процесса.
		return ProcessUtils::StopProcess(pid, start, force);
	}

	const std::wstring sessionStart = MB2WC(session->startTime);
	if (!sessionStart.empty() && !start.empty() &&
		sessionStart != start) {
		// Не совпала идентичность: job не трогаем, пусть штатный StopProcess
		// вернёт StartTimeMismatch.
		return ProcessUtils::StopProcess(pid, start, false);
	}

	const std::wstring desktopName = session->name;
	if (!force) {
		HWND window = FindMainWindowOnDesktop(desktopName, processId);
		if (window) PostMessageW(window, WM_CLOSE, 0, 0);
		if (WaitSessionExit(session, 5000)) {
			std::string json = ProcessUtils::StopProcess(pid, start, false);
			RemoveSession(desktopName);
			return json;
		}
	}

	if (session->job) {
		TerminateJobObject(session->job, 1);
	}
	WaitSessionExit(session, 5000);
	std::string json = ProcessUtils::StopProcess(pid, start, true);
	if (WaitSessionExit(session, 0)) {
		RemoveSession(desktopName);
	}
	return json;
}

bool IsIsolated(int64_t pid)
{
	std::wstring name;
	return GetDesktopName(pid, name);
}

bool GetDesktopName(int64_t pid, std::wstring& name)
{
	const DWORD processId = static_cast<DWORD>(pid);
	if (processId == 0) return false;

	{
		std::lock_guard<std::mutex> lock(g_mutex);
		for (const auto& item : g_sessions) {
			if (item.second->pid == processId) {
				name = item.second->name;
				return true;
			}
		}
	}

	std::string startTime;
	std::string startTimeUtc;
	if (!ProcessUtils::GetStartTime(pid, startTime, startTimeUtc)) {
		return false;
	}

	return DiscoverDesktopName(processId, name);
}

bool EnumProcessWindows(int64_t pid, std::vector<HWND>& windows)
{
	std::wstring desktopName;
	if (!GetDesktopName(pid, desktopName)) return false;
	windows.clear();
	return EnumWindowsOnDesktop(desktopName, static_cast<DWORD>(pid), windows);
}

std::string GetSession(int64_t pid)
{
	JSON json;
	std::wstring desktopName;
	if (GetDesktopName(pid, desktopName)) {
		json["Isolated"] = true;
		json["ProcessId"] = pid;
		json["DesktopName"] = WC2MB(desktopName);
		std::string startTime;
		std::string startTimeUtc;
		if (ProcessUtils::GetStartTime(pid, startTime, startTimeUtc)) {
			json["StartTime"] = startTime;
			json["StartTimeUTC"] = startTimeUtc;
		}
		json["error"] = "";
		json["errorCode"] = kErrorOk;
	}
	else {
		json["Isolated"] = false;
		json["ProcessId"] = pid;
		json["error"] = "";
		json["errorCode"] = kErrorOk;
	}
	return json.dump();
}

std::string GetList()
{
	JSON json = JSON::array();
	std::lock_guard<std::mutex> lock(g_mutex);
	for (const auto& item : g_sessions) {
		JSON entry;
		entry["DesktopName"] = WC2MB(item.second->name);
		entry["ProcessId"] = item.second->pid;
		entry["StartTime"] = item.second->startTime;
		json.push_back(entry);
	}
	return json.dump();
}

void AddRef()
{
	g_refs.fetch_add(1);
}

void Release()
{
	if (g_refs.fetch_sub(1) <= 1) {
		Shutdown();
	}
}

void Shutdown()
{
	std::map<std::wstring, std::shared_ptr<Session>> sessions;
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		sessions.swap(g_sessions);
	}

	for (auto& item : sessions) {
		auto& session = item.second;
		if (session->job) {
			TerminateJobObject(session->job, 1);
		}
		if (session->pid != 0) WaitSessionExit(session, 2000);
		CloseSessionHandles(*session);
	}
}

} // namespace IsolatedDesktop

#endif //_WINDOWS
