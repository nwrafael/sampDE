#pragma once

#include <client.hpp>
#include <windows.h>

#include <optional>

namespace sampde::menu
{
struct Event
{
	bool selected; // true = MenuSelect(row), false = MenuQuit
	uint8_t row;
};

// Game thread.
void registerHandlers(net::Client& client);
void reset();
void draw();
std::optional<Event> takeEvent();

// Window thread.
bool active();
bool handleMessage(HWND window, UINT msg, WPARAM wParam, LPARAM lParam);
}
