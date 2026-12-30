// Text drawn in the world: name tags with health/armour bars, chat bubbles and 3D text labels.
#include "labels.hpp"

#include "chat.hpp"
#include "encoding.hpp"
#include "game.hpp"
#include "log.hpp"
#include "memory.hpp"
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
		bool streamed = false, shown = true, paused = false;
		bool losClear = true;
		bool hasHeadBone = false;
		ULONGLONG lastLosAt = 0;
		Vec3 pos;
		Vec3 headPos;
		char name[80] = {};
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
		bool testLOS = false;
		bool losClear = true;
		ULONGLONG lastLosAt = 0;
	};

	struct CMatrix
	{
		game::Matrix m {};
		void* rwMatrix = nullptr;
		uint64_t flags = 0;
	};
	static_assert(sizeof(CMatrix) == 0x50);

	using GetIsLineOfSightClearFn = bool (*)(const Vec3* origin, const Vec3* target, bool checkBuildings, bool checkVehicles,
		bool checkPeds, bool checkObjects, bool checkDummies, bool seeThroughStuff, bool ignoreSomeObjectsForCamera);

	struct HeadQuery
	{
		uint16_t id = 0;
		Vec3 headPos {};
		bool hasHeadBone = false;
	};

	struct PendingTag
	{
		bool dirty = false;
		bool streamed = false;
		bool paused = false;
		bool formatted = false;
		bool nameChanged = false;
		Vec3 pos {};
		std::string rawName;
		char displayName[80] = {};
		uint32_t color = 0xFFFFFFFF;
		float health = 0;
		float armour = 0;
	};

	struct AttachedQuery
	{
		uint16_t id;
		uint16_t player;
		uint16_t vehicle;
		Vec3 offset {};
		Vec3 base {};
		bool visible = true;
	};

	struct LosQuery
	{
		bool isTag = false;
		uint16_t id = 0;
		Vec3 target {};
		ULONGLONG lastAt = 0;
		bool clear = true;
	};

	std::array<Tag, 1000> tags;
	std::vector<uint16_t> activeTagIds;
	std::array<PendingTag, 1000> pendingTags; // Game-thread-only staging cache (eliminates per-player uiMutex locks)
	std::vector<uint16_t> dirtyTagIds;        // Game-thread-only dirty list flushed once per tick()
	std::vector<uint16_t> gameActiveTagIds;   // Game-thread-only streamed player list for head-bone queries
	std::vector<HeadQuery> scratchHeadQueries;
	std::vector<AttachedQuery> scratchQueries;
	std::vector<LosQuery> scratchLosQueries;
	std::unordered_map<uint16_t, Label> labels;
	Vec3 cameraPos, cameraLook { 0, 1, 0 };
	float cameraFov = 81.0f;
	float cameraAspect = 16.0f / 9.0f;
	world::ObjectHit highlight;
	float tagDistance = 70;
	bool showTags = true;
	bool nameTagLOS = true;
	bool nameTagStatus = true;
	bool vehicleDebug = false;
	std::vector<vehicles::DebugEntry> vehicleDebugs;
	int32_t (*pedOf)(uint16_t);
	uint16_t localPlayerId = 0xFFFF;
	GetIsLineOfSightClearFn getIsLineOfSightClear = nullptr;
	const float* drawAspectRatioPtr = nullptr;
	const float* drawFovPtr = nullptr;
	int32_t (*getBoneIndex)(void* skeleton, int32_t gtaBoneId) = nullptr;
	int32_t (*getNodeIndex)(void* clump, int32_t boneIndex) = nullptr;
	const void* (*getBoneTransform)(void* clump, void* outTransform, int32_t nodeIndex, int32_t mode) = nullptr;
	void (*matrixFromFTransform)(CMatrix* out, const void* inTransform) = nullptr;

	float distanceSq(const Vec3& a, const Vec3& b) noexcept
	{
		const float dx = a.x - b.x;
		const float dy = a.y - b.y;
		const float dz = a.z - b.z;
		return dx * dx + dy * dy + dz * dz;
	}

	float distance(const Vec3& a, const Vec3& b) noexcept
	{
		return std::sqrt(distanceSq(a, b));
	}

	ImU32 rgba(uint32_t c, uint8_t alpha = 0xFF)
	{
		return IM_COL32(c >> 24, (c >> 16) & 0xFF, (c >> 8) & 0xFF, alpha);
	}

	// Camera basis from position and look-at point; z is up.
	bool basis(Vec3& f, Vec3& r, Vec3& u)
	{
		f = { cameraLook.x - cameraPos.x, cameraLook.y - cameraPos.y, cameraLook.z - cameraPos.z };
		const float fl = std::sqrt(f.x * f.x + f.y * f.y + f.z * f.z);
		if (fl < 1e-4f)
			return false;
		f = { f.x / fl, f.y / fl, f.z / fl };
		r = { f.y, -f.x, 0 }; // f x up
		const float rl = std::sqrt(r.x * r.x + r.y * r.y);
		if (rl < 1e-4f)
			return false;
		r = { r.x / rl, r.y / rl, 0 };
		u = { r.y * f.z - r.z * f.y, r.z * f.x - r.x * f.z, r.x * f.y - r.y * f.x };
		return true;
	}

	// Match GTA SA DE's CDraw::ms_fFOV / CDraw::ms_fAspectRatio projection (verified in SanAndreas.exe):
	// tanHalfH = tan(CDraw::ms_fFOV * pi / 360), tanHalfV = tanHalfH / CDraw::ms_fAspectRatio.
	void tanHalfAxes(float screenW, float screenH, float& tanHalfH, float& tanHalfV)
	{
		const float clampedFov = std::clamp(cameraFov, 1.0f, 179.0f);
		const float aspect = (cameraAspect > 0.25f && cameraAspect < 10.0f)
			? cameraAspect
			: (screenH > 0.0f ? screenW / screenH : (16.0f / 9.0f));
		tanHalfH = std::tan(clampedFov * (3.14159265f / 360.0f));
		tanHalfV = tanHalfH / aspect;
	}

	bool queryPedHeadPos(int32_t pedHandle, const Vec3& origin, Vec3& outHead)
	{
		if (pedHandle == -1 || !getBoneIndex || !getNodeIndex || !getBoneTransform || !matrixFromFTransform)
			return false;
		uint8_t* pedPtr = game::pedPtr(pedHandle);
		uint8_t* clump = pedPtr ? *reinterpret_cast<uint8_t**>(pedPtr + 0x20) : nullptr;
		void* skel = clump ? *reinterpret_cast<void**>(clump + 0x300) : nullptr;
		if (!skel)
			return false;
		// GTA SA ePedBones: BONE_HEAD = 8 (fallback BONE_NECK = 5 if skeleton omits bone 8).
		int32_t boneIdx = getBoneIndex(skel, 8);
		if (boneIdx < 0)
			boneIdx = getBoneIndex(skel, 5);
		if (boneIdx < 0)
			return false;
		const int32_t nodeIdx = getNodeIndex(clump, boneIdx);
		if (nodeIdx < 0)
			return false;
		alignas(16) uint8_t ftBuf[0x30] {};
		const void* ft = getBoneTransform(clump, ftBuf, nodeIdx, 3);
		if (!ft)
			return false;
		CMatrix boneMat {};
		matrixFromFTransform(&boneMat, ft);
		const Vec3 p { boneMat.m.pos.x, boneMat.m.pos.y, boneMat.m.pos.z };
		if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
			return false;
		if (distanceSq(p, origin) > 9.0f)
			return false;
		outHead = p;
		return true;
	}

	struct CameraProjector
	{
		Vec3 camF {}, camR {}, camU {};
		float tanHalfH = 1.0f, tanHalfV = 1.0f, halfW = 0.0f, halfH = 0.0f;
		ImVec2 screen {};
		bool valid = false;

		explicit CameraProjector(ImVec2 scr)
			: screen(scr), halfW(scr.x * 0.5f), halfH(scr.y * 0.5f)
		{
			valid = scr.x > 0.0f && scr.y > 0.0f && basis(camF, camR, camU);
			if (valid)
				tanHalfAxes(scr.x, scr.y, tanHalfH, tanHalfV);
		}

		bool operator()(const Vec3& p, ImVec2& out) const
		{
			if (!valid)
				return false;
			const Vec3 d { p.x - cameraPos.x, p.y - cameraPos.y, p.z - cameraPos.z };
			const float z = d.x * camF.x + d.y * camF.y + d.z * camF.z;
			if (z < 0.1f)
				return false;
			const float x = d.x * camR.x + d.y * camR.y + d.z * camR.z;
			const float y = d.x * camU.x + d.y * camU.y + d.z * camU.z;
			out = { halfW * (1.0f + x / (z * tanHalfH)), halfH * (1.0f - y / (z * tanHalfV)) };
			return out.x > -200.0f && out.x < screen.x + 200.0f && out.y > -200.0f && out.y < screen.y + 200.0f;
		}
	};

	void outlined(ImDrawList* dl, ImFont* font, float size, ImVec2 pos, ImU32 color, const char* begin, const char* end = nullptr)
	{
		const ImU32 black = IM_COL32(0, 0, 0, (color >> IM_COL32_A_SHIFT) & 0xFF);
		for (const ImVec2 o : { ImVec2(-1, 0), ImVec2(1, 0), ImVec2(0, -1), ImVec2(0, 1) })
			dl->AddText(font, size, ImVec2(pos.x + o.x, pos.y + o.y), black, begin, end);
		dl->AddText(font, size, pos, color, begin, end);
	}

	// Centred multi-line text with {RRGGBB} colour changes.
	void drawColored(ImDrawList* dl, ImFont* font, float size, ImVec2 centre, std::string_view text, ImU32 color, bool centerVertical = false)
	{
		size_t lineStart = 0;
		float y = centre.y;
		if (centerVertical)
		{
			const float lineCount = float(std::count(text.begin(), text.end(), '\n') + 1);
			y -= (lineCount * size) * 0.5f;
		}
		while (lineStart <= text.size())
		{
			size_t lineEnd = text.find('\n', lineStart);
			if (lineEnd == std::string_view::npos)
				lineEnd = text.size();
			// Width without valid {RRGGBB} colour tags.
			float width = 0;
			uint32_t rgb = 0;
			for (size_t i = lineStart; i < lineEnd;)
			{
				if (chat::parseHexColor6(text.substr(0, lineEnd), i, rgb))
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
				if (chat::parseHexColor6(text.substr(0, lineEnd), i, rgb))
				{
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

	void bar(ImDrawList* dl, ImVec2 pos, ImVec2 size, float fraction, ImU32 back, ImU32 fill, float border = 1.0f)
	{
		dl->AddRectFilled(ImVec2(pos.x - border, pos.y - border), ImVec2(pos.x + size.x + border, pos.y + size.y + border), IM_COL32(0, 0, 0, 0xFF));
		dl->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), back);
		dl->AddRectFilled(pos, ImVec2(pos.x + size.x * std::clamp(fraction, 0.0f, 1.0f), pos.y + size.y), fill);
	}

	void hourglass(ImDrawList* dl, ImVec2 center, float h)
	{
		const float hw = h * 0.38f;
		const float hh = h * 0.5f;
		const ImVec2 tl(center.x - hw, center.y - hh);
		const ImVec2 tr(center.x + hw, center.y - hh);
		const ImVec2 bl(center.x - hw, center.y + hh);
		const ImVec2 br(center.x + hw, center.y + hh);
		const ImU32 black = IM_COL32(0, 0, 0, 0xFF);
		dl->AddTriangleFilled(tl, tr, center, IM_COL32(0xE8, 0xE8, 0xE8, 0xFF));
		dl->AddTriangleFilled(bl, br, center, IM_COL32(0xE0, 0xB8, 0x58, 0xFF));
		dl->AddTriangle(tl, tr, center, black, 1.0f);
		dl->AddTriangle(bl, br, center, black, 1.0f);
		dl->AddLine(ImVec2(tl.x - 1.0f, tl.y), ImVec2(tr.x + 1.0f, tr.y), black, 2.0f);
		dl->AddLine(ImVec2(bl.x - 1.0f, bl.y), ImVec2(br.x + 1.0f, br.y), black, 2.0f);
	}
}

void registerHandlers(Client& client, int32_t (*pedOfPlayer)(uint16_t))
{
	pedOf = pedOfPlayer;
	if (!getIsLineOfSightClear)
	{
		getIsLineOfSightClear = reinterpret_cast<GetIsLineOfSightClearFn>(
			mem::find("48 8B C4 44 88 48 20 44 88 40 18 55 53 56 57 41 55 41 56 48 8D 68 C9 48 81 EC D8 00 00 00 0F 29 78 98 45 0F B6 D9"));
		log("labels: GetIsLineOfSightClear %p", getIsLineOfSightClear);
	}
	if (!drawAspectRatioPtr)
	{
		// CDraw::SetFOV (1/1 unique in SanAndreas.exe): reads CDraw::ms_fAspectRatio (+4) and writes CDraw::ms_fFOV (+0x3C).
		if (uint8_t* setFov = mem::find("F3 0F 10 0D ? ? ? ? 84 D2 75 2C 38 15 ? ? ? ? 74 10 F3 0F 10 15 ? ? ? ? 0F 2F CA 72 03 0F 28 CA "
		                                "F3 0F 5C 0D ? ? ? ? F3 0F 59 0D ? ? ? ? F3 0F 58 C1 F3 0F 11 05 ? ? ? ? C3"))
		{
			drawAspectRatioPtr = reinterpret_cast<const float*>(mem::rip(setFov + 4));
			drawFovPtr = reinterpret_cast<const float*>(mem::rip(setFov + 0x3C));
		}
		log("labels: CDraw aspect=%p fov=%p", drawAspectRatioPtr, drawFovPtr);
	}
	if (!getBoneIndex)
	{
		getBoneIndex = reinterpret_cast<decltype(getBoneIndex)>(mem::find("8B 81 40 14 00 00 4C 8B D9 3B 81 6C 14 00 00"));
		getNodeIndex = reinterpret_cast<decltype(getNodeIndex)>(mem::find("48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 30 48 8B 01 48 8B F1"));
		getBoneTransform = reinterpret_cast<decltype(getBoneTransform)>(mem::find("48 8B C4 55 53 56 57 41 54 41 56 41 57 48 8D A8 D8 FE FF FF"));
		matrixFromFTransform = reinterpret_cast<decltype(matrixFromFTransform)>(mem::find("48 83 EC 18 33 C0 0F 29 34 24 89 41 0C"));
		log("labels: bone fns %p %p %p %p", getBoneIndex, getNodeIndex, getBoneTransform, matrixFromFTransform);
	}
	client.on(Rpc::Create3DTextLabel, [](BitStream& bs) {
		uint16_t id;
		Label l;
		uint8_t los;
		if (!bs.Read(id) || !bs.Read(l.color) || !read(bs, l.offset) || !bs.Read(l.distance) || !bs.Read(los) || !bs.Read(l.player)
			|| !bs.Read(l.vehicle) || !readCompressedStr(bs, l.text))
			return;
		l.text = encoding::cp1252ToUtf8(l.text);
		l.pos = l.offset;
		l.testLOS = los != 0;
		l.losClear = true;
		l.lastLosAt = 0;
		if (l.player != 0xFFFF && l.player == localPlayerId)
			l.visible = false;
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
		tags[id].bubble = encoding::cp1252ToUtf8(text);
		tags[id].bubbleColor = color;
		tags[id].bubbleDistance = dist;
		tags[id].bubbleUntil = GetTickCount64() + expire;
	});
	client.on(Rpc::ShowNameTagForPlayer, [](BitStream& bs) {
		uint16_t id;
		uint8_t show;
		if (bs.Read(id) && bs.Read(show) && id < tags.size())
		{
			std::lock_guard lock(render::uiMutex);
			tags[id].shown = show != 0;
		}
	});
}

void init(const InitGame& init)
{
	std::lock_guard lock(render::uiMutex);
	tagDistance = init.nameTagDrawDistance;
	showTags = init.showNameTags;
	nameTagLOS = !init.disableNameTagLOS;
	localPlayerId = init.playerId;
}

void reset()
{
	dirtyTagIds.clear();
	gameActiveTagIds.clear();
	for (PendingTag& p : pendingTags)
		p = {};
	std::lock_guard lock(render::uiMutex);
	labels.clear();
	vehicleDebugs.clear();
	activeTagIds.clear();
	highlight = {};
	nameTagLOS = true;
	localPlayerId = 0xFFFF;
	for (Tag& t : tags)
		t = {};
}

void setHighlight(const world::ObjectHit& hit)
{
	if (hit.id == 0xFFFF && highlight.id == 0xFFFF)
		return;
	std::lock_guard lock(render::uiMutex);
	highlight = hit;
}

void cursorRay(float x, float y, float length, Vec3& from, Vec3& to)
{
	int w = 0, h = 0;
	game::screenSize(w, h);
	from = to = cameraPos;
	Vec3 f, r, u;
	if (w <= 0 || h <= 0 || !basis(f, r, u))
		return;
	float tanH = 1.0f, tanV = 1.0f;
	tanHalfAxes(float(w), float(h), tanH, tanV);
	const float nx = (2.0f * x / float(w) - 1.0f) * tanH;
	const float ny = (1.0f - 2.0f * y / float(h)) * tanV;
	Vec3 d { f.x + r.x * nx + u.x * ny, f.y + r.y * nx + u.y * ny, f.z + r.z * nx + u.z * ny };
	const float dl = std::hypot(d.x, d.y, d.z);
	to = { from.x + d.x / dl * length, from.y + d.y / dl * length, from.z + d.z / dl * length };
}

bool toggleVehicleDebug()
{
	std::lock_guard lock(render::uiMutex);
	vehicleDebug = !vehicleDebug;
	if (!vehicleDebug)
		vehicleDebugs.clear();
	return vehicleDebug;
}

bool toggleNameTagStatus()
{
	std::lock_guard lock(render::uiMutex);
	nameTagStatus = !nameTagStatus;
	return nameTagStatus;
}

void setNameTagStatus(bool enabled)
{
	std::lock_guard lock(render::uiMutex);
	nameTagStatus = enabled;
}

void setPlayer(uint16_t id, bool streamed, const Vec3& pos, const std::string& name, uint32_t color, float health, float armour, bool paused)
{
	if (id >= pendingTags.size())
		return;
	// Game-thread-only staging cache: diff incoming fields and defer render::uiMutex sync to tick().
	PendingTag& p = pendingTags[id];
	if (!streamed)
	{
		if (!p.streamed && !p.paused)
			return;
		if (p.streamed)
		{
			if (const auto it = std::find(gameActiveTagIds.begin(), gameActiveTagIds.end(), id); it != gameActiveTagIds.end())
			{
				*it = gameActiveTagIds.back();
				gameActiveTagIds.pop_back();
			}
		}
		p.streamed = false;
		p.paused = false;
		if (!p.dirty)
		{
			p.dirty = true;
			dirtyTagIds.push_back(id);
		}
		return;
	}

	const bool nameChanged = !p.formatted || p.rawName != name;
	const bool changed = !p.streamed || nameChanged
		|| p.pos.x != pos.x || p.pos.y != pos.y || p.pos.z != pos.z
		|| p.color != color || p.health != health || p.armour != armour || p.paused != paused;
	if (!changed)
		return;

	if (!p.streamed)
		gameActiveTagIds.push_back(id);
	p.streamed = true;
	p.pos = pos;
	p.color = color;
	p.health = health;
	p.armour = armour;
	p.paused = paused;
	if (nameChanged)
	{
		p.rawName = name;
		char utf8Name[64];
		encoding::cp1252ToUtf8(name, utf8Name, sizeof(utf8Name));
		std::snprintf(p.displayName, sizeof(p.displayName), "%s (%u)", utf8Name, id);
		p.formatted = true;
		p.nameChanged = true;
	}
	if (!p.dirty)
	{
		p.dirty = true;
		dirtyTagIds.push_back(id);
	}
}

void tick()
{
	Vec3 pos, look;
	game::command(0x068D, { &pos.x, &pos.y, &pos.z });    // GET_ACTIVE_CAMERA_COORDINATES
	game::command(0x068E, { &look.x, &look.y, &look.z }); // GET_ACTIVE_CAMERA_POINT_AT
	const uint8_t* cam = game::activeCam();
	float aspect = 0.0f;
	if (drawAspectRatioPtr)
	{
		const float ar = *drawAspectRatioPtr;
		if (std::isfinite(ar) && ar > 0.25f && ar < 10.0f)
			aspect = ar;
	}
	if (aspect <= 0.0f)
	{
		int sw = 0, sh = 0;
		game::screenSize(sw, sh);
		aspect = (sw > 0 && sh > 0) ? (float(sw) / float(sh)) : (16.0f / 9.0f);
	}
	float fov = 0.0f;
	if (drawFovPtr)
	{
		const float f = *drawFovPtr;
		if (std::isfinite(f) && f > 1.0f && f < 179.0f)
			fov = f;
	}
	if (fov <= 0.0f)
	{
		const float rawFov = cam ? *reinterpret_cast<const float*>(cam + 0x8) : 70.0f;
		fov = std::clamp(rawFov + (aspect - (4.0f / 3.0f)) * 24.75f, 1.0f, 179.0f);
	}

	scratchQueries.clear();
	bool wantVehDebug = false;
	{
		std::lock_guard lock(render::uiMutex);
		wantVehDebug = vehicleDebug;
		scratchQueries.reserve(labels.size());
		for (const auto& [id, l] : labels)
			if (l.player != 0xFFFF || l.vehicle != 0xFFFF)
				scratchQueries.push_back({ id, l.player, l.vehicle, l.offset, {}, true });
	}

	// Execute game opcodes (0x00A0, vehicle lookups, debugInfo) outside render::uiMutex to avoid stalling UI thread.
	std::vector<vehicles::DebugEntry> nextVehDebugs = wantVehDebug ? vehicles::debugInfo() : std::vector<vehicles::DebugEntry> {};
	for (AttachedQuery& q : scratchQueries)
	{
		if (q.player != 0xFFFF)
		{
			if (q.player == localPlayerId)
			{
				q.visible = false;
				continue;
			}
			const int32_t ped = pedOf(q.player);
			q.visible = ped != -1;
			if (q.visible)
			{
				game::command(0x00A0, { ped, &q.base.x, &q.base.y, &q.base.z });
				q.base.x += q.offset.x;
				q.base.y += q.offset.y;
				q.base.z += q.offset.z;
			}
		}
		else if (q.vehicle != 0xFFFF)
		{
			const game::Matrix* m = game::matrixOf(game::vehiclePtr(vehicles::handleOf(q.vehicle)));
			q.visible = m != nullptr;
			if (m)
			{
				q.base = {
					m->pos.x + m->right.x * q.offset.x + m->forward.x * q.offset.y + m->up.x * q.offset.z,
					m->pos.y + m->right.y * q.offset.x + m->forward.y * q.offset.y + m->up.y * q.offset.z,
					m->pos.z + m->right.z * q.offset.x + m->forward.z * q.offset.y + m->up.z * q.offset.z,
				};
			}
		}
	}

	// Query remote ped head bone world positions on GameThread outside render::uiMutex.
	scratchHeadQueries.clear();
	scratchHeadQueries.reserve(gameActiveTagIds.size());
	for (const uint16_t id : gameActiveTagIds)
	{
		const PendingTag& p = pendingTags[id];
		if (!p.streamed)
			continue;
		Vec3 head { p.pos.x, p.pos.y, p.pos.z + 1.0f };
		const bool hasHead = pedOf && queryPedHeadPos(pedOf(id), p.pos, head);
		scratchHeadQueries.push_back({ id, head, hasHead });
	}

	const ULONGLONG now = GetTickCount64();
	scratchLosQueries.clear();

	{
		std::lock_guard lock(render::uiMutex);
		cameraPos = pos, cameraLook = look;
		cameraFov = fov;
		cameraAspect = aspect;
		vehicleDebugs = std::move(nextVehDebugs);
		for (const uint16_t id : dirtyTagIds)
		{
			PendingTag& p = pendingTags[id];
			p.dirty = false;
			Tag& t = tags[id];
			const bool wasStreamed = t.streamed;
			t.streamed = p.streamed;
			if (!p.streamed)
			{
				t.paused = false;
				t.losClear = true;
				t.hasHeadBone = false;
				t.lastLosAt = 0;
				if (wasStreamed)
				{
					if (const auto it = std::find(activeTagIds.begin(), activeTagIds.end(), id); it != activeTagIds.end())
					{
						*it = activeTagIds.back();
						activeTagIds.pop_back();
					}
				}
				continue;
			}
			if (!wasStreamed)
				activeTagIds.push_back(id);
			t.pos = p.pos;
			t.color = p.color;
			t.health = p.health;
			t.armour = p.armour;
			t.paused = p.paused;
			if (p.nameChanged)
			{
				std::memcpy(t.name, p.displayName, sizeof(t.name));
				p.nameChanged = false;
			}
		}
		dirtyTagIds.clear();

		for (const HeadQuery& hq : scratchHeadQueries)
		{
			Tag& t = tags[hq.id];
			if (t.streamed)
			{
				t.headPos = hq.headPos;
				t.hasHeadBone = hq.hasHeadBone;
			}
		}

		for (const AttachedQuery& q : scratchQueries)
		{
			if (const auto it = labels.find(q.id); it != labels.end())
			{
				Label& l = it->second;
				l.visible = q.visible;
				if (q.visible)
					l.pos = q.base;
			}
		}
		if (getIsLineOfSightClear)
		{
			for (const auto& [id, l] : labels)
			{
				if (l.visible && l.testLOS && distanceSq(l.pos, pos) <= l.distance * l.distance && world::shouldRefreshLos(now, l.lastLosAt))
					scratchLosQueries.push_back({ false, id, l.pos, l.lastLosAt, true });
			}
			if (nameTagLOS)
			{
				const float tagDistSq = tagDistance * tagDistance;
				for (const uint16_t i : activeTagIds)
				{
					const Tag& t = tags[i];
					if (!t.streamed)
						continue;
					const float dSq = distanceSq(t.pos, pos);
					const bool wantTag = showTags && t.shown && dSq <= tagDistSq;
					const bool wantBubble = t.bubbleUntil > now && dSq <= t.bubbleDistance * t.bubbleDistance;
					if ((wantTag || wantBubble) && world::shouldRefreshLos(now, t.lastLosAt))
					{
						const Vec3 losTarget = t.hasHeadBone ? t.headPos : Vec3 { t.pos.x, t.pos.y, t.pos.z + 1.0f };
						scratchLosQueries.push_back({ true, i, losTarget, t.lastLosAt, true });
					}
				}
			}
		}
	}

	if (!scratchLosQueries.empty())
	{
		// Amortize LOS raycasts on GameThread outside render::uiMutex (prioritize stalest/new entries first).
		if (scratchLosQueries.size() > world::MaxLosChecksPerTick)
		{
			std::nth_element(scratchLosQueries.begin(), scratchLosQueries.begin() + world::MaxLosChecksPerTick, scratchLosQueries.end(),
				[](const LosQuery& a, const LosQuery& b) { return a.lastAt < b.lastAt; });
			scratchLosQueries.resize(world::MaxLosChecksPerTick);
		}
		for (LosQuery& q : scratchLosQueries)
			q.clear = getIsLineOfSightClear(&pos, &q.target, true, false, false, true, false, false, false);

		std::lock_guard lock(render::uiMutex);
		for (const LosQuery& q : scratchLosQueries)
		{
			if (q.isTag)
			{
				if (q.id < tags.size() && tags[q.id].streamed)
				{
					tags[q.id].losClear = q.clear;
					tags[q.id].lastLosAt = now;
				}
			}
			else if (const auto it = labels.find(q.id); it != labels.end())
			{
				it->second.losClear = q.clear;
				it->second.lastLosAt = now;
			}
		}
	}
}

void draw()
{
	ImDrawList* dl = ImGui::GetBackgroundDrawList();
	ImFont* font = ImGui::GetFont();
	const ImVec2 screen = ImGui::GetIO().DisplaySize;
	const float scale = screen.y / 1080.0f;
	const float size = font->LegacySize * 0.9f;
	const ULONGLONG now = GetTickCount64();

	const CameraProjector projectFast(screen);

	ImVec2 at;
	for (const auto& [id, l] : labels)
	{
		const uint8_t alpha = uint8_t(l.color & 0xFF);
		if (alpha > 0 && l.visible && (!l.testLOS || l.losClear) && distanceSq(l.pos, cameraPos) <= l.distance * l.distance && projectFast(l.pos, at))
			drawColored(dl, font, size, at, l.text, rgba(l.color, alpha), true);
	}
	if (highlight.id != 0xFFFF)
	{
		// samp.dll: the object's three local axes, 1 m each way, then its id/model/distance at the origin.
		const game::Matrix& m = highlight.matrix;
		const Vec3 p { m.pos.x, m.pos.y, m.pos.z };
		for (const game::Vec& a : { m.right, m.forward, m.up })
		{
			ImVec2 from, to;
			if (!projectFast({ p.x + a.x, p.y + a.y, p.z + a.z }, from) || !projectFast({ p.x - a.x, p.y - a.y, p.z - a.z }, to))
				break;
			dl->AddLine(from, to, IM_COL32(0xCC, 0x99, 0x99, 0xFF));
		}
		char buf[96];
		const int n = std::snprintf(buf, sizeof(buf), "[id: %u, type: %d]\nDistance: %.2fm\n", highlight.id, highlight.model, distance(p, cameraPos));
		if (n > 0 && projectFast(p, at))
			drawColored(dl, font, size, at, std::string_view(buf, size_t(std::min<int>(n, sizeof(buf) - 1))), IM_COL32(0xD4, 0x7B, 0x75, 0xFF));
	}
	if (vehicleDebug)
	{
		for (const auto& v : vehicleDebugs)
		{
			const float dist = distance(v.pos, cameraPos);
			if (dist > 100.0f || !projectFast({ v.pos.x, v.pos.y, v.pos.z + 1.0f }, at))
				continue;
			char buf[256];
			const int n = std::snprintf(buf, sizeof(buf),
				"[id: %u, type: %u, health: %.1f, preloaded: 0]\nDistance: %.2fm\nPassengerSeats: %d\ncPos: %.3f, %.3f, %.3f\nsPos: %.3f, %.3f, %.3f",
				v.id, v.model, v.health, dist, v.seats, v.pos.x, v.pos.y, v.pos.z, v.spawnPos.x, v.spawnPos.y, v.spawnPos.z);
			if (n > 0)
				drawColored(dl, font, size, at, std::string_view(buf, size_t(std::min<int>(n, sizeof(buf) - 1))), IM_COL32(0xA9, 0xC4, 0xE4, 0xFF));
		}
	}
	const float tagDistSq = tagDistance * tagDistance;
	const float barBorder = std::max(1.0f, std::round(scale));
	for (const uint16_t id : activeTagIds)
	{
		Tag& t = tags[id];
		if (!t.streamed)
			continue;
		const float distSq = distanceSq(t.pos, cameraPos);
		const float dist = std::sqrt(distSq);
		const Vec3 head = t.hasHeadBone
			? Vec3 { t.headPos.x, t.headPos.y, t.headPos.z + 0.25f + dist * 0.045f }
			: Vec3 { t.pos.x, t.pos.y, t.pos.z + 1.0f + dist * 0.045f };
		if (!projectFast(head, at))
			continue;
		float y = at.y;
		const bool losOk = !nameTagLOS || t.losClear;
		if (losOk && t.bubbleUntil > now && distSq <= t.bubbleDistance * t.bubbleDistance)
		{
			const uint8_t bubbleAlpha = uint8_t(t.bubbleColor & 0xFF);
			if (bubbleAlpha > 0)
			{
				const float lines = float(std::count(t.bubble.begin(), t.bubble.end(), '\n') + 1);
				drawColored(dl, font, size, ImVec2(at.x, y - size * (lines + 1.2f)), t.bubble, rgba(t.bubbleColor, bubbleAlpha));
			}
		}
		if (!showTags || !t.shown || !losOk || distSq > tagDistSq)
			continue;
		const ImVec2 text = font->CalcTextSizeA(size, FLT_MAX, 0, t.name);
		outlined(dl, font, size, ImVec2(at.x - text.x / 2, y - text.y), rgba(t.color), t.name);
		const ImVec2 barSize(60 * scale, 6 * scale);
		y += 4 * scale;
		const float barsTop = y;
		if (t.armour > 0)
		{
			bar(dl, ImVec2(at.x - barSize.x / 2, y), barSize, t.armour / 100, IM_COL32(0x40, 0x40, 0x40, 0xFF), IM_COL32(0xC8, 0xC8, 0xC8, 0xFF), barBorder);
			y += barSize.y + 3 * scale;
		}
		bar(dl, ImVec2(at.x - barSize.x / 2, y), barSize, t.health / 100, IM_COL32(0x4B, 0x0B, 0x14, 0xFF), IM_COL32(0xB9, 0x22, 0x28, 0xFF), barBorder);
		if (nameTagStatus && t.paused)
		{
			const float barsBottom = y + barSize.y;
			const float iconH = std::max(12.0f * scale, barsBottom - barsTop);
			hourglass(dl, ImVec2(at.x - barSize.x / 2 - iconH * 0.55f - 4.0f * scale, (barsTop + barsBottom) * 0.5f), iconH);
		}
	}
}

bool project(const Vec3& p, ImVec2& out)
{
	return CameraProjector(ImGui::GetIO().DisplaySize)(p, out);
}
}
