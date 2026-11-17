#include "render.hpp"

#include "chat.hpp"
#include "input.hpp"
#include "spawnscreen.hpp"
#include "log.hpp"

#include <d3d11.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>
#include <safetyhook.hpp>

namespace sampde::render
{
namespace
{
	SafetyHookInline presentHook, resizeHook;
	ID3D11Device* device;
	ID3D11DeviceContext* context;
	ID3D11RenderTargetView* target;
	HWND window;
	WNDPROC gameWndProc;

	LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
	{
		bool handled;
		{
			std::lock_guard lock(uiMutex);
			handled = chat::handleMessage(hwnd, msg, wParam, lParam) || spawnscreen::handleMessage(msg, wParam, lParam);
		}
		// Cursor state belongs to the window thread; the chat can also close from the render thread.
		input::release(hwnd, chat::inputOpen() || spawnscreen::active());
		return handled ? 0 : CallWindowProcW(gameWndProc, hwnd, msg, wParam, lParam);
	}

	bool setup(IDXGISwapChain* swapChain)
	{
		if (FAILED(swapChain->GetDevice(IID_PPV_ARGS(&device))))
			return false;
		device->GetImmediateContext(&context);
		DXGI_SWAP_CHAIN_DESC desc;
		swapChain->GetDesc(&desc);
		window = desc.OutputWindow;

		ImGui::CreateContext();
		ImGui::GetIO().IniFilename = nullptr;
		ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
		ImGui_ImplWin32_Init(window);
		ImGui_ImplDX11_Init(device, context);
		RECT rc;
		GetClientRect(window, &rc);
		chat::loadFont(float(rc.bottom - rc.top));
		gameWndProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(wndProc)));
		log("render: D3D11 swap chain hooked, window %p", window);
		return true;
	}

	HRESULT STDMETHODCALLTYPE present(IDXGISwapChain* swapChain, UINT syncInterval, UINT flags)
	{
		if (device || setup(swapChain))
		{
			if (!target)
			{
				ID3D11Texture2D* backBuffer;
				if (SUCCEEDED(swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer))))
				{
					device->CreateRenderTargetView(backBuffer, nullptr, &target);
					backBuffer->Release();
				}
			}
			std::lock_guard lock(uiMutex);
			ImGui_ImplDX11_NewFrame();
			ImGui_ImplWin32_NewFrame();
			ImGui::NewFrame();
			spawnscreen::draw();
			chat::draw();
			ImGui::Render();
			context->OMSetRenderTargets(1, &target, nullptr);
			ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
		}
		return presentHook.stdcall<HRESULT>(swapChain, syncInterval, flags);
	}

	HRESULT STDMETHODCALLTYPE resizeBuffers(IDXGISwapChain* swapChain, UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags)
	{
		if (target)
			target->Release(), target = nullptr;
		return resizeHook.stdcall<HRESULT>(swapChain, count, width, height, format, flags);
	}
}

bool init()
{
	// A throwaway swap chain gives the IDXGISwapChain vtable shared with the game's.
	WNDCLASSEXW wc { sizeof(wc), 0, DefWindowProcW, 0, 0, GetModuleHandleW(nullptr), nullptr, nullptr, nullptr, nullptr, L"sampde_dummy" };
	RegisterClassExW(&wc);
	HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
	DXGI_SWAP_CHAIN_DESC desc {};
	desc.BufferCount = 1;
	desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	desc.OutputWindow = hwnd;
	desc.SampleDesc.Count = 1;
	desc.Windowed = TRUE;
	IDXGISwapChain* swapChain = nullptr;
	ID3D11Device* dummyDevice = nullptr;
	const HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &desc, &swapChain,
		&dummyDevice, nullptr, nullptr);
	if (SUCCEEDED(hr))
	{
		void** vtbl = *reinterpret_cast<void***>(swapChain);
		presentHook = safetyhook::create_inline(vtbl[8], present);
		resizeHook = safetyhook::create_inline(vtbl[13], resizeBuffers);
		swapChain->Release();
		dummyDevice->Release();
	}
	DestroyWindow(hwnd);
	UnregisterClassW(wc.lpszClassName, wc.hInstance);
	log("render: hook %s (hr %08lX)", presentHook ? "ok" : "failed", hr);
	return bool(presentHook);
}
}
