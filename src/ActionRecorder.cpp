#include "stdafx.h"

#ifdef _WINDOWS

#include "ActionRecorder.h"
#include "WinUIAuto.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>

std::atomic<ActionRecorder*> ActionRecorder::s_instance{ nullptr };

namespace {

const size_t MAX_ACTIONS = 10000;
const size_t MAX_QUEUE = 10000;
const DWORD TEXT_POLL_INTERVAL = 250;

std::wstring Utf8ToWide(const std::string& text)
{
	if (text.empty()) return {};
	int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
	if (length <= 0) return {};
	std::wstring result(length, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), length);
	return result;
}

std::string WideToUtf8(const std::wstring& text)
{
	if (text.empty()) return {};
	int length = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
	if (length <= 0) return {};
	std::string result(length, '\0');
	WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), length, nullptr, nullptr);
	return result;
}

std::wstring JsonValue(const JSON& element, const char* name)
{
	if (!element.is_object()) return {};
	auto it = element.find(name);
	if (it == element.end() || !it->is_string()) return {};
	return Utf8ToWide(it->get<std::string>());
}

std::string JsonString(const JSON& element, const char* name)
{
	if (!element.is_object()) return {};
	auto it = element.find(name);
	if (it == element.end() || !it->is_string()) return {};
	return it->get<std::string>();
}

}

ActionRecorder::ActionRecorder() = default;

ActionRecorder::~ActionRecorder()
{
	Stop();
	std::unique_lock<std::mutex> lock(m_startMutex);
	if (m_stopping.load()) {
		m_stopCv.wait(lock, [this] { return m_hookFinished.load() && m_workerFinished.load(); });
	}
	FinalizeStop();
	if (s_instance.load() == this) s_instance = nullptr;
}

std::string ActionRecorder::Start(DWORD processId, HWND excludeWindow, const std::string& excludeElementId)
{
	std::lock_guard<std::mutex> startLock(m_startMutex);

	if (m_active.load()) return "Запись действий уже запущена.";
	if (m_stopping.load() && !FinalizeStop()) {
		return "Предыдущая запись ещё останавливается. Повторите попытку через секунду.";
	}
	FinalizeStop();
	ActionRecorder* current = s_instance.load();
	if (current && current != this) return "Запись действий уже запущена в другом экземпляре компоненты.";

	m_processId = processId;
	m_excludeWindow = excludeWindow;
	m_excludeElementIds.clear();
	{
		size_t start = 0;
		while (start <= excludeElementId.size()) {
			size_t end = excludeElementId.find(';', start);
			if (end == std::string::npos) end = excludeElementId.size();
			std::string id = excludeElementId.substr(start, end - start);
			size_t first = id.find_first_not_of(" \t\r\n");
			size_t last = id.find_last_not_of(" \t\r\n");
			if (first != std::string::npos) {
				m_excludeElementIds.push_back(id.substr(first, last - first + 1));
			}
			if (end == excludeElementId.size()) break;
			start = end + 1;
		}
	}
	m_startTime = GetTickCount64();
	m_stopping = false;
	m_hookFinished = false;
	m_workerFinished = false;
	m_hookThreadId = 0;
	m_startError.clear();
	m_dropped = 0;
	m_rawMouse = 0;
	m_rawKeyboard = 0;
	{
		std::lock_guard<std::mutex> lock(m_actionsMutex);
		m_actions.clear();
	}
	{
		std::lock_guard<std::mutex> lock(m_queueMutex);
		m_queue.clear();
	}
	m_pendingLeft = {};
	m_pendingRight = {};
	m_text = {};
	m_lastClick = {};
	m_probeTextOnNextKey = true;
	m_pressedKeys.fill(false);
	{
		std::lock_guard<std::mutex> lock(m_readyMutex);
		m_workerReady = false;
		m_workerOk = false;
		m_hookReady = false;
		m_hookOk = false;
	}
	m_active = true;
	s_instance = this;

	try {
		m_workerThread = std::thread(&ActionRecorder::WorkerThread, this);
	}
	catch (...) {
		m_startError = "Не удалось создать поток записи.";
		m_active = false;
		m_hookFinished = true;
		m_workerFinished = true;
		if (s_instance.load() == this) s_instance = nullptr;
		return m_startError;
	}
	bool workerReady = false;
	{
		std::unique_lock<std::mutex> lock(m_readyMutex);
		workerReady = m_readyCv.wait_for(lock, std::chrono::seconds(5), [this] { return m_workerReady; })
			&& m_workerOk;
	}
	if (!workerReady) {
		if (m_startError.empty()) m_startError = "Не удалось инициализировать UI Automation.";
		m_stopping = true;
		m_hookFinished = true;
		m_queueCv.notify_all();
		if (m_workerThread.joinable()) m_workerThread.join();
		m_stopping = false;
		m_active = false;
		if (s_instance.load() == this) s_instance = nullptr;
		return m_startError;
	}

	try {
		m_hookThread = std::thread(&ActionRecorder::HookThread, this);
	}
	catch (...) {
		m_startError = "Не удалось создать поток хуков ввода.";
		m_stopping = true;
		m_hookFinished = true;
		m_queueCv.notify_all();
		if (m_workerThread.joinable()) m_workerThread.join();
		m_stopping = false;
		m_active = false;
		if (s_instance.load() == this) s_instance = nullptr;
		return m_startError;
	}
	bool hookReady = false;
	{
		std::unique_lock<std::mutex> lock(m_readyMutex);
		hookReady = m_readyCv.wait_for(lock, std::chrono::seconds(5), [this] { return m_hookReady; })
			&& m_hookOk;
	}
	if (!hookReady) {
		if (m_startError.empty()) m_startError = "Не удалось установить глобальные хуки ввода.";
		m_stopping = true;
		if (m_hookThreadId) PostThreadMessage(m_hookThreadId, WM_QUIT, 0, 0);
		m_queueCv.notify_all();
		if (m_hookThread.joinable()) m_hookThread.join();
		if (m_workerThread.joinable()) m_workerThread.join();
		m_stopping = false;
		m_active = false;
		if (s_instance.load() == this) s_instance = nullptr;
		return m_startError;
	}

	return {};
}

std::string ActionRecorder::Stop()
{
	std::lock_guard<std::mutex> startLock(m_startMutex);

	if (!m_active.exchange(false)) return Result();

	m_stopping = true;
	if (m_hookThreadId) PostThreadMessage(m_hookThreadId, WM_QUIT, 0, 0);
	m_queueCv.notify_all();
	m_stopCv.notify_all();

	return Result();
}

std::string ActionRecorder::GetActions()
{
	std::lock_guard<std::mutex> startLock(m_startMutex);
	FinalizeStop();
	return Result();
}

std::string ActionRecorder::GetActionCount()
{
	std::lock_guard<std::mutex> startLock(m_startMutex);
	FinalizeStop();
	std::lock_guard<std::mutex> lock(m_actionsMutex);
	return std::to_string(m_actions.size());
}

bool ActionRecorder::FinalizeStop()
{
	if (m_active.load()) return false;
	if (m_stopping.load()) {
		if (!m_hookFinished.load() || !m_workerFinished.load()) return false;
	}
	if (m_hookThread.joinable()) m_hookThread.join();
	if (m_workerThread.joinable()) m_workerThread.join();
	m_stopping = false;
	if (s_instance.load() == this) s_instance = nullptr;
	return true;
}

void ActionRecorder::Clear()
{
	std::lock_guard<std::mutex> lock(m_actionsMutex);
	m_actions.clear();
	m_dropped = 0;
}

void ActionRecorder::HookThread()
{
	MSG msg;
	PeekMessage(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
	m_hookThreadId = GetCurrentThreadId();

	HHOOK mouseHook = SetWindowsHookEx(WH_MOUSE_LL, MouseProc, hModule, 0);
	if (!mouseHook) mouseHook = SetWindowsHookEx(WH_MOUSE_LL, MouseProc, nullptr, 0);
	HHOOK keyboardHook = SetWindowsHookEx(WH_KEYBOARD_LL, KeyboardProc, hModule, 0);
	if (!keyboardHook) keyboardHook = SetWindowsHookEx(WH_KEYBOARD_LL, KeyboardProc, nullptr, 0);

	{
		std::lock_guard<std::mutex> lock(m_readyMutex);
		m_hookOk = mouseHook != nullptr && keyboardHook != nullptr;
		m_hookReady = true;
	}
	m_readyCv.notify_all();

	if (!m_hookOk || m_stopping.load()) {
		if (mouseHook) UnhookWindowsHookEx(mouseHook);
		if (keyboardHook) UnhookWindowsHookEx(keyboardHook);
		m_hookFinished = true;
		m_hookThreadId = 0;
		if (s_instance.load() == this) s_instance = nullptr;
		m_queueCv.notify_all();
		m_stopCv.notify_all();
		return;
	}

	BOOL result;
	while ((result = GetMessage(&msg, nullptr, 0, 0)) > 0) {
		TranslateMessage(&msg);
		DispatchMessage(&msg);
	}

	UnhookWindowsHookEx(mouseHook);
	UnhookWindowsHookEx(keyboardHook);
	m_hookFinished = true;
	m_hookThreadId = 0;
	if (s_instance.load() == this) s_instance = nullptr;
	m_queueCv.notify_all();
	m_stopCv.notify_all();
}

void ActionRecorder::WorkerThread()
{
	std::unique_ptr<WinUIAuto> ui;
	try {
		ui = std::make_unique<WinUIAuto>();
	}
	catch (const std::exception& e) {
		m_startError = e.what();
	}
	catch (...) {
		m_startError = "Не удалось инициализировать UI Automation.";
	}

	{
		std::lock_guard<std::mutex> lock(m_readyMutex);
		m_workerOk = ui != nullptr;
		m_workerReady = true;
	}
	m_readyCv.notify_all();

	if (!ui) {
		m_workerFinished = true;
		m_stopCv.notify_all();
		return;
	}

	while (true) {
		RawEvent event;
		bool hasEvent = false;
		{
			std::unique_lock<std::mutex> lock(m_queueMutex);
			auto ready = [this] { return (m_stopping.load() && m_hookFinished.load()) || !m_queue.empty(); };
			if (m_text.active) {
				m_queueCv.wait_for(lock, std::chrono::milliseconds(TEXT_POLL_INTERVAL), ready);
			}
			else {
				m_queueCv.wait(lock, ready);
			}
			if (!m_queue.empty()) {
				event = m_queue.front();
				m_queue.pop_front();
				hasEvent = true;
			}
			else if (m_stopping.load() && m_hookFinished.load()) {
				break;
			}
		}

		if (hasEvent) {
			try {
				ProcessEvent(*ui, event);
			}
			catch (...) {
				++m_dropped;
			}
			continue;
		}

		if (!m_text.active) continue;
		try {
			PollText(*ui);
		}
		catch (...) {
			++m_dropped;
		}
	}

	try {
		FlushText(*ui);
	}
	catch (...) {
		++m_dropped;
	}
	m_workerFinished = true;
	m_stopCv.notify_all();
}

void ActionRecorder::Enqueue(const RawEvent& event)
{
	try {
		std::lock_guard<std::mutex> lock(m_queueMutex);
		if (m_queue.size() >= MAX_QUEUE) {
			++m_dropped;
			return;
		}
		m_queue.push_back(event);
		m_queueCv.notify_one();
	}
	catch (...) {
		++m_dropped;
	}
}

LRESULT CALLBACK ActionRecorder::MouseProc(int nCode, WPARAM wParam, LPARAM lParam)
{
	ActionRecorder* self = s_instance.load();
	if (!self || nCode != HC_ACTION || self->m_stopping.load()) {
		return CallNextHookEx(nullptr, nCode, wParam, lParam);
	}

	switch (wParam) {
	case WM_LBUTTONDOWN:
	case WM_LBUTTONUP:
	case WM_RBUTTONDOWN:
	case WM_RBUTTONUP:
	case WM_MBUTTONDOWN:
	case WM_MBUTTONUP:
	case WM_MOUSEWHEEL:
	{
		auto* info = reinterpret_cast<MSLLHOOKSTRUCT*>(lParam);
		RawEvent event;
		event.type = RawType::Mouse;
		event.message = static_cast<UINT>(wParam);
		event.point = info->pt;
		event.window = WindowFromPoint(info->pt);
		event.time = info->time;
		event.mouseData = info->mouseData;
		++self->m_rawMouse;
		self->Enqueue(event);
		break;
	}
	default:
		break;
	}

	return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

LRESULT CALLBACK ActionRecorder::KeyboardProc(int nCode, WPARAM wParam, LPARAM lParam)
{
	ActionRecorder* self = s_instance.load();
	if (!self || nCode != HC_ACTION || self->m_stopping.load()) {
		return CallNextHookEx(nullptr, nCode, wParam, lParam);
	}

	auto* info = reinterpret_cast<KBDLLHOOKSTRUCT*>(lParam);
	DWORD vk = info->vkCode;

	if (info->flags & LLKHF_UP) {
		if (vk < self->m_pressedKeys.size()) self->m_pressedKeys[vk] = false;
		return CallNextHookEx(nullptr, nCode, wParam, lParam);
	}

	if (vk >= self->m_pressedKeys.size() || self->m_pressedKeys[vk]) {
		return CallNextHookEx(nullptr, nCode, wParam, lParam);
	}
	self->m_pressedKeys[vk] = true;

	if (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN) {
		RawEvent event;
		event.type = RawType::Keyboard;
		event.message = static_cast<UINT>(wParam);
		event.vkCode = vk;
		event.time = info->time;
		event.ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
		event.alt = (info->flags & LLKHF_ALTDOWN) != 0
			|| (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
		event.shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
		event.win = ((GetAsyncKeyState(VK_LWIN) & 0x8000) != 0)
			|| ((GetAsyncKeyState(VK_RWIN) & 0x8000) != 0);
		++self->m_rawKeyboard;
		self->Enqueue(event);
	}

	return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

void ActionRecorder::ProcessEvent(WinUIAuto& ui, const RawEvent& event)
{
	if (event.type == RawType::Mouse) {
		ProcessMouse(ui, event);
	}
	else {
		ProcessKey(ui, event);
	}
}

void ActionRecorder::ProcessMouse(WinUIAuto& ui, const RawEvent& event)
{
	switch (event.message) {
	case WM_LBUTTONDOWN:
	{
		FlushText(ui);
		m_pendingLeft = {};
		if (!IsTargetProcess(WindowProcessId(event.window)) || IsExcludedWindow(event.window)) {
			m_lastClick = {};
			return;
		}
		bool excluded = false;
		m_pendingLeft.element = ResolveElement(ui, event.point.x, event.point.y, &excluded);
		if (excluded) {
			m_pendingLeft = {};
			m_lastClick = {};
			return;
		}
		m_pendingLeft.valid = true;
		m_pendingLeft.point = event.point;
		m_pendingLeft.window = event.window;
		m_pendingLeft.time = event.time;
		if (IsTextElement(m_pendingLeft.element)) m_pendingLeft.textElement = m_pendingLeft.element;
		break;
	}
	case WM_LBUTTONUP:
	{
		if (!m_pendingLeft.valid) return;
		PendingClick pending = m_pendingLeft;
		m_pendingLeft = {};
		if (IsDrag(pending.point, event.point)) {
			m_lastClick = {};
			return;
		}

		JSON element = pending.element;
		if (element.is_null() && !pending.textElement.is_null()) element = pending.textElement;
		JSON action = BuildAction("Click", event, element);
		std::string id = JsonString(element, "Id");

		bool doubleClick = m_lastClick.valid
			&& event.time >= m_lastClick.time
			&& event.time - m_lastClick.time <= GetDoubleClickTime()
			&& std::abs(event.point.x - m_lastClick.point.x) <= GetSystemMetrics(SM_CXDOUBLECLK)
			&& std::abs(event.point.y - m_lastClick.point.y) <= GetSystemMetrics(SM_CYDOUBLECLK)
			&& (m_lastClick.elementId.empty() || id.empty() || m_lastClick.elementId == id);

		if (doubleClick) {
			action["Type"] = "DoubleClick";
			ReplaceLastClick(action);
			m_lastClick = {};
		}
		else {
			AddAction(action);
			m_lastClick.valid = true;
			m_lastClick.time = event.time;
			m_lastClick.point = event.point;
			m_lastClick.elementId = id;
		}

		if (!pending.textElement.is_null()) StartTextState(pending.textElement);
		break;
	}
	case WM_RBUTTONDOWN:
	{
		FlushText(ui);
		m_pendingRight = {};
		m_lastClick = {};
		if (!IsTargetProcess(WindowProcessId(event.window)) || IsExcludedWindow(event.window)) return;
		bool excluded = false;
		m_pendingRight.element = ResolveElement(ui, event.point.x, event.point.y, &excluded);
		if (excluded) {
			m_pendingRight = {};
			return;
		}
		m_pendingRight.valid = true;
		m_pendingRight.point = event.point;
		m_pendingRight.window = event.window;
		m_pendingRight.time = event.time;
		break;
	}
	case WM_RBUTTONUP:
	{
		if (!m_pendingRight.valid) return;
		PendingClick pending = m_pendingRight;
		m_pendingRight = {};
		if (IsDrag(pending.point, event.point)) return;
		AddAction(BuildAction("RightClick", event, pending.element));
		break;
	}
	case WM_MBUTTONDOWN:
		FlushText(ui);
		m_lastClick = {};
		break;
	case WM_MOUSEWHEEL:
	{
		FlushText(ui);
		m_lastClick = {};
		if (!IsTargetProcess(WindowProcessId(event.window)) || IsExcludedWindow(event.window)) return;
		int delta = GET_WHEEL_DELTA_WPARAM(event.mouseData);
		bool excluded = false;
		JSON element = ResolveElement(ui, event.point.x, event.point.y, &excluded);
		if (excluded) return;
		JSON action = BuildAction("Wheel", event, element);
		action["Direction"] = delta > 0 ? "Forward" : "Back";
		action["Delta"] = delta;
		AddAction(action);
		break;
	}
	default:
		break;
	}
}

void ActionRecorder::ProcessKey(WinUIAuto& ui, const RawEvent& event)
{
	m_lastClick = {};
	if (IsModifierKey(event.vkCode)) return;

	if (m_text.active) {
		JSON current = GetFocusedElement(ui);
		if (JsonString(current, "Id") == m_text.id) {
			m_text.lastValue = JsonValue(current, "Value");
		}
	}

	bool textKey = IsTextKey(event.vkCode) || (event.ctrl && IsTextChangingCombo(event.vkCode));
	if (textKey) {
		if (m_text.active) {
			m_text.typed = true;
		}
		else if (m_probeTextOnNextKey) {
			m_probeTextOnNextKey = false;
			JSON focused = GetFocusedElement(ui);
			if (focused.is_object() && !focused.empty()) {
				int64_t processId = focused.value("ProcessId", (int64_t)0);
				if ((m_processId == 0 || processId == 0 || processId == m_processId)
					&& !IsExcludedElement(focused) && IsTextElement(focused)) {
					StartTextState(focused, true);
				}
			}
		}
	}
	if (event.vkCode == VK_TAB || event.vkCode == VK_RETURN) {
		m_probeTextOnNextKey = true;
	}

	if (!ShouldRecordKey(event, m_text.active)) return;

	JSON focused = GetFocusedElement(ui);
	if (!focused.is_object() || focused.empty()) return;
	int64_t processId = focused.value("ProcessId", (int64_t)0);
	if (m_processId != 0 && processId != 0 && processId != m_processId) return;
	if (IsExcludedElement(focused)) return;

	std::string keyName = KeyName(event.vkCode);
	if (keyName.empty()) return;

	FlushText(ui);

	std::string keys;
	if (event.ctrl) keys += "CTRL+";
	if (event.alt) keys += "ALT+";
	if (event.shift) keys += "SHIFT+";
	if (event.win) keys += "WIN+";
	keys += keyName;

	JSON action = BuildAction("Keys", event, focused);
	action["Keys"] = keys;
	AddAction(action);
}

void ActionRecorder::PollText(WinUIAuto& ui)
{
	JSON focused = GetFocusedElement(ui);
	if (!focused.is_object() || focused.empty()) {
		FlushText(ui);
		return;
	}

	int64_t processId = focused.value("ProcessId", (int64_t)0);
	if (m_processId != 0 && processId != 0 && processId != m_processId) {
		FlushText(ui);
		return;
	}
	if (!IsTextElement(focused) || IsExcludedElement(focused)) {
		FlushText(ui);
		return;
	}

	std::string id = JsonString(focused, "Id");
	if (id.empty()) {
		FlushText(ui);
		return;
	}

	std::wstring value = JsonValue(focused, "Value");
	if (m_text.active && m_text.id == id) {
		m_text.lastValue = value;
		return;
	}

	FlushText(ui);
	StartTextState(focused);
}

void ActionRecorder::StartTextState(const JSON& element, bool typed)
{
	if (!IsTextElement(element)) return;
	std::string id = JsonString(element, "Id");
	if (id.empty()) return;
	std::wstring value = JsonValue(element, "Value");
	m_text.active = true;
	m_text.typed = typed;
	m_text.force = typed;
	m_text.processId = m_processId;
	m_text.id = id;
	m_text.initialValue = value;
	m_text.lastValue = value;
	m_text.element = element;
}

void ActionRecorder::FlushText(WinUIAuto& ui)
{
	if (!m_text.active) return;

	if (!m_text.typed) {
		m_text = {};
		return;
	}

	std::wstring value = m_text.lastValue;
	JSON current = GetFocusedElement(ui);
	bool sameElement = JsonString(current, "Id") == m_text.id;
	if (sameElement) {
		value = JsonValue(current, "Value");
	}
	else if (!m_text.id.empty()) {
		try {
			JSON element = JSON::parse(ui.ElementById(m_text.id));
			if (JsonString(element, "Id") == m_text.id) {
				value = JsonValue(element, "Value");
			}
		}
		catch (...) {
		}
	}

	if (m_text.force || value != m_text.initialValue) {
		JSON element = m_text.element;
		element["InitialValue"] = WideToUtf8(m_text.initialValue);
		if (sameElement && JsonString(current, "Name") != JsonString(element, "Name")) {
			element["Name"] = "";
		}
		RawEvent event;
		event.time = static_cast<DWORD>(GetTickCount64());
		JSON action = BuildAction("Text", event, element);
		action["Text"] = WideToUtf8(value);
		AddAction(action);
	}

	m_text = {};
}

JSON ActionRecorder::ResolveElement(WinUIAuto& ui, int x, int y, bool* excluded) const
{
	if (excluded) *excluded = false;
	JSON element;
	try {
		element = JSON::parse(ui.ElementFromPoint(x, y));
	}
	catch (...) {
		return JSON();
	}
	if (!element.is_object() || element.empty()) return JSON();
	int64_t processId = element.value("ProcessId", (int64_t)0);
	if (m_processId != 0 && processId != 0 && processId != m_processId) return JSON();
	if (IsExcludedElement(element)) {
		if (excluded) *excluded = true;
		return JSON();
	}
	return element;
}

JSON ActionRecorder::GetFocusedElement(WinUIAuto& ui) const
{
	try {
		return JSON::parse(ui.GetFocusedElement());
	}
	catch (...) {
		return JSON();
	}
}

bool ActionRecorder::IsTargetProcess(DWORD processId) const
{
	if (m_processId == 0) return processId != 0;
	return processId == m_processId;
}

bool ActionRecorder::IsExcludedWindow(HWND window) const
{
	if (!m_excludeWindow || !window) return false;
	return window == m_excludeWindow || GetAncestor(window, GA_ROOT) == m_excludeWindow;
}

bool ActionRecorder::IsExcludedElement(const JSON& element) const
{
	if (!element.is_object()) return false;

	if (!m_excludeElementIds.empty()) {
		std::string id = JsonString(element, "Id");
		for (const auto& excluded : m_excludeElementIds) {
			if (!id.empty() && id == excluded) return true;
		}
		auto ancestors = element.find("AncestorIds");
		if (ancestors != element.end() && ancestors->is_array()) {
			for (const auto& ancestor : *ancestors) {
				if (!ancestor.is_string()) continue;
				const std::string& ancestorId = ancestor.get<std::string>();
				for (const auto& excluded : m_excludeElementIds) {
					if (ancestorId == excluded) return true;
				}
			}
		}
	}

	HWND window = reinterpret_cast<HWND>(static_cast<intptr_t>(element.value("NativeWindowHandle", (int64_t)0)));
	if (!window) {
		auto it = element.find("Window");
		if (it != element.end() && it->is_object()) {
			window = reinterpret_cast<HWND>(static_cast<intptr_t>(it->value("Handle", (int64_t)0)));
		}
	}
	return IsExcludedWindow(window);
}

bool ActionRecorder::IsTextElement(const JSON& element) const
{
	if (!element.is_object() || element.empty()) return false;
	if (element.value("IsPassword", false)) return false;
	if (!element.value("IsValuePatternAvailable", false)) return false;
	if (element.value("ValueIsReadOnly", false)) return false;
	if (JsonString(element, "Id").empty()) return false;

	static const std::set<std::string> excluded = {
		"Button", "CheckBox", "RadioButton", "ListItem", "MenuItem", "TabItem",
		"TreeItem", "Window", "TitleBar", "ScrollBar", "ToolBar", "StatusBar",
		"ProgressBar", "Image", "Hyperlink", "Text"
	};
	return excluded.find(JsonString(element, "Type")) == excluded.end();
}

bool ActionRecorder::ShouldRecordKey(const RawEvent& event, bool textActive) const
{
	if (KeyName(event.vkCode).empty()) return false;

	bool modified = event.ctrl || event.alt || event.win;
	if (modified) {
		return !(textActive && event.ctrl && IsEditingCombo(event.vkCode));
	}
	if (IsFunctionKey(event.vkCode)) return true;
	if (!textActive && event.vkCode == VK_SPACE) return true;
	if (IsNavigationKey(event.vkCode)) {
		return !(textActive && IsEditingKey(event.vkCode));
	}
	return false;
}

bool ActionRecorder::IsModifierKey(DWORD vk) const
{
	switch (vk) {
	case VK_SHIFT:
	case VK_LSHIFT:
	case VK_RSHIFT:
	case VK_CONTROL:
	case VK_LCONTROL:
	case VK_RCONTROL:
	case VK_MENU:
	case VK_LMENU:
	case VK_RMENU:
	case VK_LWIN:
	case VK_RWIN:
		return true;
	default:
		return false;
	}
}

bool ActionRecorder::IsFunctionKey(DWORD vk) const
{
	return vk >= VK_F1 && vk <= VK_F24;
}

bool ActionRecorder::IsNavigationKey(DWORD vk) const
{
	switch (vk) {
	case VK_TAB:
	case VK_RETURN:
	case VK_ESCAPE:
	case VK_PRIOR:
	case VK_NEXT:
	case VK_END:
	case VK_HOME:
	case VK_LEFT:
	case VK_UP:
	case VK_RIGHT:
	case VK_DOWN:
	case VK_INSERT:
	case VK_DELETE:
	case VK_BACK:
	case VK_PAUSE:
	case VK_SNAPSHOT:
		return true;
	default:
		return IsFunctionKey(vk);
	}
}

bool ActionRecorder::IsEditingKey(DWORD vk) const
{
	switch (vk) {
	case VK_BACK:
	case VK_DELETE:
	case VK_LEFT:
	case VK_UP:
	case VK_RIGHT:
	case VK_DOWN:
	case VK_HOME:
	case VK_END:
	case VK_PRIOR:
	case VK_NEXT:
		return true;
	default:
		return false;
	}
}

bool ActionRecorder::IsEditingCombo(DWORD vk) const
{
	switch (vk) {
	case 'A':
	case 'C':
	case 'V':
	case 'X':
	case 'Y':
	case 'Z':
	case VK_BACK:
	case VK_DELETE:
	case VK_LEFT:
	case VK_RIGHT:
	case VK_HOME:
	case VK_END:
		return true;
	default:
		return false;
	}
}

bool ActionRecorder::IsTextKey(DWORD vk) const
{
	if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return true;
	if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return true;
	switch (vk) {
	case VK_SPACE:
	case VK_BACK:
	case VK_DELETE:
	case VK_OEM_1:
	case VK_OEM_PLUS:
	case VK_OEM_COMMA:
	case VK_OEM_MINUS:
	case VK_OEM_PERIOD:
	case VK_OEM_2:
	case VK_OEM_3:
	case VK_OEM_4:
	case VK_OEM_5:
	case VK_OEM_6:
	case VK_OEM_7:
	case VK_OEM_8:
	case VK_OEM_102:
		return true;
	default:
		return false;
	}
}

bool ActionRecorder::IsTextChangingCombo(DWORD vk) const
{
	switch (vk) {
	case 'V':
	case 'X':
	case 'Y':
	case 'Z':
		return true;
	default:
		return false;
	}
}

std::string ActionRecorder::KeyName(DWORD vk) const
{
	if (vk >= 'A' && vk <= 'Z') return std::string(1, static_cast<char>(vk));
	if (vk >= '0' && vk <= '9') return std::string(1, static_cast<char>(vk));
	if (vk >= VK_F1 && vk <= VK_F24) return "F" + std::to_string(vk - VK_F1 + 1);
	if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return "NUMPAD" + std::to_string(vk - VK_NUMPAD0);

	switch (vk) {
	case VK_TAB: return "TAB";
	case VK_RETURN: return "ENTER";
	case VK_ESCAPE: return "ESC";
	case VK_BACK: return "BACK";
	case VK_SPACE: return "SPACE";
	case VK_PRIOR: return "PRIOR";
	case VK_NEXT: return "NEXT";
	case VK_END: return "END";
	case VK_HOME: return "HOME";
	case VK_LEFT: return "LEFT";
	case VK_UP: return "UP";
	case VK_RIGHT: return "RIGHT";
	case VK_DOWN: return "DOWN";
	case VK_INSERT: return "INSERT";
	case VK_DELETE: return "DELETE";
	case VK_PAUSE: return "PAUSE";
	case VK_CAPITAL: return "CAPITAL";
	case VK_SNAPSHOT: return "SNAPSHOT";
	case VK_APPS: return "APPS";
	case VK_SLEEP: return "SLEEP";
	case VK_ADD: return "ADD";
	case VK_SUBTRACT: return "SUBTRACT";
	case VK_MULTIPLY: return "MULTIPLY";
	case VK_DIVIDE: return "DIVIDE";
	case VK_DECIMAL: return "DECIMAL";
	case VK_NUMLOCK: return "NUMLOCK";
	case VK_SCROLL: return "SCROLL";
	case VK_CLEAR: return "CLEAR";
	case VK_SEPARATOR: return "SEPARATOR";
	case VK_OEM_1: return "OEM_1";
	case VK_OEM_PLUS: return "OEM_PLUS";
	case VK_OEM_COMMA: return "OEM_COMMA";
	case VK_OEM_MINUS: return "OEM_MINUS";
	case VK_OEM_PERIOD: return "OEM_PERIOD";
	case VK_OEM_2: return "OEM_2";
	case VK_OEM_3: return "OEM_3";
	case VK_OEM_4: return "OEM_4";
	case VK_OEM_5: return "OEM_5";
	case VK_OEM_6: return "OEM_6";
	case VK_OEM_7: return "OEM_7";
	case VK_OEM_8: return "OEM_8";
	case VK_OEM_102: return "OEM_102";
	default: return {};
	}
}

JSON ActionRecorder::BuildAction(const char* type, const RawEvent& event, const JSON& element) const
{
	JSON action;
	action["Type"] = type;
	action["X"] = event.point.x;
	action["Y"] = event.point.y;
	action["Time"] = static_cast<int64_t>(event.time - static_cast<DWORD>(m_startTime));

	HWND window = event.window;
	if (!window && element.is_object()) {
		auto it = element.find("Window");
		if (it != element.end() && it->is_object()) {
			window = reinterpret_cast<HWND>(static_cast<intptr_t>(it->value("Handle", (int64_t)0)));
		}
		if (!window) {
			window = reinterpret_cast<HWND>(static_cast<intptr_t>(element.value("NativeWindowHandle", (int64_t)0)));
		}
	}
	if (window) {
		action["Window"] = { { "Handle", static_cast<int64_t>(reinterpret_cast<intptr_t>(window)) } };
	}

	if (element.is_object() && !element.empty()) {
		action["Element"] = element;
	}

	int64_t processId = element.is_object() ? element.value("ProcessId", (int64_t)0) : 0;
	if (!processId && window) processId = WindowProcessId(window);
	if (processId) action["ProcessId"] = processId;

	return action;
}

void ActionRecorder::AddAction(const JSON& action)
{
	std::lock_guard<std::mutex> lock(m_actionsMutex);
	if (m_actions.size() >= MAX_ACTIONS) {
		++m_dropped;
		return;
	}
	m_actions.push_back(action);
}

void ActionRecorder::ReplaceLastClick(const JSON& action)
{
	std::lock_guard<std::mutex> lock(m_actionsMutex);
	if (!m_actions.empty() && m_actions.back().value("Type", "") == "Click") {
		m_actions.back() = action;
		return;
	}
	if (m_actions.size() >= MAX_ACTIONS) {
		++m_dropped;
		return;
	}
	m_actions.push_back(action);
}

std::string ActionRecorder::Result() const
{
	JSON result;
	result["Error"] = m_startError;
	result["Dropped"] = static_cast<int64_t>(m_dropped.load());
	result["RawMouse"] = m_rawMouse.load();
	result["RawKeyboard"] = m_rawKeyboard.load();
	result["Recording"] = m_active.load();
	result["Stopping"] = m_stopping.load();
	result["Actions"] = JSON::array();

	{
		std::lock_guard<std::mutex> lock(m_actionsMutex);
		for (const auto& action : m_actions) {
			result["Actions"].push_back(action);
		}
	}

	return result.dump();
}

DWORD ActionRecorder::WindowProcessId(HWND window) const
{
	DWORD processId = 0;
	if (window) GetWindowThreadProcessId(window, &processId);
	return processId;
}

bool ActionRecorder::IsDrag(const POINT& from, const POINT& to)
{
	int dragX = GetSystemMetrics(SM_CXDRAG);
	int dragY = GetSystemMetrics(SM_CYDRAG);
	if (dragX < 2) dragX = 2;
	if (dragY < 2) dragY = 2;
	return std::abs(to.x - from.x) > dragX || std::abs(to.y - from.y) > dragY;
}

#endif//_WINDOWS
