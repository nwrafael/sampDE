// SA-MP 0.3.7 death window: last 5 kills/deaths on the right side of the screen.
#include "deathwindow.hpp"

#include "encoding.hpp"
#include "render.hpp"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <utility>

namespace sampde::deathwindow
{
namespace
{
	using namespace net;

	constexpr size_t MaxEntries = 5;

	struct Entry
	{
		std::string killer, killee;
		ImU32 killerColor = 0, killeeColor = 0;
		const char* reason = "";
		uint8_t reasonId = 255;
	};

	std::array<Entry, MaxEntries> entries;
	size_t count;
	bool visible = true;
	PlayerLookup lookupPlayer;

	ImU32 rgba(uint32_t c)
	{
		return IM_COL32(c >> 24, (c >> 16) & 0xFF, (c >> 8) & 0xFF, 0xFF);
	}

	const char* reasonLabel(uint8_t reason)
	{
		switch (reason)
		{
		case 0: return "Fist";
		case 1: return "Knuckles";
		case 2: return "Golf Club";
		case 3: return "Nightstick";
		case 4: return "Knife";
		case 5: return "Bat";
		case 6: return "Shovel";
		case 7: return "Pool Cue";
		case 8: return "Katana";
		case 9: return "Chainsaw";
		case 10:
		case 11:
		case 12:
		case 13: return "Club";
		case 14: return "Flowers";
		case 15: return "Cane";
		case 16: return "Grenade";
		case 17: return "Tear Gas";
		case 18: return "Molotov";
		case 22: return "Colt 45";
		case 23: return "Silenced";
		case 24: return "Deagle";
		case 25: return "Shotgun";
		case 26: return "Sawnoff";
		case 27: return "Combat SG";
		case 28: return "Uzi";
		case 29: return "MP5";
		case 30: return "AK-47";
		case 31: return "M4";
		case 32: return "Tec-9";
		case 33: return "Rifle";
		case 34: return "Sniper";
		case 35: return "RPG";
		case 36: return "HS Rocket";
		case 37: return "Flamer";
		case 38: return "Minigun";
		case 39: return "Satchel";
		case 40: return "Bomb";
		case 41: return "Spraycan";
		case 42: return "Extinguisher";
		case 43: return "Camera";
		case 44: return "Night Vis";
		case 45: return "Thermal";
		case 46: return "Parachute";
		case 47: return "Pistol";
		case 49: return "Vehicle";
		case 50: return "Heli Blades";
		case 51: return "Explosion";
		case 53: return "Drowned";
		case 54: return "Splat";
		case 200: return "Connected";
		case 201: return "Left";
		default: return "Died";
		}
	}

	void outlined(ImDrawList* dl, ImFont* font, float size, ImVec2 pos, ImU32 color, const std::string& s)
	{
		const char* b = s.data();
		const char* e = b + s.size();
		for (const ImVec2 o : { ImVec2(-1, 0), ImVec2(1, 0), ImVec2(0, -1), ImVec2(0, 1) })
			dl->AddText(font, size, ImVec2(pos.x + o.x, pos.y + o.y), IM_COL32(0, 0, 0, 0xFF), b, e);
		dl->AddText(font, size, pos, color, b, e);
	}

	bool isConnectionIcon(uint8_t reason)
	{
		return reason == 200 || reason == 201;
	}

	void drawConnectionIcon(ImDrawList* dl, ImVec2 center, float size, bool connected)
	{
		const float x0 = std::floor(center.x - size * 0.5f);
		const float y0 = std::floor(center.y - size * 0.5f);
		const float u = size / 16.0f;
		const ImU32 black = IM_COL32(0, 0, 0, 0xFF);
		const ImU32 frameCol = IM_COL32(0xE8, 0xE8, 0xE8, 0xFF);
		const ImU32 arrowCol = connected ? IM_COL32(0x44, 0xD6, 0x5A, 0xFF) : IM_COL32(0xE8, 0x45, 0x45, 0xFF);

		const auto pt = [&](float x, float y) { return ImVec2(x0 + x * u, y0 + y * u); };
		const std::array<std::array<ImVec2, 2>, 4> rects = {
			connected ? std::array { pt(11.0f, 2.0f), pt(14.0f, 14.0f) } : std::array { pt(2.0f, 2.0f), pt(5.0f, 14.0f) },
			connected ? std::array { pt(8.0f, 2.0f), pt(14.0f, 4.5f) } : std::array { pt(2.0f, 2.0f), pt(8.0f, 4.5f) },
			connected ? std::array { pt(8.0f, 11.5f), pt(14.0f, 14.0f) } : std::array { pt(2.0f, 11.5f), pt(8.0f, 14.0f) },
			connected ? std::array { pt(1.5f, 6.5f), pt(7.5f, 9.5f) } : std::array { pt(5.5f, 6.5f), pt(11.0f, 9.5f) },
		};
		const ImVec2 a = connected ? pt(6.5f, 3.8f) : pt(10.0f, 3.8f);
		const ImVec2 b = connected ? pt(11.2f, 8.0f) : pt(14.8f, 8.0f);
		const ImVec2 c = connected ? pt(6.5f, 12.2f) : pt(10.0f, 12.2f);

		for (const auto& r : rects)
			dl->AddRectFilled(ImVec2(r[0].x - 1.0f, r[0].y - 1.0f), ImVec2(r[1].x + 1.0f, r[1].y + 1.0f), black);
		for (const ImVec2 o : { ImVec2(-1, 0), ImVec2(1, 0), ImVec2(0, -1), ImVec2(0, 1) })
			dl->AddTriangleFilled(ImVec2(a.x + o.x, a.y + o.y), ImVec2(b.x + o.x, b.y + o.y), ImVec2(c.x + o.x, c.y + o.y), black);

		for (int i = 0; i < 3; ++i)
			dl->AddRectFilled(rects[i][0], rects[i][1], frameCol);
		dl->AddRectFilled(rects[3][0], rects[3][1], arrowCol);
		dl->AddTriangleFilled(a, b, c, arrowCol);
	}

	void pushEntry(Entry entry)
	{
		std::lock_guard lock(render::uiMutex);
		if (count == MaxEntries)
		{
			for (size_t i = 1; i < MaxEntries; ++i)
				entries[i - 1] = std::move(entries[i]);
			--count;
		}
		entries[count++] = std::move(entry);
	}
}

void add(std::string_view killer, uint32_t killerColor, std::string_view killee, uint32_t killeeColor, uint8_t reason)
{
	pushEntry(Entry { encoding::cp1252ToUtf8(killer), encoding::cp1252ToUtf8(killee), rgba(killerColor), rgba(killeeColor), reasonLabel(reason), reason });
}

void registerHandlers(Client& client, PlayerLookup lookup)
{
	lookupPlayer = lookup;
	client.on(Rpc::DeathMessage, [](BitStream& bs) {
		uint16_t killer, killee;
		uint8_t reason;
		if (!bs.Read(killer) || !bs.Read(killee) || !bs.Read(reason))
			return;
		std::string_view killerName, killeeName;
		uint32_t killerColor = 0, killeeColor = 0;
		const bool hasKillee = lookupPlayer && lookupPlayer(killee, killeeName, killeeColor);
		const bool hasKiller = reason != 255 && killer != 0xFFFF && lookupPlayer && lookupPlayer(killer, killerName, killerColor);
		if (!hasKillee)
			pushEntry({});
		else
			pushEntry({ hasKiller ? encoding::cp1252ToUtf8(killerName) : std::string(), encoding::cp1252ToUtf8(killeeName),
				rgba(killerColor), rgba(killeeColor), reasonLabel(reason), reason });
	});
}

void reset()
{
	std::lock_guard lock(render::uiMutex);
	for (Entry& e : entries)
		e = {};
	count = 0;
}

bool enabled()
{
	return visible;
}

void setEnabled(bool on)
{
	visible = on;
}

bool toggleEnabled()
{
	return visible = !visible;
}

void draw()
{
	if (!visible || !count)
		return;
	const ImVec2 screen = ImGui::GetIO().DisplaySize;
	ImDrawList* dl = ImGui::GetBackgroundDrawList();
	ImFont* font = ImGui::GetFont();
	const float scale = screen.y / 1080.0f;
	const float nameSize = std::round(font->LegacySize * 0.85f);
	const float badgeSize = std::round(font->LegacySize * 0.72f);
	const float rowH = std::max(nameSize + 6.0f * scale, 22.0f * scale);
	const float padX = 7.0f * scale, gap = 8.0f * scale;
	const float iconSize = std::max(12.0f, std::round(nameSize * 0.95f));

	float maxKilleeW = 0, maxBadgeW = 0;
	for (size_t i = 0; i < count; ++i)
	{
		const Entry& e = entries[i];
		if (e.killee.empty())
			continue;
		maxKilleeW = std::max(maxKilleeW, font->CalcTextSizeA(nameSize, FLT_MAX, 0, e.killee.data(), e.killee.data() + e.killee.size()).x);
		const float bw = isConnectionIcon(e.reasonId) ? iconSize : font->CalcTextSizeA(badgeSize, FLT_MAX, 0, e.reason).x + padX * 2;
		maxBadgeW = std::max(maxBadgeW, bw);
	}
	if (maxKilleeW == 0)
		return;

	const float killeeX = screen.x * 0.977f - maxKilleeW;
	const float badgeRight = killeeX - gap;
	const float badgeLeft = badgeRight - maxBadgeW;
	float y = screen.y * 0.30f;
	for (size_t i = 0; i < count; ++i)
	{
		const Entry& e = entries[i];
		if (!e.killee.empty())
		{
			if (!e.killer.empty())
			{
				const ImVec2 kw = font->CalcTextSizeA(nameSize, FLT_MAX, 0, e.killer.data(), e.killer.data() + e.killer.size());
				outlined(dl, font, nameSize, ImVec2(badgeLeft - gap - kw.x, y + (rowH - kw.y) * 0.5f), e.killerColor, e.killer);
			}
			if (isConnectionIcon(e.reasonId))
				drawConnectionIcon(dl, ImVec2((badgeLeft + badgeRight) * 0.5f, y + rowH * 0.5f), iconSize, e.reasonId == 200);
			else
			{
				const float bh = badgeSize + 4.0f * scale;
				const float by = y + (rowH - bh) * 0.5f;
				dl->AddRectFilled(ImVec2(badgeLeft, by), ImVec2(badgeRight, by + bh), IM_COL32(0x1C, 0x1C, 0x1C, 0xDC), 4.0f * scale);
				dl->AddRect(ImVec2(badgeLeft, by), ImVec2(badgeRight, by + bh), IM_COL32(0, 0, 0, 0xFF), 4.0f * scale);
				const ImVec2 rw = font->CalcTextSizeA(badgeSize, FLT_MAX, 0, e.reason);
				dl->AddText(font, badgeSize, ImVec2(badgeLeft + (maxBadgeW - rw.x) * 0.5f, by + (bh - rw.y) * 0.5f),
					IM_COL32(0xF0, 0xF0, 0xF0, 0xFF), e.reason);
			}
			outlined(dl, font, nameSize, ImVec2(killeeX, y + (rowH - nameSize) * 0.5f), e.killeeColor, e.killee);
		}
		y += rowH;
	}
}
}
