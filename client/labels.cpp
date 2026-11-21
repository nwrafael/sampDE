// Text drawn in the world: name tags with health/armour bars, chat bubbles and 3D text labels.
#include "labels.hpp"

#include "game.hpp"
#include "render.hpp"
#include "vehicles.hpp"

#include <imgui.h>

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sampde::labels
{
namespace
{
	using namespace net;

	struct Tag
	{
		bool streamed = false, shown = true;
		Vec3 pos;
		char name[32] = {};
		uint32_t color = 0xFFFFFFFF;
		float health = 0, armour = 0;
		std::string bubble;
		uint32_t bubbleColor = 0;
		float bubbleDistance = 0;
		ULONGLONG bubbleUntil = 0;
	};

	struct Label
	{
		std::string text;
		uint32_t color;
		Vec3 offset, pos;
		float distance;
		uint16_t player, vehicle;
		bool visible = true;
	};

	std::array<Tag, 1000> tags;
	std::unordered_map<uint16_t, Label> labels;
	Vec3 cameraPos, cameraLook { 0, 1, 0 };
	float cameraFov = 70;
	float tagDistance = 70;
	bool showTags = true;
	bool vehicleDebug = false;
	std::vector<vehicles::DebugEntry> vehicleDebugs;
	int32_t (*pedOf)(uint16_t);

	float distance(const Vec3& a, const Vec3& b)
	{
		return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z);
	}

	ImU32 rgba(uint32_t c, uint8_t alpha = 0xFF)
	{
		return IM_COL32(c >> 24, (c >> 16) & 0xFF, (c >> 8) & 0xFF, alpha);
	}

	// Camera basis from position and look-at point; z is up.
	bool project(const Vec3& p, ImVec2& out)
	{
		const ImVec2 screen = ImGui::GetIO().DisplaySize;
		Vec3 f { cameraLook.x - cameraPos.x, cameraLook.y - cameraPos.y, cameraLook.z - cameraPos.z };
		const float fl = std::hypot(f.x, f.y, f.z);
		if (fl < 1e-4f)
			return false;
		f = { f.x / fl, f.y / fl, f.z / fl };
		Vec3 r { f.y, -f.x, 0 }; // f x up
		const float rl = std::hypot(r.x, r.y);
		if (rl < 1e-4f)
			return false;
		r = { r.x / rl, r.y / rl, 0 };
		const Vec3 u { r.y * f.z - r.z * f.y, r.z * f.x - r.x * f.z, r.x * f.y - r.y * f.x };
		const Vec3 d { p.x - cameraPos.x, p.y - cameraPos.y, p.z - cameraPos.z };
		const float z = d.x * f.x + d.y * f.y + d.z * f.z;
		if (z < 0.1f)
			return false;
		const float x = d.x * r.x + d.y * r.y + d.z * r.z, y = d.x * u.x + d.y * u.y + d.z * u.z;
		// The DE draws SA's horizontal field of view 1.2 times wider (measured against pickups at 16:9).
		const float tanHalfH = std::tan(cameraFov * 3.14159265f / 360.0f) * 1.2f;
		out = { screen.x / 2 * (1 + x / (z * tanHalfH)), screen.y / 2 * (1 - y / (z * tanHalfH * screen.y / screen.x)) };
		return out.x > -200 && out.x < screen.x + 200 && out.y > -200 && out.y < screen.y + 200;
	}

	void outlined(ImDrawList* dl, ImFont* font, float size, ImVec2 pos, ImU32 color, const char* begin, const char* end = nullptr)
	{
		const ImU32 black = IM_COL32(0, 0, 0, (color >> IM_COL32_A_SHIFT) & 0xFF);
		for (const ImVec2 o : { ImVec2(-1, 0), ImVec2(1, 0), ImVec2(0, -1), ImVec2(0, 1) })
			dl->AddText(font, size, ImVec2(pos.x + o.x, pos.y + o.y), black, begin, end);
		dl->AddText(font, size, pos, color, begin, end);
	}

	// Centred multi-line text with {RRGGBB} colour changes.
	void drawColored(ImDrawList* dl, ImFont* font, float size, ImVec2 centre, std::string_view text, ImU32 color)
	{
		size_t lineStart = 0;
		float y = centre.y;
		while (lineStart <= text.size())
		{
			size_t lineEnd = text.find('\n', lineStart);
			if (lineEnd == std::string_view::npos)
				lineEnd = text.size();
			// Width without colour tags.
			float width = 0;
			for (size_t i = lineStart; i < lineEnd;)
			{
				if (text[i] == '{' && i + 7 < lineEnd && text[i + 7] == '}')
				{
					i += 8;
					continue;
				}
				const size_t next = std::min(text.find('{', i + 1), lineEnd);
				width += font->CalcTextSizeA(size, FLT_MAX, 0, text.data() + i, text.data() + next).x;
				i = next;
			}
			float x = centre.x - width / 2;
			for (size_t i = lineStart; i < lineEnd;)
			{
				if (text[i] == '{' && i + 7 < lineEnd && text[i + 7] == '}')
				{
					char hex[7] {};
					std::memcpy(hex, text.data() + i + 1, 6);
					const unsigned long rgb = std::strtoul(hex, nullptr, 16);
					color = IM_COL32(rgb >> 16, (rgb >> 8) & 0xFF, rgb & 0xFF, (color >> IM_COL32_A_SHIFT) & 0xFF);
					i += 8;
					continue;
				}
				const size_t next = std::min(text.find('{', i + 1), lineEnd);
				outlined(dl, font, size, ImVec2(x, y), color, text.data() + i, text.data() + next);
				x += font->CalcTextSizeA(size, FLT_MAX, 0, text.data() + i, text.data() + next).x;
				i = next;
			}
			y += size;
			lineStart = lineEnd + 1;
		}
	}

	void bar(ImDrawList* dl, ImVec2 pos, ImVec2 size, float fraction, ImU32 back, ImU32 fill)
	{
		dl->AddRectFilled(ImVec2(pos.x - 1, pos.y - 1), ImVec2(pos.x + size.x + 1, pos.y + size.y + 1), IM_COL32(0, 0, 0, 0xFF));
		dl->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), back);
		dl->AddRectFilled(pos, ImVec2(pos.x + size.x * std::clamp(fraction, 0.0f, 1.0f), pos.y + size.y), fill);
	}
}

void registerHandlers(Client& client, int32_t (*pedOfPlayer)(uint16_t))
{
	pedOf = pedOfPlayer;
	client.on(Rpc::Create3DTextLabel, [](BitStream& bs) {
		uint16_t id;
		Label l;
		uint8_t los;
		if (!bs.Read(id) || !bs.Read(l.color) || !read(bs, l.offset) || !bs.Read(l.distance) || !bs.Read(los) || !bs.Read(l.player)
			|| !bs.Read(l.vehicle) || !readCompressedStr(bs, l.text))
			return;
		l.pos = l.offset;
		std::lock_guard lock(render::uiMutex);
		labels[id] = std::move(l);
	});
	client.on(Rpc::Delete3DTextLabel, [](BitStream& bs) {
		uint16_t id;
		std::lock_guard lock(render::uiMutex);
		if (bs.Read(id))
			labels.erase(id);
	});
	client.on(Rpc::ChatBubble, [](BitStream& bs) {
		uint16_t id;
		uint32_t color, expire;
		float dist;
		std::string text;
		if (!bs.Read(id) || !bs.Read(color) || !bs.Read(dist) || !bs.Read(expire) || !readStr<uint8_t>(bs, text) || id >= tags.size())
			return;
		std::lock_guard lock(render::uiMutex);
		tags[id].bubble = std::move(text);
		tags[id].bubbleColor = color;
		tags[id].bubbleDistance = dist;
		tags[id].bubbleUntil = GetTickCount64() + expire;
	});
	client.on(Rpc::ShowNameTagForPlayer, [](BitStream& bs) {
		uint16_t id;
		uint8_t show;
		if (bs.Read(id) && bs.Read(show) && id < tags.size())
			tags[id].shown = show != 0;
	});
}

void init(const InitGame& init)
{
	tagDistance = init.nameTagDrawDistance;
	showTags = init.showNameTags;
}

void reset()
{
	std::lock_guard lock(render::uiMutex);
	labels.clear();
	vehicleDebugs.clear();
	for (Tag& t : tags)
		t = {};
}

bool toggleVehicleDebug()
{
	std::lock_guard lock(render::uiMutex);
	vehicleDebug = !vehicleDebug;
	if (!vehicleDebug)
		vehicleDebugs.clear();
	return vehicleDebug;
}

void setPlayer(uint16_t id, bool streamed, const Vec3& pos, const std::string& name, uint32_t color, float health, float armour)
{
	if (id >= tags.size())
		return;
	std::lock_guard lock(render::uiMutex);
	Tag& t = tags[id];
	t.streamed = streamed;
	if (!streamed)
		return;
	t.pos = pos;
	std::snprintf(t.name, sizeof(t.name), "%s (%u)", name.c_str(), id);
	t.color = color, t.health = health, t.armour = armour;
}

void tick()
{
	Vec3 pos, look;
	game::command(0x068D, { &pos.x, &pos.y, &pos.z });    // GET_ACTIVE_CAMERA_COORDINATES
	game::command(0x068E, { &look.x, &look.y, &look.z }); // GET_ACTIVE_CAMERA_POINT_AT
	const float fov = *reinterpret_cast<const float*>(game::activeCam() + 0x8);
	std::lock_guard lock(render::uiMutex);
	cameraPos = pos, cameraLook = look, cameraFov = fov;
	vehicleDebugs = vehicleDebug ? vehicles::debugInfo() : std::vector<vehicles::DebugEntry> {};
	for (auto& [id, l] : labels)
	{
		l.visible = true;
		Vec3 base;
		if (l.player != 0xFFFF)
		{
			const int32_t ped = pedOf(l.player);
			l.visible = ped != -1;
			if (l.visible)
				game::command(0x00A0, { ped, &base.x, &base.y, &base.z });
		}
		else if (l.vehicle != 0xFFFF)
		{
			const game::Matrix* m = game::matrixOf(game::vehiclePtr(vehicles::handleOf(l.vehicle)));
			l.visible = m != nullptr;
			if (m)
				base = { m->pos.x, m->pos.y, m->pos.z };
		}
		l.pos = { base.x + l.offset.x, base.y + l.offset.y, base.z + l.offset.z };
	}
}

void draw()
{
	ImDrawList* dl = ImGui::GetBackgroundDrawList();
	ImFont* font = ImGui::GetFont();
	const float scale = ImGui::GetIO().DisplaySize.y / 1080.0f;
	const float size = font->LegacySize * 0.9f;
	const ULONGLONG now = GetTickCount64();
	ImVec2 at;
	for (const auto& [id, l] : labels)
		if (l.visible && distance(l.pos, cameraPos) <= l.distance && project(l.pos, at))
			drawColored(dl, font, size, at, l.text, rgba(l.color));
	if (vehicleDebug)
	{
		for (const auto& v : vehicleDebugs)
		{
			const float dist = distance(v.pos, cameraPos);
			if (dist > 100.0f || !project({ v.pos.x, v.pos.y, v.pos.z + 1.0f }, at))
				continue;
			char buf[256];
			const int n = std::snprintf(buf, sizeof(buf),
				"[id: %u, type: %u, health: %.1f, preloaded: 0]\nDistance: %.2fm\nPassengerSeats: %d\ncPos: %.3f, %.3f, %.3f\nsPos: %.3f, %.3f, %.3f",
				v.id, v.model, v.health, dist, v.seats, v.pos.x, v.pos.y, v.pos.z, v.spawnPos.x, v.spawnPos.y, v.spawnPos.z);
			if (n > 0)
				drawColored(dl, font, size, at, std::string_view(buf, size_t(std::min<int>(n, sizeof(buf) - 1))), IM_COL32(0xA9, 0xC4, 0xE4, 0xFF));
		}
	}
	for (Tag& t : tags)
	{
		if (!t.streamed)
			continue;
		const float dist = distance(t.pos, cameraPos);
		const Vec3 head { t.pos.x, t.pos.y, t.pos.z + 1.0f };
		if (!project(head, at))
			continue;
		float y = at.y;
		if (t.bubbleUntil > now && dist <= t.bubbleDistance)
		{
			const float lines = float(std::count(t.bubble.begin(), t.bubble.end(), '\n') + 1);
			drawColored(dl, font, size, ImVec2(at.x, y - size * (lines + 1.2f)), t.bubble, rgba(t.bubbleColor));
		}
		if (!showTags || !t.shown || dist > tagDistance)
			continue;
		const ImVec2 text = font->CalcTextSizeA(size, FLT_MAX, 0, t.name);
		outlined(dl, font, size, ImVec2(at.x - text.x / 2, y - text.y), rgba(t.color), t.name);
		const ImVec2 barSize(60 * scale, 6 * scale);
		y += 4 * scale;
		if (t.armour > 0)
		{
			bar(dl, ImVec2(at.x - barSize.x / 2, y), barSize, t.armour / 100, IM_COL32(0x40, 0x40, 0x40, 0xFF), IM_COL32(0xC8, 0xC8, 0xC8, 0xFF));
			y += barSize.y + 3 * scale;
		}
		bar(dl, ImVec2(at.x - barSize.x / 2, y), barSize, t.health / 100, IM_COL32(0x4B, 0x0B, 0x14, 0xFF), IM_COL32(0xB9, 0x22, 0x28, 0xFF));
	}
}
}
