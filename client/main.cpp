#include "game.hpp"
#include "log.hpp"
#include "session.hpp"

#include <windows.h>

namespace
{
using namespace sampde;

// What main.scm would do before the story starts: player, scene, camera, control.
void setupWorld()
{
	constexpr float x = 2488.56f, y = -1666.86f, z = 13.38f;
	int32_t player = 0;
	game::command(0x0053, { 0, x, y, z, &player }); // CREATE_PLAYER
	game::command(0x03CB, { x, y, z });             // LOAD_SCENE
	game::command(0x0373);                          // SET_CAMERA_BEHIND_PLAYER
	game::command(0x01B4, { player, 1 });           // SET_PLAYER_CONTROL
	game::command(0x016A, { 1000, 1 });             // DO_FADE in
	log("world set up, player %d", player);
}

void tick()
{
	static bool ready;
	if (!ready)
	{
		ready = true;
		setupWorld();
		if (!session::start())
			log("no server given; single player world only");
	}
	session::tick();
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
