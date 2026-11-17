#pragma once

namespace sampde::input
{
// Hooks the user32 functions the game uses to capture the mouse.
bool init();
// While released the system cursor is free and visible and the game gets no mouse input.
void release(bool released);
}
