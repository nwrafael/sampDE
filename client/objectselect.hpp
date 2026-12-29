#pragma once

#include <client.hpp>

#include <windows.h>

// SelectObject / EditObject / CancelEdit: picking and moving server objects with the cursor, like samp.dll.
namespace sampde::objectselect
{
void registerHandlers(net::Client& client);
void reset();
void tick(); // game thread, after labels::tick
bool active(); // selecting or editing
bool isEditingObject(uint16_t id); // currently editing a world/player object with this ID
bool cursor(); // cursor shown; holding Sprint frees the camera instead
bool handleMessage(HWND window, UINT msg, WPARAM wParam, LPARAM lParam); // window thread
void draw(); // render thread, inside the UI frame
}
