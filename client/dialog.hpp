#pragma once

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace sampde::dialog
{
struct Response
{
	int16_t id;
	bool button1;
	int16_t listItem;
	std::string text;
};

// Game thread. A negative id hides the open dialog.
void show(int16_t id, uint8_t style, std::string title, std::string button1, std::string button2, std::string body);
std::vector<Response> takeResponses();

// Render thread, inside the UI frame.
void draw();

// Window thread, UI mutex held. True when the message must not reach the game.
bool handleMessage(HWND window, UINT msg, WPARAM wParam, LPARAM lParam);
bool active();
bool isLocal();
// F1 SA-MP help dialog: opens if no dialog is open, closes if the local help dialog is open.
bool toggleHelp();
}
