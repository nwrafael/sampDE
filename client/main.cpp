#include "audiostream.hpp"
#include "chat.hpp"
#include "commands.hpp"
#include "config.hpp"
#include "custom_models.hpp"
#include "far_objects.hpp"
#include "game.hpp"
#include "gametext.hpp"
#include "input.hpp"
#include "labels.hpp"
#include "loadscreen.hpp"
#include "loadwindow.hpp"
#include "log.hpp"
#include "map_cache.hpp"
#include "menu.hpp"
#include "minimap_overlay.hpp"
#include "render.hpp"
#include "session.hpp"
#include "slotmap.hpp"
#include "textdraw.hpp"

#include <windows.h>

#include <filesystem>

namespace
{
using namespace sampde;

// What main.scm would do before the story starts, minus everything SA-MP's world doesn't have.
void setupWorld(bool multiplayer)
{
	int32_t player = 0;
	if (multiplayer)
		game::command(0x0053, { 0, 1093.0f, -2036.0f, 90.0f, &player }); // CREATE_PLAYER
	else
		game::command(0x0053, { 0, 2488.56f, -1666.86f, 13.38f, &player }); // CREATE_PLAYER
	game::command(0x0629, { 181, 4 });                                      // SET_INT_STAT (CITIES_PASSED)
	game::command(0x01F0, { 0 });                                           // SET_MAX_WANTED_LEVEL
	game::command(0x0110, { player });                                      // CLEAR_WANTED_LEVEL
	game::command(0x01F7, { player, 1 });                                   // SET_POLICE_IGNORE_PLAYER
	game::setWantedLevel(0);
	game::command(0x03DE, { 0.0f });                                        // SET_PED_DENSITY_MULTIPLIER
	game::command(0x01EB, { 0.0f });                                        // SET_CAR_DENSITY_MULTIPLIER
	game::command(0x06D0, { 0 });                                           // SWITCH_RANDOM_TRAINS / car generators flag
	if (multiplayer)
	{
		session::enterConnecting();
	}
	else
	{
		game::command(0x0373);                // SET_CAMERA_BEHIND_PLAYER
		game::command(0x01B4, { player, 1 }); // SET_PLAYER_CONTROL
		game::command(0x016A, { 1000, 1 });   // DO_FADE in
	}
	log("world set up, player %d (mp=%d)", player, int(multiplayer));
	loadscreen::progress(65.0f, 98.0f, 8.0f);
}

void tick()
{
	static int phase;
	static int settleFrames;
	if (phase == 0)
	{
		custom_models::ensureRegistered();
		game::ensureStorySkinsRegistered();
		if (session::hasServer())
		{
			setupWorld(true);
			phase = 1;
			return;
		}
		setupWorld(false);
		game::setZoneNames(true), game::setClock(true), log("no server given; single player world only");
		render::setLoadingCover(false);
		phase = 2;
	}
	else if (phase == 1)
	{
		if (++settleFrames < 5)
			return;
		session::start();
		game::command(0x016A, { 0, 1 }); // DO_FADE in
		phase = 2;
		return;
	}
	else if (phase == 2)
	{
		render::setLoadingCover(false);
		phase = 3;
	}
	chat::gameTick();
	session::tick();
}

void drawHud()
{
	{
		std::lock_guard lock(render::uiMutex);
		if (chat::paused() || render::hudSuppressed())
			return;
	}
	textdraw::draw();
	menu::draw();
	gametext::draw();
}

void loadConfig()
{
	const auto dir = chat::userDir();
	const auto cfgPath = dir.empty() ? std::filesystem::path {} : dir / L"sa-mp.cfg";
	const config::Settings cfg = config::load(cfgPath);
	chat::setPageSize(cfg.pageSize);
	chat::setFontSize(cfg.fontSize);
	chat::setTimestamp(cfg.timestamp);
	chat::setFontStyle(cfg.fontFace, cfg.fontWeight);
	if (cfg.fpsLimit > 0)
		render::setFpsLimit(cfg.fpsLimit);
	commands::setAudioMessagesEnabled(!cfg.audioMsgOff);
	commands::setHeadMoveEnabled(!cfg.disableHeadMove);
	labels::setNameTagStatus(!cfg.noNameTagStatus);
	audiostream::setProxyDisabled(cfg.audioProxyOff);
	minimap_overlay::setEnabled(cfg.customMap);
	map_cache::setEnabled(cfg.mapCache);
	map_cache::setTtlDays(cfg.mapCacheTtlDays);
	far_objects::setEnabled(cfg.farObjects);
	far_objects::setFarDistanceMeters(cfg.farObjectsDist);
	log("config: loaded (pagesize=%d fontsize=%d timestamp=%d fpslimit=%d headmove=%d audiomsg=%d nametagstatus=%d audioproxyoff=%d custommap=%d mapcache=%d ttl=%d farobjects=%d fardist=%d font=%s weight=%d)",
		cfg.pageSize, cfg.fontSize, int(cfg.timestamp), cfg.fpsLimit, int(!cfg.disableHeadMove),
		int(!cfg.audioMsgOff), int(!cfg.noNameTagStatus), int(cfg.audioProxyOff), int(cfg.customMap),
		int(cfg.mapCache), cfg.mapCacheTtlDays, int(cfg.farObjects), cfg.farObjectsDist,
		cfg.fontFace.c_str(), cfg.fontWeight);
}

std::filesystem::path dllDir;

void loadSlotmap()
{
	std::filesystem::path candidates[3];
	size_t count = 0;
	if (!dllDir.empty())
	{
		candidates[count++] = dllDir / L"models" / L"sampde_slotmap.dat";
		candidates[count++] = dllDir / L"sampde_slotmap.dat";
	}
	wchar_t exePath[MAX_PATH] {};
	if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0)
		candidates[count++] = std::filesystem::path(exePath).parent_path() / L".." / L".." / L"Content" / L"Paks" / L"~mods" / L"sampde_slotmap.dat";

	for (size_t i = 0; i < count; ++i)
	{
		std::error_code ec;
		if (std::filesystem::exists(candidates[i], ec) && slotmap::loadFromFile(candidates[i]))
		{
			log("slotmap: loaded %zu vanilla entries from %ls", slotmap::entryCount(), candidates[i].c_str());
			return;
		}
	}
	log("slotmap: sampde_slotmap.dat not found, using reverse fallback");
}

void attach(HMODULE self)
{
	wchar_t path[MAX_PATH] {};
	const DWORD len = GetModuleFileNameW(self, path, MAX_PATH);
	if (len > 0 && len < MAX_PATH)
	{
		dllDir = std::filesystem::path(path).parent_path();
		std::filesystem::path logPath(path);
		logPath.replace_extension(L".log");
		_wfopen_s(&logFile, logPath.c_str(), L"w");
	}
	log("sampDE loaded into %ls", GetCommandLineW());
	loadscreen::progress(0.0f, 30.0f, 15.0f);
	loadwindow::open();

	if (!game::init())
	{
		loadwindow::close();
		log("game init failed: unsupported game build");
		return;
	}
	render::setLoadingCover(true);
	custom_models::init();
	game::onEarlyInit = [] {
		loadConfig();
		loadSlotmap();
		render::init();
	};
	game::onScriptsProcess = tick;
	game::onHudDraw = drawHud;
	game::onBridgeTick = session::bridgeTick;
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
