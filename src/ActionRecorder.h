#pragma once

#ifdef _WINDOWS

#include "stdafx.h"

#include <atomic>
#include <array>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

class WinUIAuto;

class ActionRecorder {
public:
	ActionRecorder();
	~ActionRecorder();

	std::string Start(DWORD processId, HWND excludeWindow, const std::string& excludeElementId);
	std::string Stop();
	std::string GetActions();
	std::string GetActionCount();
	void Clear();
	bool IsRecording() const { return m_active.load(); }

private:
	enum class RawType {
		Mouse,
		Keyboard,
	};

	struct RawEvent {
		RawType type = RawType::Mouse;
		UINT message = 0;
		POINT point{};
		HWND window = nullptr;
		DWORD time = 0;
		DWORD mouseData = 0;
		DWORD vkCode = 0;
		bool ctrl = false;
		bool alt = false;
		bool shift = false;
		bool win = false;
	};

	struct PendingClick {
		bool valid = false;
		POINT point{};
		HWND window = nullptr;
		DWORD time = 0;
		JSON element;
		JSON textElement;
	};

	struct TextState {
		bool active = false;
		bool typed = false;
		bool force = false;
		DWORD processId = 0;
		std::string id;
		std::wstring initialValue;
		std::wstring lastValue;
		JSON element;
	};

	struct LastClick {
		bool valid = false;
		DWORD time = 0;
		POINT point{};
		std::string elementId;
	};

	static LRESULT CALLBACK MouseProc(int nCode, WPARAM wParam, LPARAM lParam);
	static LRESULT CALLBACK KeyboardProc(int nCode, WPARAM wParam, LPARAM lParam);
	static std::atomic<ActionRecorder*> s_instance;

	void HookThread();
	void WorkerThread();
	void Enqueue(const RawEvent& event);
	void ProcessEvent(WinUIAuto& ui, const RawEvent& event);
	void ProcessMouse(WinUIAuto& ui, const RawEvent& event);
	void ProcessKey(WinUIAuto& ui, const RawEvent& event);
	void PollText(WinUIAuto& ui);
	void FlushText(WinUIAuto& ui);
	void StartTextState(const JSON& element, bool typed = false);
	JSON ResolveElement(WinUIAuto& ui, int x, int y, bool* excluded = nullptr) const;
	JSON GetFocusedElement(WinUIAuto& ui) const;
	bool IsTargetProcess(DWORD processId) const;
	bool IsExcludedWindow(HWND window) const;
	bool IsExcludedElement(const JSON& element) const;
	bool IsTextElement(const JSON& element) const;
	bool ShouldRecordKey(const RawEvent& event, bool textActive) const;
	bool IsModifierKey(DWORD vk) const;
	bool IsFunctionKey(DWORD vk) const;
	bool IsNavigationKey(DWORD vk) const;
	bool IsEditingKey(DWORD vk) const;
	bool IsEditingCombo(DWORD vk) const;
	bool IsTextKey(DWORD vk) const;
	bool IsTextChangingCombo(DWORD vk) const;
	std::string KeyName(DWORD vk) const;
	JSON BuildAction(const char* type, const RawEvent& event, const JSON& element) const;
	void AddAction(const JSON& action);
	void ReplaceLastClick(const JSON& action);
	std::string Result() const;
	bool FinalizeStop();
	DWORD WindowProcessId(HWND window) const;
	static bool IsDrag(const POINT& from, const POINT& to);

	std::atomic<bool> m_active{ false };
	std::atomic<bool> m_stopping{ false };
	std::atomic<bool> m_hookFinished{ false };
	std::atomic<bool> m_workerFinished{ false };
	DWORD m_processId = 0;
	HWND m_excludeWindow = nullptr;
	std::vector<std::string> m_excludeElementIds;
	ULONGLONG m_startTime = 0;

	std::thread m_hookThread;
	std::thread m_workerThread;
	std::atomic<DWORD> m_hookThreadId{ 0 };
	std::mutex m_startMutex;
	std::mutex m_queueMutex;
	std::condition_variable m_queueCv;
	std::deque<RawEvent> m_queue;
	mutable std::mutex m_actionsMutex;
	std::vector<JSON> m_actions;
	std::atomic<size_t> m_dropped{ 0 };
	std::atomic<int64_t> m_rawMouse{ 0 };
	std::atomic<int64_t> m_rawKeyboard{ 0 };

	std::mutex m_readyMutex;
	std::condition_variable m_readyCv;
	std::condition_variable m_stopCv;
	bool m_hookReady = false;
	bool m_hookOk = false;
	bool m_workerReady = false;
	bool m_workerOk = false;
	std::string m_startError;

	PendingClick m_pendingLeft;
	PendingClick m_pendingRight;
	TextState m_text;
	LastClick m_lastClick;
	bool m_probeTextOnNextKey = false;
	std::array<bool, 256> m_pressedKeys{};
};

#endif//_WINDOWS
