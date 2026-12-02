#pragma once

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
}
