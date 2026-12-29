#include "loadwindow.hpp"

#include "loadscreen.hpp"
#include "log.hpp"
#include "render.hpp"
#include "render_mode.hpp"

#include <d3d11.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace sampde::loadwindow
{
namespace
{
	std::atomic<bool> closing;
	std::atomic<bool> displayChanged;
	std::atomic<bool> gdiMode;
	std::atomic<DWORD> gdiThreadId;
	std::atomic<HWND> gameWindow;
	std::atomic<IDXGISwapChain*> ownSwapChain;
	std::mutex threadMutex;
	HANDLE workerThread = nullptr;
	ID3D11Device* device = nullptr;
	ID3D11DeviceContext* context = nullptr;
	IDXGIFactory* factory = nullptr;

	struct GdiState
	{
		HDC memDc = nullptr;
		int w = 0;
		int h = 0;
	};

	LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
	{
		if (msg == WM_MOUSEACTIVATE)
			return MA_NOACTIVATE;
		if (msg == WM_SETCURSOR)
			return SetCursor(nullptr), TRUE;
		if (msg == WM_ERASEBKGND)
			return 1;
		if (msg == WM_DISPLAYCHANGE || msg == WM_DPICHANGED)
			displayChanged.store(true, std::memory_order_release);
		auto* gdi = reinterpret_cast<GdiState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
		if (gdi && msg == WM_PAINT)
		{
			PAINTSTRUCT ps {};
			HDC dc = BeginPaint(hwnd, &ps);
			if (dc && gdi->memDc && gdi->w > 0 && gdi->h > 0)
				BitBlt(dc, 0, 0, gdi->w, gdi->h, gdi->memDc, 0, 0, SRCCOPY);
			EndPaint(hwnd, &ps);
			return 0;
		}
		return DefWindowProcW(hwnd, msg, wParam, lParam);
	}

	RECT primaryMonitorRect()
	{
		MONITORINFOEXW mi {};
		mi.cbSize = sizeof(mi);
		if (!GetMonitorInfoW(MonitorFromPoint({}, MONITOR_DEFAULTTOPRIMARY), &mi))
			return { 0, 0, std::max(1, GetSystemMetrics(SM_CXSCREEN)), std::max(1, GetSystemMetrics(SM_CYSCREEN)) };
		RECT r = mi.rcMonitor;
		DEVMODEW dm {};
		dm.dmSize = sizeof(dm);
		const wchar_t* dev = mi.szDevice[0] ? mi.szDevice : nullptr;
		if (EnumDisplaySettingsW(dev, ENUM_CURRENT_SETTINGS, &dm) && dm.dmPelsWidth > 0 && dm.dmPelsHeight > 0)
		{
			// Under DPI scaling (e.g. 150% on 1080p), rcMonitor can report logical 1280x720 while the physical
			// mode is 1920x1080; cover the full physical monitor so no top-left box artifact appears.
			const int monW = std::max(int(r.right - r.left), int(dm.dmPelsWidth));
			const int monH = std::max(int(r.bottom - r.top), int(dm.dmPelsHeight));
			r.right = r.left + monW;
			r.bottom = r.top + monH;
		}
		return r;
	}

	struct Surface
	{
		HWND hwnd;
		IDXGISwapChain* chain;
		ID3D11RenderTargetView* target;
		int w, h;
		bool shown;

		bool bind()
		{
			ID3D11Texture2D* backBuffer = nullptr;
			if (FAILED(chain->GetBuffer(0, IID_PPV_ARGS(&backBuffer))))
				return false;
			D3D11_TEXTURE2D_DESC desc {};
			backBuffer->GetDesc(&desc);
			const HRESULT hr = device->CreateRenderTargetView(backBuffer, nullptr, &target);
			backBuffer->Release();
			if (FAILED(hr))
				return false;
			w = int(desc.Width);
			h = int(desc.Height);
			return true;
		}

		// A topmost popup until the game has a window, then a child of it: window managers stack a fullscreen
		// window over "topmost" ones, and a hidden window's Present stalls for a second per frame.
		bool create(HWND parent, int width, int height, int x = 0, int y = 0)
		{
			const int reqW = std::max(1, width);
			const int reqH = std::max(1, height);
			const HINSTANCE inst = GetModuleHandleW(nullptr);
			hwnd = parent
				? CreateWindowExW(WS_EX_NOPARENTNOTIFY, L"sampde_loading", L"", WS_CHILD | WS_CLIPSIBLINGS, 0, 0, reqW, reqH, parent, nullptr, inst, nullptr)
				: CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"sampde_loading", L"sampDE", WS_POPUP, x, y, reqW, reqH,
					nullptr, nullptr, inst, nullptr);
			if (!hwnd)
				return false;
			RECT clientRc {};
			GetClientRect(hwnd, &clientRc);
			const int initW = clientRc.right > 0 ? int(clientRc.right) : reqW;
			const int initH = clientRc.bottom > 0 ? int(clientRc.bottom) : reqH;
			DXGI_SWAP_CHAIN_DESC desc {};
			desc.BufferCount = 2;
			desc.BufferDesc = { UINT(initW), UINT(initH), {}, DXGI_FORMAT_R8G8B8A8_UNORM };
			desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
			desc.OutputWindow = hwnd;
			desc.SampleDesc.Count = 1;
			desc.Windowed = TRUE;
			desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
			if (SUCCEEDED(factory->CreateSwapChain(device, &desc, &chain)))
			{
				factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_WINDOW_CHANGES);
				if (bind())
				{
					ownSwapChain.store(chain, std::memory_order_release);
					return true;
				}
			}
			release();
			return false;
		}

		bool resizeBuffers(int width, int height)
		{
			if (!chain || width <= 0 || height <= 0)
				return false;
			context->OMSetRenderTargets(0, nullptr, nullptr);
			if (target)
				target->Release(), target = nullptr;
			context->Flush();
			const HRESULT hr = chain->ResizeBuffers(0, UINT(width), UINT(height), DXGI_FORMAT_UNKNOWN, 0);
			if (FAILED(hr))
			{
				bind();
				return false;
			}
			return bind();
		}

		void release()
		{
			if (context && target)
				context->OMSetRenderTargets(0, nullptr, nullptr);
			if (target)
				target->Release();
			if (chain)
			{
				IDXGISwapChain* expected = chain;
				ownSwapChain.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
				chain->Release();
			}
			if (hwnd)
				DestroyWindow(hwnd);
			*this = {};
		}
	};

	// ImGui's current context is process-wide: ours is only current while uiMutex is held.
	struct Scope
	{
		std::lock_guard<std::recursive_mutex> lock { render::uiMutex };
		ImGuiContext* prev = ImGui::GetCurrentContext();
		explicit Scope(ImGuiContext* ctx) { ImGui::SetCurrentContext(ctx); }
		~Scope() { ImGui::SetCurrentContext(prev); }
	};

	void releaseDevice()
	{
		if (factory)
			factory->Release(), factory = nullptr;
		if (context)
			context->Release(), context = nullptr;
		if (device)
			device->Release(), device = nullptr;
	}

	bool initDevice()
	{
		HMODULE d3d11 = GetModuleHandleW(L"d3d11.dll");
		if (!d3d11)
			d3d11 = LoadLibraryW(L"d3d11.dll");
		auto create = d3d11 ? reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(GetProcAddress(d3d11, "D3D11CreateDevice")) : nullptr;
		if (!create)
			return false;
		IDXGIDevice* dxgi = nullptr;
		IDXGIAdapter* adapter = nullptr;
		const bool ok = SUCCEEDED(create(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context))
			&& SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) && SUCCEEDED(dxgi->GetAdapter(&adapter))
			&& SUCCEEDED(adapter->GetParent(IID_PPV_ARGS(&factory)));
		if (adapter)
			adapter->Release();
		if (dxgi)
			dxgi->Release();
		if (!ok)
			releaseDevice();
		return ok;
	}

	bool hasFontFamily(HDC dc, const wchar_t* face)
	{
		LOGFONTW lf {};
		lf.lfCharSet = DEFAULT_CHARSET;
		for (size_t i = 0; i + 1 < LF_FACESIZE && face[i]; ++i)
			lf.lfFaceName[i] = face[i];
		bool found = false;
		auto cb = [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM lp) -> int {
			*reinterpret_cast<bool*>(lp) = true;
			return 0;
		};
		EnumFontFamiliesExW(dc, &lf, cb, reinterpret_cast<LPARAM>(&found), 0);
		return found;
	}

	const wchar_t* pickUiFontFace(HDC dc, bool embeddedLoaded)
	{
		if (embeddedLoaded)
		{
			if (hasFontFamily(dc, L"Barlow Medium"))
				return L"Barlow Medium";
			if (hasFontFamily(dc, L"Barlow"))
				return L"Barlow";
		}
		for (const wchar_t* face : { L"Liberation Sans", L"DejaVu Sans", L"Arial", L"Tahoma" })
			if (hasFontFamily(dc, face))
				return face;
		return L"Arial";
	}

	std::wstring utf8ToWide(const std::string& s)
	{
		if (s.empty())
			return {};
		const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
		if (n <= 0)
			return {};
		std::wstring out(size_t(n), L'\0');
		MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), n);
		return out;
	}

	void buildStaticBackground(std::vector<uint32_t>& bg, int w, int h, bool classic, int& outLogoBottom)
	{
		bg.assign(size_t(w) * size_t(h), 0xFF151514u);
		const loadscreen::Art art = loadscreen::decodeArt(w, h);
		outLogoBottom = int(std::lround(h * 0.42 + 66.0 * h / 1080.0));

		if (classic)
		{
			if (!art.rgba.empty() && art.width > 0 && art.height > 0)
			{
				for (int y = 0; y < h; ++y)
				{
					const int sy = std::min(art.height - 1, int(int64_t(y) * art.height / h));
					uint32_t* dst = &bg[size_t(y) * size_t(w)];
					const uint8_t* srcRow = &art.rgba[size_t(sy) * size_t(art.width) * 4];
					for (int x = 0; x < w; ++x)
					{
						const int sx = std::min(art.width - 1, int(int64_t(x) * art.width / w));
						const uint8_t* p = srcRow + size_t(sx) * 4;
						dst[x] = 0xFF000000u | (uint32_t(p[0]) << 16) | (uint32_t(p[1]) << 8) | uint32_t(p[2]);
					}
				}
			}
			return;
		}

		// Modern theme: night ground (0x151514) with overhead sodium lamp glow (0xF0A33C) + centered logo.
		const float logoH = std::round(132.0f * float(h) / 1080.0f);
		const float top = std::round(float(h) * 0.42f - logoH * 0.5f);
		outLogoBottom = int(std::lround(top + logoH));

		const float cx = float(w) * 0.5f;
		const float cy = top - 0.38f * float(h);
		const float invRx = 1.0f / std::max(1.0f, 0.55f * float(h));
		const float invRy = 1.0f / std::max(1.0f, 0.75f * float(h));
		constexpr float gR = 0x15, gG = 0x15, gB = 0x14;
		constexpr float sR = 0xF0 - gR, sG = 0xA3 - gG, sB = 0x3C - gB;
		for (int y = 0; y < h; ++y)
		{
			const float dy = (float(y) - cy) * invRy;
			const float dy2 = dy * dy;
			if (dy2 >= 1.0f)
				continue;
			uint32_t* dst = &bg[size_t(y) * size_t(w)];
			for (int x = 0; x < w; ++x)
			{
				const float dx = (float(x) - cx) * invRx;
				const float r2 = dx * dx + dy2;
				if (r2 >= 1.0f)
					continue;
				const float q = 1.0f - r2;
				const float a = 0.10f * q * q;
				const uint32_t cr = uint32_t(gR + sR * a + 0.5f);
				const uint32_t cg = uint32_t(gG + sG * a + 0.5f);
				const uint32_t cb = uint32_t(gB + sB * a + 0.5f);
				dst[x] = 0xFF000000u | (cr << 16) | (cg << 8) | cb;
			}
		}

		if (!art.rgba.empty() && art.width > 0 && art.height > 0)
		{
			const int dstX0 = int(std::lround(cx - float(art.width) * 0.5f));
			const int dstY0 = int(std::lround(top + (logoH - float(art.height)) * 0.5f));
			for (int sy = 0; sy < art.height; ++sy)
			{
				const int dy = dstY0 + sy;
				if (dy < 0 || dy >= h)
					continue;
				uint32_t* dstRow = &bg[size_t(dy) * size_t(w)];
				const uint8_t* srcRow = &art.rgba[size_t(sy) * size_t(art.width) * 4];
				for (int sx = 0; sx < art.width; ++sx)
				{
					const int dx = dstX0 + sx;
					if (dx < 0 || dx >= w)
						continue;
					const uint8_t* p = srcRow + size_t(sx) * 4;
					const uint32_t alpha = p[3];
					if (alpha == 0)
						continue;
					if (alpha == 255)
					{
						dstRow[dx] = 0xFF000000u | (uint32_t(p[0]) << 16) | (uint32_t(p[1]) << 8) | uint32_t(p[2]);
						continue;
					}
					const uint32_t bgPx = dstRow[dx];
					const uint32_t inv = 255u - alpha;
					const uint32_t cr = (uint32_t(p[0]) * alpha + ((bgPx >> 16) & 0xFFu) * inv + 127u) / 255u;
					const uint32_t cg = (uint32_t(p[1]) * alpha + ((bgPx >> 8) & 0xFFu) * inv + 127u) / 255u;
					const uint32_t cb = (uint32_t(p[2]) * alpha + (bgPx & 0xFFu) * inv + 127u) / 255u;
					dstRow[dx] = 0xFF000000u | (cr << 16) | (cg << 8) | cb;
				}
			}
		}
	}

	// Software GDI loading window used in DX12 mode so we never initialize D3D11/DXVK or attach a second GPU
	// swap chain to the game's D3D12 window. Starts as a topmost popup, then moves into a pure GDI WS_CHILD
	// of the game HWND as soon as FWindowsWindow::Initialize creates it (preventing uninitialized D3D12/XWayland
	// VRAM artifacts when FWindowsWindow::Show maps the game window before the first Present frame).
	DWORD runGdi(const RECT& initialRect)
	{
		gdiThreadId.store(GetCurrentThreadId(), std::memory_order_release);
		RECT monRect = initialRect;
		int winW = std::max(1, int(monRect.right - monRect.left));
		int winH = std::max(1, int(monRect.bottom - monRect.top));
		const HINSTANCE inst = GetModuleHandleW(nullptr);
		HWND popup = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"sampde_loading", L"sampDE", WS_POPUP,
			monRect.left, monRect.top, winW, winH, nullptr, nullptr, inst, nullptr);
		if (!popup)
		{
			gdiThreadId.store(0, std::memory_order_release);
			log("loadwindow: GDI setup failed");
			return 0;
		}
		HDC memDc = CreateCompatibleDC(nullptr);
		if (!memDc)
		{
			DestroyWindow(popup);
			gdiThreadId.store(0, std::memory_order_release);
			log("loadwindow: GDI setup failed");
			return 0;
		}

		GdiState state {};
		state.memDc = memDc;
		SetWindowLongPtrW(popup, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));

		size_t fontBytes = 0;
		const unsigned char* ttf = loadscreen::fontData(fontBytes);
		DWORD installedFonts = 0;
		HANDLE memFont = (ttf && fontBytes > 0)
			? AddFontMemResourceEx(const_cast<unsigned char*>(ttf), DWORD(fontBytes), nullptr, &installedFonts)
			: nullptr;
		const wchar_t* fontFace = pickUiFontFace(memDc, memFont != nullptr);
		const bool classic = loadscreen::isClassic();
		const std::wstring serverAddr = utf8ToWide(loadscreen::serverAddress());

		HBITMAP bmp = nullptr;
		HGDIOBJ oldBmp = nullptr;
		void* dibBits = nullptr;
		HFONT statusFont = nullptr;
		HFONT addrFont = nullptr;
		std::vector<uint32_t> baseBg;
		int logoBottom = 0;

		auto rebuildBuffer = [&](int w, int h) -> bool {
			state.w = 0;
			state.h = 0;
			if (oldBmp)
				SelectObject(memDc, oldBmp), oldBmp = nullptr;
			if (bmp)
				DeleteObject(bmp), bmp = nullptr;
			if (statusFont)
				DeleteObject(statusFont), statusFont = nullptr;
			if (addrFont)
				DeleteObject(addrFont), addrFont = nullptr;
			dibBits = nullptr;

			BITMAPINFO bmi {};
			bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
			bmi.bmiHeader.biWidth = w;
			bmi.bmiHeader.biHeight = -h; // top-down BGRA
			bmi.bmiHeader.biPlanes = 1;
			bmi.bmiHeader.biBitCount = 32;
			bmi.bmiHeader.biCompression = BI_RGB;
			bmp = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0);
			if (!bmp || !dibBits)
			{
				if (bmp)
					DeleteObject(bmp), bmp = nullptr;
				dibBits = nullptr;
				return false;
			}
			oldBmp = SelectObject(memDc, bmp);
			state.w = w;
			state.h = h;

			const float s = float(h) / 1080.0f;
			const int statusPx = std::max(14, int(std::lround(20.0f * s)));
			const int addrPx = std::max(12, int(std::lround(16.0f * s)));
			statusFont = CreateFontW(-statusPx, 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
				CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, fontFace);
			addrFont = CreateFontW(-addrPx, 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
				CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, fontFace);
			buildStaticBackground(baseBg, w, h, classic, logoBottom);
			return true;
		};

		RECT clientRc {};
		GetClientRect(popup, &clientRc);
		const int initW = clientRc.right > 0 ? int(clientRc.right) : winW;
		const int initH = clientRc.bottom > 0 ? int(clientRc.bottom) : winH;
		if (!rebuildBuffer(initW, initH))
		{
			SetWindowLongPtrW(popup, GWLP_USERDATA, 0);
			if (memFont)
				RemoveFontMemResourceEx(memFont);
			DeleteDC(memDc);
			DestroyWindow(popup);
			gdiThreadId.store(0, std::memory_order_release);
			log("loadwindow: GDI DIB setup failed");
			return 0;
		}

		HBRUSH trackBrush = CreateSolidBrush(RGB(0x27, 0x27, 0x25));
		HBRUSH barBrush = CreateSolidBrush(RGB(0xF0, 0xA3, 0x3C));
		HBRUSH classicFillBrush = CreateSolidBrush(RGB(225, 225, 225));
		HBRUSH classicBackBrush = CreateSolidBrush(RGB(112, 112, 112));
		HBRUSH blackBrush = CreateSolidBrush(RGB(0, 0, 0));
		SetBkMode(memDc, TRANSPARENT);
		log("loadwindow: %dx%d window up (GDI, %s, font %ls)", state.w, state.h, classic ? "classic" : "modern", fontFace);

		LARGE_INTEGER freq, start, end;
		QueryPerformanceFrequency(&freq), QueryPerformanceCounter(&start);
		int frames = 0;
		bool popupShown = false;
		HWND child = nullptr;
		bool childFailed = false;
		bool childShown = false;
		for (; !closing; ++frames)
		{
			MSG msg;
			while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
				TranslateMessage(&msg), DispatchMessageW(&msg);

			const HWND parent = gameWindow.load(std::memory_order_acquire);
			if (parent && IsWindow(parent))
			{
				RECT prc {};
				GetClientRect(parent, &prc);
				if (!child && !childFailed && prc.right > 0 && prc.bottom > 0)
				{
					child = CreateWindowExW(WS_EX_NOPARENTNOTIFY, L"sampde_loading", L"", WS_CHILD | WS_CLIPSIBLINGS, 0, 0, prc.right, prc.bottom,
						parent, nullptr, inst, nullptr);
					if (child)
					{
						SetWindowLongPtrW(child, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));
						log("loadwindow: moved into a GDI child of the game window, %dx%d", int(prc.right), int(prc.bottom));
					}
					else
					{
						childFailed = true;
						log("loadwindow: failed to create GDI child of the game window, %dx%d", int(prc.right), int(prc.bottom));
					}
				}
				else if (child && prc.right > 0 && prc.bottom > 0)
				{
					RECT crc {};
					GetClientRect(child, &crc);
					if (crc.right != prc.right || crc.bottom != prc.bottom)
						SetWindowPos(child, HWND_TOP, 0, 0, prc.right, prc.bottom, SWP_NOACTIVATE);
				}
			}

			if (!child && popup && displayChanged.exchange(false, std::memory_order_acq_rel))
			{
				const RECT nr = primaryMonitorRect();
				const int nw = std::max(1, int(nr.right - nr.left));
				const int nh = std::max(1, int(nr.bottom - nr.top));
				SetWindowPos(popup, HWND_TOPMOST, nr.left, nr.top, nw, nh, SWP_NOACTIVATE);
			}

			HWND targetHwnd = child ? child : popup;
			if (!targetHwnd)
				break;

			GetClientRect(targetHwnd, &clientRc);
			if (clientRc.right > 0 && clientRc.bottom > 0 && (clientRc.right != state.w || clientRc.bottom != state.h))
			{
				if (rebuildBuffer(int(clientRc.right), int(clientRc.bottom)))
					log("loadwindow: resized GDI buffer to %dx%d", state.w, state.h);
				else
				{
					log("loadwindow: GDI DIB resize failed (%ldx%ld)", clientRc.right, clientRc.bottom);
					break;
				}
			}

			if (!dibBits || state.w <= 0 || state.h <= 0 || baseBg.size() < size_t(state.w) * size_t(state.h))
				break;
			const int w = state.w, h = state.h;
			std::memcpy(dibBits, baseBg.data(), size_t(w) * size_t(h) * 4);
			const float pct = loadscreen::percent();

			if (classic)
			{
				if (pct > 0.0f && pct < 100.0f)
				{
					const float sx = float(w) / 640.0f, sy = float(h) / 448.0f;
					const int bx0 = int(std::lround(50.0f * sx));
					const int by0 = int(std::lround(float(h) - 40.0f * sy));
					const int bw = std::max(4, int(std::floor(180.0f * sx)));
					const int bh = std::max(4, int(std::floor(10.0f * sy)));
					const int fill = bx0 + int(std::lround(float(bw) * pct / 100.0f));
					const int bdx = std::max(1, int(std::lround(2.0f * sx)));
					const int bdy = std::max(1, int(std::lround(2.0f * sy)));
					const RECT fillR { bx0, by0, fill, by0 + bh };
					const RECT remR { fill, by0, bx0 + bw, by0 + bh };
					const RECT topB { bx0, by0, bx0 + bw, by0 + bdy };
					const RECT botB { bx0, by0 + bh - bdy, bx0 + bw, by0 + bh };
					const RECT leftB { bx0, by0, bx0 + bdx, by0 + bh };
					const RECT rightB { bx0 + bw - bdx, by0, bx0 + bw, by0 + bh };
					FillRect(memDc, &fillR, classicFillBrush);
					FillRect(memDc, &remR, classicBackBrush);
					FillRect(memDc, &topB, blackBrush);
					FillRect(memDc, &botB, blackBrush);
					FillRect(memDc, &leftB, blackBrush);
					FillRect(memDc, &rightB, blackBrush);
				}
			}
			else
			{
				const float s = float(h) / 1080.0f;
				const int statusY = logoBottom + int(std::lround(28.0f * s));
				const int statusH = std::max(20, int(std::lround(28.0f * s)));
				RECT statusRect { 0, statusY, w, statusY + statusH };
				HGDIOBJ oldFont = SelectObject(memDc, statusFont);
				SetTextColor(memDc, RGB(0xA6, 0xA4, 0x9C));
				DrawTextW(memDc, pct < 50.0f ? L"Starting the game" : L"Loading the world", -1, &statusRect, DT_CENTER | DT_TOP | DT_SINGLELINE);
				if (!serverAddr.empty())
				{
					const int addrY = statusY + int(std::lround(28.0f * s));
					RECT addrRect { 0, addrY, w, addrY + std::max(18, int(std::lround(24.0f * s))) };
					SelectObject(memDc, addrFont);
					SetTextColor(memDc, RGB(0x85, 0x83, 0x7B));
					DrawTextW(memDc, serverAddr.c_str(), -1, &addrRect, DT_CENTER | DT_TOP | DT_SINGLELINE);
				}
				SelectObject(memDc, oldFont);

				const int barH = std::max(2, int(std::lround(3.0f * s)));
				const RECT trackRect { 0, h - barH, w, h };
				FillRect(memDc, &trackRect, trackBrush);
				const int fillW = int(std::lround(double(w) * double(pct) / 100.0));
				if (fillW > 0)
				{
					const RECT barRect { 0, h - barH, fillW, h };
					FillRect(memDc, &barRect, barBrush);
				}
			}

			if (child)
			{
				if (!childShown)
				{
					childShown = true;
					ShowWindow(child, SW_SHOWNOACTIVATE);
				}
				SetWindowPos(child, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
				if (HDC dc = GetDC(child))
				{
					BitBlt(dc, 0, 0, w, h, memDc, 0, 0, SRCCOPY);
					ReleaseDC(child, dc);
				}
				// Keep the topmost popup alive until the parent game window is actually visible, then drop it
				// so tiling window managers don't split the screen between the popup and the game window.
				if (popup && parent && IsWindowVisible(parent))
				{
					SetWindowLongPtrW(popup, GWLP_USERDATA, 0);
					DestroyWindow(popup);
					popup = nullptr;
				}
			}
			else if (popup)
			{
				if (!popupShown)
				{
					popupShown = true;
					ShowWindow(popup, SW_SHOWNOACTIVATE);
				}
				if (HDC dc = GetDC(popup))
				{
					BitBlt(dc, 0, 0, w, h, memDc, 0, 0, SRCCOPY);
					ReleaseDC(popup, dc);
				}
			}
			MsgWaitForMultipleObjects(0, nullptr, FALSE, 16, QS_ALLINPUT);
		}

		gdiThreadId.store(0, std::memory_order_release);
		if (child)
		{
			SetWindowLongPtrW(child, GWLP_USERDATA, 0);
			DestroyWindow(child);
		}
		if (popup)
		{
			SetWindowLongPtrW(popup, GWLP_USERDATA, 0);
			DestroyWindow(popup);
		}
		if (oldBmp)
			SelectObject(memDc, oldBmp);
		if (statusFont)
			DeleteObject(statusFont);
		if (addrFont)
			DeleteObject(addrFont);
		DeleteObject(blackBrush);
		DeleteObject(classicBackBrush);
		DeleteObject(classicFillBrush);
		DeleteObject(barBrush);
		DeleteObject(trackBrush);
		if (bmp)
			DeleteObject(bmp);
		if (memFont)
			RemoveFontMemResourceEx(memFont);
		DeleteDC(memDc);
		QueryPerformanceCounter(&end);
		const double secs = std::max(1e-3, double(end.QuadPart - start.QuadPart) / double(freq.QuadPart));
		log("loadwindow: closed (GDI) after %d frames in %.1f s", frames, secs);
		return 0;
	}

	DWORD WINAPI run(LPVOID)
	{
		SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
		WNDCLASSEXW wc { sizeof(wc) };
		wc.lpfnWndProc = wndProc;
		wc.hInstance = GetModuleHandleW(nullptr);
		wc.lpszClassName = L"sampde_loading";
		RegisterClassExW(&wc);

		displayChanged.store(false, std::memory_order_release);
		const RECT r = primaryMonitorRect();
		if (gdiMode.load(std::memory_order_acquire))
			return runGdi(r);
		Surface popup {}, child {};
		const int winW = std::max(1, int(r.right - r.left));
		const int winH = std::max(1, int(r.bottom - r.top));
		if (!initDevice() || !popup.create(nullptr, winW, winH, r.left, r.top))
		{
			popup.release();
			releaseDevice();
			log("loadwindow: D3D11 setup failed");
			return 0;
		}

		ImGuiContext* ctx;
		{
			std::lock_guard lock(render::uiMutex);
			ImGuiContext* prev = ImGui::GetCurrentContext();
			ctx = ImGui::CreateContext();
			ImGui::SetCurrentContext(ctx);
			ImGui::GetIO().IniFilename = nullptr;
			ImGui_ImplDX11_Init(device, context);
			loadscreen::init();
			ImGui::SetCurrentContext(prev);
		}
		log("loadwindow: %dx%d window up", popup.w, popup.h);

		int frames = 0;
		LARGE_INTEGER freq, start, last, end;
		QueryPerformanceFrequency(&freq), QueryPerformanceCounter(&start);
		last = start;
		// Present(1) does not wait for vblank everywhere (KDE/Wayland ran this at 1300+ fps): pace to the refresh rate.
		DEVMODEW mode { .dmSize = sizeof(mode) };
		const DWORD hz = EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1 ? mode.dmDisplayFrequency : 60;
		const LONGLONG interval = freq.QuadPart / hz;
		LONGLONG due = start.QuadPart + interval;
		bool childFailed = false;
		for (; !closing; ++frames)
		{
			MSG msg;
			while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
				TranslateMessage(&msg), DispatchMessageW(&msg);

			const HWND parent = gameWindow.load(std::memory_order_acquire);
			if (parent && IsWindow(parent))
			{
				RECT prc {};
				GetClientRect(parent, &prc);
				if (!child.hwnd && !childFailed && prc.right > 0 && prc.bottom > 0)
				{
					childFailed = !child.create(parent, int(prc.right), int(prc.bottom));
					log("loadwindow: %s child of the game window, %dx%d", childFailed ? "failed to create" : "moved into a", int(prc.right), int(prc.bottom));
				}
				else if (child.hwnd && prc.right > 0 && prc.bottom > 0)
				{
					RECT crc {};
					GetClientRect(child.hwnd, &crc);
					if (crc.right != prc.right || crc.bottom != prc.bottom)
						SetWindowPos(child.hwnd, HWND_TOP, 0, 0, int(prc.right), int(prc.bottom), SWP_NOACTIVATE);
				}
			}

			if (!child.hwnd && popup.hwnd && displayChanged.exchange(false, std::memory_order_acq_rel))
			{
				const RECT nr = primaryMonitorRect();
				const int nw = std::max(1, int(nr.right - nr.left));
				const int nh = std::max(1, int(nr.bottom - nr.top));
				SetWindowPos(popup.hwnd, HWND_TOPMOST, nr.left, nr.top, nw, nh, SWP_NOACTIVATE);
			}

			Surface& s = child.hwnd ? child : popup;
			RECT clientRc {};
			GetClientRect(s.hwnd, &clientRc);
			if (clientRc.right > 0 && clientRc.bottom > 0 && (clientRc.right != s.w || clientRc.bottom != s.h))
			{
				if (s.resizeBuffers(int(clientRc.right), int(clientRc.bottom)))
					log("loadwindow: resized D3D11 %s swap chain to %dx%d", &s == &child ? "child" : "popup", s.w, s.h);
				else
					log("loadwindow: D3D11 %s ResizeBuffers failed (%ldx%ld)", &s == &child ? "child" : "popup", clientRc.right, clientRc.bottom);
			}

			LARGE_INTEGER t;
			QueryPerformanceCounter(&t);
			if (s.target && s.w > 0 && s.h > 0)
			{
				{
					Scope scope(ctx);
					ImGuiIO& io = ImGui::GetIO();
					io.DisplaySize = { float(s.w), float(s.h) };
					io.DeltaTime = std::max(1e-4f, float(double(t.QuadPart - last.QuadPart) / double(freq.QuadPart)));
					ImGui_ImplDX11_NewFrame();
					ImGui::NewFrame();
					loadscreen::draw(true);
					ImGui::Render();
					context->OMSetRenderTargets(1, &s.target, nullptr);
					constexpr float clearColor[4] = { 0x15 / 255.0f, 0x15 / 255.0f, 0x14 / 255.0f, 1.0f };
					context->ClearRenderTargetView(s.target, clearColor);
					ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
					context->OMSetRenderTargets(0, nullptr, nullptr);
				}
				last = t;
				s.chain->Present(1, 0);
			}
			QueryPerformanceCounter(&t);
			if (t.QuadPart < due)
				Sleep(DWORD((due - t.QuadPart) * 1000 / freq.QuadPart));
			due = std::max(due + interval, t.QuadPart);
			// Shown once its first frame is in the swap chain, so no window ever flashes empty.
			if (&s == &child)
			{
				if (!s.shown)
				{
					s.shown = true;
					ShowWindow(s.hwnd, SW_SHOWNOACTIVATE);
				}
				SetWindowPos(child.hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
				if (popup.hwnd && parent && IsWindowVisible(parent))
					popup.release();
			}
			else if (!s.shown)
			{
				s.shown = true;
				ShowWindow(s.hwnd, SW_SHOWNOACTIVATE);
			}
		}

		{
			Scope scope(ctx);
			ImGui_ImplDX11_Shutdown();
			loadscreen::forget();
			ImGui::DestroyContext(ctx);
		}
		ownSwapChain = nullptr;
		child.release(), popup.release();
		releaseDevice();
		QueryPerformanceCounter(&end);
		const double secs = double(end.QuadPart - start.QuadPart) / double(freq.QuadPart);
		log("loadwindow: closed after %d frames in %.1f s (%.0f fps)", frames, secs, frames / secs);
		return 0;
	}
}

void open()
{
	std::lock_guard lock(threadMutex);
	if (workerThread)
		return;
	closing.store(false, std::memory_order_release);
	gdiMode.store(render::isDx12CommandLine(std::wstring_view(GetCommandLineW())), std::memory_order_release);
	workerThread = CreateThread(nullptr, 0, run, nullptr, 0, nullptr);
}

void follow(HWND window)
{
	if (gdiMode.load(std::memory_order_acquire))
		closing = true;
	else
		gameWindow.store(window, std::memory_order_release);
}

void followEarly(HWND window)
{
	if (!window || !gdiMode.load(std::memory_order_acquire))
		return;
	if (gameWindow.exchange(window, std::memory_order_acq_rel) != window)
	{
		if (const DWORD tid = gdiThreadId.load(std::memory_order_acquire))
			PostThreadMessageW(tid, WM_NULL, 0, 0);
	}
}

void close()
{
	closing.store(true, std::memory_order_release);
	if (const DWORD tid = gdiThreadId.load(std::memory_order_acquire))
		PostThreadMessageW(tid, WM_NULL, 0, 0);
	HANDLE thread = nullptr;
	{
		std::lock_guard lock(threadMutex);
		thread = workerThread;
		workerThread = nullptr;
	}
	if (thread)
	{
		if (GetCurrentThreadId() != GetThreadId(thread))
			WaitForSingleObject(thread, 3000);
		CloseHandle(thread);
	}
}

bool owns(IDXGISwapChain* swapChain)
{
	return swapChain && swapChain == ownSwapChain.load(std::memory_order_acquire);
}
}
