#include "chat.hpp"
#include "game.hpp"
#include "gametext.hpp"
#include "input.hpp"
#include "log.hpp"
#include "menu.hpp"
#include "render.hpp"
#include "session.hpp"
#include "textdraw.hpp"

#include <windows.h>

namespace
{
using namespace sampde;

// What main.scm would do before the story starts, minus everything SA-MP's world doesn't have.
void setupWorld()
{
	int32_t player = 0;
	game::command(0x0053, { 0, 2488.56f, -1666.86f, 13.38f, &player }); // CREATE_PLAYER
	game::command(0x01F0, { 0 });                                         // SET_MAX_WANTED_LEVEL
	game::command(0x0110, { player });                                    // CLEAR_WANTED_LEVEL
	game::command(0x03DE, { 0.0f });                                      // SET_PED_DENSITY_MULTIPLIER
	game::command(0x01EB, { 0.0f });                                      // SET_CAR_DENSITY_MULTIPLIER
	game::command(0x0373);                                                // SET_CAMERA_BEHIND_PLAYER
	game::command(0x01B4, { player, 1 });                                 // SET_PLAYER_CONTROL
	game::command(0x016A, { 1000, 1 });                                   // DO_FADE in
	log("world set up, player %d", player);
}

void tick()
{
	static bool ready;
	if (!ready)
	{
		ready = true;
		render::init();
		setupWorld();
		if (!session::start())
			game::setZoneNames(true), game::setClock(true), log("no server given; single player world only");
	}
	chat::gameTick();
	session::tick();
}

void drawHud()
{
	textdraw::draw();
	menu::draw();
	gametext::draw();
}

void attach(HMODULE self)
{
	wchar_t path[MAX_PATH];
	const DWORD len = GetModuleFileNameW(self, path, MAX_PATH);
	wcscpy_s(path + len - 3, 4, L"log");
	_wfopen_s(&logFile, path, L"w");
	log("sampDE loaded into %ls", GetCommandLineW());

	if (!game::init())
	{
		log("game init failed: unsupported game build");
		return;
	}
	game::onScriptsProcess = tick;
	game::onHudDraw = drawHud;
	input::init();
}
}

BOOL WINAPI DllMain(HMODULE self, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH)
	{
		DisableThreadLibraryCalls(self);
		attach(self);
	}
	return TRUE;
}
