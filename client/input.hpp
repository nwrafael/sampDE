#pragma once

#include <array>
#include <cstdint>
#include <windows.h>

namespace sampde::input
{
// Hooks the user32 functions the game uses to capture the mouse.
bool init();
// While released the system cursor is free and visible and the game gets no mouse input.
void release(bool released);
// Mutes mouse camera and direct key polling without showing the system cursor.
void freezeCamera(bool frozen);
// Mutes game-side keyboard polling (GetAsyncKeyState/GetKeyState/RawInput) while chat or a dialog is open.
void muteKeyboard(bool muted);
// While set, the game sees `window` as the foreground one: losing the focus under the loading screen would pause it
// with its menu hidden and the boot stalled.
void holdFocus(HWND window);
// Records an unhandled gameplay WM_KEYDOWN so intra-frame taps are never missed by frame polling,
// and marks the key as held until WM_KEYUP or focus/UI reset.
void noteGameplayKeyDown(int vk);
// Clears the held state for a key on WM_KEYUP / WM_SYSKEYUP.
void noteGameplayKeyUp(int vk);
// Clears all tracked held gameplay keys (called on focus loss or UI capture).
void clearGameplayKeys();
// Atomically drains the 256-bit mask of gameplay VKs pressed since the previous tick.
std::array<uint64_t, 4> drainGameplayKeyDown();
// Returns the current 256-bit mask of gameplay VKs held via WndProc WM_KEYDOWN/WM_KEYUP.
std::array<uint64_t, 4> gameplayKeyHeld();

// Consumes trailing Escape key messages (WM_CHAR/WM_KEYUP/repeat WM_KEYDOWN) after closing an overlay with Esc,
// preventing GTA's pause menu from opening.
template <typename Flag>
inline bool consumeSwallowedEsc(Flag& flag, UINT msg, WPARAM wParam, LPARAM lParam)
{
	if (!flag)
		return false;
	if (msg == WM_KEYDOWN && !(lParam & (1 << 30)))
	{
		flag = false;
		return false;
	}
	const bool escMsg = (msg == WM_CHAR && wParam == 0x1B)
		|| ((msg == WM_KEYDOWN || msg == WM_KEYUP) && wParam == VK_ESCAPE);
	if (msg == WM_KEYUP && wParam == VK_ESCAPE)
		flag = false;
	return escMsg;
}
}
