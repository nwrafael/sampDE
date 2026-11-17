#pragma once

#include <windows.h>

namespace sampde::input
{
// Hooks the user32 functions the game uses to capture the mouse.
bool init();
// While released the system cursor is free and visible and the game gets no mouse input.
void release(HWND window, bool released);
// Window thread, on mouse moves.
void confine();
}
