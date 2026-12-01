#pragma once

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace sampde::scoreboard
{
struct Entry
{
	uint16_t id;
	std::string name;
	uint32_t color; // RGBA
	int32_t score;
	uint32_t ping;
};

// Game thread.
void update(std::string hostname, std::vector<Entry> entries, int localId = -1);
void reset();
int takeClicked(); // player id double-clicked, or -1

// Render thread, inside the UI frame.
void draw();

// Window thread, UI mutex held. True when the message must not reach the game.
bool handleMessage(HWND window, UINT msg, WPARAM wParam, LPARAM lParam);
void close();
bool active();
}
