#include "input.hpp"

#include "log.hpp"

#include <windows.h>

#include <safetyhook.hpp>

#include <atomic>

using QWORD = uint64_t; // NEXTRAWINPUTBLOCK needs it and the SDK does not define it

namespace sampde::input
{
namespace
{
	SafetyHookInline rawData, rawBuffer, setCursorPos, clipCursor, setCursor, showCursor;
	std::atomic<bool> released;
	int shownSteps;
	RECT gameClip;
	bool gameClipped;

	void muteMouse(RAWINPUT* input)
	{
		if (input->header.dwType == RIM_TYPEMOUSE)
			input->data.mouse.lLastX = input->data.mouse.lLastY = 0, input->data.mouse.usButtonFlags = 0;
	}

	UINT WINAPI getRawInputData(HRAWINPUT handle, UINT command, LPVOID data, PUINT size, UINT headerSize)
	{
		const UINT result = rawData.stdcall<UINT>(handle, command, data, size, headerSize);
		if (released && data && command == RID_INPUT && result != UINT(-1))
			muteMouse(static_cast<RAWINPUT*>(data));
		return result;
	}

	UINT WINAPI getRawInputBuffer(PRAWINPUT data, PUINT size, UINT headerSize)
	{
		const UINT result = rawBuffer.stdcall<UINT>(data, size, headerSize);
		if (released && data && result != UINT(-1))
			for (UINT i = 0; i < result; ++i, data = NEXTRAWINPUTBLOCK(data))
				muteMouse(data);
		return result;
	}

	BOOL WINAPI setCursorPosHook(int x, int y)
	{
		return released ? TRUE : setCursorPos.stdcall<BOOL>(x, y);
	}

	BOOL WINAPI clipCursorHook(const RECT* rect)
	{
		gameClipped = rect != nullptr;
		if (rect)
			gameClip = *rect;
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
	clipCursor = hook(user32, "ClipCursor", reinterpret_cast<void*>(clipCursorHook));
	setCursor = hook(user32, "SetCursor", reinterpret_cast<void*>(setCursorHook));
	showCursor = hook(user32, "ShowCursor", reinterpret_cast<void*>(showCursorHook));
	const bool ok = rawData && rawBuffer && setCursorPos && clipCursor && setCursor && showCursor;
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
		released = true;
		while (showCursor.stdcall<int>(TRUE) < 0)
			++shownSteps;
		clipCursor.stdcall<BOOL>(nullptr);
		setCursor.stdcall<HCURSOR>(LoadCursor(nullptr, IDC_ARROW));
		return;
	}
	released = false;
	for (; shownSteps; --shownSteps)
		showCursor.stdcall<int>(FALSE);
	clipCursor.stdcall<BOOL>(gameClipped ? &gameClip : nullptr);
}
}
