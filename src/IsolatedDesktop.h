#pragma once

#ifdef _WINDOWS

#include <cstdint>
#include <string>
#include <vector>
#include <windows.h>

// Изолированные Win32-рабочие столы (hidden desktop) для клиента тестирования.
// Сессия владеет desktop и job object; процесс запускается через lpDesktop и
// назначается job до возобновления. Все методы возвращают JSON в UTF-8, кроме
// служебных предикатов.
namespace IsolatedDesktop {

// Запускает процесс на новом (или указанном) hidden desktop.
// name пустое — имя генерируется. Возвращает JSON формата ЗапуститьПроцесс
// с дополнительными полями Isolated и DesktopName.
std::string StartProcess(const std::wstring& command,
                         const std::wstring& windowMode,
                         const std::wstring& name);

// Останавливает процесс. Для сессии с job завершает job, затем обновляет
// состояние процесса через ProcessUtils. Возвращает JSON ЗавершитьПроцесс.
std::string StopProcess(int64_t pid, const std::wstring& startTime, bool force);

// Признак того, что PID принадлежит изолированному desktop.
bool IsIsolated(int64_t pid);

// Имя desktop для PID: сначала сессия, затем поиск по потокам/desktop'ам.
bool GetDesktopName(int64_t pid, std::wstring& name);

// Перечисляет окна процесса на его изолированном desktop.
// false — PID не изолирован или desktop недоступен.
bool EnumProcessWindows(int64_t pid, std::vector<HWND>& windows);

// Информация о сессии/desktop по PID.
std::string GetSession(int64_t pid);

// Список активных сессий.
std::string GetList();

// Счётчик экземпляров компоненты. Последний Release останавливает сессии.
void AddRef();
void Release();

// Останавливает job, закрывает desktop и job. Вызывается при выгрузке компоненты.
void Shutdown();

} // namespace IsolatedDesktop

#endif //_WINDOWS
