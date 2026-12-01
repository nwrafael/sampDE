#pragma once

#include <mutex>

namespace sampde::render
{
// Guards ImGui and UI state shared by the game, window and render threads. Recursive: ImGui's
// SetCapture/ReleaseCapture re-enter the window procedure.
inline std::recursive_mutex uiMutex;

// Hooks the D3D11/D3D12 swap chain (game thread, after the game created its device).
bool init();
void setLoadingCover(bool covered);
void setConnecting(bool active);
void setFpsLimit(int fps);
void wakeWindow();
}
