#pragma once

#include <client.hpp>
#include <windows.h>

#include <vector>

namespace sampde::textdraw
{
// Game thread.
void registerHandlers(net::Client& client);
void reset();
void draw();
std::vector<int> takeClicked();

// Window thread.
bool selecting();
bool handleMessage(HWND window, UINT msg, WPARAM wParam, LPARAM lParam);
}
