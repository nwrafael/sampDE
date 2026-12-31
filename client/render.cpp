#include "render.hpp"

#include "audiostream.hpp"
#include "chat.hpp"
#include "deathwindow.hpp"
#include "dialog.hpp"
#include "game.hpp"
#include "labels.hpp"
#include "loadscreen.hpp"
#include "loadwindow.hpp"
#include "map_cache.hpp"
#include "materials.hpp"
#include "menu.hpp"
#include "minimap_overlay.hpp"
#include "netstats.hpp"
#include "objectselect.hpp"
#include "render_mode.hpp"
#include "scoreboard.hpp"
#include "input.hpp"
#include "spawnscreen.hpp"
#include "textdraw.hpp"
#include "world_map.hpp"
#include "log.hpp"

#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_dx12.h>
#include <imgui_impl_win32.h>
#include <safetyhook.hpp>
#include <wincodec.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <string_view>
#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace sampde::render
{
namespace
{
	SafetyHookInline presentHook, resizeHook, resize1Hook, executeHook;
	std::mutex swapChainMutex; // serializes Present and ResizeBuffers without blocking uiMutex
	IDXGISwapChain* mainSwapChain = nullptr;
	HWND window;
	float lastFontHeight = 0.0f;
	bool pendingFontReload = false;
	UINT targetW = 0, targetH = 0;
	std::atomic<WNDPROC> gameWndProc;
	enum class Api { None, D3D11, D3D12, Failed } api;
	std::atomic<int> maxFps;
	std::atomic<bool> screenshotRequested;
	std::atomic<bool> f5Held;
	std::atomic<bool> f10Held;
	std::atomic<bool> loadingCover;
	std::atomic<bool> connecting;
	bool firstPresentLogged;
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
	std::atomic<bool> captureQueue12 { true };
	std::atomic<bool> dx12LoadWindowClosed { false };
	std::atomic<ID3D12CommandQueue*> queue;
	std::atomic<ID3D12Device*> targetDevice12;
	ID3D12CommandQueue* queue12;
	ID3D12Device* device12;
	DXGI_FORMAT rtvFormat12;
	UINT imguiFrames12;
	bool resized12;
	ID3D12DescriptorHeap *rtvHeap, *srvHeap;
	ID3D12GraphicsCommandList* list;
	ID3D12Fence* fence;
	HANDLE fenceEvent;
	UINT64 fenceValue;
	std::vector<Frame> frames;
	std::vector<UINT> freeSrvs;
	UINT mutedMouseButtons; // pressed while an overlay owned the mouse: releases must not reach the game

	void hookQueue();

	bool isFocusLoss(UINT msg, WPARAM wParam)
	{
		return (msg == WM_ACTIVATEAPP && !wParam) || (msg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE) || msg == WM_KILLFOCUS;
	}

	void syncHeldFocus()
	{
		input::holdFocus((loadingCover || connecting) ? window : nullptr);
	}

	UINT mouseButtonBit(UINT msg, WPARAM wParam)
	{
		switch (msg)
		{
		case WM_LBUTTONDOWN:
		case WM_LBUTTONUP:
		case WM_LBUTTONDBLCLK:
			return 1;
		case WM_RBUTTONDOWN:
		case WM_RBUTTONUP:
		case WM_RBUTTONDBLCLK:
			return 2;
		case WM_MBUTTONDOWN:
		case WM_MBUTTONUP:
		case WM_MBUTTONDBLCLK:
			return 4;
		case WM_XBUTTONDOWN:
		case WM_XBUTTONUP:
		case WM_XBUTTONDBLCLK:
			return HIWORD(wParam) == XBUTTON1 ? 8 : 16;
		}
		return 0;
	}

	bool mouseButtonUp(UINT msg)
	{
		return msg == WM_LBUTTONUP || msg == WM_RBUTTONUP || msg == WM_MBUTTONUP || msg == WM_XBUTTONUP;
	}

	LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
	{
		if (msg == WM_DESTROY)
		{
			audiostream::shutdown();
			materials::shutdown();
			chat::shutdown();
			map_cache::flushAndShutdown();
			minimap_overlay::shutdown();
			world_map::shutdown();
		}
		if (msg == WM_KEYDOWN && wParam == VK_F8)
		{
			if (!(lParam & (1 << 30)))
				screenshotRequested = true;
			return 0;
		}
		const bool focusLoss = isFocusLoss(msg, wParam);
		if (loadingCover)
		{
			// Losing the focus pauses the game, with its menu hidden under the loading screen and the boot stalled.
			if (focusLoss)
				return DefWindowProcW(hwnd, msg, wParam, lParam);
			return CallWindowProcW(gameWndProc.load(std::memory_order_acquire), hwnd, msg, wParam, lParam);
		}
		bool handled = false, uiMouse = false, paused = false, passDefault = false;
		{
			std::lock_guard lock(uiMutex);
			if (focusLoss)
			{
				mutedMouseButtons = 0;
				f5Held.store(false, std::memory_order_release);
				f10Held.store(false, std::memory_order_release);
				scoreboard::close();
				if (ImGui::GetCurrentContext())
					ImGui::GetIO().ClearInputKeys();
				if (connecting)
					passDefault = true;
			}
			if (!passDefault)
			{
				// Paused: the game's menu owns input; the chat still watches Esc around the pause.
				paused = chat::paused();
				if (paused)
				{
					f5Held.store(false, std::memory_order_release);
					f10Held.store(false, std::memory_order_release);
					if (scoreboard::active())
						scoreboard::close();
					handled = chat::handleMessage(hwnd, msg, wParam, lParam);
				}
				else
				{
					// Global SA-MP F-key shortcuts (F1, F5, F7, F9, F10; F6 is in chat, F8 above, F4 in session).
					const bool keyDown = (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN);
					const bool keyUp = (msg == WM_KEYUP || msg == WM_SYSKEYUP);
					const bool firstPress = keyDown && !(lParam & (1 << 30));
					if (wParam == VK_F10 && (keyDown || keyUp))
					{
						if (keyUp)
						{
							f10Held.store(false, std::memory_order_release);
							handled = true;
						}
						else if (!chat::inputOpen() && !dialog::active())
						{
							f10Held.store(true, std::memory_order_release);
							handled = true;
						}
					}
					else if (wParam == VK_F5 && (keyDown || keyUp))
					{
						if (keyUp)
						{
							f5Held.store(false, std::memory_order_release);
							handled = true;
						}
						else if (!chat::inputOpen() && !dialog::active() && !scoreboard::active())
						{
							f5Held.store(true, std::memory_order_release);
							handled = true;
						}
					}
					else if (wParam == VK_F1 && (keyDown || keyUp) && !chat::inputOpen() && !scoreboard::active() && !menu::active())
					{
						if (firstPress)
							dialog::toggleHelp();
						handled = true;
					}
					else if (wParam == VK_F7 && (keyDown || keyUp) && !chat::inputOpen() && !dialog::active())
					{
						if (firstPress)
							chat::cycleMode();
						handled = true;
					}
					else if (wParam == VK_F9 && (keyDown || keyUp) && !chat::inputOpen() && !dialog::active())
					{
						if (firstPress)
							deathwindow::toggleEnabled();
						handled = true;
					}
					if (!handled)
						handled = dialog::handleMessage(hwnd, msg, wParam, lParam) || chat::handleMessage(hwnd, msg, wParam, lParam)
							|| scoreboard::handleMessage(hwnd, msg, wParam, lParam) || spawnscreen::handleMessage(msg, wParam, lParam)
							|| menu::handleMessage(hwnd, msg, wParam, lParam) || textdraw::handleMessage(hwnd, msg, wParam, lParam)
							|| objectselect::handleMessage(hwnd, msg, wParam, lParam);
					if (keyUp)
					{
						const bool extended = (lParam & (1 << 24)) != 0;
						int vk = int(wParam);
						if (vk == VK_MENU)
							vk = extended ? VK_RMENU : VK_LMENU;
						else if (vk == VK_CONTROL)
							vk = extended ? VK_RCONTROL : VK_LCONTROL;
						input::noteGameplayKeyUp(vk);
					}
					else if (!handled && firstPress && !chat::inputOpen() && !dialog::active() && !menu::active())
					{
						const bool extended = (lParam & (1 << 24)) != 0;
						int vk = int(wParam);
						if (vk == VK_MENU)
							vk = extended ? VK_RMENU : VK_LMENU;
						else if (vk == VK_CONTROL)
							vk = extended ? VK_RCONTROL : VK_LCONTROL;
						input::noteGameplayKeyDown(vk);
					}
					if (chat::inputOpen() || dialog::active() || menu::active())
						input::clearGameplayKeys();
				}
				// Mouse button releases must match who received the press: buttons held before an overlay opened still
				// reach the game on release; buttons pressed in an overlay stay muted even if the click closed it.
				if (const UINT bit = mouseButtonBit(msg, wParam))
				{
					if (mouseButtonUp(msg))
					{
						if (mutedMouseButtons & bit)
						{
							mutedMouseButtons &= ~bit;
							if (!handled && ImGui::GetCurrentContext())
								ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam);
							handled = true;
						}
						else
							handled = false;
					}
					else if (handled)
						mutedMouseButtons |= bit;
					else
						mutedMouseButtons &= ~bit;
				}
				// Cursor state belongs to the window thread; the chat can also close from the render thread.
				uiMouse = !chat::paused()
					&& (chat::inputOpen() || spawnscreen::active() || dialog::active() || scoreboard::active() || textdraw::selecting() || objectselect::cursor());
			}
		}
		if (focusLoss)
		{
			input::clearGameplayKeys();
			input::release(false);
			if (passDefault)
				return DefWindowProcW(hwnd, msg, wParam, lParam);
		}
		else if (passDefault)
		{
			return DefWindowProcW(hwnd, msg, wParam, lParam);
		}
		else
		{
			input::release(uiMouse);
		}
		// The arrow only while SA-MP's UI wants the mouse (DefWindowProc would apply the game's null class cursor past
		// the SetCursor hook); hidden otherwise, as the game shows it until it captures the mouse. The pause menu has its own.
		if (!paused && msg == WM_SETCURSOR && LOWORD(lParam) == HTCLIENT)
			return SetCursor(uiMouse ? LoadCursor(nullptr, IDC_ARROW) : nullptr), TRUE;
		input::freezeCamera(menu::active() && !uiMouse);
		input::muteKeyboard(!paused && (chat::inputOpen() || dialog::active()));
		return handled ? 0 : CallWindowProcW(gameWndProc.load(std::memory_order_acquire), hwnd, msg, wParam, lParam);
	}

	void srvAlloc(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE* cpu, D3D12_GPU_DESCRIPTOR_HANDLE* gpu)
	{
		if (freeSrvs.empty() || !device12 || !srvHeap)
		{
			cpu->ptr = 0;
			gpu->ptr = 0;
			return;
		}
		const UINT index = freeSrvs.back(), size = device12->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
		freeSrvs.pop_back();
		*cpu = srvHeap->GetCPUDescriptorHandleForHeapStart();
		*gpu = srvHeap->GetGPUDescriptorHandleForHeapStart();
		cpu->ptr += SIZE_T(index) * size;
		gpu->ptr += UINT64(index) * size;
	}

	void srvFree(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE)
	{
		if (!device12 || !srvHeap || !cpu.ptr)
			return;
		const UINT size = device12->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
		freeSrvs.push_back(UINT((cpu.ptr - srvHeap->GetCPUDescriptorHandleForHeapStart().ptr) / size));
	}

	bool waitForFence12(UINT64 value)
	{
		if (!fence || !fenceEvent)
			return false;
		const UINT64 completed = fence->GetCompletedValue();
		if (completed == UINT64_MAX)
			return false; // device removed
		if (completed < value)
		{
			if (FAILED(fence->SetEventOnCompletion(value, fenceEvent)))
				return false;
			WaitForSingleObject(fenceEvent, INFINITE);
		}
		return true;
	}

	void waitForGpu12()
	{
		if (!queue12 || !fence || !fenceEvent || fence->GetCompletedValue() == UINT64_MAX)
			return;
		const UINT64 waitVal = ++fenceValue;
		if (SUCCEEDED(queue12->Signal(fence, waitVal)))
			waitForFence12(waitVal);
	}

	void releaseFrameResources12()
	{
		for (Frame& frame : frames)
		{
			if (frame.buffer)
				frame.buffer->Release(), frame.buffer = nullptr;
			if (frame.allocator)
				frame.allocator->Release(), frame.allocator = nullptr;
		}
		frames.clear();
		if (rtvHeap)
			rtvHeap->Release(), rtvHeap = nullptr;
	}

	bool createFrameResources12(UINT bufferCount)
	{
		if (bufferCount == 0 || !device12)
			return false;
		releaseFrameResources12();
		D3D12_DESCRIPTOR_HEAP_DESC rtvDesc { D3D12_DESCRIPTOR_HEAP_TYPE_RTV, bufferCount };
		if (FAILED(device12->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&rtvHeap))))
		{
			releaseFrameResources12();
			return false;
		}
		frames.resize(bufferCount);
		const UINT rtvSize = device12->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
		for (UINT i = 0; i < bufferCount; ++i)
		{
			if (FAILED(device12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&frames[i].allocator))))
			{
				releaseFrameResources12();
				return false;
			}
			frames[i].rtv = rtvHeap->GetCPUDescriptorHandleForHeapStart();
			frames[i].rtv.ptr += SIZE_T(i) * rtvSize;
		}
		return true;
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
		ID3D12Device* swapDevice = nullptr;
		if (FAILED(swapChain->GetDevice(IID_PPV_ARGS(&swapDevice))))
			return false;
		targetDevice12.store(swapDevice, std::memory_order_release);
		if (!executeHook)
		{
			hookQueue();
			swapDevice->Release();
			return false;
		}
		ID3D12CommandQueue* candidate = queue.exchange(nullptr, std::memory_order_acq_rel);
		if (!candidate)
		{
			swapDevice->Release();
			return false;
		}
		ID3D12Device* qDevice = nullptr;
		const bool validQueue = candidate->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT
			&& SUCCEEDED(candidate->GetDevice(IID_PPV_ARGS(&qDevice))) && qDevice == swapDevice;
		if (qDevice)
			qDevice->Release();
		if (!validQueue)
		{
			// Captured a queue from a different device or non-DIRECT type: discard and wait for the game's DIRECT queue.
			candidate->Release();
			swapDevice->Release();
			return false;
		}
		DXGI_SWAP_CHAIN_DESC desc {};
		if (FAILED(swapChain->GetDesc(&desc)) || desc.BufferCount == 0)
		{
			candidate->Release();
			swapDevice->Release();
			return false;
		}
		// Past this point a failure is permanent: stop capturing and clean up on any error.
		captureQueue12.store(false, std::memory_order_release);
		targetDevice12.store(nullptr, std::memory_order_release);
		if (ID3D12CommandQueue* extra = queue.exchange(nullptr, std::memory_order_acq_rel))
			extra->Release();
		api = Api::Failed;
		device12 = swapDevice;
		queue12 = candidate; // owns the single ref acquired in executeCommandLists()
		rtvFormat12 = desc.BufferDesc.Format;
		imguiFrames12 = desc.BufferCount;
		resized12 = false;
		auto fail = [&]() {
			if (fenceEvent)
				CloseHandle(fenceEvent), fenceEvent = nullptr;
			if (list)
				list->Release(), list = nullptr;
			releaseFrameResources12();
			if (fence)
				fence->Release(), fence = nullptr;
			if (srvHeap)
				srvHeap->Release(), srvHeap = nullptr;
			if (queue12)
				queue12->Release(), queue12 = nullptr;
			if (device12)
				device12->Release(), device12 = nullptr;
			return false;
		};
		D3D12_DESCRIPTOR_HEAP_DESC srvDesc { D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, SrvCount, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE };
		if (FAILED(device12->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&srvHeap)))
			|| FAILED(device12->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))
			|| !createFrameResources12(desc.BufferCount))
			return fail();
		if (FAILED(device12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, frames[0].allocator, nullptr, IID_PPV_ARGS(&list))))
			return fail();
		list->Close();
		fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		if (!fenceEvent)
			return fail();
		freeSrvs.clear();
		for (UINT i = SrvCount; i--;)
			freeSrvs.push_back(i);
		ImGui_ImplDX12_InitInfo info;
		info.Device = device12;
		info.CommandQueue = queue12;
		info.NumFramesInFlight = int(desc.BufferCount);
		info.RTVFormat = rtvFormat12;
		info.SrvDescriptorHeap = srvHeap;
		info.SrvDescriptorAllocFn = srvAlloc;
		info.SrvDescriptorFreeFn = srvFree;
		if (!ImGui_ImplDX12_Init(&info))
			return fail();
		api = Api::D3D12;
		return true;
	}

	bool setup(IDXGISwapChain* swapChain, HWND& outWindow)
	{
		DXGI_SWAP_CHAIN_DESC desc;
		swapChain->GetDesc(&desc);
		RECT rc {};
		GetClientRect(desc.OutputWindow, &rc);
		const float screenHeight = rc.bottom > rc.top ? float(rc.bottom - rc.top) : 720.0f;
		{
			std::lock_guard lock(uiMutex);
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
			chat::loadFont(screenHeight);
			loadscreen::init(screenHeight);
			lastFontHeight = screenHeight;
		}
		mainSwapChain = swapChain;
		outWindow = desc.OutputWindow;
		log("render: %s swap chain hooked, window %p", api == Api::D3D11 ? "D3D11" : "D3D12", window);
		return true;
	}

	void reloadFontsIfNeededLocked(UINT bbH, bool isDx12)
	{
		if (!pendingFontReload)
			return;
		pendingFontReload = false;
		RECT rc {};
		if (window)
			GetClientRect(window, &rc);
		const float targetHeight = (rc.bottom > rc.top) ? float(rc.bottom - rc.top) : float(bbH);
		if (targetHeight <= 0.0f || std::fabs(targetHeight - lastFontHeight) < 1.0f)
			return;
		if (isDx12)
			ImGui_ImplDX12_InvalidateDeviceObjects();
		else
			ImGui_ImplDX11_InvalidateDeviceObjects();
		ImGuiIO& io = ImGui::GetIO();
		io.Fonts->Clear();
		io.FontDefault = nullptr;
		chat::loadFont(targetHeight);
		loadscreen::init(targetHeight);
		lastFontHeight = targetHeight;
	}

	bool buildFrame(UINT bbW, UINT bbH)
	{
		ImGui_ImplWin32_NewFrame();
		ImGuiIO& io = ImGui::GetIO();
		if (io.DisplaySize.x > 0.0f && io.DisplaySize.y > 0.0f && bbW > 0 && bbH > 0)
			io.DisplayFramebufferScale = ImVec2(float(bbW) / io.DisplaySize.x, float(bbH) / io.DisplaySize.y);
		else
			io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
		ImGui::NewFrame();
		const bool covered = loadingCover;
		const bool paused = !covered && chat::paused();
		if (io.DisplaySize.x >= 1.0f && io.DisplaySize.y >= 1.0f)
		{
			if (!covered)
			{
				const bool hideAll = !paused && f10Held.load(std::memory_order_acquire);
				const bool showStats = !paused && !hideAll && f5Held.load(std::memory_order_acquire) && netstats::connected();
				const bool board = !paused && !hideAll && scoreboard::active();
				if (!hideAll)
				{
					if (showStats && !board)
					{
						netstats::draw();
					}
					else
					{
						if (!paused)
							spawnscreen::draw();
						if (!board)
							chat::draw();
						if (!paused)
						{
							if (!board)
								labels::draw();
							objectselect::draw();
							deathwindow::draw();
							scoreboard::draw();
							dialog::draw();
						}
					}
				}
			}
			loadscreen::draw(covered);
		}
		ImGui::Render();
		return paused;
	}

	bool nextScreenshotPath(std::filesystem::path& outPath, std::string& outName)
	{
		const auto base = chat::userDir();
		if (base.empty())
			return false;
		const auto dir = base / L"screens";
		std::error_code ec;
		std::filesystem::create_directories(dir, ec);
		if (ec)
			return false;
		for (int i = 0; i < 10000; ++i)
		{
			char name[32];
			std::snprintf(name, sizeof(name), "sa-mp-%03d.png", i);
			const auto candidate = dir / name;
			if (!std::filesystem::exists(candidate, ec) && !ec)
			{
				outPath = candidate;
				outName = name;
				return true;
			}
		}
		return false;
	}

	bool convertBgr24(UINT width, UINT height, DXGI_FORMAT format, const uint8_t* src, UINT rowPitch, std::vector<uint8_t>& bgr)
	{
		const bool isBgra = format == DXGI_FORMAT_B8G8R8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
		const bool isRgba = format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
		const bool isRgb10 = format == DXGI_FORMAT_R10G10B10A2_UNORM;
		if (!isBgra && !isRgba && !isRgb10)
			return false;
		bgr.resize(size_t(width) * height * 3);
		for (UINT y = 0; y < height; ++y)
		{
			const uint8_t* row = src + size_t(y) * rowPitch;
			uint8_t* dst = bgr.data() + size_t(y) * width * 3;
			for (UINT x = 0; x < width; ++x)
			{
				if (isBgra)
				{
					dst[x * 3 + 0] = row[x * 4 + 0];
					dst[x * 3 + 1] = row[x * 4 + 1];
					dst[x * 3 + 2] = row[x * 4 + 2];
				}
				else if (isRgba)
				{
					dst[x * 3 + 0] = row[x * 4 + 2];
					dst[x * 3 + 1] = row[x * 4 + 1];
					dst[x * 3 + 2] = row[x * 4 + 0];
				}
				else
				{
					uint32_t v;
					std::memcpy(&v, row + x * 4, 4);
					dst[x * 3 + 0] = uint8_t(((v >> 20) & 0x3FF) * 255 / 1023);
					dst[x * 3 + 1] = uint8_t(((v >> 10) & 0x3FF) * 255 / 1023);
					dst[x * 3 + 2] = uint8_t((v & 0x3FF) * 255 / 1023);
				}
			}
		}
		return true;
	}

	bool writePng(const wchar_t* path, UINT width, UINT height, DXGI_FORMAT format, const uint8_t* src, UINT rowPitch)
	{
		std::vector<uint8_t> bgr;
		if (!convertBgr24(width, height, format, src, rowPitch, bgr))
			return false;
		const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		const bool uninit = co == S_OK || co == S_FALSE;
		if (FAILED(co) && co != RPC_E_CHANGED_MODE)
			return false;
		IWICImagingFactory* factory = nullptr;
		IWICStream* stream = nullptr;
		IWICBitmapEncoder* encoder = nullptr;
		IWICBitmapFrameEncode* frame = nullptr;
		IPropertyBag2* props = nullptr;
		WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
		const UINT stride = width * 3;
		const bool ok = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory1, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))
			&& SUCCEEDED(factory->CreateStream(&stream))
			&& SUCCEEDED(stream->InitializeFromFilename(path, GENERIC_WRITE))
			&& SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder))
			&& SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache))
			&& SUCCEEDED(encoder->CreateNewFrame(&frame, &props))
			&& SUCCEEDED(frame->Initialize(props))
			&& SUCCEEDED(frame->SetSize(width, height))
			&& SUCCEEDED(frame->SetPixelFormat(&fmt))
			&& IsEqualGUID(fmt, GUID_WICPixelFormat24bppBGR)
			&& SUCCEEDED(frame->WritePixels(height, stride, stride * height, bgr.data()))
			&& SUCCEEDED(frame->Commit())
			&& SUCCEEDED(encoder->Commit());
		if (props)
			props->Release();
		if (frame)
			frame->Release();
		if (encoder)
			encoder->Release();
		if (stream)
			stream->Release();
		if (factory)
			factory->Release();
		if (uninit)
			CoUninitialize();
		return ok;
	}

	void saveScreenshot(UINT width, UINT height, DXGI_FORMAT format, const uint8_t* data, UINT rowPitch)
	{
		constexpr uint32_t InfoColor = 0xA9C4E4FF;
		std::filesystem::path path;
		std::string name;
		if (nextScreenshotPath(path, name) && writePng(path.c_str(), width, height, format, data, rowPitch))
		{
			log("screenshot: saved %s", name.c_str());
			chat::add("Screenshot Taken - " + name, InfoColor);
		}
		else
		{
			log("screenshot: failed (format %u)", unsigned(format));
			chat::add("Unable to save screenshot.", InfoColor);
		}
	}

	void takeScreenshot11(IDXGISwapChain* swapChain)
	{
		ID3D11Texture2D* backBuffer = nullptr;
		if (FAILED(swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer))))
			return saveScreenshot(0, 0, DXGI_FORMAT_UNKNOWN, nullptr, 0);
		ID3D11Device* device = nullptr;
		backBuffer->GetDevice(&device);
		D3D11_TEXTURE2D_DESC desc;
		backBuffer->GetDesc(&desc);
		D3D11_TEXTURE2D_DESC st = desc;
		st.MipLevels = 1;
		st.ArraySize = 1;
		st.SampleDesc = { 1, 0 };
		st.Usage = D3D11_USAGE_STAGING;
		st.BindFlags = 0;
		st.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		st.MiscFlags = 0;
		ID3D11Texture2D* staging = nullptr;
		ID3D11Texture2D* resolved = nullptr;
		bool saved = false;
		if (SUCCEEDED(device->CreateTexture2D(&st, nullptr, &staging)))
		{
			ID3D11Resource* copySrc = backBuffer;
			if (desc.SampleDesc.Count > 1)
			{
				D3D11_TEXTURE2D_DESC res = st;
				res.Usage = D3D11_USAGE_DEFAULT;
				res.CPUAccessFlags = 0;
				if (SUCCEEDED(device->CreateTexture2D(&res, nullptr, &resolved)))
				{
					context->ResolveSubresource(resolved, 0, backBuffer, 0, desc.Format);
					copySrc = resolved;
				}
				else
					copySrc = nullptr;
			}
			D3D11_MAPPED_SUBRESOURCE mapped;
			if (copySrc)
			{
				context->CopyResource(staging, copySrc);
				if (SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped)))
				{
					saveScreenshot(desc.Width, desc.Height, desc.Format, static_cast<const uint8_t*>(mapped.pData), mapped.RowPitch);
					context->Unmap(staging, 0);
					saved = true;
				}
			}
		}
		if (!saved)
			saveScreenshot(0, 0, desc.Format, nullptr, 0);
		if (resolved)
			resolved->Release();
		if (staging)
			staging->Release();
		device->Release();
		backBuffer->Release();
	}

	void takeScreenshot12(Frame& frame)
	{
		if (!frame.buffer || !queue12 || !waitForFence12(frame.fence))
			return saveScreenshot(0, 0, DXGI_FORMAT_UNKNOWN, nullptr, 0);
		const D3D12_RESOURCE_DESC desc = frame.buffer->GetDesc();
		D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint {};
		UINT64 totalBytes = 0;
		device12->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &totalBytes);
		D3D12_HEAP_PROPERTIES heap { D3D12_HEAP_TYPE_READBACK };
		D3D12_RESOURCE_DESC bufDesc {};
		bufDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		bufDesc.Width = totalBytes;
		bufDesc.Height = 1;
		bufDesc.DepthOrArraySize = 1;
		bufDesc.MipLevels = 1;
		bufDesc.SampleDesc.Count = 1;
		bufDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		ID3D12Resource* readback = nullptr;
		bool saved = false;
		if (SUCCEEDED(device12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bufDesc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
				IID_PPV_ARGS(&readback))))
		{
			if (SUCCEEDED(frame.allocator->Reset()) && SUCCEEDED(list->Reset(frame.allocator, nullptr)))
			{
				D3D12_RESOURCE_BARRIER barrier {};
				barrier.Transition = { frame.buffer, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE };
				list->ResourceBarrier(1, &barrier);
				D3D12_TEXTURE_COPY_LOCATION srcLoc { frame.buffer, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
				D3D12_TEXTURE_COPY_LOCATION dstLoc { readback, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, footprint };
				list->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
				std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
				list->ResourceBarrier(1, &barrier);
				if (SUCCEEDED(list->Close()))
				{
					ID3D12CommandList* lists[] = { list };
					executeHook.stdcall<void>(queue12, 1u, lists);
					const UINT64 sig = ++fenceValue;
					if (SUCCEEDED(queue12->Signal(fence, sig)))
					{
						frame.fence = sig;
						if (waitForFence12(frame.fence))
						{
							void* mapped = nullptr;
							D3D12_RANGE range { 0, SIZE_T(totalBytes) };
							if (SUCCEEDED(readback->Map(0, &range, &mapped)))
							{
								saveScreenshot(UINT(desc.Width), desc.Height, desc.Format, static_cast<const uint8_t*>(mapped) + footprint.Offset, footprint.Footprint.RowPitch);
								D3D12_RANGE empty {};
								readback->Unmap(0, &empty);
								saved = true;
							}
						}
					}
				}
			}
			readback->Release();
		}
		if (!saved)
			saveScreenshot(0, 0, desc.Format, nullptr, 0);
	}

	void present11(IDXGISwapChain* swapChain)
	{
		if (!target)
		{
			ID3D11Texture2D* backBuffer;
			ID3D11Device* device;
			if (FAILED(swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer))))
				return;
			D3D11_TEXTURE2D_DESC bbDesc {};
			backBuffer->GetDesc(&bbDesc);
			targetW = bbDesc.Width;
			targetH = bbDesc.Height;
			backBuffer->GetDevice(&device);
			device->CreateRenderTargetView(backBuffer, nullptr, &target);
			device->Release();
			backBuffer->Release();
		}
		if (!target)
			return;
		bool paused = false;
		{
			std::lock_guard lock(uiMutex);
			reloadFontsIfNeededLocked(targetH, false);
			ImGui_ImplDX11_NewFrame();
			paused = buildFrame(targetW, targetH);
			context->OMSetRenderTargets(1, &target, nullptr);
			if (loadingCover.load(std::memory_order_relaxed))
			{
				constexpr float classicClear[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
				constexpr float modernClear[4] = { 0x15 / 255.0f, 0x15 / 255.0f, 0x14 / 255.0f, 1.0f };
				context->ClearRenderTargetView(target, loadscreen::isClassic() ? classicClear : modernClear);
			}
			ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
		}
		audiostream::setPaused(paused, game::radioVolume());
		if (screenshotRequested.exchange(false))
			takeScreenshot11(swapChain);
	}

	bool present12(IDXGISwapChain* swapChain)
	{
		if (!queue12 || !device12 || !fence || fence->GetCompletedValue() == UINT64_MAX)
			return false;
		IDXGISwapChain3* swapChain3;
		if (FAILED(swapChain->QueryInterface(IID_PPV_ARGS(&swapChain3))))
			return false;
		const UINT index = swapChain3->GetCurrentBackBufferIndex();
		swapChain3->Release();
		if (resized12 || index >= frames.size())
		{
			DXGI_SWAP_CHAIN_DESC desc {};
			if (FAILED(swapChain->GetDesc(&desc)) || desc.BufferCount == 0)
				return false;
			const bool formatChanged = desc.BufferDesc.Format != rtvFormat12;
			const bool countIncreased = desc.BufferCount > frames.size();
			if (formatChanged || countIncreased)
			{
				waitForGpu12();
				if (countIncreased && !createFrameResources12(desc.BufferCount))
					return false;
				if (formatChanged || desc.BufferCount > imguiFrames12)
				{
					std::lock_guard lock(uiMutex);
					ImGui_ImplDX12_Shutdown();
					ImGui_ImplDX12_InitInfo info;
					info.Device = device12;
					info.CommandQueue = queue12;
					info.NumFramesInFlight = int(desc.BufferCount);
					info.RTVFormat = desc.BufferDesc.Format;
					info.SrvDescriptorHeap = srvHeap;
					info.SrvDescriptorAllocFn = srvAlloc;
					info.SrvDescriptorFreeFn = srvFree;
					if (!ImGui_ImplDX12_Init(&info))
					{
						api = Api::Failed;
						return false;
					}
					rtvFormat12 = desc.BufferDesc.Format;
					imguiFrames12 = desc.BufferCount;
				}
			}
			resized12 = false;
			if (index >= frames.size())
				return false;
		}
		Frame& frame = frames[index];
		if (!frame.allocator)
			return false;
		if (!frame.buffer)
		{
			if (FAILED(swapChain->GetBuffer(index, IID_PPV_ARGS(&frame.buffer))))
				return false;
			device12->CreateRenderTargetView(frame.buffer, nullptr, frame.rtv);
		}
		if (pendingFontReload)
			waitForGpu12();
		const D3D12_RESOURCE_DESC bbDesc = frame.buffer->GetDesc();
		if (!waitForFence12(frame.fence))
			return false;
		if (FAILED(frame.allocator->Reset()) || FAILED(list->Reset(frame.allocator, nullptr)))
			return false;
		D3D12_RESOURCE_BARRIER barrier {};
		barrier.Transition = { frame.buffer, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET };
		list->ResourceBarrier(1, &barrier);
		list->OMSetRenderTargets(1, &frame.rtv, FALSE, nullptr);
		if (loadingCover.load(std::memory_order_relaxed))
		{
			constexpr float classicClear[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
			constexpr float modernClear[4] = { 0x15 / 255.0f, 0x15 / 255.0f, 0x14 / 255.0f, 1.0f };
			list->ClearRenderTargetView(frame.rtv, loadscreen::isClassic() ? classicClear : modernClear, 0, nullptr);
		}
		list->SetDescriptorHeaps(1, &srvHeap);
		bool paused = false;
		{
			std::lock_guard lock(uiMutex);
			reloadFontsIfNeededLocked(bbDesc.Height, true);
			ImGui_ImplDX12_NewFrame();
			paused = buildFrame(UINT(bbDesc.Width), bbDesc.Height);
			ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), list);
		}
		std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
		list->ResourceBarrier(1, &barrier);
		if (FAILED(list->Close()))
			return false;
		ID3D12CommandList* lists[] = { list };
		executeHook.stdcall<void>(queue12, 1u, lists);
		const UINT64 sig = ++fenceValue;
		const bool signaled = SUCCEEDED(queue12->Signal(fence, sig));
		if (signaled)
			frame.fence = sig;
		audiostream::setPaused(paused, game::radioVolume());
		if (screenshotRequested.exchange(false))
		{
			if (signaled)
				takeScreenshot12(frame);
			else
				saveScreenshot(0, 0, DXGI_FORMAT_UNKNOWN, nullptr, 0);
		}
		return true;
	}

	HRESULT STDMETHODCALLTYPE present(IDXGISwapChain* swapChain, UINT syncInterval, UINT flags)
	{
		if (loadwindow::owns(swapChain))
			return presentHook.stdcall<HRESULT>(swapChain, syncInterval, flags);
		bool rendered12 = false;
		if (!(flags & DXGI_PRESENT_TEST))
		{
			bool foreignSwapChain = false;
			HWND hookedWindow = nullptr;
			{
				std::lock_guard lock(swapChainMutex);
				if (mainSwapChain && swapChain != mainSwapChain)
				{
					foreignSwapChain = true;
				}
				else
				{
					bool ok = true;
					if (api == Api::None)
						ok = setup(swapChain, hookedWindow);
					if (ok)
					{
						if (!firstPresentLogged)
							firstPresentLogged = true, log("render: first Present frame (cover=%d)", int(loadingCover.load()));
						if (api == Api::D3D11)
							present11(swapChain);
						else if (api == Api::D3D12)
							rendered12 = present12(swapChain);
					}
				}
			}
			if (foreignSwapChain)
				return presentHook.stdcall<HRESULT>(swapChain, syncInterval, flags);
			// Hook WndProc outside swapChainMutex and uiMutex so SetWindowLongPtrW cannot deadlock with the window thread.
			if (hookedWindow)
			{
				// In D3D12 mode, loadwindow is closed after presentHook.stdcall() presents the first rendered frame.
				if (api != Api::D3D12)
					loadwindow::follow(hookedWindow);
				syncHeldFocus();
				gameWndProc.store(reinterpret_cast<WNDPROC>(GetWindowLongPtrW(hookedWindow, GWLP_WNDPROC)), std::memory_order_release);
				if (auto prev = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hookedWindow, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(wndProc))))
					gameWndProc.store(prev, std::memory_order_release);
			}
		}
		const HRESULT hr = presentHook.stdcall<HRESULT>(swapChain, syncInterval, flags);
		if (rendered12 && !dx12LoadWindowClosed.exchange(true, std::memory_order_acq_rel))
			loadwindow::close();
		if (!(flags & DXGI_PRESENT_TEST))
			paceFrame();
		return hr;
	}

	// The swap chain's buffers must have no outstanding references across a resize.
	void releaseBuffers(IDXGISwapChain* swapChain)
	{
		std::lock_guard lock(swapChainMutex);
		if (mainSwapChain && swapChain != mainSwapChain)
			return;
		pendingFontReload = true;
		targetW = targetH = 0;
		if (target)
			target->Release(), target = nullptr;
		if (api != Api::D3D12)
			return;
		waitForGpu12();
		for (Frame& frame : frames)
			if (frame.buffer)
				frame.buffer->Release(), frame.buffer = nullptr;
		resized12 = true;
	}

	HRESULT STDMETHODCALLTYPE resizeBuffers(IDXGISwapChain* swapChain, UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags)
	{
		if (!loadwindow::owns(swapChain))
			releaseBuffers(swapChain);
		return resizeHook.stdcall<HRESULT>(swapChain, count, width, height, format, flags);
	}

	HRESULT STDMETHODCALLTYPE resizeBuffers1(IDXGISwapChain* swapChain, UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags,
		const UINT* nodeMasks, IUnknown* const* queues)
	{
		if (!loadwindow::owns(swapChain))
			releaseBuffers(swapChain);
		return resize1Hook.stdcall<HRESULT>(swapChain, count, width, height, format, flags, nodeMasks, queues);
	}

	void STDMETHODCALLTYPE executeCommandLists(ID3D12CommandQueue* commandQueue, UINT count, ID3D12CommandList* const* lists)
	{
		if (captureQueue12.load(std::memory_order_acquire) && !queue.load(std::memory_order_relaxed) && commandQueue
			&& commandQueue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT)
		{
			ID3D12Device* expected = targetDevice12.load(std::memory_order_acquire);
			bool match = (expected == nullptr);
			if (!match)
			{
				ID3D12Device* qDev = nullptr;
				if (SUCCEEDED(commandQueue->GetDevice(IID_PPV_ARGS(&qDev))))
				{
					match = (qDev == expected);
					qDev->Release();
				}
			}
			if (match)
			{
				commandQueue->AddRef();
				ID3D12CommandQueue* nullQ = nullptr;
				if (!queue.compare_exchange_strong(nullQ, commandQueue, std::memory_order_release, std::memory_order_relaxed))
					commandQueue->Release();
			}
		}
		executeHook.stdcall<void>(commandQueue, count, lists);
	}

	struct SwapChainVtbl
	{
		void* present = nullptr;
		void* resize = nullptr;
		void* resize1 = nullptr;
	};

	SwapChainVtbl extractSwapChainVtbl(IDXGISwapChain* swapChain)
	{
		SwapChainVtbl out;
		void** vtbl = *reinterpret_cast<void***>(swapChain);
		out.present = vtbl[8];
		out.resize = vtbl[13];
		IDXGISwapChain3* swapChain3 = nullptr;
		if (SUCCEEDED(swapChain->QueryInterface(IID_PPV_ARGS(&swapChain3))))
		{
			void** vtbl3 = *reinterpret_cast<void***>(swapChain3);
			out.resize1 = vtbl3[39];
			swapChain3->Release();
		}
		return out;
	}

	void installSwapChainHooks(const SwapChainVtbl& v)
	{
		if (v.present)
			presentHook = safetyhook::create_inline(v.present, present);
		if (v.resize)
			resizeHook = safetyhook::create_inline(v.resize, resizeBuffers);
		if (v.resize1)
			resize1Hook = safetyhook::create_inline(v.resize1, resizeBuffers1);
	}

	// ID3D12CommandQueue::ExecuteCommandLists, from a throwaway queue; only when the game loaded D3D12.
	void hookQueue()
	{
		if (executeHook)
			return;
		HMODULE d3d12 = GetModuleHandleW(L"d3d12.dll");
		auto create = d3d12 ? reinterpret_cast<PFN_D3D12_CREATE_DEVICE>(GetProcAddress(d3d12, "D3D12CreateDevice")) : nullptr;
		ID3D12Device* device = nullptr;
		if (!create || FAILED(create(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))))
			return;
		D3D12_COMMAND_QUEUE_DESC desc { D3D12_COMMAND_LIST_TYPE_DIRECT };
		ID3D12CommandQueue* dummy = nullptr;
		void* execFn = nullptr;
		if (SUCCEEDED(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&dummy))))
		{
			execFn = (*reinterpret_cast<void***>(dummy))[10];
			dummy->Release();
		}
		device->Release();
		if (execFn)
			executeHook = safetyhook::create_inline(execFn, executeCommandLists);
	}

	HRESULT initDummy12(HWND hwnd)
	{
		HMODULE d3d12 = GetModuleHandleW(L"d3d12.dll");
		if (!d3d12)
			d3d12 = LoadLibraryW(L"d3d12.dll");
		auto create = d3d12 ? reinterpret_cast<PFN_D3D12_CREATE_DEVICE>(GetProcAddress(d3d12, "D3D12CreateDevice")) : nullptr;
		if (!create)
			return E_FAIL;
		ID3D12Device* dummyDevice = nullptr;
		HRESULT hr = create(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dummyDevice));
		if (FAILED(hr))
			return hr;
		SwapChainVtbl scVtbl;
		void* execFn = nullptr;
		D3D12_COMMAND_QUEUE_DESC qDesc { D3D12_COMMAND_LIST_TYPE_DIRECT };
		ID3D12CommandQueue* dummyQueue = nullptr;
		hr = dummyDevice->CreateCommandQueue(&qDesc, IID_PPV_ARGS(&dummyQueue));
		if (SUCCEEDED(hr))
		{
			IDXGIFactory4* factory = nullptr;
			hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
			if (SUCCEEDED(hr))
			{
				DXGI_SWAP_CHAIN_DESC1 scDesc {};
				scDesc.Width = 64;
				scDesc.Height = 64;
				scDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
				scDesc.SampleDesc.Count = 1;
				scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
				scDesc.BufferCount = 2;
				scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
				IDXGISwapChain1* swapChain = nullptr;
				hr = factory->CreateSwapChainForHwnd(dummyQueue, hwnd, &scDesc, nullptr, nullptr, &swapChain);
				if (SUCCEEDED(hr))
				{
					scVtbl = extractSwapChainVtbl(swapChain);
					execFn = (*reinterpret_cast<void***>(dummyQueue))[10];
					swapChain->Release();
				}
				factory->Release();
			}
			dummyQueue->Release();
		}
		dummyDevice->Release();
		if (SUCCEEDED(hr))
		{
			installSwapChainHooks(scVtbl);
			if (execFn)
				executeHook = safetyhook::create_inline(execFn, executeCommandLists);
		}
		return hr;
	}

	HRESULT initDummy11(HWND hwnd)
	{
		HMODULE d3d11 = GetModuleHandleW(L"d3d11.dll");
		if (!d3d11)
			d3d11 = LoadLibraryW(L"d3d11.dll");
		auto create = d3d11 ? reinterpret_cast<PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN>(GetProcAddress(d3d11, "D3D11CreateDeviceAndSwapChain")) : nullptr;
		if (!create)
			return E_FAIL;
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
		const HRESULT hr = create(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &desc, &swapChain,
			&dummyDevice, nullptr, nullptr);
		SwapChainVtbl scVtbl;
		if (SUCCEEDED(hr))
		{
			scVtbl = extractSwapChainVtbl(swapChain);
			swapChain->Release();
			dummyDevice->Release();
			installSwapChainHooks(scVtbl);
		}
		hookQueue();
		return hr;
	}
}

bool init()
{
	// A throwaway swap chain gives the IDXGISwapChain vtable shared with the game's.
	// In DX12 mode, create it with D3D12 so D3D11/DXVK is never initialized under Proton.
	WNDCLASSEXW wc { sizeof(wc), 0, DefWindowProcW, 0, 0, GetModuleHandleW(nullptr), nullptr, nullptr, nullptr, nullptr, L"sampde_dummy" };
	RegisterClassExW(&wc);
	HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
	const bool wantDx12 = isDx12CommandLine(std::wstring_view(GetCommandLineW()));
	HRESULT hr = E_FAIL;
	const char* dummyApi = "D3D11";
	if (wantDx12)
	{
		dummyApi = "D3D12";
		hr = initDummy12(hwnd);
		if (!presentHook)
		{
			dummyApi = "D3D11-fallback";
			hr = initDummy11(hwnd);
		}
	}
	else
		hr = initDummy11(hwnd);
	DestroyWindow(hwnd);
	UnregisterClassW(wc.lpszClassName, wc.hInstance);
	log("render: hook %s via %s (hr %08lX), D3D12 queue hook %s", presentHook ? "ok" : "failed", dummyApi, hr, executeHook ? "ok" : "absent");
	return bool(presentHook);
}

void setLoadingCover(bool covered)
{
	if (loadingCover.exchange(covered) != covered)
		log("render: loading cover %s", covered ? "on" : "off");
	minimap_overlay::setLoadingCover(covered);
	if (!covered)
		loadwindow::close();
	syncHeldFocus();
}

void setConnecting(bool active)
{
	connecting = active;
	minimap_overlay::setConnecting(active);
	syncHeldFocus();
}

void setFpsLimit(int fps)
{
	maxFps = fps;
	nextFrame.QuadPart = 0;
}

void wakeWindow()
{
	if (window)
		PostMessageW(window, WM_NULL, 0, 0);
}

bool hudSuppressed()
{
	return f10Held.load(std::memory_order_acquire)
		|| (f5Held.load(std::memory_order_acquire) && netstats::connected());
}

bool hideNativeHud()
{
	return hudSuppressed() || scoreboard::active() || chat::mode() == chat::DisplayMode::Hidden;
}
}
