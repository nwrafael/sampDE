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
#include <string_view>

namespace sampde::loadwindow
{
namespace
{
	std::atomic<bool> closing;
	std::atomic<bool> gdiMode;
	std::atomic<HWND> gameWindow;
	std::atomic<IDXGISwapChain*> ownSwapChain;
	ID3D11Device* device;
	ID3D11DeviceContext* context;
	IDXGIFactory* factory;

	LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
	{
		if (msg == WM_MOUSEACTIVATE)
			return MA_NOACTIVATE;
		if (msg == WM_SETCURSOR)
			return SetCursor(nullptr), TRUE;
		return DefWindowProcW(hwnd, msg, wParam, lParam);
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
			ID3D11Texture2D* backBuffer;
			if (FAILED(chain->GetBuffer(0, IID_PPV_ARGS(&backBuffer))))
				return false;
			const HRESULT hr = device->CreateRenderTargetView(backBuffer, nullptr, &target);
			backBuffer->Release();
			return SUCCEEDED(hr);
		}

		// A topmost popup until the game has a window, then a child of it: window managers stack a fullscreen
		// window over "topmost" ones, and a hidden window's Present stalls for a second per frame.
		bool create(HWND parent, int width, int height, int x = 0, int y = 0)
		{
			w = width, h = height;
			const HINSTANCE inst = GetModuleHandleW(nullptr);
			hwnd = parent ? CreateWindowExW(WS_EX_NOPARENTNOTIFY, L"sampde_loading", L"", WS_CHILD, 0, 0, w, h, parent, nullptr, inst, nullptr)
						  : CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"sampde_loading", L"sampDE", WS_POPUP, x, y, w, h,
								nullptr, nullptr, inst, nullptr);
			DXGI_SWAP_CHAIN_DESC desc {};
			desc.BufferCount = 2;
			desc.BufferDesc = { UINT(w), UINT(h), {}, DXGI_FORMAT_R8G8B8A8_UNORM };
			desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
			desc.OutputWindow = hwnd;
			desc.SampleDesc.Count = 1;
			desc.Windowed = TRUE;
			desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
			if (hwnd && SUCCEEDED(factory->CreateSwapChain(device, &desc, &chain)))
			{
				factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_WINDOW_CHANGES);
				ownSwapChain = chain;
				if (bind())
					return true;
			}
			release();
			return false;
		}

		void resize(int width, int height)
		{
			w = width, h = height;
			SetWindowPos(hwnd, nullptr, 0, 0, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
			target->Release(), target = nullptr;
			chain->ResizeBuffers(0, UINT(w), UINT(h), DXGI_FORMAT_UNKNOWN, 0);
			bind();
		}

		void release()
		{
			if (target)
				target->Release();
			if (chain)
				chain->Release();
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
		return ok;
	}

	// Software GDI popup used in DX12 mode so we never initialize D3D11/DXVK or attach a second GPU
	// swap chain as a child of the game's D3D12 window. Closes cleanly once the game presents its first frame.
	DWORD runGdi(const RECT& r)
	{
		const int w = r.right - r.left, h = r.bottom - r.top;
		const HINSTANCE inst = GetModuleHandleW(nullptr);
		HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"sampde_loading", L"sampDE", WS_POPUP, r.left, r.top, w, h,
			nullptr, nullptr, inst, nullptr);
		if (!hwnd)
		{
			log("loadwindow: GDI setup failed");
			return 0;
		}
		HDC winDc = GetDC(hwnd);
		HDC memDc = winDc ? CreateCompatibleDC(winDc) : nullptr;
		HBITMAP bmp = (winDc && memDc) ? CreateCompatibleBitmap(winDc, w, h) : nullptr;
		if (!winDc || !memDc || !bmp)
		{
			if (bmp)
				DeleteObject(bmp);
			if (memDc)
				DeleteDC(memDc);
			if (winDc)
				ReleaseDC(hwnd, winDc);
			DestroyWindow(hwnd);
			log("loadwindow: GDI setup failed");
			return 0;
		}
		HGDIOBJ oldBmp = SelectObject(memDc, bmp);
		HBRUSH bgBrush = CreateSolidBrush(RGB(0x15, 0x15, 0x14));
		HBRUSH trackBrush = CreateSolidBrush(RGB(0x27, 0x27, 0x25));
		HBRUSH barBrush = CreateSolidBrush(RGB(0xF0, 0xA3, 0x3C));
		const int titlePx = std::max(28, int(std::lround(56.0 * h / 1080.0)));
		const int subPx = std::max(14, int(std::lround(22.0 * h / 1080.0)));
		HFONT titleFont = CreateFontW(-titlePx, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
			CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
		HFONT subFont = CreateFontW(-subPx, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
			CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
		SetBkMode(memDc, TRANSPARENT);
		log("loadwindow: %dx%d window up (GDI)", w, h);

		LARGE_INTEGER freq, start, end;
		QueryPerformanceFrequency(&freq), QueryPerformanceCounter(&start);
		int frames = 0;
		bool shown = false;
		const int barH = std::max(2, int(std::lround(3.0 * h / 1080.0)));
		const RECT fullRect { 0, 0, w, h };
		const RECT trackRect { 0, h - barH, w, h };
		RECT titleRect { 0, int(h * 0.36), w, int(h * 0.48) };
		RECT subRect { 0, int(h * 0.49), w, int(h * 0.56) };
		for (; !closing; ++frames)
		{
			MSG msg;
			while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
				TranslateMessage(&msg), DispatchMessageW(&msg);

			FillRect(memDc, &fullRect, bgBrush);
			HGDIOBJ oldFont = SelectObject(memDc, titleFont);
			SetTextColor(memDc, RGB(0xEC, 0xEB, 0xE6));
			DrawTextW(memDc, L"sampDE", -1, &titleRect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
			SelectObject(memDc, subFont);
			SetTextColor(memDc, RGB(0xA6, 0xA4, 0x9C));
			const float pct = loadscreen::percent();
			DrawTextW(memDc, pct < 50.0f ? L"Starting the game" : L"Loading the world", -1, &subRect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
			SelectObject(memDc, oldFont);

			FillRect(memDc, &trackRect, trackBrush);
			const int fillW = int(std::lround(double(w) * double(pct) / 100.0));
			if (fillW > 0)
			{
				const RECT barRect { 0, h - barH, fillW, h };
				FillRect(memDc, &barRect, barBrush);
			}
			if (!shown)
			{
				shown = true;
				ShowWindow(hwnd, SW_SHOWNOACTIVATE);
			}
			BitBlt(winDc, 0, 0, w, h, memDc, 0, 0, SRCCOPY);
			Sleep(16);
		}
		SelectObject(memDc, oldBmp);
		DeleteObject(subFont);
		DeleteObject(titleFont);
		DeleteObject(barBrush);
		DeleteObject(trackBrush);
		DeleteObject(bgBrush);
		DeleteObject(bmp);
		DeleteDC(memDc);
		ReleaseDC(hwnd, winDc);
		DestroyWindow(hwnd);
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

		MONITORINFO mi { sizeof(mi) };
		GetMonitorInfoW(MonitorFromPoint({}, MONITOR_DEFAULTTOPRIMARY), &mi);
		const RECT& r = mi.rcMonitor;
		if (gdiMode.load(std::memory_order_acquire))
			return runGdi(r);
		Surface popup {}, child {};
		if (!initDevice() || !popup.create(nullptr, r.right - r.left, r.bottom - r.top, r.left, r.top))
		{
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

			const HWND parent = gameWindow;
			RECT rc {};
			if (parent)
				GetClientRect(parent, &rc);
			if (parent && !child.hwnd && !childFailed && rc.right > 0 && rc.bottom > 0)
			{
				childFailed = !child.create(parent, rc.right, rc.bottom);
				log("loadwindow: %s child of the game window, %dx%d", childFailed ? "failed to create" : "moved into a", int(rc.right), int(rc.bottom));
			}
			else if (child.hwnd && rc.right > 0 && rc.bottom > 0 && (rc.right != child.w || rc.bottom != child.h))
				child.resize(rc.right, rc.bottom);
			Surface& s = child.hwnd ? child : popup;

			LARGE_INTEGER t;
			QueryPerformanceCounter(&t);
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
				ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
			}
			last = t;
			s.chain->Present(1, 0);
			QueryPerformanceCounter(&t);
			if (t.QuadPart < due)
				Sleep(DWORD((due - t.QuadPart) * 1000 / freq.QuadPart));
			due = std::max(due + interval, t.QuadPart);
			// Shown once its first frame is in the swap chain, so no window ever flashes empty.
			if (!s.shown)
			{
				s.shown = true;
				ShowWindow(s.hwnd, SW_SHOWNOACTIVATE);
				if (&s == &child)
					popup.release();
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
		factory->Release(), context->Release(), device->Release();
		QueryPerformanceCounter(&end);
		const double secs = double(end.QuadPart - start.QuadPart) / double(freq.QuadPart);
		log("loadwindow: closed after %d frames in %.1f s (%.0f fps)", frames, secs, frames / secs);
		return 0;
	}
}

void open()
{
	gdiMode.store(render::isDx12CommandLine(std::wstring_view(GetCommandLineW())), std::memory_order_release);
	if (HANDLE thread = CreateThread(nullptr, 0, run, nullptr, 0, nullptr))
		CloseHandle(thread);
}

void follow(HWND window)
{
	if (gdiMode.load(std::memory_order_acquire))
		closing = true;
	else
		gameWindow = window;
}

void close()
{
	closing = true;
}

bool owns(IDXGISwapChain* swapChain)
{
	return swapChain && swapChain == ownSwapChain.load();
}
}
