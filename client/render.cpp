#include "render.hpp"

#include "chat.hpp"
#include "deathwindow.hpp"
#include "dialog.hpp"
#include "gametext.hpp"
#include "labels.hpp"
#include "scoreboard.hpp"
#include "input.hpp"
#include "spawnscreen.hpp"
#include "log.hpp"

#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_dx12.h>
#include <imgui_impl_win32.h>
#include <safetyhook.hpp>

#include <atomic>
#include <vector>

namespace sampde::render
{
namespace
{
	SafetyHookInline presentHook, resizeHook, resize1Hook, executeHook;
	HWND window;
	WNDPROC gameWndProc;
	enum class Api { None, D3D11, D3D12, Failed } api;
	std::atomic<int> maxFps;
	LARGE_INTEGER qpcFreq, nextFrame;

	void paceFrame()
	{
		const int fps = maxFps;
		if (fps <= 0)
			return;
		if (!qpcFreq.QuadPart)
			QueryPerformanceFrequency(&qpcFreq);
		const LONGLONG interval = qpcFreq.QuadPart / fps;
		LARGE_INTEGER now;
		QueryPerformanceCounter(&now);
		if (nextFrame.QuadPart == 0 || now.QuadPart - nextFrame.QuadPart > interval * 4)
		{
			nextFrame.QuadPart = now.QuadPart + interval;
			return;
		}
		while (now.QuadPart < nextFrame.QuadPart)
		{
			const LONGLONG remMs = (nextFrame.QuadPart - now.QuadPart) * 1000 / qpcFreq.QuadPart;
			if (remMs > 2)
				Sleep(DWORD(remMs - 1));
			else
				YieldProcessor();
			QueryPerformanceCounter(&now);
		}
		nextFrame.QuadPart += interval;
	}

	ID3D11DeviceContext* context;
	ID3D11RenderTargetView* target;

	struct Frame
	{
		ID3D12CommandAllocator* allocator;
		ID3D12Resource* buffer;
		D3D12_CPU_DESCRIPTOR_HANDLE rtv;
		UINT64 fence;
	};
	constexpr UINT SrvCount = 64;
	std::atomic<ID3D12CommandQueue*> queue;
	ID3D12Device* device12;
	ID3D12DescriptorHeap *rtvHeap, *srvHeap;
	ID3D12GraphicsCommandList* list;
	ID3D12Fence* fence;
	HANDLE fenceEvent;
	UINT64 fenceValue;
	std::vector<Frame> frames;
	std::vector<UINT> freeSrvs;

	LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
	{
		bool handled;
		{
			std::lock_guard lock(uiMutex);
			handled = dialog::handleMessage(hwnd, msg, wParam, lParam) || chat::handleMessage(hwnd, msg, wParam, lParam)
				|| scoreboard::handleMessage(hwnd, msg, wParam, lParam) || spawnscreen::handleMessage(msg, wParam, lParam);
		}
		// Cursor state belongs to the window thread; the chat can also close from the render thread.
		input::release(hwnd, chat::inputOpen() || spawnscreen::active() || dialog::active() || scoreboard::active());
		return handled ? 0 : CallWindowProcW(gameWndProc, hwnd, msg, wParam, lParam);
	}

	void srvAlloc(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE* cpu, D3D12_GPU_DESCRIPTOR_HANDLE* gpu)
	{
		const UINT index = freeSrvs.back(), size = device12->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
		freeSrvs.pop_back();
		*cpu = srvHeap->GetCPUDescriptorHandleForHeapStart();
		*gpu = srvHeap->GetGPUDescriptorHandleForHeapStart();
		cpu->ptr += SIZE_T(index) * size;
		gpu->ptr += UINT64(index) * size;
	}

	void srvFree(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE)
	{
		const UINT size = device12->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
		freeSrvs.push_back(UINT((cpu.ptr - srvHeap->GetCPUDescriptorHandleForHeapStart().ptr) / size));
	}

	bool setup11(IDXGISwapChain* swapChain)
	{
		ID3D11Device* device;
		if (FAILED(swapChain->GetDevice(IID_PPV_ARGS(&device))))
			return false;
		device->GetImmediateContext(&context);
		ImGui_ImplDX11_Init(device, context);
		device->Release();
		api = Api::D3D11;
		return true;
	}

	bool setup12(IDXGISwapChain* swapChain)
	{
		DXGI_SWAP_CHAIN_DESC desc;
		swapChain->GetDesc(&desc);
		if (!queue)
			return false;
		// Past this point a failure is permanent: do not retry (and leak) every frame.
		api = Api::Failed;
		if (FAILED(queue.load()->GetDevice(IID_PPV_ARGS(&device12))))
			return false;
		frames.resize(desc.BufferCount);
		D3D12_DESCRIPTOR_HEAP_DESC rtvDesc { D3D12_DESCRIPTOR_HEAP_TYPE_RTV, desc.BufferCount };
		D3D12_DESCRIPTOR_HEAP_DESC srvDesc { D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, SrvCount, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE };
		if (FAILED(device12->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&rtvHeap))) || FAILED(device12->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&srvHeap)))
			|| FAILED(device12->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))))
			return false;
		const UINT rtvSize = device12->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
		for (UINT i = 0; i < desc.BufferCount; ++i)
		{
			if (FAILED(device12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&frames[i].allocator))))
				return false;
			frames[i].rtv = rtvHeap->GetCPUDescriptorHandleForHeapStart();
			frames[i].rtv.ptr += SIZE_T(i) * rtvSize;
		}
		if (FAILED(device12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, frames[0].allocator, nullptr, IID_PPV_ARGS(&list))))
			return false;
		list->Close();
		fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		for (UINT i = SrvCount; i--;)
			freeSrvs.push_back(i);
		ImGui_ImplDX12_InitInfo info;
		info.Device = device12;
		info.CommandQueue = queue;
		info.NumFramesInFlight = int(desc.BufferCount);
		info.RTVFormat = desc.BufferDesc.Format;
		info.SrvDescriptorHeap = srvHeap;
		info.SrvDescriptorAllocFn = srvAlloc;
		info.SrvDescriptorFreeFn = srvFree;
		ImGui_ImplDX12_Init(&info);
		api = Api::D3D12;
		return true;
	}

	bool setup(IDXGISwapChain* swapChain)
	{
		DXGI_SWAP_CHAIN_DESC desc;
		swapChain->GetDesc(&desc);
		ImGui::CreateContext();
		ImGui::GetIO().IniFilename = nullptr;
		ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
		if (!setup11(swapChain) && !setup12(swapChain))
		{
			ImGui::DestroyContext();
			return false;
		}
		window = desc.OutputWindow;
		ImGui_ImplWin32_Init(window);
		RECT rc;
		GetClientRect(window, &rc);
		const float screenHeight = float(rc.bottom - rc.top);
		chat::loadFont(screenHeight);
		gametext::loadFonts(screenHeight);
		gameWndProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(wndProc)));
		log("render: %s swap chain hooked, window %p", api == Api::D3D11 ? "D3D11" : "D3D12", window);
		return true;
	}

	void buildFrame()
	{
		ImGui_ImplWin32_NewFrame();
		ImGui::NewFrame();
		spawnscreen::draw();
		chat::draw();
		labels::draw();
		deathwindow::draw();
		gametext::draw();
		scoreboard::draw();
		dialog::draw();
		ImGui::Render();
	}

	void present11(IDXGISwapChain* swapChain)
	{
		if (!target)
		{
			ID3D11Texture2D* backBuffer;
			ID3D11Device* device;
			if (FAILED(swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer))))
				return;
			backBuffer->GetDevice(&device);
			device->CreateRenderTargetView(backBuffer, nullptr, &target);
			device->Release();
			backBuffer->Release();
		}
		ImGui_ImplDX11_NewFrame();
		buildFrame();
		context->OMSetRenderTargets(1, &target, nullptr);
		ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
	}

	void present12(IDXGISwapChain* swapChain)
	{
		IDXGISwapChain3* swapChain3;
		if (FAILED(swapChain->QueryInterface(IID_PPV_ARGS(&swapChain3))))
			return;
		const UINT index = swapChain3->GetCurrentBackBufferIndex();
		swapChain3->Release();
		if (index >= frames.size())
			return;
		Frame& frame = frames[index];
		if (!frame.buffer)
		{
			if (FAILED(swapChain->GetBuffer(index, IID_PPV_ARGS(&frame.buffer))))
				return;
			device12->CreateRenderTargetView(frame.buffer, nullptr, frame.rtv);
		}
		if (fence->GetCompletedValue() < frame.fence)
		{
			fence->SetEventOnCompletion(frame.fence, fenceEvent);
			WaitForSingleObject(fenceEvent, INFINITE);
		}
		ImGui_ImplDX12_NewFrame();
		buildFrame();
		frame.allocator->Reset();
		list->Reset(frame.allocator, nullptr);
		D3D12_RESOURCE_BARRIER barrier {};
		barrier.Transition = { frame.buffer, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET };
		list->ResourceBarrier(1, &barrier);
		list->OMSetRenderTargets(1, &frame.rtv, FALSE, nullptr);
		list->SetDescriptorHeaps(1, &srvHeap);
		ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), list);
		std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
		list->ResourceBarrier(1, &barrier);
		list->Close();
		ID3D12CommandList* lists[] = { list };
		executeHook.stdcall<void>(queue.load(), 1u, lists);
		queue.load()->Signal(fence, frame.fence = ++fenceValue);
	}

	HRESULT STDMETHODCALLTYPE present(IDXGISwapChain* swapChain, UINT syncInterval, UINT flags)
	{
		if (!(flags & DXGI_PRESENT_TEST) && (api != Api::None || setup(swapChain)))
		{
			std::lock_guard lock(uiMutex);
			if (api == Api::D3D11)
				present11(swapChain);
			else if (api == Api::D3D12)
				present12(swapChain);
		}
		const HRESULT hr = presentHook.stdcall<HRESULT>(swapChain, syncInterval, flags);
		if (!(flags & DXGI_PRESENT_TEST))
			paceFrame();
		return hr;
	}

	// The swap chain's buffers must have no outstanding references across a resize.
	void releaseBuffers()
	{
		std::lock_guard lock(uiMutex);
		if (target)
			target->Release(), target = nullptr;
		if (api != Api::D3D12)
			return;
		if (fence->GetCompletedValue() < fenceValue)
		{
			fence->SetEventOnCompletion(fenceValue, fenceEvent);
			WaitForSingleObject(fenceEvent, INFINITE);
		}
		for (Frame& frame : frames)
			if (frame.buffer)
				frame.buffer->Release(), frame.buffer = nullptr;
	}

	HRESULT STDMETHODCALLTYPE resizeBuffers(IDXGISwapChain* swapChain, UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags)
	{
		releaseBuffers();
		return resizeHook.stdcall<HRESULT>(swapChain, count, width, height, format, flags);
	}

	HRESULT STDMETHODCALLTYPE resizeBuffers1(IDXGISwapChain* swapChain, UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags,
		const UINT* nodeMasks, IUnknown* const* queues)
	{
		releaseBuffers();
		return resize1Hook.stdcall<HRESULT>(swapChain, count, width, height, format, flags, nodeMasks, queues);
	}

	void STDMETHODCALLTYPE executeCommandLists(ID3D12CommandQueue* commandQueue, UINT count, ID3D12CommandList* const* lists)
	{
		if (!queue && commandQueue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT)
			queue = commandQueue;
		executeHook.stdcall<void>(commandQueue, count, lists);
	}

	// ID3D12CommandQueue::ExecuteCommandLists, from a throwaway queue; only when the game loaded D3D12.
	void hookQueue()
	{
		HMODULE d3d12 = GetModuleHandleW(L"d3d12.dll");
		auto create = d3d12 ? reinterpret_cast<PFN_D3D12_CREATE_DEVICE>(GetProcAddress(d3d12, "D3D12CreateDevice")) : nullptr;
		ID3D12Device* device;
		if (!create || FAILED(create(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))))
			return;
		D3D12_COMMAND_QUEUE_DESC desc { D3D12_COMMAND_LIST_TYPE_DIRECT };
		ID3D12CommandQueue* dummy;
		if (SUCCEEDED(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&dummy))))
		{
			executeHook = safetyhook::create_inline((*reinterpret_cast<void***>(dummy))[10], executeCommandLists);
			dummy->Release();
		}
		device->Release();
	}
}

bool init()
{
	// A throwaway swap chain gives the IDXGISwapChain vtable shared with the game's (D3D11 or D3D12).
	WNDCLASSEXW wc { sizeof(wc), 0, DefWindowProcW, 0, 0, GetModuleHandleW(nullptr), nullptr, nullptr, nullptr, nullptr, L"sampde_dummy" };
	RegisterClassExW(&wc);
	HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
	DXGI_SWAP_CHAIN_DESC desc {};
	desc.BufferCount = 2;
	desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	desc.OutputWindow = hwnd;
	desc.SampleDesc.Count = 1;
	desc.Windowed = TRUE;
	desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
	IDXGISwapChain* swapChain = nullptr;
	ID3D11Device* dummyDevice = nullptr;
	const HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &desc, &swapChain,
		&dummyDevice, nullptr, nullptr);
	if (SUCCEEDED(hr))
	{
		void** vtbl = *reinterpret_cast<void***>(swapChain);
		presentHook = safetyhook::create_inline(vtbl[8], present);
		resizeHook = safetyhook::create_inline(vtbl[13], resizeBuffers);
		resize1Hook = safetyhook::create_inline(vtbl[39], resizeBuffers1);
		swapChain->Release();
		dummyDevice->Release();
	}
	DestroyWindow(hwnd);
	UnregisterClassW(wc.lpszClassName, wc.hInstance);
	hookQueue();
	log("render: hook %s (hr %08lX), D3D12 queue hook %s", presentHook ? "ok" : "failed", hr, executeHook ? "ok" : "absent");
	return bool(presentHook);
}

void setFpsLimit(int fps)
{
	maxFps = fps;
	nextFrame.QuadPart = 0;
}
}
