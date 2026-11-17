#pragma once

#include <mutex>

namespace sampde::render
{
// Guards ImGui and UI state shared by the game, window and render threads.
inline std::mutex uiMutex;

// Hooks the D3D11 swap chain (game thread, after the game created its device).
bool init();
}
