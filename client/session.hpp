#pragma once

namespace sampde::session
{
// True when launched with multiplayer args (-n and -h).
bool hasServer();
// Sets the classic connecting camera, hides HUD/radar/ped, and streams the scene around the camera.
void enterConnecting();
// Reads -n/-h/-p/-z from the command line and connects. False when not launched for multiplayer.
bool start();
// Game thread, once per frame.
void tick();
}
