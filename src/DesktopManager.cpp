#ifdef _WINDOWS

//  Copyright (c) 2015, 2016 Jari Pennanen
//  https://github.com/Ciantic/VirtualDesktopAccessor

#define WIN32_LEAN_AND_MEAN  // Exclude rarely-used stuff from Windows headers
// Windows Header Files:
#include <windows.h>
#include <inspectable.h>
#include <SDKDDKVer.h>
#include <ObjectArray.h>
#include <stdio.h>
#include "Win10Desktops.h"

#define VDA_VirtualDesktopCreated 5
#define VDA_VirtualDesktopDestroyBegin 4
#define VDA_VirtualDesktopDestroyFailed 3
#define VDA_VirtualDesktopDestroyed 2
#define VDA_ViewVirtualDesktopChanged 1
#define VDA_CurrentVirtualDesktopChanged 0

#define VDA_IS_NORMAL 1
#define VDA_IS_MINIMIZED 2
#define VDA_IS_MAXIMIZED 3

std::map<HWND, int> listeners;
IServiceProvider* pServiceProvider = nullptr;
IVirtualDesktopManagerInternal *pDesktopManagerInternal = nullptr;
IVirtualDesktopManager *pDesktopManager = nullptr;
IApplicationViewCollection *viewCollection = nullptr;
IVirtualDesktopPinnedApps *pinnedApps = nullptr;
IVirtualDesktopNotificationService* pDesktopNotificationService = nullptr;
BOOL registeredForNotifications = FALSE;

DWORD idNotificationService = 0;

static std::u16string g_lastDesktopError;

static void SetDesktopError(const wchar_t* stage, HRESULT hr)
{
	wchar_t buf[256] = {};
	swprintf_s(buf, 256, L"%s: HRESULT 0x%08X", stage, (unsigned)hr);
	g_lastDesktopError.assign(reinterpret_cast<const char16_t*>(buf));
}

static void SetDesktopError(const wchar_t* stage)
{
	g_lastDesktopError.assign(reinterpret_cast<const char16_t*>(stage));
}

std::u16string GetLastDesktopError()
{
	return g_lastDesktopError;
}

// COM инициализируется один раз на процесс и в модели STA: ImmersiveShell —
// LOCAL_SERVER, и в MTA CoCreateInstance вернёт ошибку с невнятной причиной.
// Флаг нужен, чтобы не копить счётчик инициализаций: раньше CoInitialize
// вызывался на каждом входе в _RegisterService и ни разу не паровался.
static bool g_comInitialized = false;

static bool _InitComOnce() {
	if (g_comInitialized) {
		return true;
	}
	HRESULT hr = ::CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
	if (hr == RPC_E_CHANGED_MODE) {
		// Поток уже инициализирован в MTA — переинициализировать нельзя, и
		// повторять попытку на каждом вызове бессмысленно.
		SetDesktopError(L"CoInitializeEx: поток в MTA (RPC_E_CHANGED_MODE)");
		return false;
	}
	if (FAILED(hr)) {
		SetDesktopError(L"CoInitializeEx", hr);
		return false;
	}
	// S_FALSE — COM уже был инициализирован этим же потоком в той же модели,
	// но счётчик всё равно увеличен: парный CoUninitialize нужен и здесь.
	g_comInitialized = true;
	return true;
}

static void _UninitCom() {
	if (g_comInitialized) {
		::CoUninitialize();
		g_comInitialized = false;
	}
}

// Возвращает false, если интерфейсы оболочки недоступны.
// Исключений не бросает: вызывающие методы возвращают -1 / false / nullptr,
// а причина сохраняется в g_lastDesktopError (см. GetLastDesktopError).
// Освободить все интерфейсы оболочки и вернуть глобальное состояние в
// исходное. Нужна и при принудительной перерегистрации, и при ошибке:
// иначе «наполовину» инициализированный кэш (pServiceProvider есть, а
// pDesktopManagerInternal ещё нет) следующий вызов считает рабочим и
// разыменовывает nullptr. На Windows Server 2025 без проводника часть
// QueryService отказывает, и это ровно тот случай.
static void _ResetServices() {
	if (pDesktopNotificationService) { pDesktopNotificationService->Release(); pDesktopNotificationService = nullptr; }
	if (pinnedApps) { pinnedApps->Release(); pinnedApps = nullptr; }
	if (viewCollection) { viewCollection->Release(); viewCollection = nullptr; }
	if (pDesktopManager) { pDesktopManager->Release(); pDesktopManager = nullptr; }
	if (pDesktopManagerInternal) { pDesktopManagerInternal->Release(); pDesktopManagerInternal = nullptr; }
	if (pServiceProvider) { pServiceProvider->Release(); pServiceProvider = nullptr; }
	listeners.clear();
	registeredForNotifications = FALSE;
}

static bool _FailRegister(const wchar_t* stage, HRESULT hr) {
	if (FAILED(hr)) {
		SetDesktopError(stage, hr);
	} else {
		SetDesktopError(stage);
	}
	_ResetServices();
	// Регистрация не удалась — интерфейсов не осталось, и парный CoUninitialize
	// вернёт счётчик COM в исходное состояние. Следующий вызов инициализирует
	// COM заново.
	_UninitCom();
	return false;
}

bool _RegisterService(BOOL force = FALSE) {
	// Ошибка описывает последнюю операцию, поэтому на входе она всегда пуста:
	// иначе после успешной перерегистрации ПолучитьОшибкуРабочихСтолов
	// возвращал бы причину прошлого, уже отработавшего сбоя.
	g_lastDesktopError.clear();

	if (force) {
		_ResetServices();
	}

	if (pServiceProvider != nullptr) {
		// Полная инициализация — только когда есть все обязательные сервисы.
		if (pDesktopManagerInternal != nullptr && pDesktopManager != nullptr
			&& viewCollection != nullptr) {
			return true;
		}
		// Прошлая попытка оборвалась на середине: кэш негодный, начинаем заново.
		_ResetServices();
	}

	if (!_InitComOnce()) {
		return false;
	}

	HRESULT hr = ::CoCreateInstance(
		CLSID_ImmersiveShell, NULL, CLSCTX_LOCAL_SERVER,
		__uuidof(IServiceProvider), (PVOID*)&pServiceProvider);

	if (FAILED(hr) || pServiceProvider == nullptr) {
		return _FailRegister(L"CoCreateInstance(ImmersiveShell)", hr);
	}

	hr = pServiceProvider->QueryService(__uuidof(IApplicationViewCollection), &viewCollection);
	if (FAILED(hr) || viewCollection == nullptr) {
		return _FailRegister(L"QueryService(IApplicationViewCollection)", hr);
	}

	hr = pServiceProvider->QueryService(__uuidof(IVirtualDesktopManager), &pDesktopManager);
	if (FAILED(hr) || pDesktopManager == nullptr) {
		return _FailRegister(L"QueryService(IVirtualDesktopManager)", hr);
	}

	// Необязательные сервисы: их отсутствие не блокирует работу с рабочими столами
	pServiceProvider->QueryService(
		CLSID_VirtualDesktopPinnedApps,
		__uuidof(IVirtualDesktopPinnedApps), (PVOID*)&pinnedApps);

	hr = pServiceProvider->QueryService(
		CLSID_VirtualDesktopManagerInternal,
		__uuidof(IVirtualDesktopManagerInternal), (PVOID*)&pDesktopManagerInternal);
	if (FAILED(hr) || pDesktopManagerInternal == nullptr) {
		return _FailRegister(L"QueryService(IVirtualDesktopManagerInternal)", hr);
	}

	pServiceProvider->QueryService(
		CLSID_IVirtualNotificationService,
		__uuidof(IVirtualDesktopNotificationService),
		(PVOID*)&pDesktopNotificationService);

	return true;
}

int GetDesktopCount()
{
	if (!_RegisterService()) return -1;

	IObjectArray *pObjectArray = nullptr;
	HRESULT hr = pDesktopManagerInternal->GetDesktops(&pObjectArray);
	if (FAILED(hr) || pObjectArray == nullptr) {
		return -1;
	}

	UINT count = 0;
	hr = pObjectArray->GetCount(&count);
	pObjectArray->Release();
	return SUCCEEDED(hr) ? (int)count : -1;
}

int GetDesktopNumberById(const GUID &desktopId) {
	if (!_RegisterService()) return -1;

	IObjectArray *pObjectArray = nullptr;
	HRESULT hr = pDesktopManagerInternal->GetDesktops(&pObjectArray);
	if (FAILED(hr) || pObjectArray == nullptr) {
		return -1;
	}

	UINT count = 0;
	hr = pObjectArray->GetCount(&count);
	if (FAILED(hr)) {
		pObjectArray->Release();
		return -1;
	}

	int found = -1;
	for (UINT i = 0; i < count; i++)
	{
		IVirtualDesktop *pDesktop = nullptr;

		if (FAILED(pObjectArray->GetAt(i, __uuidof(IVirtualDesktop), (void**)&pDesktop)) || pDesktop == nullptr)
			continue;

		GUID id = { 0 };
		if (SUCCEEDED(pDesktop->GetID(&id)) && id == desktopId)
		{
			found = i;
			pDesktop->Release();
			break;
		}

		pDesktop->Release();
	}

	pObjectArray->Release();
	return found;
}

IVirtualDesktop* _GetDesktopByNumber(int number) {
	if (!_RegisterService()) return nullptr;

	IObjectArray *pObjectArray = nullptr;
	HRESULT hr = pDesktopManagerInternal->GetDesktops(&pObjectArray);
	IVirtualDesktop* found = nullptr;

	if (SUCCEEDED(hr) && pObjectArray != nullptr)
	{
		UINT count = 0;
		hr = pObjectArray->GetCount(&count);
		if (SUCCEEDED(hr) && number >= 0 && (UINT)number < count) {
			pObjectArray->GetAt(number, __uuidof(IVirtualDesktop), (void**)&found);
		}
		pObjectArray->Release();
	}

	return found;
}

GUID GetWindowDesktopId(HWND window) {
	if (!_RegisterService()) return GUID{};

	GUID pDesktopId = {};
	pDesktopManager->GetWindowDesktopId(window, &pDesktopId);

	return pDesktopId;
}

int GetWindowDesktopNumber(HWND window) {
	if (!_RegisterService()) return -1;

	GUID pDesktopId = {};
	if (SUCCEEDED(pDesktopManager->GetWindowDesktopId(window, &pDesktopId))) {
		return GetDesktopNumberById(pDesktopId);
	}

	return -1;
}

int IsWindowOnCurrentVirtualDesktop(HWND window) {
	if (!_RegisterService()) return -1;

	BOOL b;
	if (SUCCEEDED(pDesktopManager->IsWindowOnCurrentVirtualDesktop(window, &b))) {
		return b;
	}

	return -1;
}

GUID GetDesktopIdByNumber(int number) {
	GUID id;
	IVirtualDesktop* pDesktop = _GetDesktopByNumber(number);
	if (pDesktop != nullptr) {
		pDesktop->GetID(&id);
		pDesktop->Release();
	}
	return id;
}

int IsWindowOnDesktopNumber(HWND window, int number) {
	if (!_RegisterService()) return -1;
	IApplicationView* app = nullptr;
	if (window == 0) {
		return -1;
	}
	if (FAILED(viewCollection->GetViewForHwnd(window, &app)) || app == nullptr) {
		return -1;
	}
	GUID desktopId = { 0 };
	HRESULT hr = app->GetVirtualDesktopId(&desktopId);
	app->Release();
	if (FAILED(hr)) {
		return -1;
	}

	// Идентификатор искомого стола берётся один раз: GetDesktopIdByNumber —
	// это полный GetDesktops плюс линейный поиск, второй вызов ничего не менял.
	GUID desktopCheckId = GetDesktopIdByNumber(number);
	if (desktopCheckId == GUID_NULL || desktopId == GUID_NULL) {
		return -1;
	}

	return desktopId == desktopCheckId ? 1 : 0;
}

BOOL MoveWindowToDesktopNumber(HWND window, int number) {
	if (!_RegisterService()) return false;

	// Проверка окна — до _GetDesktopByNumber: та возвращает владеющую ссылку,
	// и при раннем возврате её пришлось бы освобождать в каждой ветке. Раньше
	// ветка window == 0 как раз её и теряла.
	if (window == 0) {
		SetDesktopError(L"MoveWindowToDesktopNumber: window == 0");
		return false;
	}

	IVirtualDesktop* pDesktop = _GetDesktopByNumber(number);
	if (pDesktop == nullptr) {
		SetDesktopError(L"MoveWindowToDesktopNumber: рабочий стол не найден");
		return false;
	}

	bool ok = false;
	IApplicationView* app = nullptr;
	if (SUCCEEDED(viewCollection->GetViewForHwnd(window, &app)) && app != nullptr) {
		HRESULT hr = pDesktopManagerInternal->MoveViewToDesktop(app, pDesktop);
		ok = SUCCEEDED(hr);
		if (FAILED(hr)) {
			SetDesktopError(L"MoveViewToDesktop", hr);
		}
		app->Release();
	}
	else {
		SetDesktopError(L"GetViewForHwnd");
	}
	pDesktop->Release();
	return ok;
}

int GetDesktopNumber(IVirtualDesktop *pDesktop) {
	if (!_RegisterService()) return -1;

	if (pDesktop == nullptr) {
		return -1;
	}

	GUID guid;

	if (SUCCEEDED(pDesktop->GetID(&guid))) {
		return GetDesktopNumberById(guid);
	}

	return -1;
}

IVirtualDesktop* GetCurrentDesktop() {
	if (!_RegisterService()) return nullptr;

	if (pDesktopManagerInternal == nullptr) {
		return nullptr;
	}
	IVirtualDesktop* found = nullptr;
	pDesktopManagerInternal->GetCurrentDesktop(&found);
	return found;
}

int GetCurrentDesktopNumber() {
	IVirtualDesktop* virtualDesktop = GetCurrentDesktop();
	int number = GetDesktopNumber(virtualDesktop);
	if (virtualDesktop) virtualDesktop->Release();
	return number;
}

IVirtualDesktop* CreateDesktopW() {
	if (!_RegisterService()) return nullptr;

	if (pDesktopManagerInternal == nullptr) {
		return nullptr;
	}
	IVirtualDesktop* found = nullptr;
	pDesktopManagerInternal->CreateDesktopW(&found);
	return found;
}

int CreateDesktopNumber() {
	IVirtualDesktop* virtualDesktop = CreateDesktopW();
	int number = GetDesktopNumber(virtualDesktop);
	if (virtualDesktop) virtualDesktop->Release();
	return number;
}

bool RemoveDesktopByNumber(int number, int fallback) {
	if (!_RegisterService()) return false;

	if (pDesktopManagerInternal == nullptr) {
		return false;
	}

	bool ok = false;
	IVirtualDesktop* virtualDesktop = _GetDesktopByNumber(number);
	IVirtualDesktop* fallbackDesktop = _GetDesktopByNumber(fallback);
	if (virtualDesktop && fallbackDesktop) {
		HRESULT hr = pDesktopManagerInternal->RemoveDesktop(virtualDesktop, fallbackDesktop);
		ok = SUCCEEDED(hr);
	}
	if (fallbackDesktop) fallbackDesktop->Release();
	if (virtualDesktop) virtualDesktop->Release();
	return ok;
}

bool GoToDesktopNumber(int number) {
	if (!_RegisterService()) return false;

	if (pDesktopManagerInternal == nullptr) {
		return false;
	}

	// Отрицательный номер не совпадёт ни с одним индексом, а приведение к UINT
	// превратило бы его в огромное значение.
	if (number < 0) {
		SetDesktopError(L"GoToDesktopNumber: отрицательный номер рабочего стола");
		return false;
	}

	IObjectArray *pObjectArray = nullptr;
	HRESULT hr = pDesktopManagerInternal->GetDesktops(&pObjectArray);
	if (FAILED(hr) || pObjectArray == nullptr) {
		return false;
	}

	UINT count = 0;
	hr = pObjectArray->GetCount(&count);
	if (FAILED(hr)) {
		pObjectArray->Release();
		return false;
	}

	bool ok = false;
	for (UINT i = 0; i < count; i++)
	{
		IVirtualDesktop *pDesktop = nullptr;

		if (FAILED(pObjectArray->GetAt(i, __uuidof(IVirtualDesktop), (void**)&pDesktop)) || pDesktop == nullptr)
			continue;

		if (i == (UINT)number) {
			hr = pDesktopManagerInternal->SwitchDesktop(pDesktop);
			ok = SUCCEEDED(hr);
		}

		pDesktop->Release();
	}

	pObjectArray->Release();
	return ok;
}

#include "DesktopManager.h"

int64_t DesktopManager::GetDesktopCount()
{
	return ::GetDesktopCount();
}

int64_t DesktopManager::CreateDesktopNumber()
{
	return ::CreateDesktopNumber();
}

int64_t DesktopManager::GetCurrentDesktopNumber()
{
	return ::GetCurrentDesktopNumber();
}

bool  DesktopManager::GoToDesktopNumber(int64_t number)
{
	return ::GoToDesktopNumber((int)number);
}

bool DesktopManager::RemoveDesktopByNumber(int64_t number, int64_t fallback)
{
	return ::RemoveDesktopByNumber((int)number, (int)fallback);
}

int64_t DesktopManager::GetWindowDesktopNumber(int64_t window)
{
	return ::GetWindowDesktopNumber((HWND)window);
}

bool DesktopManager::MoveWindowToDesktopNumber(int64_t window, int64_t number)
{
	return ::MoveWindowToDesktopNumber((HWND)window, (int)number);
}

std::u16string DesktopManager::GetLastDesktopError()
{
	return ::GetLastDesktopError();
}

#endif//_WINDOWS