#include "loadwindow.hpp"

#include "loadscreen.hpp"
#include "log.hpp"
#include "render.hpp"

#include <d3d11.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>

#include <algorithm>
#include <atomic>

namespace sampde::loadwindow
{
namespace
{
	std::atomic<bool> closing;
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
		IDXGIDevice* dxgi = nullptr;
		IDXGIAdapter* adapter = nullptr;
		const bool ok = SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context))
			&& SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) && SUCCEEDED(dxgi->GetAdapter(&adapter))
			&& SUCCEEDED(adapter->GetParent(IID_PPV_ARGS(&factory)));
		if (adapter)
			adapter->Release();
		if (dxgi)
			dxgi->Release();
		return ok;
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
	if (HANDLE thread = CreateThread(nullptr, 0, run, nullptr, 0, nullptr))
		CloseHandle(thread);
}

void follow(HWND window)
{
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
