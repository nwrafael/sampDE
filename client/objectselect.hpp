#pragma once

#include <client.hpp>

#include <windows.h>

// SelectObject / CancelEdit: picking server objects with the cursor, like samp.dll.
namespace sampde::objectselect
{
void registerHandlers(net::Client& client);
void reset();
void tick(); // game thread, after labels::tick
bool active();
bool cursor(); // cursor shown; holding Sprint frees the camera instead
bool handleMessage(HWND window, UINT msg, WPARAM wParam, LPARAM lParam); // window thread
}
