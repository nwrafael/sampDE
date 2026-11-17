#pragma once

namespace sampde::session
{
// Reads -n/-h/-p/-z from the command line and connects. False when not launched for multiplayer.
bool start();
// Game thread, once per frame.
void tick();
}
