#include "stdafx.h"
#include "EducationShow.h"
#include "ScreenManager.h"
#include "WindowsManager.h"
#include <math.h>

BOOL BaseHelper::ScreenManager::CaptureProcess(VH variant, int64_t pid)
{
	int64_t window = WindowsManager::GetMainProcessWindow(pid);
	if (!window) window = WindowsManager::GetTopProcessWindow(pid);
	return window && CaptureWindow(variant, window);
}

#ifdef _WINDOWS

#include <dwmapi.h>
#pragma comment(lib, "dwmapi.lib")

#include "ImageHelper.h"

nlohmann::json RectToJson(const RECT& rect)
{
	nlohmann::json json;
	json["Left"] = rect.left;
	json["Top"] = rect.top;
	json["Right"] = rect.right;
	json["Bottom"] = rect.bottom;
	json["Width"] = rect.right - rect.left;
	json["Height"] = rect.bottom - rect.top;
	return json;
}

std::string BaseHelper::ScreenManager::GetDisplayList(int64_t window)
{
	HWND hWnd = (HWND)window;
	if (!IsWindow(hWnd)) hWnd = 0;

	HDC hdc = NULL;
	RECT rect;
	LPCRECT lpRect = NULL;
	if (hWnd) {
		GetClientRect(hWnd, &rect);
		hdc = GetDC(hWnd);
		lpRect = &rect;
	}

	nlohmann::json json;
	BOOL bResult = ::EnumDisplayMonitors(hdc, lpRect, [](HMONITOR hMonitor, HDC, LPRECT rect, LPARAM lParam) -> BOOL
		{
			nlohmann::json j = RectToJson(*rect);
			MONITORINFOEX mi;
			mi.cbSize = sizeof(mi);
			if (::GetMonitorInfo(hMonitor, &mi)) {
				j["Name"] = WC2MB((mi.szDevice));
				j["Work"] = RectToJson(mi.rcWork);
			}
			nlohmann::json* json = (JSON*)lParam;
			json->push_back(j);
			return TRUE;
		}, (LPARAM)&json);

	if (hdc) ReleaseDC(hWnd, hdc);
	return json.dump();
}

std::string BaseHelper::ScreenManager::GetDisplayInfo(int64_t window)
{
	HWND hWnd = (HWND)window;
	if (!hWnd) hWnd = ::GetForegroundWindow();
	if (!IsWindow(hWnd)) return {};

	RECT rect;
	GetWindowRect(hWnd, &rect);
	HMONITOR hMonitor = ::MonitorFromRect(&rect, MONITOR_DEFAULTTONEAREST);
	if (!hMonitor) return {};

	MONITORINFOEX mi;
	mi.cbSize = sizeof(mi);
	BOOL bResult = ::GetMonitorInfo(hMonitor, &mi);
	if (!bResult) return {};

	nlohmann::json json = RectToJson(mi.rcMonitor);
	json["Name"] = WC2MB((mi.szDevice));
	json["Work"] = RectToJson(mi.rcWork);
	return json.dump();
}

std::string BaseHelper::ScreenManager::GetScreenInfo()
{
	RECT rect, work{ 0,0,0,0 };
	rect.left = GetSystemMetrics(SM_XVIRTUALSCREEN);
	rect.top = GetSystemMetrics(SM_YVIRTUALSCREEN);
	rect.right = rect.left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
	rect.bottom = rect.top + GetSystemMetrics(SM_CYVIRTUALSCREEN);
	SystemParametersInfo(SPI_GETWORKAREA, 0, &work, 0);
	nlohmann::json json = RectToJson(rect);
	json["Work"] = RectToJson(work);
	return json.dump();
}

std::string BaseHelper::ScreenManager::GetScreenList()
{
	return {};
}

BOOL BaseHelper::ScreenManager::CaptureScreen(VH variant, int64_t mode)
{
	if (mode) return Capture(variant, (HWND)0);

	HWND hWnd = ::GetForegroundWindow();
	if (IsWindow(hWnd)) UpdateWindow(hWnd);

	LONG w = GetSystemMetrics(SM_CXSCREEN);
	LONG h = GetSystemMetrics(SM_CYSCREEN);

	HDC hScreen = GetDC(NULL);
	HDC hDC = CreateCompatibleDC(hScreen);
	HBITMAP hBitmap = CreateCompatibleBitmap(hScreen, w, h);
	HGDIOBJ object = SelectObject(hDC, hBitmap);
	BitBlt(hDC, 0, 0, w, h, hScreen, 0, 0, SRCCOPY);
	ImageHelper(hBitmap).Save(variant);
	SelectObject(hDC, object);
	DeleteDC(hDC);
	ReleaseDC(NULL, hScreen);
	DeleteObject(hBitmap);
	return true;
}

BOOL BaseHelper::ScreenManager::CaptureRegion(VH variant, int64_t x, int64_t y, int64_t w, int64_t h)
{
	HDC hScreen = GetDC(NULL);
	HDC hDC = CreateCompatibleDC(hScreen);
	HBITMAP hBitmap = CreateCompatibleBitmap(hScreen, (int)w, (int)h);
	HGDIOBJ object = SelectObject(hDC, hBitmap);
	BitBlt(hDC, 0, 0, (int)w, (int)h, hScreen, (int)x, (int)y, SRCCOPY);
	ImageHelper(hBitmap).Save(variant);
	SelectObject(hDC, object);
	DeleteDC(hDC);
	ReleaseDC(NULL, hScreen);
	DeleteObject(hBitmap);
	return true;
}

BOOL BaseHelper::ScreenManager::CaptureWindow(VH variant, int64_t window)
{
	return Capture(variant, (HWND)window);
}

#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif

BOOL BaseHelper::ScreenManager::Capture(VH variant, HWND window)
{
	HWND hWnd = (HWND)window;
	if (hWnd == 0) hWnd = ::GetForegroundWindow();
	if (!IsWindow(hWnd)) return true;

	// Force the window to repaint before capture — critical after modal dialog closure
	::RedrawWindow(hWnd, NULL, NULL, RDW_UPDATENOW | RDW_ALLCHILDREN);

	RECT rc;
	GetClientRect(hWnd, &rc);
	HDC hdcScreen = GetDC(NULL);
	HDC hDC = CreateCompatibleDC(hdcScreen);
	HBITMAP hBitmap = CreateCompatibleBitmap(hdcScreen, rc.right - rc.left, rc.bottom - rc.top);
	// Save the default object so we can restore it before DeleteDC; otherwise
	// DeleteObject(hBitmap) silently fails because the bitmap is still selected
	// into hDC, leaking the HBITMAP (1 GDI handle per call).
	HGDIOBJ object = SelectObject(hDC, hBitmap);
	::PrintWindow(hWnd, hDC, PW_CLIENTONLY | PW_RENDERFULLCONTENT);
	ImageHelper(hBitmap).Save(variant);
	SelectObject(hDC, object);
	DeleteDC(hDC);
	ReleaseDC(NULL, hdcScreen);
	DeleteObject(hBitmap);
	return true;
}

std::string BaseHelper::ScreenManager::GetCursorPos()
{
	POINT pos;
	::GetCursorPos(&pos);
	JSON json;
	json["x"] = pos.x;
	json["y"] = pos.y;
	return json.dump();
}

BOOL BaseHelper::ScreenManager::SetCursorPos(int64_t x, int64_t y)
{
	return ::SetCursorPos((int)x, (int)y);
}

class BaseHelper::ScreenManager::Hotkey
	: private std::vector<INPUT>
{
public:
	Hotkey(VH keys) {
		if (keys.type() == VTYPE_PWSTR) {
			add(keys);
		}
		else if (keys.type() == VTYPE_I4) {
			auto flags = (int64_t)keys;
			if (flags & 0x04) add(VK_SHIFT);
			if (flags & 0x08) add(VK_CONTROL);
			if (flags & 0x10) add(VK_MENU);
		}
	}
	Hotkey(VH keys, int64_t flags) {
		if (keys.type() == VTYPE_PWSTR) {
			add(keys);
		}
		else if (keys.type() == VTYPE_I4) {
			if (flags & 0x04) add(VK_SHIFT);
			if (flags & 0x08) add(VK_CONTROL);
			if (flags & 0x10) add(VK_MENU);
			auto key = (WORD)(int64_t)keys;
			if (key) add(key);
		}
	}
	void add(WORD key) {
		INPUT ip;
		::ZeroMemory(&ip, sizeof(ip));
		ip.type = INPUT_KEYBOARD;
		ip.ki.wVk = key;
		push_back(ip);
	}
	void add(const std::wstring &text) {
		auto json = JSON::parse(WC2MB(text));
		for (JSON::iterator it = json.begin(); it != json.end(); ++it) {
			add((WORD)it.value());
		}
	}
	void send() {
		down();
		up();
	}
	void down() {
		if (size() == 0) return;
		SendInput((UINT)size(), data(), sizeof(INPUT));
	}
	void up() {
		std::reverse(begin(), end());
		for (auto it = begin(); it != end(); ++it) {
			it->ki.dwFlags = KEYEVENTF_KEYUP;
		}
		SendInput((UINT)size(), data(), sizeof(INPUT));
	}
};

BOOL BaseHelper::ScreenManager::EmulateDblClick(int64_t delay)
{
	DWORD dwFlags = MOUSEEVENTF_LEFTDOWN | MOUSEEVENTF_LEFTUP;
	mouse_event(dwFlags, 0, 0, 0, 0);
	Sleep((DWORD)delay);
	mouse_event(dwFlags, 0, 0, 0, 0);
	return true;
}

BOOL BaseHelper::ScreenManager::EmulateClick(int64_t button, VH keys)
{
	DWORD dwFlags;
	switch (button) {
	case 1: dwFlags = MOUSEEVENTF_RIGHTDOWN | MOUSEEVENTF_RIGHTUP; break;
	case 2: dwFlags = MOUSEEVENTF_MIDDLEDOWN | MOUSEEVENTF_MIDDLEUP; break;
	case 3: dwFlags = MOUSEEVENTF_XDOWN | MOUSEEVENTF_XUP; break;
	default: dwFlags = MOUSEEVENTF_LEFTDOWN | MOUSEEVENTF_LEFTUP;
	}
	Hotkey hotkey(keys);
	hotkey.down();
	mouse_event(dwFlags, 0, 0, 0, 0);
	hotkey.up();
	return true;
}

BOOL BaseHelper::ScreenManager::EmulateWheel(int64_t sign, VH keys)
{
	Hotkey hotkey(keys);
	hotkey.down();
	DWORD delta = sign < 0 ? -WHEEL_DELTA : WHEEL_DELTA;
	mouse_event(MOUSEEVENTF_WHEEL, 0, 0, delta, 0);
	hotkey.up();
	return true;
}

BOOL BaseHelper::ScreenManager::EmulateMouse(int64_t X, int64_t Y, int64_t C, int64_t P, bool button)
{
	if (button) mouse_event(MOUSEEVENTF_LEFTDOWN, 0, 0, 0, 0);

	double x = (double)X;
	double y = (double)Y;
	double count = (double)C;
	DWORD pause = (DWORD)P;

	POINT p;
	::GetCursorPos(&p);
	double dx = x - p.x;
	double dy = y - p.y;
	int px = 3, py = 2;
	if (abs(dx) < abs(dy)) {
		px = 2; py = 3;
	}
	count /= 2;
	double cx = pow(count, px) * 2;
	double cy = pow(count, py) * 2;
	double fx = 65535.0f / (::GetSystemMetrics(SM_CXSCREEN) - 1);
	double fy = 65535.0f / (::GetSystemMetrics(SM_CYSCREEN) - 1);

	INPUT ip;
	::ZeroMemory(&ip, sizeof(ip));
	ip.type = INPUT_MOUSE;
	ip.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
	for (double i = 1; i <= count; i++) {
		ip.mi.dx = LONG(fx * (p.x + dx * pow(i, px) / cx));
		ip.mi.dy = LONG(fy * (p.y + dy * pow(i, py) / cy));
		SendInput(1, &ip, sizeof(INPUT));
		if (pause) Sleep(pause);
	}
	for (double i = count - 1; i >= 0; i--) {
		ip.mi.dx = LONG(fx * (x - dx * pow(i, px) / cx));
		ip.mi.dy = LONG(fy * (y - dy * pow(i, py) / cy));
		SendInput(1, &ip, sizeof(INPUT));
		if (pause) Sleep(pause);
	}

	if (button) mouse_event(MOUSEEVENTF_LEFTUP, 0, 0, 0, 0);

	return true;
}

BOOL BaseHelper::ScreenManager::EmulateHotkey(VH keys, int64_t flags)
{
	Sleep(100);
	Hotkey hotkey(keys, flags);
	hotkey.send();
	return true;
}

BOOL BaseHelper::ScreenManager::EmulateText(const std::wstring& text, int64_t pause)
{
	Sleep(100);
	for (auto ch : text) {
		if (EducationShow::sm_stop)
			break;

		INPUT ip;
		::ZeroMemory(&ip, sizeof(ip));
		ip.type = INPUT_KEYBOARD;
		ip.ki.dwFlags = KEYEVENTF_UNICODE;
		ip.ki.wScan = ch;
		SendInput(1, &ip, sizeof(INPUT));
		ip.ki.dwFlags |= KEYEVENTF_KEYUP;
		SendInput(1, &ip, sizeof(INPUT));

		if (pause) 
			Sleep((WORD)pause);
	}
	return true;
}

#else //_WINDOWS

#include "XWinBase.h"
#include <X11/extensions/XTest.h>
#include <cstdint>
#include <unistd.h>

static bool HasWindowManager(Display* display)
{
	if (!display) return false;

	Window root = DefaultRootWindow(display);
	Atom property = XInternAtom(display, "_NET_SUPPORTING_WM_CHECK", False);
	Atom actual_type = None;
	int actual_format = 0;
	unsigned long item_count = 0;
	unsigned long bytes_after = 0;
	unsigned char* data = NULL;

	int result = XGetWindowProperty(
		display,
		root,
		property,
		0,
		1,
		False,
		XA_WINDOW,
		&actual_type,
		&actual_format,
		&item_count,
		&bytes_after,
		&data);

	if (data) XFree(data);
	return result == Success && actual_type == XA_WINDOW && actual_format == 32 && item_count > 0;
}

static void PrepareWindowForCapture(Display* display, Window window, XWindowAttributes& attributes)
{
	if (!display || !window || window == DefaultRootWindow(display)) return;

	if (HasWindowManager(display)) return;

	unsigned int width = attributes.width > 0 ? (unsigned int)attributes.width : 1200;
	unsigned int height = attributes.height > 0 ? (unsigned int)attributes.height : 800;

	if (width > 1200) width = 1200;
	if (height > 800) height = 800;

	XMapRaised(display, window);
	XMoveResizeWindow(display, window, 0, 0, width, height);

	XFlush(display);
	usleep(200000);
	XGetWindowAttributes(display, window, &attributes);
}

class ScreenEnumerator : public WindowHelper
{
public:
	std::string Enumerate() {
		int count_screens = ScreenCount(display);
		for (int i = 0; i < count_screens; ++i) {
			Screen* screen = ScreenOfDisplay(display, i);
			JSON j;
			j["Id"] = i;
			j["Width"] = screen->width;
			j["Height"] = screen->height;
			json.push_back(j);
		}
		return json.dump();
	}
};

static void Assign(JSON& json, Display* display, XRRMonitorInfo* info)
{
	char* name = XGetAtomName(display, info->name);
	json["Name"] = name;
	json["Left"] = info->x;
	json["Top"] = info->y;
	json["Width"] = info->width;
	json["Height"] = info->height;
	json["mWidth"] = info->mwidth;
	json["mHeight"] = info->mheight;
	json["Right"] = info->x + info->width;
	json["Bottom"] = info->y + info->height;
	json["Automatic"] = (bool)info->automatic;
	json["Primary"] = (bool)info->primary;
	XFree(name);
}

class DisplayEnumerator : public WindowHelper
{
public:
	std::string Enumerate(Window window) {
		int	count;
		Rect rect = Rect(display, window);
		Window root = DefaultRootWindow(display);
		XRRMonitorInfo* monitors = XRRGetMonitors(display, root, false, &count);
		if (count == -1 || monitors == NULL) return {};
		for (int i = 0; i < count; ++i) {
			if (window != 0) {
				int s = rect * Rect(monitors + i);
				if (s == 0) continue;
			}
			JSON j;
			Assign(j, display, monitors + i);
			json.push_back(j);
		}
		XFree(monitors);
		return json.dump();
	}
};

class DisplayFinder : public WindowHelper
{
public:
	std::string FindDisplay(Window window) {
		Rect rect = Rect(display, window);
		if (window == 0) window = GetActiveWindow();
		int	count = -1, result = -1; int sq = 0;
		Window root = DefaultRootWindow(display);
		XRRMonitorInfo* monitors = XRRGetMonitors(display, root, false, &count);
		if (count == -1 || monitors == NULL) return {};
		for (int i = 0; i < count; ++i) {
			int s = rect * Rect(monitors + i);
			if (s > sq) { result = i; sq = s; }
		}
		if (result >= 0) {
			Assign(json, display, monitors + result);
		}
		XFree(monitors);
		return json.dump();
	}
};

std::string BaseHelper::ScreenManager::GetScreenList()
{
	return ScreenEnumerator().Enumerate();
}

std::string BaseHelper::ScreenManager::GetDisplayList(int64_t window)
{
	return DisplayEnumerator().Enumerate(window);
}

std::string BaseHelper::ScreenManager::GetDisplayInfo(int64_t window)
{
	return DisplayFinder().FindDisplay(window);
}

BOOL BaseHelper::ScreenManager::CaptureScreen(VH variant, int64_t mode)
{
	Window window = mode == 0 ? 0 : WindowsManager::ActiveWindow();
	return Capture(variant, window);
}

BOOL BaseHelper::ScreenManager::CaptureWindow(VH variant, int64_t win)
{
	return Capture(variant, (Window)win);
}

#include "X11Screenshot.h"

BOOL BaseHelper::ScreenManager::Save(XImage* image, VH &variant, int width, int height)
{
	X11Screenshot screenshot = X11Screenshot(image);
	std::vector<char> buffer;
	if (screenshot.save_to_png(buffer)) {
		variant.AllocMemory(buffer.size());
		memcpy((void*)variant.data(), &buffer[0], buffer.size());
		return true;
	}
	return false;
}

BOOL BaseHelper::ScreenManager::Capture(VH variant, Window window)
{
	Display* display = XOpenDisplay(NULL);
	if (display == nullptr) return false;
	if (window == 0) window = DefaultRootWindow(display);
	XWindowAttributes gwa;
	if (XGetWindowAttributes(display, window, &gwa) == 0) {
		XCloseDisplay(display);
		return false;
	}
	PrepareWindowForCapture(display, window, gwa);
	XImage* image = XGetImage(display, window, 0, 0, gwa.width, gwa.height, AllPlanes, ZPixmap);
	auto success = image && Save(image, variant, gwa.width, gwa.height);
	if (image) XDestroyImage(image);
	XCloseDisplay(display);
	return success;
}

BOOL BaseHelper::ScreenManager::CaptureRegion(VH variant, int64_t x, int64_t y, int64_t w, int64_t h)
{
	Display* display = XOpenDisplay(NULL);
	if (display == nullptr) return false;
	Window window = DefaultRootWindow(display);
	XWindowAttributes gwa;
	XImage* image = XGetImage(display, window, (int)x, (int)y, (unsigned int)w, (unsigned int)h, AllPlanes, ZPixmap);
	auto success = image && Save(image, variant, (int)w, (int)h);
	XDestroyImage(image);
	XCloseDisplay(display);
	return success;
}

class ScreenHelper : public WindowHelper
{
public:
	ScreenHelper() {
		unsigned long* geometry = NULL;
		unsigned long geometry_size = 0;
		unsigned long* workarea = NULL;
		unsigned long workarea_size = 0;
		Window root = DefaultRootWindow(display);
		if (!GetProperty(root, XA_CARDINAL, "_NET_DESKTOP_GEOMETRY", VXX(&geometry), &geometry_size)) return;
		if (!GetProperty(root, XA_CARDINAL, "_NET_WORKAREA", VXX(&workarea), &workarea_size)) {
			if (!GetProperty(root, XA_CARDINAL, "_WIN_WORKAREA", VXX(&workarea), &workarea_size)) {
				XFree(geometry);
				return;
			}
		};
		if (geometry_size >= 2) {
			json["Left"] = json["Top"] = 0;
			json["Right"] = json["Width"] = geometry[0];
			json["Bottom"] = json["Height"] = geometry[1];
		}
		if (workarea_size >= 4) {
			JSON j;
			j["Left"] = workarea[0];
			j["Top"] = workarea[1];
			j["Width"] = workarea[2];
			j["Height"] = workarea[3];
			json["Work"] = j;
		}
		XFree(geometry);
		XFree(workarea);
	}
};

std::string BaseHelper::ScreenManager::GetScreenInfo()
{
	ScreenHelper helper;
	if (helper) return helper;

	JSON json;
	Display* display = XOpenDisplay(NULL);
	if (!display) return {};
	int number = DefaultScreen(display);
	json["Left"] = json["Top"] = 0;
	json["Right"] = json["Width"] = DisplayWidth(display, number);
	json["Bottom"] = json["Height"] = DisplayHeight(display, number);
	XCloseDisplay(display);
	return json.dump();
}

std::string BaseHelper::ScreenManager::GetCursorPos()
{
	Display* dsp = XOpenDisplay(NULL);
	if (!dsp) return {};

	int screenNumber = DefaultScreen(dsp);

	XEvent event;

	/* get info about current pointer position */
	XQueryPointer(dsp, RootWindow(dsp, DefaultScreen(dsp)),
		&event.xbutton.root, &event.xbutton.window,
		&event.xbutton.x_root, &event.xbutton.y_root,
		&event.xbutton.x, &event.xbutton.y,
		&event.xbutton.state
	);

	XCloseDisplay(dsp);

	JSON json;
	json["x"] = event.xbutton.x;
	json["y"] = event.xbutton.y;
	return json.dump();
}

BOOL BaseHelper::ScreenManager::SetCursorPos(int64_t x, int64_t y)
{
	Display* display = XOpenDisplay(0);
	Window root_window = XRootWindow(display, 0);
	XSelectInput(display, root_window, KeyReleaseMask);
	XWarpPointer(display, None, root_window, 0, 0, 0, 0, x, y);
	XFlush(display);
	XCloseDisplay(display);
	return true;
}

#include <X11/keysymdef.h>

class BaseHelper::ScreenManager::Hotkey
	: private std::vector<KeyCode>
{
private:
	Display* m_display;
public:
	Hotkey(VH keys) {
		m_display = XOpenDisplay(NULL);
		if (keys.type() == VTYPE_PWSTR) {
			add(std::wstring(keys));
		}
		else if (keys.type() == VTYPE_I4) {
			WORD flags = (int64_t)keys;
			if (flags & 0x04) add(XK_Shift_L);
			if (flags & 0x08) add(XK_Control_L);
			if (flags & 0x10) add(XK_Alt_L);
		}
	}
	Hotkey(VH keys, int64_t flags) {
		m_display = XOpenDisplay(NULL);
		if (keys.type() == VTYPE_PWSTR) {
			add(std::wstring(keys));
		}
		else if (keys.type() == VTYPE_I4) {
			if (flags & 0x04) add(XK_Shift_L);
			if (flags & 0x08) add(XK_Control_L);
			if (flags & 0x10) add(XK_Alt_L);
			auto key = (WORD)(int64_t)keys;
			if (key) add(key);
		}
	}
	virtual ~Hotkey() {
		if (m_display) XCloseDisplay(m_display);
	}
	void add(const std::wstring& text) {
		auto json = JSON::parse(WC2MB(text));
		for (JSON::iterator it = json.begin(); it != json.end(); ++it) {
			add(it.value());
		}
	}
	void add(JSON value) {
		KeySym keysym = NoSymbol; 
		std::cout << "JSON: " << value.get<std::string>();
		if (value.is_string()) keysym = StringToKeysym(value.get<std::string>());
		else if (value.is_number()) keysym = value.get<unsigned long>();
		if (keysym == NoSymbol) throw u"Failed to parse hotkey string";
		KeyCode keycode = XKeysymToKeycode(m_display, keysym);
		std::wcout << std::endl << keysym << " : " << keycode << std::endl;
		push_back(keycode);
	}
	KeySym StringToKeysym(const std::string &value) {
		const char* text = value.c_str();
		if (0 == strcasecmp(text, "CTRL")) return XK_Control_L;
		if (0 == strcasecmp(text, "CONTROL")) return XK_Control_L;
		if (0 == strcasecmp(text, "SHIFT")) return XK_Shift_L;
		if (0 == strcasecmp(text, "MENU")) return XK_Alt_L;
		if (0 == strcasecmp(text, "ALT")) return XK_Alt_L;
		if (0 == strcasecmp(text, "WIN")) return XK_Super_L;
		if (0 == strcasecmp(text, "LWIN")) return XK_Super_L;
		if (0 == strcasecmp(text, "RWIN")) return XK_Super_R;
		if (0 == strcasecmp(text, "NUMLOCK")) return XK_Num_Lock;
		return XStringToKeysym(value.c_str());
	}

	void send() {
		down();
		up();
	}
	void down() {
		if (!m_display) return;
		if (size() == 0) return;
		for (auto it = begin(); it != end(); ++it) {
			XTestFakeKeyEvent(m_display, *it, true, CurrentTime);
		}
		XFlush(m_display);
	}
	void up() {
		if (!m_display) return;
		if (size() == 0) return;
		std::reverse(begin(), end());
		for (auto it = begin(); it != end(); ++it) {
			XTestFakeKeyEvent(m_display, *it, false, CurrentTime);
		}
		XFlush(m_display);
	}
};

BOOL BaseHelper::ScreenManager::EmulateClick(int64_t button, VH keys)
{
	Display* display = XOpenDisplay(NULL);
	if (!display) return false;
	switch (button) {
	case 1: button = 3; break; // right
	case 2: button = 2; break; // middle
	default: button = 1; break; // left
	}

	Hotkey hotkey(keys);
	hotkey.down();
	XTestFakeButtonEvent(display, button, true, CurrentTime);
	XTestFakeButtonEvent(display, button, false, CurrentTime);
	hotkey.up();
	XFlush(display);
	XCloseDisplay(display);
	return true;
}

BOOL BaseHelper::ScreenManager::EmulateWheel(int64_t sign, VH keys)
{
	Display* display = XOpenDisplay(NULL);
	if (!display) return false;
	unsigned int button = sign < 0 ? 5 : 4;

	Hotkey hotkey(keys);
	hotkey.down();
	XTestFakeButtonEvent(display, button, true, CurrentTime);
	XTestFakeButtonEvent(display, button, false, CurrentTime);
	hotkey.up();
	XFlush(display);
	XCloseDisplay(display);
	return true;
}

BOOL BaseHelper::ScreenManager::EmulateDblClick(int64_t delay)
{
	Display* display = XOpenDisplay(NULL);
	if (!display) return false;
	XTestFakeButtonEvent(display, 1, true, CurrentTime);
	XTestFakeButtonEvent(display, 1, false, CurrentTime);
	::usleep((unsigned long)delay * 1000);
	XTestFakeButtonEvent(display, 1, true, CurrentTime);
	XTestFakeButtonEvent(display, 1, false, CurrentTime);
	XFlush(display);
	XCloseDisplay(display);
	return true;
}

BOOL BaseHelper::ScreenManager::EmulateMouse(int64_t X, int64_t Y, int64_t C, int64_t P, bool button)
{
	Display* display = XOpenDisplay(NULL);
	if (!display) return false;

	if (button) XTestFakeButtonEvent(display, 1, true, CurrentTime);

	double x2 = X;
	double y2 = Y;
	double count = C;
	DWORD pause = P;

	XEvent event;
	XQueryPointer(display, RootWindow(display, DefaultScreen(display)),
		&event.xbutton.root, &event.xbutton.window,
		&event.xbutton.x_root, &event.xbutton.y_root,
		&event.xbutton.x, &event.xbutton.y,
		&event.xbutton.state
	);
	double x1 = event.xbutton.x;
	double y1 = event.xbutton.y;

	double dx = x2 - x1;
	double dy = y2 - y1;
	int px = 3, py = 2;
	if (abs(dx) < abs(dy)) {
		px = 2; py = 3;
	}
	count /= 2;
	double cx = pow(count, px) * 2;
	double cy = pow(count, py) * 2;

	for (double i = 1; i <= count; i++) {
		int xx = round(x1 + dx * pow(i, px) / cx);
		int yy = round(y1 + dy * pow(i, py) / cy);
		XTestFakeMotionEvent(display, DefaultScreen(display), xx, yy, CurrentTime);
		XFlush(display);
		if (pause) usleep(pause * 1000);
	}
	for (double i = count - 1; i >= 0; i--) {
		int xx = round(x2 - dx * pow(i, px) / cx);
		int yy = round(y2 - dy * pow(i, py) / cy);
		XTestFakeMotionEvent(display, DefaultScreen(display), xx, yy, CurrentTime);
		XFlush(display);
		if (pause) usleep(pause * 1000);
	}

	if (button) XTestFakeButtonEvent(display, 1, false, CurrentTime);

	XCloseDisplay(display);

	return true;
}

BOOL BaseHelper::ScreenManager::EmulateHotkey(VH keys, int64_t flags)
{
	usleep(100 * 1000);
	Hotkey hotkey(keys, flags);
	hotkey.send();
	return true;
}

namespace {

// Converts a Unicode code point to an X11 keysym.
KeySym UnicodeToKeysym(uint32_t code) {
	switch (code) {
	case '\n':
	case '\r': return XK_Return;
	case '\t': return XK_Tab;
	case '\b': return XK_BackSpace;
	case 0x1B: return XK_Escape;
	default: break;
	}
	if ((code >= 0x20 && code <= 0x7E) || (code >= 0xA0 && code <= 0xFF)) {
		return (KeySym)code;
	}
	// Unicode keysyms have the form 0x01000000 | code point
	return (KeySym)(0x01000000 | code);
}

// Returns a key code without any keysyms assigned, or 0 if there is none.
KeyCode FindSpareKeycode(Display* display) {
	int min_code = 0, max_code = 0;
	XDisplayKeycodes(display, &min_code, &max_code);
	int per_code = 0;
	KeySym* keysyms = XGetKeyboardMapping(display, (KeyCode)min_code,
		max_code - min_code + 1, &per_code);
	if (!keysyms || per_code <= 0) {
		if (keysyms) XFree(keysyms);
		return 0;
	}
	KeyCode result = 0;
	for (int code = max_code; code >= min_code && !result; --code) {
		bool empty = true;
		for (int level = 0; level < per_code; ++level) {
			if (keysyms[(code - min_code) * per_code + level] != NoSymbol) {
				empty = false;
				break;
			}
		}
		if (empty) result = (KeyCode)code;
	}
	XFree(keysyms);
	return result;
}

// Sends a press/release pair for the keysym. When a spare key code is available it is
// temporarily remapped to the keysym, which makes input independent of the current
// keyboard layout (Cyrillic, uppercase letters and shifted symbols included).
bool SendKeysym(Display* display, KeyCode spare, KeySym keysym) {
	KeyCode keycode = spare;
	bool shift = false;

	if (keycode) {
		// Fill all levels and groups, so the result doesn't depend on modifiers or layout.
		KeySym keysyms[4] = { keysym, keysym, keysym, keysym };
		XChangeKeyboardMapping(display, keycode, 4, keysyms, 1);
		XSync(display, False);
	}
	else {
		// Fallback: use the key code the keysym is already mapped to.
		keycode = XKeysymToKeycode(display, keysym);
		if (!keycode) return false;

		int per_code = 0;
		KeySym* keysyms = XGetKeyboardMapping(display, keycode, 1, &per_code);
		if (keysyms) {
			if (per_code > 1 && keysyms[0] != keysym && keysyms[1] == keysym) shift = true;
			XFree(keysyms);
		}
	}

	KeyCode shiftCode = shift ? XKeysymToKeycode(display, XK_Shift_L) : 0;
	if (shiftCode) XTestFakeKeyEvent(display, shiftCode, True, CurrentTime);
	XTestFakeKeyEvent(display, keycode, True, CurrentTime);
	XTestFakeKeyEvent(display, keycode, False, CurrentTime);
	if (shiftCode) XTestFakeKeyEvent(display, shiftCode, False, CurrentTime);
	XFlush(display);
	return true;
}

} // namespace

BOOL BaseHelper::ScreenManager::EmulateText(const std::wstring& text, int64_t pause)
{
	Display* display = XOpenDisplay(NULL);
	if (!display) return false;
	usleep(100 * 1000);

	KeyCode spare = FindSpareKeycode(display);
	bool result = true;

	for (auto ch : text) {
		uint32_t code = (uint32_t)ch;
		KeySym keysym = UnicodeToKeysym(code);

		// Control keys are always present in the keymap, press them directly.
		if (code == '\n' || code == '\r' || code == '\t' || code == '\b' || code == 0x1B) {
			KeyCode keycode = XKeysymToKeycode(display, keysym);
			if (keycode) {
				XTestFakeKeyEvent(display, keycode, True, CurrentTime);
				XTestFakeKeyEvent(display, keycode, False, CurrentTime);
				XFlush(display);
			}
			else {
				result = SendKeysym(display, spare, keysym) && result;
			}
		}
		else {
			result = SendKeysym(display, spare, keysym) && result;
		}

		if (pause > 0) usleep((unsigned long)pause * 1000);
	}

	if (spare) {
		KeySym keysyms[4] = { NoSymbol, NoSymbol, NoSymbol, NoSymbol };
		XChangeKeyboardMapping(display, spare, 4, keysyms, 1);
		XSync(display, False);
	}

	XCloseDisplay(display);
	return result;
}

#endif //_WINDOWS
