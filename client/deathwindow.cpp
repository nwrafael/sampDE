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

	void outlined(ImDrawList* dl, ImFont* font, float size, ImVec2 pos, ImU32 color, const std::string& s, float outlinePx)
	{
		const char* b = s.data();
		const char* e = b + s.size();
		const ImVec2 offsets[4] = { { -outlinePx, 0 }, { outlinePx, 0 }, { 0, -outlinePx }, { 0, outlinePx } };
		for (const ImVec2 o : offsets)
			dl->AddText(font, size, ImVec2(pos.x + o.x, pos.y + o.y), IM_COL32(0, 0, 0, 0xFF), b, e);
		dl->AddText(font, size, pos, color, b, e);
	}

	bool isConnectionIcon(uint8_t reason)
	{
		return reason == 200 || reason == 201;
	}

	void drawConnectionIcon(ImDrawList* dl, ImVec2 center, float size, bool connected, float outlinePx)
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
			dl->AddRectFilled(ImVec2(r[0].x - outlinePx, r[0].y - outlinePx), ImVec2(r[1].x + outlinePx, r[1].y + outlinePx), black);
		const ImVec2 offsets[4] = { { -outlinePx, 0 }, { outlinePx, 0 }, { 0, -outlinePx }, { 0, outlinePx } };
		for (const ImVec2 o : offsets)
			dl->AddTriangleFilled(ImVec2(a.x + o.x, a.y + o.y), ImVec2(b.x + o.x, b.y + o.y), ImVec2(c.x + o.x, c.y + o.y), black);

		for (int i = 0; i < 3; ++i)
			dl->AddRectFilled(rects[i][0], rects[i][1], frameCol);
		dl->AddRectFilled(rects[3][0], rects[3][1], arrowCol);
		dl->AddTriangleFilled(a, b, c, arrowCol);
	}

	// Clean-room outlined vector silhouettes for SA-MP 0.3.7 weapon and death cause IDs (24x14 unit grid).
	void drawDeathIcon(ImDrawList* dl, ImVec2 center, float boxW, float boxH, uint8_t reason, float outlinePx)
	{
		if (isConnectionIcon(reason))
		{
			drawConnectionIcon(dl, center, std::min(boxW, boxH), reason == 200, outlinePx);
			return;
		}
		const float u = std::min(boxW / 24.0f, boxH / 14.0f);
		const float x0 = std::floor(center.x - 12.0f * u);
		const float y0 = std::floor(center.y - 7.0f * u);
		const ImU32 black = IM_COL32(0, 0, 0, 0xFF);
		const ImU32 white = IM_COL32(0xF0, 0xF0, 0xF0, 0xFF);
		const ImU32 accent = IM_COL32(0xF0, 0x98, 0x38, 0xFF);
		const ImU32 water = IM_COL32(0x64, 0xB8, 0xF0, 0xFF);

		const auto pt = [&](float x, float y) { return ImVec2(x0 + x * u, y0 + y * u); };
		auto drawPass = [&](bool outline) {
			const float pad = outline ? outlinePx : 0.0f;
			const auto col = [&](ImU32 c) { return outline ? black : c; };
			const auto rect = [&](float ax, float ay, float bx, float by, ImU32 c = white) {
				dl->AddRectFilled(ImVec2(x0 + ax * u - pad, y0 + ay * u - pad), ImVec2(x0 + bx * u + pad, y0 + by * u + pad), col(c));
			};
			const auto seg = [&](float ax, float ay, float bx, float by, float thick, ImU32 c = white) {
				dl->AddLine(pt(ax, ay), pt(bx, by), col(c), thick * u + pad * 2.0f);
			};
			const auto circ = [&](float cx, float cy, float r, ImU32 c = white) {
				dl->AddCircleFilled(pt(cx, cy), r * u + pad, col(c), 12);
			};
			const auto tri = [&](float ax, float ay, float bx, float by, float cx, float cy, ImU32 c = white) {
				if (outline)
				{
					const ImVec2 offs[4] = { { -pad, 0 }, { pad, 0 }, { 0, -pad }, { 0, pad } };
					for (const ImVec2 o : offs)
						dl->AddTriangleFilled(
							ImVec2(x0 + ax * u + o.x, y0 + ay * u + o.y),
							ImVec2(x0 + bx * u + o.x, y0 + by * u + o.y),
							ImVec2(x0 + cx * u + o.x, y0 + cy * u + o.y), black);
				}
				else
					dl->AddTriangleFilled(pt(ax, ay), pt(bx, by), pt(cx, cy), c);
			};

			switch (reason)
			{
			case 0: // Fist
			case 1: // Brass Knuckles
				rect(7.0f, 3.0f, 17.0f, 9.5f);
				rect(8.5f, 9.0f, 15.5f, 12.0f);
				rect(5.5f, 5.5f, 8.0f, 9.5f);
				break;
			case 2: // Golf Club
			case 3: // Nightstick
			case 5: // Bat
			case 6: // Shovel
			case 7: // Pool Cue
			case 10: case 11: case 12: case 13: case 14: case 15: // Melee clubs/flowers/cane
				seg(4.0f, 11.5f, 19.5f, 2.5f, 2.4f);
				if (reason == 2 || reason == 6)
					rect(17.5f, 1.5f, 21.5f, 5.0f);
				break;
			case 4: // Knife
			case 8: // Katana
				seg(3.5f, 11.0f, 8.0f, 8.5f, 2.6f);
				seg(7.0f, 7.0f, 9.5f, 10.0f, 1.6f);
				tri(8.0f, 8.5f, 21.0f, 2.0f, 10.5f, 9.8f);
				break;
			case 9: // Chainsaw
				rect(3.0f, 5.0f, 11.0f, 11.0f);
				rect(11.0f, 6.2f, 21.5f, 9.5f);
				rect(4.5f, 3.0f, 9.5f, 5.0f);
				break;
			case 16: // Grenade
			case 17: // Tear Gas
			case 18: // Molotov
			case 39: // Satchel
			case 40: // Detonator
				circ(12.0f, 8.2f, 4.2f);
				rect(10.5f, 2.5f, 13.5f, 4.8f);
				seg(13.0f, 3.0f, 16.0f, 5.5f, 1.5f, reason == 18 ? accent : white);
				break;
			case 22: // Colt 45
			case 23: // Silenced
			case 24: // Deagle
			case 47: // Fake Pistol
				rect(5.0f, 3.5f, reason == 23 ? 21.5f : 17.5f, reason == 24 ? 7.2f : 6.4f);
				rect(5.0f, 6.0f, 9.0f, 11.8f);
				break;
			case 25: // Shotgun
			case 26: // Sawnoff
			case 27: // Combat Shotgun
				rect(2.0f, 5.5f, 6.5f, 9.5f);
				rect(6.0f, 4.5f, reason == 26 ? 17.0f : 22.0f, 7.0f);
				rect(10.0f, 7.0f, 16.0f, 8.8f);
				break;
			case 28: // Uzi
			case 29: // MP5
			case 32: // Tec-9
				rect(4.5f, 4.0f, 19.0f, 7.2f);
				rect(6.0f, 7.0f, 9.2f, 11.8f);
				rect(12.0f, 7.0f, 14.5f, 12.2f);
				break;
			case 30: // AK-47
			case 31: // M4
				rect(1.5f, 5.5f, 6.5f, 9.2f);
				rect(6.0f, 4.5f, 22.5f, 7.2f);
				if (reason == 31)
					rect(8.5f, 2.5f, 14.5f, 4.5f);
				seg(13.5f, 7.2f, reason == 30 ? 15.8f : 14.2f, 12.2f, 2.2f);
				rect(7.5f, 7.2f, 10.0f, 11.2f);
				break;
			case 33: // Country Rifle
			case 34: // Sniper Rifle
				rect(1.5f, 5.5f, 6.5f, 9.2f);
				rect(6.0f, 4.8f, 22.5f, 6.8f);
				if (reason == 34)
					rect(9.0f, 2.2f, 16.5f, 4.2f);
				break;
			case 35: // RPG
			case 36: // HS Rocket
				rect(2.5f, 5.0f, 19.0f, 8.6f);
				tri(19.0f, 4.0f, 22.8f, 6.8f, 19.0f, 9.6f, accent);
				rect(7.5f, 8.5f, 10.0f, 11.8f);
				break;
			case 37: // Flamethrower
				rect(3.0f, 5.0f, 14.5f, 9.2f);
				rect(14.5f, 5.8f, 19.0f, 7.8f);
				tri(19.0f, 4.2f, 23.0f, 6.8f, 19.0f, 9.4f, accent);
				break;
			case 38: // Minigun
				rect(2.5f, 4.5f, 10.5f, 10.5f);
				rect(10.5f, 4.8f, 22.0f, 6.2f);
				rect(10.5f, 6.8f, 22.0f, 8.2f);
				rect(10.5f, 8.8f, 22.0f, 10.2f);
				break;
			case 41: // Spraycan
			case 42: // Extinguisher
				rect(8.5f, 4.2f, 15.5f, 12.2f);
				rect(10.5f, 2.0f, 13.5f, 4.2f);
				seg(13.5f, 3.0f, 17.5f, 4.5f, 1.4f);
				break;
			case 43: // Camera
			case 44: // Night Vision
			case 45: // Thermal
				rect(5.5f, 4.0f, 18.5f, 11.5f);
				rect(8.5f, 2.2f, 14.5f, 4.0f);
				break;
			case 46: // Parachute
				circ(12.0f, 5.5f, 5.0f);
				seg(7.5f, 6.5f, 12.0f, 12.2f, 1.3f);
				seg(16.5f, 6.5f, 12.0f, 12.2f, 1.3f);
				break;
			case 49: // Vehicle
				rect(3.0f, 6.0f, 21.0f, 10.2f);
				rect(6.5f, 3.0f, 16.5f, 6.2f);
				circ(7.0f, 10.6f, 2.1f);
				circ(17.0f, 10.6f, 2.1f);
				break;
			case 50: // Helicopter Blades
				seg(3.0f, 3.0f, 21.0f, 11.0f, 2.2f);
				seg(3.0f, 11.0f, 21.0f, 3.0f, 2.2f);
				circ(12.0f, 7.0f, 2.4f);
				break;
			case 51: // Explosion
				seg(12.0f, 1.5f, 12.0f, 12.5f, 2.2f, accent);
				seg(5.5f, 7.0f, 18.5f, 7.0f, 2.2f, accent);
				seg(7.2f, 2.8f, 16.8f, 11.2f, 2.0f, accent);
				seg(7.2f, 11.2f, 16.8f, 2.8f, 2.0f, accent);
				circ(12.0f, 7.0f, 3.2f, white);
				break;
			case 53: // Drowned
				seg(3.5f, 5.5f, 8.0f, 3.5f, 2.0f, water);
				seg(8.0f, 3.5f, 12.0f, 5.5f, 2.0f, water);
				seg(12.0f, 5.5f, 16.0f, 3.5f, 2.0f, water);
				seg(16.0f, 3.5f, 20.5f, 5.5f, 2.0f, water);
				seg(3.5f, 10.2f, 8.0f, 8.2f, 2.0f, water);
				seg(8.0f, 8.2f, 12.0f, 10.2f, 2.0f, water);
				seg(12.0f, 10.2f, 16.0f, 8.2f, 2.0f, water);
				seg(16.0f, 8.2f, 20.5f, 10.2f, 2.0f, water);
				break;
			case 54: // Splat / Fall
				seg(12.0f, 2.0f, 12.0f, 9.5f, 2.2f);
				tri(8.0f, 7.5f, 16.0f, 7.5f, 12.0f, 12.2f);
				break;
			default: // Skull (suicide / unknown / 255)
				circ(12.0f, 5.8f, 4.2f);
				rect(9.2f, 8.8f, 14.8f, 12.0f);
				if (!outline)
				{
					dl->AddCircleFilled(pt(10.3f, 5.6f), 1.15f * u, black, 8);
					dl->AddCircleFilled(pt(13.7f, 5.6f), 1.15f * u, black, 8);
				}
				break;
			}
		};
		drawPass(true);
		drawPass(false);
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
	if (killee.empty() && !killer.empty() && isConnectionIcon(reason))
		pushEntry(Entry { std::string(), encoding::cp1252ToUtf8(killer), 0, rgba(killerColor), reason });
	else
		pushEntry(Entry { encoding::cp1252ToUtf8(killer), encoding::cp1252ToUtf8(killee), rgba(killerColor), rgba(killeeColor), reason });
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
		const bool hasKillee = killee != 0xFFFF && lookupPlayer && lookupPlayer(killee, killeeName, killeeColor);
		const bool hasKiller = reason != 255 && killer != 0xFFFF && lookupPlayer && lookupPlayer(killer, killerName, killerColor);
		if (!hasKillee && hasKiller && isConnectionIcon(reason))
			pushEntry({ std::string(), encoding::cp1252ToUtf8(killerName), 0, rgba(killerColor), reason });
		else if (!hasKillee)
			pushEntry({});
		else
			pushEntry({ hasKiller ? encoding::cp1252ToUtf8(killerName) : std::string(), encoding::cp1252ToUtf8(killeeName),
				rgba(killerColor), rgba(killeeColor), reason });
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
	if (screen.x <= 0.0f || screen.y <= 0.0f)
		return;
	ImDrawList* dl = ImGui::GetBackgroundDrawList();
	ImFont* font = ImGui::GetFont();
	const float scale = screen.y / 1080.0f;
	const float outlinePx = std::max(1.0f, std::round(scale));
	const float nameSize = std::round(font->LegacySize * 0.85f);
	const float rowH = std::max(nameSize + 6.0f * scale, 22.0f * scale);
	const float gap = 8.0f * scale;
	const float iconH = std::max(13.0f, std::round(nameSize * 0.95f));
	const float iconColW = std::max(28.0f * scale, std::round(iconH * 1.85f));
	const float killeeColW = std::min(screen.x * 0.14f, screen.y * 0.25f);

	bool anyVisible = false;
	for (size_t i = 0; i < count; ++i)
		if (!entries[i].killee.empty())
			anyVisible = true;
	if (!anyVisible)
		return;

	const float killeeX = screen.x * 0.98f - killeeColW;
	const float iconRight = killeeX - gap;
	const float iconLeft = iconRight - iconColW;
	const float iconCenterX = (iconLeft + iconRight) * 0.5f;
	float y = screen.y * 0.30f;
	for (size_t i = 0; i < count; ++i)
	{
		const Entry& e = entries[i];
		if (!e.killee.empty())
		{
			if (!e.killer.empty())
			{
				const ImVec2 kw = font->CalcTextSizeA(nameSize, FLT_MAX, 0, e.killer.data(), e.killer.data() + e.killer.size());
				outlined(dl, font, nameSize, ImVec2(iconLeft - gap - kw.x, y + (rowH - kw.y) * 0.5f), e.killerColor, e.killer, outlinePx);
			}
			drawDeathIcon(dl, ImVec2(iconCenterX, y + rowH * 0.5f), iconColW, iconH, e.reasonId, outlinePx);
			const ImVec2 vw = font->CalcTextSizeA(nameSize, FLT_MAX, 0, e.killee.data(), e.killee.data() + e.killee.size());
			outlined(dl, font, nameSize, ImVec2(killeeX, y + (rowH - vw.y) * 0.5f), e.killeeColor, e.killee, outlinePx);
		}
		y += rowH;
	}
}
}
