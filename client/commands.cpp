#include "commands.hpp"

#include "audiostream.hpp"
#include "chat.hpp"
#include "config.hpp"
#include "deathwindow.hpp"
#include "far_objects.hpp"
#include "game.hpp"
#include "labels.hpp"
#include "log.hpp"
#include "map_cache.hpp"
#include "minimap_overlay.hpp"
#include "render.hpp"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <iterator>
#include <mutex>
#include <string_view>

namespace sampde::commands
{
namespace
{
	constexpr uint32_t InfoColor = 0xA9C4E4FF;

	std::atomic<bool> audioMessages { true };
	std::atomic<bool> headMove { true };
	std::atomic<bool> objectLighting { true };
	std::atomic<bool> clickableTextDrawDebug { false };
	std::mutex netStatsMtx;
	bool hasServerNetStats = false;
	net::Client::NetStats serverNetStats {};
	uint8_t testDwIndex = 0;

	std::string lowerAscii(std::string_view s)
	{
		std::string out(s);
		for (char& c : out)
			c = char(std::tolower(static_cast<unsigned char>(c)));
		return out;
	}

	std::string_view trimSpaces(std::string_view s)
	{
		while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
			s.remove_prefix(1);
		while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
			s.remove_suffix(1);
		return s;
	}

	bool parseInt(std::string_view s, int& out)
	{
		s = trimSpaces(s);
		if (s.empty())
			return false;
		const char* begin = s.data();
		const char* end = begin + s.size();
		auto [ptr, ec] = std::from_chars(begin, end, out);
		return ec == std::errc {} && ptr == end;
	}

	bool appendLine(const wchar_t* filename, const char* line)
	{
		const auto dir = chat::userDir();
		if (dir.empty())
			return false;
		FILE* f = nullptr;
		if (_wfopen_s(&f, (dir / filename).c_str(), L"at") != 0 || !f)
			return false;
		std::fputs(line, f);
		std::fputc('\n', f);
		std::fclose(f);
		return true;
	}

	bool readPose(bool& inVehicle, int32_t& model, float& x, float& y, float& z, float& angle, int32_t& color1, int32_t& color2)
	{
		const int32_t ped = game::localPed();
		if (ped == -1 || !game::pedPtr(ped))
			return false;
		if (game::command(0x00DF, { ped })) // IS_CHAR_IN_ANY_CAR
		{
			int32_t car = -1;
			game::command(0x03C0, { ped, &car }); // STORE_CAR_CHAR_IS_IN_NO_SAVE
			if (car == -1 || !game::vehiclePtr(car))
				return false;
			inVehicle = true;
			game::command(0x0441, { car, &model });          // GET_CAR_MODEL
			game::command(0x00AA, { car, &x, &y, &z });      // GET_CAR_COORDINATES
			game::command(0x0174, { car, &angle });          // GET_CAR_HEADING
			game::command(0x03F3, { car, &color1, &color2 }); // GET_CAR_COLOURS
			return true;
		}
		inVehicle = false;
		game::command(0x0665, { ped, &model });    // GET_CHAR_MODEL
		game::command(0x00A0, { ped, &x, &y, &z }); // GET_CHAR_COORDINATES
		game::command(0x0172, { ped, &angle });    // GET_CHAR_HEADING
		return true;
	}

	void savePosition(std::string_view comment)
	{
		bool inVehicle = false;
		int32_t model = 0, c1 = 0, c2 = 0;
		float x = 0, y = 0, z = 0, angle = 0;
		if (!readPose(inVehicle, model, x, y, z, angle, c1, c2))
			return;
		char line[512];
		const std::string_view c = trimSpaces(comment);
		if (inVehicle)
			std::snprintf(line, sizeof(line), "AddStaticVehicle(%d, %.4f, %.4f, %.4f, %.4f, %d, %d); // %.*s", model, x, y, z, angle, c1, c2,
				int(c.size()), c.data());
		else
			std::snprintf(line, sizeof(line), "AddPlayerClass(%d, %.4f, %.4f, %.4f, %.4f, 0, 0, 0, 0, 0, 0); // %.*s", model, x, y, z, angle,
				int(c.size()), c.data());
		if (appendLine(L"savedpositions.txt", line))
			chat::add(inVehicle ? "-> InVehicle position saved" : "-> OnFoot position saved", InfoColor);
		else
			chat::add("-> Failed to save position", InfoColor);
	}

	void saveRaw(std::string_view comment)
	{
		bool inVehicle = false;
		int32_t model = 0, c1 = 0, c2 = 0;
		float x = 0, y = 0, z = 0, angle = 0;
		if (!readPose(inVehicle, model, x, y, z, angle, c1, c2))
			return;
		char line[512];
		const std::string_view c = trimSpaces(comment);
		if (c.empty())
			std::snprintf(line, sizeof(line), "%.4f, %.4f, %.4f, %.4f", x, y, z, angle);
		else
			std::snprintf(line, sizeof(line), "%.4f, %.4f, %.4f, %.4f ; %.*s", x, y, z, angle, int(c.size()), c.data());
		if (appendLine(L"rawpositions.txt", line))
			chat::add("-> Raw position saved", InfoColor);
		else
			chat::add("-> Failed to save raw position", InfoColor);
	}
}

bool handle(const std::string& text, net::Client& client)
{
	if (text.empty() || text[0] != '/')
		return false;

	const std::string_view sv(text);
	const size_t sep = sv.find(' ');
	const std::string cmd = lowerAscii(sv.substr(0, sep));
	const std::string_view arg = sep == std::string_view::npos ? std::string_view {} : sv.substr(sep + 1);

	if (cmd == "/q" || cmd == "/quit")
	{
		map_cache::flushAndShutdown();
		client.disconnect();
		TerminateProcess(GetCurrentProcess(), 0);
		return true;
	}
	if (cmd == "/save")
	{
		savePosition(arg);
		return true;
	}
	if (cmd == "/rs")
	{
		saveRaw(arg);
		return true;
	}
	if (cmd == "/pagesize")
	{
		int n = 0;
		if (!parseInt(arg, n) || n < config::MinPageSize || n > config::MaxPageSize)
			chat::add("-> Valid pagesize: 10-20", InfoColor);
		else
		{
			chat::setPageSize(n);
			config::setInt("pagesize", n);
			chat::add("-> Pagesize: " + std::to_string(n), InfoColor);
		}
		return true;
	}
	if (cmd == "/fontsize")
	{
		int n = 0;
		if (!parseInt(arg, n) || n < config::MinFontSize || n > config::MaxFontSize)
			chat::add("-> Valid fontsize: -3 to 5", InfoColor);
		else
		{
			chat::setFontSize(n);
			config::setInt("fontsize", n);
			chat::add("-> Fontsize: " + std::to_string(n), InfoColor);
		}
		return true;
	}
	if (cmd == "/timestamp")
	{
		const bool on = chat::toggleTimestamp();
		config::setBool("timestamp", on);
		chat::add(on ? "-> Timestamp enabled" : "-> Timestamp disabled", InfoColor);
		return true;
	}
	if (cmd == "/fpslimit")
	{
		int n = 0;
		if (!parseInt(arg, n) || n < config::MinFpsLimit || n > config::MaxFpsLimit)
			chat::add("-> FrameLimiter: Valid values are 20-90", InfoColor);
		else
		{
			render::setFpsLimit(n);
			config::setInt("fpslimit", n);
			chat::add("-> FrameLimiter: " + std::to_string(n), InfoColor);
		}
		return true;
	}
	if (cmd == "/dl")
	{
		const bool on = labels::toggleVehicleDebug();
		log("commands: /dl %s", on ? "on" : "off");
		return true;
	}
	if (cmd == "/audiomsg")
	{
		const bool on = !audioMessages.load(std::memory_order_relaxed);
		audioMessages.store(on, std::memory_order_relaxed);
		config::setBool("audiomsgoff", !on);
		chat::add(on ? "-> Audio stream messages enabled" : "-> Audio stream messages disabled", InfoColor);
		return true;
	}
	if (cmd == "/rcon")
	{
		const std::string_view rcon = trimSpaces(arg);
		if (!rcon.empty())
			client.sendRconCommand(rcon);
		return true;
	}
	if (cmd == "/interior")
	{
		int32_t interior = 0;
		game::command(0x077E, { &interior }); // GET_AREA_VISIBLE
		chat::add("Current interior: " + std::to_string(interior), InfoColor);
		return true;
	}
	if (cmd == "/mem")
	{
		PROCESS_MEMORY_COUNTERS pmc {};
		pmc.cb = sizeof(pmc);
		if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)))
		{
			char buf[96];
			std::snprintf(buf, sizeof(buf), "Current memory usage: %llu KB",
				static_cast<unsigned long long>(pmc.WorkingSetSize / 1024));
			chat::add(buf, InfoColor);
		}
		return true;
	}
	if (cmd == "/headmove")
	{
		const bool on = !headMove.load(std::memory_order_relaxed);
		headMove.store(on, std::memory_order_relaxed);
		config::setBool("disableheadmove", !on);
		chat::add(on ? "-> Head movements enabled" : "-> Head movements disabled", InfoColor);
		return true;
	}
	if (cmd == "/nametagstatus")
	{
		const bool on = labels::toggleNameTagStatus();
		config::setBool("nonametagstatus", !on);
		chat::add(on ? "-> Nametag status enabled" : "-> Nametag status disabled", InfoColor);
		return true;
	}
	if (cmd == "/cmpstat")
	{
		net::Client::NetStats st {};
		if (!client.stats(st))
		{
			chat::add("-> NetStats: not connected", InfoColor);
		}
		else
		{
			char buf[192];
			std::snprintf(buf, sizeof(buf),
				"-> NetStats: sent %u pkts (%llu KB, %u resends) | recv %u pkts (%llu KB) | %.1f kbps",
				st.packetsSent, static_cast<unsigned long long>(st.bytesSent / 1024), st.messageResends,
				st.packetsReceived, static_cast<unsigned long long>(st.bytesReceived / 1024),
				st.bitsPerSecond / 1000.0);
			chat::add(buf, InfoColor);

			net::Client::NetStats srv {};
			bool haveSrv = false;
			{
				std::lock_guard lock(netStatsMtx);
				haveSrv = hasServerNetStats;
				srv = serverNetStats;
			}
			if (haveSrv)
			{
				std::snprintf(buf, sizeof(buf),
					"-> Server NetStats: sent %u pkts (%llu KB, %u resends) | recv %u pkts (%llu KB) | %.1f kbps",
					srv.packetsSent, static_cast<unsigned long long>(srv.bytesSent / 1024), srv.messageResends,
					srv.packetsReceived, static_cast<unsigned long long>(srv.bytesReceived / 1024),
					srv.bitsPerSecond / 1000.0);
				chat::add(buf, InfoColor);
			}
		}
		return true;
	}
	if (cmd == "/logurls")
	{
		const bool on = !audiostream::logUrlsEnabled();
		audiostream::setLogUrlsEnabled(on);
		chat::add(on ? "-> Audio stream URL logging enabled" : "-> Audio stream URL logging disabled", InfoColor);
		log("commands: /logurls %s", on ? "on" : "off");
		return true;
	}
	if (cmd == "/togobjlight")
	{
		const bool on = !objectLighting.load(std::memory_order_relaxed);
		objectLighting.store(on, std::memory_order_relaxed);
		chat::add(on ? "-> Object lighting enabled" : "-> Object lighting disabled", InfoColor);
		log("commands: /togobjlight %s", on ? "on" : "off");
		return true;
	}
	if (cmd == "/ctd")
	{
		const bool on = !clickableTextDrawDebug.load(std::memory_order_relaxed);
		clickableTextDrawDebug.store(on, std::memory_order_relaxed);
		chat::add(on ? "-> Clickable textdraw debug enabled" : "-> Clickable textdraw debug disabled", InfoColor);
		log("commands: /ctd %s", on ? "on" : "off");
		return true;
	}
	if (cmd == "/custommap" || cmd == "/minimap")
	{
		const bool on = minimap_overlay::toggleEnabled();
		config::setBool("custommap", on);
		chat::add(on ? "-> Custom minimap overlay enabled" : "-> Custom minimap overlay disabled", InfoColor);
		log("commands: %s %s", cmd.c_str(), on ? "on" : "off");
		return true;
	}
	if (cmd == "/mapcache")
	{
		const std::string sub = lowerAscii(trimSpaces(arg));
		if (sub.empty() || sub == "status")
		{
			const map_cache::Status st = map_cache::status();
			const char* vwStr = st.vwState == map_cache::VwState::ConfirmedMainVw ? "MainVW"
				: st.vwState == map_cache::VwState::SuspendedOtherVw ? "Suspended" : "Unknown";
			char buf[224];
			std::snprintf(buf, sizeof(buf),
				"-> MapCache [%s]: %u cached (%u live) | VW: %s | R: %.0fm | evicted: %u | disk: %.1f KB",
				st.enabled ? "ON" : "OFF", st.totalCached, st.activeLiveMatched, vwStr,
				st.observedStreamRadius, st.evictedThisSession, st.diskBytes / 1024.0);
			chat::add(buf, InfoColor);
		}
		else if (sub == "on" || sub == "off")
		{
			const bool on = (sub == "on");
			map_cache::setEnabled(on);
			config::setBool("mapcache", on);
			chat::add(on ? "-> Persistent map cache enabled" : "-> Persistent map cache disabled", InfoColor);
			log("commands: /mapcache %s", on ? "on" : "off");
		}
		else if (sub == "clear")
		{
			map_cache::clearActiveServerCache();
			chat::add("-> Active server map cache cleared", InfoColor);
			log("commands: /mapcache clear");
		}
		else
		{
			chat::add("-> Usage: /mapcache [on|off|status|clear]", InfoColor);
		}
		return true;
	}
	if (cmd == "/farobjects")
	{
		const std::string sub = lowerAscii(trimSpaces(arg));
		if (sub.empty())
		{
			const bool on = !far_objects::enabled();
			far_objects::setEnabled(on);
			config::setBool("farobjects", on);
			chat::add(on ? "-> 3D far objects enabled" : "-> 3D far objects disabled", InfoColor);
			log("commands: /farobjects %s", on ? "on" : "off");
		}
		else if (sub == "on" || sub == "off")
		{
			const bool on = (sub == "on");
			far_objects::setEnabled(on);
			config::setBool("farobjects", on);
			chat::add(on ? "-> 3D far objects enabled" : "-> 3D far objects disabled", InfoColor);
			log("commands: /farobjects %s", on ? "on" : "off");
		}
		else if (sub == "status")
		{
			const far_objects::Status st = far_objects::status();
			char buf[224];
			std::snprintf(buf, sizeof(buf),
				"-> FarObjects [%s%s]: %u instances | %u buckets | dist: %dm | pending loads: %u | meshes: %u",
				st.enabled ? "ON" : "OFF", st.vwSuspended ? "/VW-Paused" : "",
				st.activeInstances, st.bucketCount, st.farDistMeters, st.pendingModelLoads, st.cachedMeshes);
			chat::add(buf, InfoColor);
		}
		else if (int dist = 0; parseInt(sub, dist) && dist >= config::MinFarObjectsDist && dist <= config::MaxFarObjectsDist)
		{
			far_objects::setFarDistanceMeters(dist);
			config::setInt("farobjects_dist", dist);
			chat::add("-> Far objects draw distance: " + std::to_string(dist) + "m", InfoColor);
			log("commands: /farobjects dist=%d", dist);
		}
		else
		{
			chat::add("-> Usage: /farobjects [on|off|300..2000|status]", InfoColor);
		}
		return true;
	}
	if (cmd == "/skinvar")
	{
		auto splitArgs = [](std::string_view s, std::string_view& first, std::string_view& second, std::string_view& rest) {
			s = trimSpaces(s);
			first = second = rest = {};
			if (s.empty())
				return;
			const size_t sp1 = s.find_first_of(" \t");
			if (sp1 == std::string_view::npos)
			{
				first = s;
				return;
			}
			first = s.substr(0, sp1);
			s = trimSpaces(s.substr(sp1 + 1));
			if (s.empty())
				return;
			const size_t sp2 = s.find_first_of(" \t");
			if (sp2 == std::string_view::npos)
			{
				second = s;
				return;
			}
			second = s.substr(0, sp2);
			rest = trimSpaces(s.substr(sp2 + 1));
		};

		auto printUsage = [](int32_t maxIdx) {
			char buf[192];
			if (maxIdx > 0)
				std::snprintf(buf, sizeof(buf),
					"-> Usage: /skinvar <0..%d|reset>  or  /skinvar <skinId> <0..N-1|reset>  or  /skinvar reset all", maxIdx);
			else
				std::snprintf(buf, sizeof(buf),
					"-> Usage: /skinvar <0..N-1|reset>  or  /skinvar <skinId> <0..N-1|reset>  or  /skinvar reset all");
			chat::add(buf, InfoColor);
		};

		auto getLocalSkin = []() -> int32_t {
			const int32_t ped = game::localPed();
			if (ped == -1 || !game::pedPtr(ped))
				return -1;
			int32_t model = -1;
			game::command(0x0665, { ped, &model }); // GET_CHAR_MODEL
			return model;
		};

		std::string_view tok1, tok2, rest;
		splitArgs(arg, tok1, tok2, rest);

		if (tok1.empty())
		{
			const int32_t ped = game::localPed();
			const int32_t skinId = getLocalSkin();
			if (skinId < 0)
			{
				chat::add("-> Local ped not spawned yet.", InfoColor);
				printUsage(0);
				return true;
			}
			const int32_t rawCount = game::pedSkinVariationCount(ped);
			const int32_t count = rawCount > 0 ? rawCount : 1;
			const auto saved = config::skinVariation(skinId);
			const int32_t active = saved ? std::clamp(*saved, 0, count - 1) : 0;
			char buf[192];
			if (count == 1)
				std::snprintf(buf, sizeof(buf), "-> Skin %d: variation default (0) (1 variation: 0)", skinId);
			else if (active == 0)
				std::snprintf(buf, sizeof(buf), "-> Skin %d: variation default (0) (%d variations: 0..%d)", skinId, count, count - 1);
			else
				std::snprintf(buf, sizeof(buf), "-> Skin %d: variation %d (%d variations: 0..%d)", skinId, active, count, count - 1);
			chat::add(buf, InfoColor);
			printUsage(count - 1);
			return true;
		}

		if (!rest.empty())
		{
			printUsage(0);
			return true;
		}

		const std::string low1 = lowerAscii(tok1);
		const std::string low2 = lowerAscii(tok2);

		// /skinvar reset  or  /skinvar reset all
		if (low1 == "reset")
		{
			if (low2 == "all")
			{
				config::clearAllSkinVariations();
				const int32_t refreshed = game::refreshSkinVariations(-1);
				chat::add("-> All skin variations reset to default (0).", InfoColor);
				log("commands: /skinvar reset all (refreshed=%d)", refreshed);
				return true;
			}
			if (!low2.empty())
			{
				printUsage(0);
				return true;
			}
			const int32_t skinId = getLocalSkin();
			if (skinId < 0)
			{
				chat::add("-> Local ped not spawned yet.", InfoColor);
				return true;
			}
			config::clearSkinVariation(skinId);
			const int32_t refreshed = game::refreshSkinVariations(skinId);
			char buf[128];
			std::snprintf(buf, sizeof(buf), "-> Skin %d variation reset to default (0).", skinId);
			chat::add(buf, InfoColor);
			log("commands: /skinvar reset skin=%d (refreshed=%d)", skinId, refreshed);
			return true;
		}

		// /skinvar <index> (single-argument form for local player's current skin)
		if (tok2.empty())
		{
			int idx = 0;
			if (!parseInt(tok1, idx))
			{
				printUsage(0);
				return true;
			}
			const int32_t ped = game::localPed();
			const int32_t skinId = getLocalSkin();
			if (skinId < 0)
			{
				chat::add("-> Local ped not spawned yet.", InfoColor);
				return true;
			}
			if (idx == -1)
			{
				config::clearSkinVariation(skinId);
				const int32_t refreshed = game::refreshSkinVariations(skinId);
				char buf[128];
				std::snprintf(buf, sizeof(buf), "-> Skin %d variation reset to default (0).", skinId);
				chat::add(buf, InfoColor);
				log("commands: /skinvar -1 skin=%d (refreshed=%d)", skinId, refreshed);
				return true;
			}
			const int32_t rawCount = game::pedSkinVariationCount(ped);
			const int32_t count = rawCount > 0 ? rawCount : 1;
			if (count <= 1)
			{
				if (idx == 0)
				{
					config::clearSkinVariation(skinId);
					game::refreshSkinVariations(skinId);
				}
				char buf[128];
				std::snprintf(buf, sizeof(buf), "-> Skin %d has 1 variation (valid: 0).", skinId);
				chat::add(buf, InfoColor);
				return true;
			}
			if (idx < 0 || idx >= count)
			{
				char buf[128];
				std::snprintf(buf, sizeof(buf), "-> Skin %d has %d variations (valid: 0..%d).", skinId, count, count - 1);
				chat::add(buf, InfoColor);
				return true;
			}
			if (idx == 0)
				config::clearSkinVariation(skinId);
			else
				config::setSkinVariation(skinId, idx);
			const int32_t refreshed = game::refreshSkinVariations(skinId);
			char buf[128];
			if (idx == 0)
				std::snprintf(buf, sizeof(buf), "-> Skin %d variation set to default (0).", skinId);
			else
				std::snprintf(buf, sizeof(buf), "-> Skin %d variation set to %d.", skinId, idx);
			chat::add(buf, InfoColor);
			log("commands: /skinvar skin=%d var=%d (refreshed=%d)", skinId, idx, refreshed);
			return true;
		}

		// /skinvar <skinId> <index|reset>
		int skinId = 0;
		if (!parseInt(tok1, skinId))
		{
			printUsage(0);
			return true;
		}
		if (!game::isValidSkin(skinId))
		{
			char buf[128];
			std::snprintf(buf, sizeof(buf), "-> Invalid skin ID: %d (valid: %d..%d, excluding %d).",
				skinId, config::MinSkinId, config::MaxSkinId, config::InvalidSkinId);
			chat::add(buf, InfoColor);
			return true;
		}
		int idx = 0;
		const bool isReset = (low2 == "reset") || (parseInt(tok2, idx) && idx == -1);
		if (isReset)
		{
			config::clearSkinVariation(skinId);
			const int32_t refreshed = game::refreshSkinVariations(skinId);
			char buf[128];
			std::snprintf(buf, sizeof(buf), "-> Skin %d variation reset to default (0).", skinId);
			chat::add(buf, InfoColor);
			log("commands: /skinvar %d reset (refreshed=%d)", skinId, refreshed);
			return true;
		}
		if (!parseInt(tok2, idx))
		{
			printUsage(0);
			return true;
		}
		const int32_t count = game::skinVariationCount(skinId);
		if (count > 0)
		{
			if (count == 1 && idx != 0)
			{
				char buf[128];
				std::snprintf(buf, sizeof(buf), "-> Skin %d has 1 variation (valid: 0).", skinId);
				chat::add(buf, InfoColor);
				return true;
			}
			if (idx < 0 || idx >= count)
			{
				char buf[128];
				std::snprintf(buf, sizeof(buf), "-> Skin %d has %d variations (valid: 0..%d).", skinId, count, count - 1);
				chat::add(buf, InfoColor);
				return true;
			}
			if (idx == 0)
				config::clearSkinVariation(skinId);
			else
				config::setSkinVariation(skinId, idx);
			const int32_t refreshed = game::refreshSkinVariations(skinId);
			char buf[128];
			if (idx == 0)
				std::snprintf(buf, sizeof(buf), "-> Skin %d variation set to default (0).", skinId);
			else
				std::snprintf(buf, sizeof(buf), "-> Skin %d variation set to %d.", skinId, idx);
			chat::add(buf, InfoColor);
			log("commands: /skinvar %d %d (refreshed=%d)", skinId, idx, refreshed);
			return true;
		}
		if (idx < 0 || idx > config::MaxSkinVariationIndex)
		{
			char buf[128];
			std::snprintf(buf, sizeof(buf), "-> Invalid variation index (valid: 0..%d, or reset).", config::MaxSkinVariationIndex);
			chat::add(buf, InfoColor);
			return true;
		}
		if (idx == 0)
		{
			config::clearSkinVariation(skinId);
			char buf[128];
			std::snprintf(buf, sizeof(buf), "-> Skin %d variation reset to default (0).", skinId);
			chat::add(buf, InfoColor);
		}
		else
		{
			config::setSkinVariation(skinId, idx);
			char buf[128];
			std::snprintf(buf, sizeof(buf), "-> Skin %d variation set to %d (will apply on spawn).", skinId, idx);
			chat::add(buf, InfoColor);
		}
		log("commands: /skinvar %d %d (deferred)", skinId, idx);
		return true;
	}
	if (cmd == "/testdw")
	{
		static constexpr uint8_t SampleReasons[] = { 24, 31, 30, 34, 51 };
		int reason = SampleReasons[testDwIndex++ % std::size(SampleReasons)];
		if (int parsed = 0; parseInt(arg, parsed) && parsed >= 0 && parsed <= 255)
			reason = parsed;
		deathwindow::add("Killer_Test", 0x33AA33FF, "Victim_Test", 0xAA3333FF, uint8_t(reason));
		return true;
	}
	return false;
}

bool audioMessagesEnabled()
{
	return audioMessages.load(std::memory_order_relaxed);
}

void setAudioMessagesEnabled(bool enabled)
{
	audioMessages.store(enabled, std::memory_order_relaxed);
}

void setHeadMoveEnabled(bool enabled)
{
	headMove.store(enabled, std::memory_order_relaxed);
}

void setServerNetStats(const net::Client::NetStats& stats)
{
	std::lock_guard lock(netStatsMtx);
	serverNetStats = stats;
	hasServerNetStats = true;
}

void clearServerNetStats()
{
	std::lock_guard lock(netStatsMtx);
	serverNetStats = {};
	hasServerNetStats = false;
}
}
