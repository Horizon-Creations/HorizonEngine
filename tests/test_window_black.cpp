#include "doctest.h"
#include <Window/Window.h>

// A window stays black until something has been drawn into it. On a window of the kind that
// can only receive messages: Windows never puts one on a screen.

#ifdef _WIN32
#include <windows.h>

namespace
{
	int g_ownErases = 0;
	LRESULT CALLBACK ownProc(HWND w, UINT m, WPARAM wp, LPARAM lp)
	{
		if (m == WM_ERASEBKGND) { ++g_ownErases; return 7; }
		return DefWindowProcW(w, m, wp, lp);
	}
	WNDPROC g_below = nullptr;
	LRESULT CALLBACK somebodyElse(HWND w, UINT m, WPARAM wp, LPARAM lp) { return CallWindowProcW(g_below, w, m, wp, lp); }

	struct MessageWindow
	{
		HWND hwnd = nullptr;
		MessageWindow()
		{
			WNDCLASSEXW c{ sizeof(c) };
			c.lpfnWndProc   = ownProc;
			c.hInstance     = GetModuleHandleW(nullptr);
			c.lpszClassName = L"HE.Test.WindowBlack";
			RegisterClassExW(&c);
			// WS_POPUP: no caption, so its inside is the 40 x 30 asked for.
			hwnd = CreateWindowExW(0, c.lpszClassName, L"", WS_POPUP, 0, 0, 40, 30, HWND_MESSAGE, nullptr, c.hInstance, nullptr);
		}
		~MessageWindow()
		{
			if (hwnd) DestroyWindow(hwnd);
			UnregisterClassW(L"HE.Test.WindowBlack", GetModuleHandleW(nullptr));
		}
	};

	// What an erase leaves on a surface that was white, at (x, y).
	struct Canvas
	{
		HDC dc = CreateCompatibleDC(nullptr);
		HBITMAP bmp = nullptr;
		HGDIOBJ was = nullptr;
		Canvas()
		{
			BITMAPINFO bi{};
			bi.bmiHeader = { sizeof(BITMAPINFOHEADER), 64, -64, 1, 32, BI_RGB };
			void* bits = nullptr;
			bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
			was = SelectObject(dc, bmp);
			PatBlt(dc, 0, 0, 64, 64, WHITENESS);
		}
		~Canvas() { SelectObject(dc, was); DeleteObject(bmp); DeleteDC(dc); }
	};
	LRESULT erase(HWND w, const Canvas& c) { return SendMessageW(w, WM_ERASEBKGND, reinterpret_cast<WPARAM>(c.dc), 0); }
}

TEST_CASE("Window: black at every erase until something is drawn, then its own again")
{
	MessageWindow w;
	REQUIRE(w.hwnd);
	const auto procOf = [&] { return GetWindowLongPtrW(w.hwnd, GWLP_WNDPROC); };
	const LONG_PTR own = procOf();
	RECT client{};
	GetClientRect(w.hwnd, &client);
	REQUIRE(client.right == 40);
	REQUIRE(client.bottom == 30);
	g_ownErases = 0;

	HE::blackUntilDrawnHwnd(w.hwnd, true);
	HE::blackUntilDrawnHwnd(w.hwnd, true);              // twice is once
	for (int i = 0; i < 3; ++i)                         // not only the first one, which SDL does
	{
		const Canvas c;
		CHECK(erase(w.hwnd, c) == 1);
		CHECK(GetPixel(c.dc, 4, 4) == RGB(0, 0, 0));
		CHECK(GetPixel(c.dc, client.right - 1, client.bottom - 1) == RGB(0, 0, 0));
		CHECK(GetPixel(c.dc, client.right, client.bottom) == RGB(255, 255, 255));
	}
	// Only what came up: Windows hands over a surface that is clipped to it.
	{
		const Canvas c;
		IntersectClipRect(c.dc, 8, 0, 64, 64);
		erase(w.hwnd, c);
		CHECK(GetPixel(c.dc, 9, 4) == RGB(0, 0, 0));
		SelectClipRgn(c.dc, nullptr);
		CHECK(GetPixel(c.dc, 4, 4) == RGB(255, 255, 255));
	}
	CHECK(g_ownErases == 0);

	HE::blackUntilDrawnHwnd(w.hwnd, false);
	CHECK(procOf() == own);                             // nothing of it is left in the window
	const Canvas c;
	CHECK(erase(w.hwnd, c) == 7);
	CHECK(g_ownErases == 1);
	CHECK(GetPixel(c.dc, 4, 4) == RGB(255, 255, 255));
	HE::blackUntilDrawnHwnd(w.hwnd, false);             // was off
	CHECK(procOf() == own);
	HE::blackUntilDrawnHwnd(nullptr, true);             // no window: SDL's dummy driver
	HE::blackUntilDrawn(nullptr, true);
}

TEST_CASE("Window: somebody who put his procedure in front meanwhile keeps it")
{
	MessageWindow w;
	REQUIRE(w.hwnd);
	g_ownErases = 0;
	HE::blackUntilDrawnHwnd(w.hwnd, true);
	g_below = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(w.hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&somebodyElse)));
	HE::blackUntilDrawnHwnd(w.hwnd, false);
	CHECK(GetWindowLongPtrW(w.hwnd, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(&somebodyElse));
	const Canvas c;
	CHECK(erase(w.hwnd, c) == 7);                       // through both, to the window's own
	CHECK(GetPixel(c.dc, 4, 4) == RGB(255, 255, 255));
}   // and destroyed with the procedure still in the chain

#endif
