#pragma once

#include <cstdint>
#include <string>

// Результат запуска процесса без JSON-обёртки.
struct ProcessStartResult {
	int errorCode = 0;
	std::string error;
	int64_t pid = 0;
	std::string startTime;
	std::string startTimeUtc;
	bool immediateExit = false;
	bool hasExitCode = false;
	int exitCode = 0;
};

// Кроссплатформенный запуск и сопровождение процессов по паре PID + StartTime.
// StartProcess/StopProcess/GetProcessState возвращают JSON в UTF-8; конвертацию
// в std::wstring выполняет ProcessManager на границе компоненты.
// GetStartTime возвращает каноническую строку StartTime и UTC-представление.
class ProcessUtils
{
public:
	static std::string StartProcess(const std::wstring& command,
	                                const std::wstring& windowMode);
#ifdef _WINDOWS
	// Запускает процесс на указанном desktop. jobHandle — job object владельца
	// сессии; процесс создаётся приостановленным, назначается job и только
	// затем возобновляется.
	static bool StartProcessOnDesktop(const std::wstring& command,
	                                  const std::wstring& windowMode,
	                                  const std::wstring& desktopName,
	                                  void* jobHandle,
	                                  ProcessStartResult& result);
#endif
	static std::string StopProcess(int64_t pid,
	                               const std::wstring& startTime,
	                               bool force);
	static std::string GetProcessState(int64_t pid,
	                                   const std::wstring& startTime);

	// Канонический StartTime процесса. Для уже завершившегося процесса
	// на Windows значение доступно, пока открыт handle; на Linux — пока
	// существует запись /proc.
	static bool GetStartTime(int64_t pid,
	                         std::string& startTime,
	                         std::string& startTimeUtc);

	// Счётчик экземпляров компоненты. Первый AddRef запускает reaper,
	// последний Release останавливает его.
	static void AddRef();
	static void Release();
	static void Shutdown();
};
