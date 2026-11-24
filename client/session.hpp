#pragma once

#include <cstdint>
#include <string>

namespace sampde::session
{
// Reads -n/-h/-p/-z from the command line; false without -n and -h.
bool launchArgs(std::string& name, std::string& host, uint16_t& port, std::string& password);
// True when launched with multiplayer args (-n and -h).
bool hasServer();
// Sets the classic connecting camera, hides HUD/radar/ped, and streams the scene around the camera.
void enterConnecting();
// Reads -n/-h/-p/-z from the command line and connects. False when not launched for multiplayer.
bool start();
// Game thread, once per frame.
void tick();
// UE bridge tick while the pause menu is open (CTheScripts::Process is paused).
void bridgeTick();
}
