#include "game.hpp"
#include "log.hpp"

#include <windows.h>

namespace
{
using namespace sampde;

void tick()
{
	static ULONGLONG next;
	if (GetTickCount64() < next)
		return;
	next = GetTickCount64() + 2000;

	int32_t ped = -1;
	float x = 0, y = 0, z = 0;
	game::command(0x01F5, { 0, &ped });
	game::command(0x00A0, { ped, &x, &y, &z });
	log("player ped %d at %.2f %.2f %.2f", ped, x, y, z);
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
