#include "render.hpp"

#include "audiostream.hpp"
#include "chat.hpp"
#include "deathwindow.hpp"
#include "dialog.hpp"
#include "game.hpp"
#include "labels.hpp"
#include "loadscreen.hpp"
#include "loadwindow.hpp"
#include "menu.hpp"
#include "objectselect.hpp"
#include "scoreboard.hpp"
#include "input.hpp"
#include "spawnscreen.hpp"
#include "textdraw.hpp"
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
#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace sampde::render
{
namespace
{
	SafetyHookInline presentHook, resizeHook, resize1Hook, executeHook;
	std::mutex swapChainMutex; // serializes Present and ResizeBuffers without blocking uiMutex
	HWND window;
	std::atomic<WNDPROC> gameWndProc;
	enum class Api { None, D3D11, D3D12, Failed } api;
	std::atomic<int> maxFps;
	std::atomic<bool> screenshotRequested;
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
	std::atomic<ID3D12CommandQueue*> queue;
	ID3D12Device* device12;
	ID3D12DescriptorHeap *rtvHeap, *srvHeap;
	ID3D12GraphicsCommandList* list;
	ID3D12Fence* fence;
	HANDLE fenceEvent;
	UINT64 fenceValue;
	std::vector<Frame> frames;
	std::vector<UINT> freeSrvs;
	UINT mutedMouseButtons; // pressed while an overlay owned the mouse: releases must not reach the game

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
			audiostream::shutdown();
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
				scoreboard::close();
				if (connecting)
					passDefault = true;
			}
			if (!passDefault)
			{
				// Paused: the game's menu owns input; the chat still watches Esc around the pause.
				paused = chat::paused();
				if (paused)
				{
					if (scoreboard::active())
						scoreboard::close();
					handled = chat::handleMessage(hwnd, msg, wParam, lParam);
				}
				else
					handled = dialog::handleMessage(hwnd, msg, wParam, lParam) || chat::handleMessage(hwnd, msg, wParam, lParam)
						|| scoreboard::handleMessage(hwnd, msg, wParam, lParam) || spawnscreen::handleMessage(msg, wParam, lParam)
						|| menu::handleMessage(hwnd, msg, wParam, lParam) || textdraw::handleMessage(hwnd, msg, wParam, lParam)
						|| objectselect::handleMessage(hwnd, msg, wParam, lParam);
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
		if (passDefault)
			return DefWindowProcW(hwnd, msg, wParam, lParam);
		input::release(uiMouse);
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
			loadscreen::init();
		}
		outWindow = desc.OutputWindow;
		log("render: %s swap chain hooked, window %p", api == Api::D3D11 ? "D3D11" : "D3D12", window);
		return true;
	}

	bool buildFrame()
	{
		ImGui_ImplWin32_NewFrame();
		ImGui::NewFrame();
		const bool covered = loadingCover;
		const bool paused = !covered && chat::paused();
		if (!covered)
		{
			const bool board = !paused && scoreboard::active();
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
		loadscreen::draw(covered);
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
		if (fence->GetCompletedValue() < frame.fence)
		{
			fence->SetEventOnCompletion(frame.fence, fenceEvent);
			WaitForSingleObject(fenceEvent, INFINITE);
		}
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
			frame.allocator->Reset();
			list->Reset(frame.allocator, nullptr);
			D3D12_RESOURCE_BARRIER barrier {};
			barrier.Transition = { frame.buffer, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE };
			list->ResourceBarrier(1, &barrier);
			D3D12_TEXTURE_COPY_LOCATION srcLoc { frame.buffer, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
			D3D12_TEXTURE_COPY_LOCATION dstLoc { readback, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, footprint };
			list->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
			std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
			list->ResourceBarrier(1, &barrier);
			list->Close();
			ID3D12CommandList* lists[] = { list };
			executeHook.stdcall<void>(queue.load(), 1u, lists);
			queue.load()->Signal(fence, frame.fence = ++fenceValue);
			fence->SetEventOnCompletion(frame.fence, fenceEvent);
			WaitForSingleObject(fenceEvent, INFINITE);
			void* mapped = nullptr;
			D3D12_RANGE range { 0, SIZE_T(totalBytes) };
			if (SUCCEEDED(readback->Map(0, &range, &mapped)))
			{
				saveScreenshot(UINT(desc.Width), desc.Height, desc.Format, static_cast<const uint8_t*>(mapped) + footprint.Offset, footprint.Footprint.RowPitch);
				D3D12_RANGE empty {};
				readback->Unmap(0, &empty);
				saved = true;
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
			backBuffer->GetDevice(&device);
			device->CreateRenderTargetView(backBuffer, nullptr, &target);
			device->Release();
			backBuffer->Release();
		}
		bool paused = false;
		{
			std::lock_guard lock(uiMutex);
			ImGui_ImplDX11_NewFrame();
			paused = buildFrame();
			context->OMSetRenderTargets(1, &target, nullptr);
			ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
		}
		audiostream::setPaused(paused, game::radioVolume());
		if (screenshotRequested.exchange(false))
			takeScreenshot11(swapChain);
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
		frame.allocator->Reset();
		list->Reset(frame.allocator, nullptr);
		D3D12_RESOURCE_BARRIER barrier {};
		barrier.Transition = { frame.buffer, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET };
		list->ResourceBarrier(1, &barrier);
		list->OMSetRenderTargets(1, &frame.rtv, FALSE, nullptr);
		list->SetDescriptorHeaps(1, &srvHeap);
		bool paused = false;
		{
			std::lock_guard lock(uiMutex);
			ImGui_ImplDX12_NewFrame();
			paused = buildFrame();
			ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), list);
		}
		std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
		list->ResourceBarrier(1, &barrier);
		list->Close();
		ID3D12CommandList* lists[] = { list };
		executeHook.stdcall<void>(queue.load(), 1u, lists);
		queue.load()->Signal(fence, frame.fence = ++fenceValue);
		audiostream::setPaused(paused, game::radioVolume());
		if (screenshotRequested.exchange(false))
			takeScreenshot12(frame);
	}

	HRESULT STDMETHODCALLTYPE present(IDXGISwapChain* swapChain, UINT syncInterval, UINT flags)
	{
		if (loadwindow::owns(swapChain))
			return presentHook.stdcall<HRESULT>(swapChain, syncInterval, flags);
		if (!(flags & DXGI_PRESENT_TEST))
		{
			HWND hookedWindow = nullptr;
			{
				std::lock_guard lock(swapChainMutex);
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
						present12(swapChain);
				}
			}
			// Hook WndProc outside swapChainMutex and uiMutex so SetWindowLongPtrW cannot deadlock with the window thread.
			if (hookedWindow)
			{
				loadwindow::follow(hookedWindow);
				syncHeldFocus();
				gameWndProc.store(reinterpret_cast<WNDPROC>(GetWindowLongPtrW(hookedWindow, GWLP_WNDPROC)), std::memory_order_release);
				if (auto prev = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hookedWindow, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(wndProc))))
					gameWndProc.store(prev, std::memory_order_release);
			}
		}
		const HRESULT hr = presentHook.stdcall<HRESULT>(swapChain, syncInterval, flags);
		if (!(flags & DXGI_PRESENT_TEST))
			paceFrame();
		return hr;
	}

	// The swap chain's buffers must have no outstanding references across a resize.
	void releaseBuffers()
	{
		std::lock_guard lock(swapChainMutex);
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
		if (!loadwindow::owns(swapChain))
			releaseBuffers();
		return resizeHook.stdcall<HRESULT>(swapChain, count, width, height, format, flags);
	}

	HRESULT STDMETHODCALLTYPE resizeBuffers1(IDXGISwapChain* swapChain, UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags,
		const UINT* nodeMasks, IUnknown* const* queues)
	{
		if (!loadwindow::owns(swapChain))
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

void setLoadingCover(bool covered)
{
	if (loadingCover.exchange(covered) != covered)
		log("render: loading cover %s", covered ? "on" : "off");
	if (!covered)
		loadwindow::close();
	syncHeldFocus();
}

void setConnecting(bool active)
{
	connecting = active;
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
}
