#ifdef _WINDOWS

#include "stdafx.h"
#include "Magnifier.h"

#include <magnification.h>
#pragma comment(lib, "magnification.lib")

static LRESULT CALLBACK MagnifierWndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam)
{
	switch (message) {
	case WM_NCCREATE: {
		LPCREATESTRUCT lpcp = (LPCREATESTRUCT)lParam;
		lpcp->style &= (~WS_CAPTION);
		lpcp->style &= (~WS_BORDER);
		SetWindowLong(hWnd, GWL_STYLE, lpcp->style);
		return TRUE;
	}
	case WM_DESTROY:
		PostQuitMessage(0);
		return 0;
	default:
		return DefWindowProc(hWnd, message, wParam, lParam);
	}
}

class MagnifierData {
public:
	float factor = 2.0f;
	int x, y, w, h, ww, hh, form;
	const UINT interval = 16;
	MagnifierData(int x, int y, int w, int h, float z, int f)
		: x(x), y(y), w(w), h(h), factor(z), form(f), ww(0), hh(0) {}
	HWND create();
};

static void CALLBACK MagnifierUpdateProc(HWND hMag, UINT uMsg, UINT_PTR idEvent, DWORD dwTime)
{
	auto data = (MagnifierData*)GetWindowLongPtr(hMag, GWLP_USERDATA);

	POINT pos;
	GetCursorPos(&pos);

	int w = (int)(data->ww / data->factor);
	int h = (int)(data->hh / data->factor);
	int x = pos.x - w / 2;
	int y = pos.y - h / 2;
	x = max(x, 0); x = min(x, GetSystemMetrics(SM_CXSCREEN) - w);
	y = max(y, 0); y = min(y, GetSystemMetrics(SM_CYSCREEN) - h);
	RECT rect{ x, y, x + w, y + h };
	MagSetWindowSource(hMag, rect);
	SetWindowPos(hMag, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
	InvalidateRect(hMag, NULL, TRUE);
}

LPCWSTR wsMagnifierName = L"VanessaMagnifierWindow";

void setRegion(HWND hWnd, int form, int x, int y, int w, int h)
{
	HRGN hRgn = 0;
	int r = min(w, h) / 8;
	switch (form) {
	case 1: hRgn = CreateRoundRectRgn(x, y, w, h, r, r); break;
	case 2: hRgn = CreateEllipticRgn(x, y, w, h); break;
	}
	if (hRgn) SetWindowRgn(hWnd, hRgn, FALSE);
}

HWND MagnifierData::create()
{
	WNDCLASS wndClass = {};
	wndClass.style = CS_HREDRAW | CS_VREDRAW;
	wndClass.lpfnWndProc = MagnifierWndProc;
	wndClass.hInstance = hModule;
	wndClass.hbrBackground = (HBRUSH)COLOR_GRAYTEXT;
	wndClass.lpszClassName = wsMagnifierName;
	RegisterClass(&wndClass);

	DWORD dwExStyle = WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT;
	HWND hWnd = CreateWindowEx(dwExStyle, wsMagnifierName, NULL, WS_POPUP, x, y, w, h, NULL, NULL, hModule, 0);
	if (!hWnd) return NULL;
	setRegion(hWnd, form, 0, 0, w, h);

	SetLayeredWindowAttributes(hWnd, 0, 255, LWA_ALPHA);
	ShowWindow(hWnd, SW_SHOWNOACTIVATE);
	UpdateWindow(hWnd);

	// Окно лупы — WS_POPUP без рамки (WM_NCCREATE снимает WS_CAPTION и
	// WS_BORDER), поэтому его клиентская область совпадает с окном. Раньше
	// дочерний магнификатор всё равно сдвигали на SM_CXDLGFRAME и уменьшали
	// на два бортика: лупа показывала область (w-2*cx)/factor вместо
	// w/factor, и снимок, масштабированный в factor раз, переставал
	// совпадать с тем, что видно в лупе (совпадение 0.875 вместо ~1.0 в
	// автотесте «Увеличение экрана»).
	ww = w;
	hh = h;
	DWORD dwMagStyle = WS_CHILD | MS_SHOWMAGNIFIEDCURSOR | WS_VISIBLE;
	HWND hMag = CreateWindow(WC_MAGNIFIER, NULL, dwMagStyle, 0, 0, ww, hh, hWnd, NULL, hModule, 0);
	if (!hMag) return NULL;
	setRegion(hMag, form, 0, 0, ww, hh);

	SetWindowLongPtr(hMag, GWLP_USERDATA, (LONG_PTR)this);

	MAGTRANSFORM matrix;
	memset(&matrix, 0, sizeof(matrix));
	matrix.v[0][0] = factor;
	matrix.v[1][1] = factor;
	matrix.v[2][2] = 1.0f;
	BOOL ret = MagSetWindowTransform(hMag, &matrix);

	return hMag;
}

static DWORD WINAPI MagnifierThreadProc(LPVOID lpParam)
{
	std::unique_ptr<MagnifierData> data((MagnifierData*)lpParam);
	if (FALSE == MagInitialize()) return 0;
	auto hMag = data->create();
	if (FALSE == hMag) return 0;

	UINT_PTR timerId = SetTimer(hMag, 0, data->interval, MagnifierUpdateProc);
	MSG msg;
	while (GetMessage(&msg, NULL, 0, 0)) {
		TranslateMessage(&msg);
		DispatchMessage(&msg);
	}
	KillTimer(NULL, timerId);
	MagUninitialize();
	return (int)msg.wParam;
}

void Magnifier::Show(int x, int y, int w, int h, double z, int f)
{
	Hide();
	auto data = new MagnifierData(x, y, w, h, (float)z, f);
	HANDLE hThread = CreateThread(0, NULL, MagnifierThreadProc, (LPVOID)data, NULL, NULL);
	if (hThread) CloseHandle(hThread);
	else delete data;

	// Окно создаётся в отдельном потоке. Без ожидания снимок экрана, сделанный
	// сразу после ПоказатьУвеличение, может не застать лупу, и НайтиНаЭкране
	// вернёт случайное совпадение.
	for (int i = 0; i < 400 && !FindWindow(wsMagnifierName, NULL); ++i) ::Sleep(5);
}

void Magnifier::Hide()
{
	auto hWnd = FindWindow(wsMagnifierName, NULL);
	if (!hWnd) return;

	PostMessage(hWnd, WM_DESTROY, 0, 0);

	// PostMessage асинхронный: поток лупы ещё должен выйти из цикла сообщений
	// и вызвать MagUninitialize, а окно — исчезнуть с экрана. Пока Hide
	// возвращал управление сразу, снимок экрана после СкрытьУвеличение ловил
	// остатки лупы — отсюда флак автотеста «Увеличение экрана».
	for (int i = 0; i < 400 && IsWindow(hWnd); ++i) ::Sleep(5);
}

#endif //_WINDOWS
