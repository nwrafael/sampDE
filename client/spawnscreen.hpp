#pragma once

#include <windows.h>

// SA-MP class selection: << Spawn >> buttons, arrow keys and Shift.
namespace sampde::spawnscreen
{
enum class Action { None, Previous, Next, Spawn };

// Game thread.
void show(bool visible);
Action takeAction();

// Render thread, inside the UI frame.
void draw();

// Window thread, UI mutex held. True when the message must not reach the game.
bool handleMessage(UINT msg, WPARAM wParam, LPARAM lParam);
bool active();
}
