#pragma once

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace sampde::chat
{
// Game thread.
void gameTick();
void add(std::string text, uint32_t rgba = 0xFFFFFFFF);
std::vector<std::string> takeOutgoing();
std::filesystem::path userDir();
void setPageSize(int size);
void setFontSize(int size);
void setFontStyle(std::string face, int weight);
void setTimestamp(bool enabled);
bool toggleTimestamp();

// Render thread, inside the UI frame.
void loadFont(float screenHeight);
void draw();

// Window thread, UI mutex held. True when the message must not reach the game.
bool handleMessage(HWND window, UINT msg, WPARAM wParam, LPARAM lParam);
bool inputOpen();
// UI mutex held. The pause menu is open or opening (or a long load stopped the game): SA-MP's UI hides.
bool paused();
}
