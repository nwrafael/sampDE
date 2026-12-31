#include "input.hpp"

#include "log.hpp"

#include <windows.h>

#include <safetyhook.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <intrin.h>
#include <mutex>

using QWORD = uint64_t; // NEXTRAWINPUTBLOCK needs it and the SDK does not define it
extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace sampde::input
{
namespace
{
	SafetyHookInline rawData, rawBuffer, setCursorPos, getCursorPos, clipCursor, setCursor, showCursor, asyncKeyState, keyState, foreground;
	std::atomic<HWND> heldFocus;
	std::atomic<bool> released, cameraFrozen, keyboardMuted;
	std::array<std::atomic<uint64_t>, 4> gameplayKeyDownMask {};
	std::array<std::atomic<uint64_t>, 4> gameplayKeyHeldMask {};
	int shownSteps;
	std::mutex clipMutex;
	RECT gameClip;
	bool gameClipped;
	POINT frozen;

	bool mouseButton(int vk)
	{
		return vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON || vk == VK_XBUTTON1 || vk == VK_XBUTTON2;
	}

	bool fromSelf(void* address)
	{
		HMODULE module = nullptr;
		GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(address), &module);
		return module == reinterpret_cast<HMODULE>(&__ImageBase);
	}

	void muteRaw(RAWINPUT* input)
	{
		if ((released || cameraFrozen) && input->header.dwType == RIM_TYPEMOUSE)
			input->data.mouse.lLastX = input->data.mouse.lLastY = 0, input->data.mouse.usButtonFlags = 0;
		else if (keyboardMuted && input->header.dwType == RIM_TYPEKEYBOARD)
			input->data.keyboard.VKey = 0, input->data.keyboard.MakeCode = 0, input->data.keyboard.Message = 0;
	}

	UINT WINAPI getRawInputData(HRAWINPUT handle, UINT command, LPVOID data, PUINT size, UINT headerSize)
	{
		const UINT result = rawData.stdcall<UINT>(handle, command, data, size, headerSize);
		if ((released || cameraFrozen || keyboardMuted) && data && command == RID_INPUT && result != UINT(-1))
			muteRaw(static_cast<RAWINPUT*>(data));
		return result;
	}

	UINT WINAPI getRawInputBuffer(PRAWINPUT data, PUINT size, UINT headerSize)
	{
		const UINT result = rawBuffer.stdcall<UINT>(data, size, headerSize);
		if ((released || cameraFrozen || keyboardMuted) && data && result != UINT(-1))
			for (UINT i = 0; i < result; ++i, data = NEXTRAWINPUTBLOCK(data))
				muteRaw(data);
		return result;
	}

	BOOL WINAPI setCursorPosHook(int x, int y)
	{
		return (released || cameraFrozen) ? TRUE : setCursorPos.stdcall<BOOL>(x, y);
	}

	// The engine turns cursor offsets from the window center into camera motion while a button is held.
	BOOL WINAPI getCursorPosHook(LPPOINT point)
	{
		if (!(released || cameraFrozen) || !point || fromSelf(_ReturnAddress()))
			return getCursorPos.stdcall<BOOL>(point);
		*point = frozen;
		return TRUE;
	}

	SHORT WINAPI asyncKeyStateHook(int vk)
	{
		if ((released && mouseButton(vk)) || ((cameraFrozen || keyboardMuted) && !fromSelf(_ReturnAddress())))
			return 0;
		return asyncKeyState.stdcall<SHORT>(vk);
	}

	SHORT WINAPI keyStateHook(int vk)
	{
		if ((released && mouseButton(vk)) || ((cameraFrozen || keyboardMuted) && !fromSelf(_ReturnAddress())))
			return 0;
		return keyState.stdcall<SHORT>(vk);
	}

	BOOL WINAPI clipCursorHook(const RECT* rect)
	{
		{
			std::lock_guard lock(clipMutex);
			gameClipped = rect != nullptr;
			if (rect)
				gameClip = *rect;
		}
		return clipCursor.stdcall<BOOL>(released ? nullptr : rect);
	}

	HCURSOR WINAPI setCursorHook(HCURSOR cursor)
	{
		return setCursor.stdcall<HCURSOR>(released ? LoadCursor(nullptr, IDC_ARROW) : cursor);
	}

	int WINAPI showCursorHook(BOOL show)
	{
		return released ? 0 : showCursor.stdcall<int>(show);
	}

	HWND WINAPI getForegroundWindowHook()
	{
		const HWND held = heldFocus;
		return held && !fromSelf(_ReturnAddress()) ? held : foreground.stdcall<HWND>();
	}

	SafetyHookInline hook(HMODULE module, const char* name, void* destination)
	{
		return safetyhook::create_inline(reinterpret_cast<void*>(GetProcAddress(module, name)), destination);
	}
}

bool init()
{
	HMODULE user32 = LoadLibraryW(L"user32.dll");
	rawData = hook(user32, "GetRawInputData", reinterpret_cast<void*>(getRawInputData));
	rawBuffer = hook(user32, "GetRawInputBuffer", reinterpret_cast<void*>(getRawInputBuffer));
	setCursorPos = hook(user32, "SetCursorPos", reinterpret_cast<void*>(setCursorPosHook));
	getCursorPos = hook(user32, "GetCursorPos", reinterpret_cast<void*>(getCursorPosHook));
	asyncKeyState = hook(user32, "GetAsyncKeyState", reinterpret_cast<void*>(asyncKeyStateHook));
	keyState = hook(user32, "GetKeyState", reinterpret_cast<void*>(keyStateHook));
	clipCursor = hook(user32, "ClipCursor", reinterpret_cast<void*>(clipCursorHook));
	setCursor = hook(user32, "SetCursor", reinterpret_cast<void*>(setCursorHook));
	showCursor = hook(user32, "ShowCursor", reinterpret_cast<void*>(showCursorHook));
	foreground = hook(user32, "GetForegroundWindow", reinterpret_cast<void*>(getForegroundWindowHook));
	const bool ok = rawData && rawBuffer && setCursorPos && getCursorPos && asyncKeyState && keyState && clipCursor && setCursor && showCursor && foreground;
	log("input: hooks %s", ok ? "ok" : "failed");
	return ok;
}

// Window thread (cursor visibility is per thread).
void release(bool free)
{
	if (free == released)
		return;
	if (free)
	{
		getCursorPos.stdcall<BOOL>(&frozen);
		// Unclipped: with monitors side by side Wine under XWayland reports the cursor in another frame than the
		// window rect, so a clip to the window pinned the pointer to its edge.
		released = true;
		int c;
		do
		{
			c = showCursor.stdcall<int>(TRUE);
			++shownSteps;
		} while (c < 0);
		clipCursor.stdcall<BOOL>(nullptr);
		setCursor.stdcall<HCURSOR>(LoadCursor(nullptr, IDC_ARROW));
		return;
	}
	released = false;
	for (; shownSteps; --shownSteps)
		showCursor.stdcall<int>(FALSE);
	RECT clipCopy {};
	bool wasClipped = false;
	{
		std::lock_guard lock(clipMutex);
		wasClipped = gameClipped;
		clipCopy = gameClip;
	}
	clipCursor.stdcall<BOOL>(wasClipped ? &clipCopy : nullptr);
	setCursorPos.stdcall<BOOL>(frozen.x, frozen.y);
}

void holdFocus(HWND window)
{
	heldFocus = window;
}

void freezeCamera(bool freeze)
{
	if (freeze == cameraFrozen)
		return;
	if (freeze && !released)
		getCursorPos.stdcall<BOOL>(&frozen);
	cameraFrozen = freeze;
}

void muteKeyboard(bool muted)
{
	keyboardMuted = muted;
	if (muted)
		clearGameplayKeys();
}

void noteGameplayKeyDown(int vk)
{
	if (vk < 0 || vk >= 256)
		return;
	const uint64_t bit = uint64_t(1) << (vk & 63);
	gameplayKeyDownMask[size_t(vk >> 6)].fetch_or(bit, std::memory_order_relaxed);
	gameplayKeyHeldMask[size_t(vk >> 6)].fetch_or(bit, std::memory_order_release);
}

void noteGameplayKeyUp(int vk)
{
	if (vk < 0 || vk >= 256)
		return;
	const uint64_t bit = uint64_t(1) << (vk & 63);
	gameplayKeyHeldMask[size_t(vk >> 6)].fetch_and(~bit, std::memory_order_release);
}

void clearGameplayKeys()
{
	for (size_t i = 0; i < 4; ++i)
		gameplayKeyHeldMask[i].store(0, std::memory_order_release);
}

std::array<uint64_t, 4> drainGameplayKeyDown()
{
	std::array<uint64_t, 4> out {};
	for (size_t i = 0; i < 4; ++i)
		out[i] = gameplayKeyDownMask[i].exchange(0, std::memory_order_acq_rel);
	return out;
}

std::array<uint64_t, 4> gameplayKeyHeld()
{
	std::array<uint64_t, 4> out {};
	for (size_t i = 0; i < 4; ++i)
		out[i] = gameplayKeyHeldMask[i].load(std::memory_order_acquire);
	return out;
}
}
