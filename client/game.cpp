#include "game.hpp"

#include "loadscreen.hpp"
#include "log.hpp"
#include "memory.hpp"

#include <safetyhook.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <mutex>
#include <utility>

namespace sampde::game
{
void (*onEarlyInit)();
void (*onScriptsProcess)();
void (*onHudDraw)();
bool (*onPedDamagePre)(uint8_t* victim, uint8_t* attacker, float rawDamage, uint32_t weapon, uint32_t bodypart);
void (*onPedDamagePost)(uint8_t* victim, uint8_t* attacker, float damage, uint32_t weapon, uint32_t bodypart);
void (*onBulletImpact)(uint8_t* owner, uint32_t weapon, uint8_t* hitEntity, const Vec& origin, const Vec& end, const Vec* hitPos,
	int32_t incrementalDamage);
void (*onBridgeTick)();

namespace
{
	using CommandHandler = bool (*)(void* script, int opcode);

	// CRunningScript (DE x64) offsets.
	constexpr size_t ScriptBaseIp = 0x18, ScriptIp = 0x20, ScriptLocals = 0x6C, ScriptCondResult = 0x115, ScriptNotFlag = 0x122;

	uint8_t* theScriptsProcess;
	CommandHandler* commandHandlers;
	SafetyHookInline scriptsProcessHook;
	SafetyHookInline runningScriptProcessHook;
	SafetyHookInline placeOnRoadHook;
	SafetyHookInline drawAreaNameHook;
	SafetyHookInline drawAfterFadeHook;
	SafetyHookInline camProcessVisHook;
	SafetyHookInline camFollowPedHook;
	uint8_t* cpad0;
	int32_t hiddenPed = -1;
	uint8_t* (*getColModel)(const uint8_t*);
	int (*getScreenW)();
	int (*getScreenH)();
	void (*fontRenderBuffer)();
	void (*fontPrintString)(float x, float y, const wchar_t* text);
	void (*fontSetColor)(uint32_t rgba);
	void (*fontSetDropColor)(uint32_t rgba);
	void (*fontSetStyle)(uint8_t style);
	void (*fontSetOrient)(uint8_t orient);
	float (*fontGetStringWidth)(const wchar_t* text, bool full, bool scriptText);
	uint8_t* fontBase;
	void (*spriteSetVertices)(const float* rect, const uint32_t* c0, const uint32_t* c1, const uint32_t* c2, const uint32_t* c3);
	void (*spriteRender2d)(void*, void* verts);
	void* spriteVerts;
	void** spriteRaster;
	void** uiManagerPtr;
	uint32_t uiTexMapOffset;
	void* (*findUiTexture)(void* map, const char* name);
	uint32_t uiCreateRwTexVtblOffset;
	void** zoneNamePtr;
	void** lastZoneNamePtr;
	int32_t* zoneState;
	int32_t* zoneFadeTimer;
	bool zoneNamesAllowed;
	SafetyHookInline updatePlayerInfoHook;
	SafetyHookInline splashShowHook;
	SafetyHookInline movieSetupHook;
	SafetyHookInline startIntroMovieHook;
	SafetyHookInline showingLegalHook;
	SafetyHookInline startLoadTransitionHook;
	SafetyHookInline bridgeTickHook;
	SafetyHookInline winInitHook;
	SafetyHookInline winShowHook;
	SafetyHookInline computeDamageResponseHook;
	SafetyHookInline doBulletImpactHook;
	SafetyHookInline vehCollisionHook;
	SafetyHookInline pedCollisionHook;
	bool vehCollisionsDisabled = false;
	uint8_t* colLocalPed = nullptr;
	uint8_t* colLocalVeh = nullptr;
	bool (*weaponProcessLineOfSight)(const Vec* start, const Vec* end, void* outCol, uint8_t** outEntity);
	void (*addGunflashAndSmoke)(uint8_t* unused, uint8_t* rwObject, const Vec* origin, const Vec* dir, bool doGunFlash, void* weaponObj);
	void (*addMuzzleFlash)(const int32_t* weapon, uint8_t* ped, const Vec* pos, const float* forwardXY, float scale);
	void (*weaponAudioFire)(uint8_t* weaponAudioEntity, int32_t eventId);
	uint8_t** pIgnoreEntity;
	uint8_t* bIncludeCarTyres;
	bool (*isWidgetValid)(const void* handle);
	void* (*resolveWidget)(const void* handle);
	void (*setContentText)(void* uwidget, const void* ftext, const float* color);
	const void* (*emptyFText)();
	bool clockAllowed;
	uint8_t** gameEnginePtr;
	void* (*findTaskByType)(void* pedIntel, int32_t taskId);
	void (*scannerReport)(uint8_t* scanner, int64_t event, int32_t crime, const Vec* pos);
	uint8_t* scannerPlayerSite; // the scanner's inlined FindPlayerPed; struct offsets are read from it
	uint8_t** playerInfo0;      // CPlayerInfo[0]: ped at +0, CWanted* at +8
	const uint8_t* vehAudioSettings;
	uint8_t* radarTraceBase;
	uint8_t* stuntBonusActive;
	int32_t pedWeaponSlotOffset;
	int32_t pedWeaponsOffset;
	uint32_t* gameTimeMs;
	uint32_t* prevGameTimeMs;

	void* startNewGameThunk;
	void* bridge;
	int startNewGameVtblOffset;
	bool startRequested;
	std::once_flag earlyInitOnce;

	// Parameterless natives of the UE bridge class the frontend calls often; any of them reveals the object.
	constexpr const char* BridgeNatives[] = { "IsPlayingGame", "GetCurrentInputType", "DoesGameViewportHaveFocus", "GetPlatformType",
		"IsVeryWideScreen" };
	using Exec = void (*)(void* context, void* stack, void* result);
	Exec bridgeOriginals[std::size(BridgeNatives)];

	alignas(16) uint8_t fakeScript[0x400];
	bool scriptReady;
	uint8_t bytecode[256];

	void hookedScriptsProcess()
	{
		scriptsProcessHook.call();
		if (onScriptsProcess)
			onScriptsProcess();
	}

	// Story scripts (main.scm and missions) never run in multiplayer.
	uint64_t blockedRunningScriptProcess(void*)
	{
		return 0;
	}

	// DE's CHud::DrawAreaName ignores DISPLAY_ZONE_NAMES (0x09BA); enforce it here and clear any active widget text.
	void hookedDrawAreaName()
	{
		if (!zoneNamesAllowed)
		{
			if (*zoneState == 0)
				return;
			*lastZoneNamePtr = *zoneNamePtr;
			*zoneFadeTimer = -1;
			*zoneState = 3;
		}
		drawAreaNameHook.call();
	}

	void hookedDrawAfterFade()
	{
		drawAfterFadeHook.call();
		if (onHudDraw)
			onHudDraw();
	}

	// CCamera::Process resets FindPlayerPed()->bIsVisible every frame outside MODE_FIXED; keep the local ped hidden while spectating.
	void hookedCamProcessVis(void* cam)
	{
		camProcessVisHook.call(cam);
		if (hiddenPed != -1)
			if (uint8_t* p = pedPtr(hiddenPed))
				p[0x30] &= ~0x80;
	}

	// CCam::Process_FollowPed rejects non-player peds (m_nPedType > 1) and ignores look-around when player control is off.
	void hookedCamFollowPed(uint8_t* cam, float* targetPos, float targetOrient, float speedVar, float a5, uint8_t a6)
	{
		uint8_t* target = *reinterpret_cast<uint8_t**>(cam + 0x1A0);
		uint8_t* local = hiddenPed != -1 ? pedPtr(hiddenPed) : nullptr;
		if (local && target && target != local && (target[0x6A] & 7) == 3)
		{
			auto* pedType = reinterpret_cast<uint32_t*>(target + 0x7E0);
			const uint32_t savedType = *pedType;
			if (savedType > 1)
				*pedType = 0;
			auto* disableCtrl = cpad0 ? reinterpret_cast<int16_t*>(cpad0 + 0x30) : nullptr;
			const int16_t savedCtrl = disableCtrl ? *disableCtrl : 0;
			if (disableCtrl)
				*disableCtrl = 0;
			camFollowPedHook.call<void>(cam, targetPos, targetOrient, speedVar, a5, a6);
			if (disableCtrl)
				*disableCtrl = savedCtrl;
			*pedType = savedType;
			return;
		}
		camFollowPedHook.call<void>(cam, targetPos, targetOrient, speedVar, a5, a6);
	}

	// DE's WIDGET_PLAYER_INFO always formats %.2d:%.2d and pushes it via SetContentText; clear it when hidden.
	void hookedUpdatePlayerInfo(uint8_t* widget, int32_t money, int32_t hours, int32_t minutes, const float* moneyColor)
	{
		if (clockAllowed)
		{
			updatePlayerInfoHook.call<void>(widget, money, hours, minutes, moneyColor);
			return;
		}
		*reinterpret_cast<int32_t*>(widget + 0x1A4) = -1;
		*reinterpret_cast<int32_t*>(widget + 0x1A8) = -1;
		updatePlayerInfoHook.call<void>(widget, money, -1, -1, moneyColor);
		if (isWidgetValid && resolveWidget && setContentText && emptyFText &&
			*reinterpret_cast<int32_t*>(widget + 0x15C) != -1 && isWidgetValid(widget + 0x15C))
		{
			if (void* uwidget = resolveWidget(widget + 0x15C))
			{
				alignas(16) static constexpr float clearColor[4] = {};
				setContentText(uwidget, emptyFText(), clearColor);
			}
		}
	}
	// CTrailer has no wheel spheres in CColData, so CAutomobile::PlaceOnRoadProperly crashes on spawn.
	void hookedPlaceOnRoad(uint8_t* vehicle)
	{
		if (!vehicle || *reinterpret_cast<const int32_t*>(vehicle + 0x894) == 10)
			return;
		if (getColModel)
		{
			const uint8_t* col = getColModel(vehicle);
			const uint8_t* data = col ? *reinterpret_cast<const uint8_t* const*>(col + 0x30) : nullptr;
			if (!data || !*reinterpret_cast<void* const*>(data + 0x18))
				return;
		}
		placeOnRoadHook.call(vehicle);
	}

	struct DamageCalc
	{
		uint8_t* damager;
		float damageFactor;
		int32_t pedPieceType;
		int32_t weaponType;
		uint8_t unk;
	};
	struct DamageResponse
	{
		float damageHealth;
		float damageArmour;
		uint8_t healthZero;
		uint8_t forceDeath;
		uint8_t damageCalculated;
	};

	void hookedComputeDamageResponse(DamageCalc* calc, uint8_t* victim, DamageResponse* out, bool speak)
	{
		if (!calc || !victim || !out || out->damageCalculated)
		{
			computeDamageResponseHook.call(calc, victim, out, speak);
			return;
		}
		uint8_t* attacker = calc->damager;
		if (attacker)
		{
			const uint8_t type = attacker[0x6A] & 7;
			if (type == 2) // CVehicle -> driver CPed
				attacker = *reinterpret_cast<uint8_t**>(attacker + 0x6A8);
			else if (type != 3)
				attacker = nullptr;
		}
		const uint32_t weapon = uint32_t(calc->weaponType);
		const uint32_t bodypart = (calc->pedPieceType >= 3 && calc->pedPieceType <= 9) ? uint32_t(calc->pedPieceType) : 3u;
		if (onPedDamagePre && !onPedDamagePre(victim, attacker, calc->damageFactor, weapon, bodypart))
		{
			out->damageHealth = 0.0f;
			out->damageArmour = 0.0f;
			out->healthZero = 0;
			out->forceDeath = 0;
			out->damageCalculated = 1;
			return;
		}
		computeDamageResponseHook.call(calc, victim, out, speak);
		if (onPedDamagePost)
		{
			const float total = out->damageHealth + out->damageArmour;
			if (total > 0.0f)
				onPedDamagePost(victim, attacker, total, weapon, bodypart);
		}
	}

	struct ColPoint
	{
		Vec point;
		float pad0;
		Vec normal;
		float pad1;
		uint8_t extra[32];
	};

	void hookedDoBulletImpact(const int32_t* weapon, uint8_t* owner, uint8_t* hitEntity, const Vec* origin, const Vec* end,
		const ColPoint* colPoint, int32_t incrementalDamage)
	{
		if (onBulletImpact && weapon && origin && end)
			onBulletImpact(owner, uint32_t(*weapon), hitEntity, *origin, *end, colPoint ? &colPoint->point : nullptr, incrementalDamage);
		doBulletImpactHook.call(weapon, owner, hitEntity, origin, end, colPoint, incrementalDamage);
	}

	void hookedVehCollision(uint8_t* self, uint8_t* other, uint8_t flag, uint8_t* skip1, uint8_t* skip2, uint8_t* skip3, uint8_t* skip4)
	{
		if (vehCollisionsDisabled && other && self != other && skip1)
		{
			const uint8_t otherType = other[0x6A] & 7;
			if (((self == colLocalVeh || other == colLocalVeh) && otherType == 2)
				|| (other == colLocalPed && self != colLocalVeh))
			{
				*skip1 = 1;
				return;
			}
		}
		vehCollisionHook.call(self, other, flag, skip1, skip2, skip3, skip4);
	}

	void hookedPedCollision(uint8_t* self, uint8_t* other, uint8_t flag, uint8_t* skip1, uint8_t* skip2, uint8_t* skip3, uint8_t* skip4)
	{
		if (vehCollisionsDisabled && self == colLocalPed && other && other != colLocalVeh && (other[0x6A] & 7) == 2 && skip1)
		{
			*skip1 = 1;
			return;
		}
		pedCollisionHook.call(self, other, flag, skip1, skip2, skip3, skip4);
	}

	void runEarlyInit(const char* source)
	{
		std::call_once(earlyInitOnce, [source] {
			log("boot: early render init via %s", source);
			loadscreen::progress(30.0f, 50.0f, 40.0f);
			if (onEarlyInit)
				onEarlyInit();
		});
	}

	void hookedSplashShow() { log("boot: skipped FPlatformSplash::Show"); }

	void hookedMovieSetup(void*)
	{
		runEarlyInit("MovieSetup");
		log("boot: skipped MoviePlayer StartupMovies");
	}

	void hookedStartIntroMovie(void*) { log("boot: skipped StartIntroMovie"); }

	uint8_t hookedShowingLegal() { return 0; }

	void hookedStartLoadTransition(void*) {}

	void hookedWinInit(void* self, void* def, void* inst, void* hInst, void* parent)
	{
		runEarlyInit("FWindowsWindow::Initialize");
		log("boot: FWindowsWindow::Initialize");
		winInitHook.call(self, def, inst, hInst, parent);
	}

	void hookedWinShow(void* self)
	{
		log("boot: FWindowsWindow::Show");
		winShowHook.call(self);
	}

	void hookedBridgeTick(void* b, float dt)
	{
		bridgeTickHook.call(b, dt);
		if (!bridge)
			bridge = b, loadscreen::progress(50.0f, 55.0f, 2.0f), log("UE bridge object %p (via Tick)", b);
		// Wait until case 6 creates UI_Menu_Base (bridge + 0x348) so engine tables (DEFAULT.DAT/GTA.DAT) are ready.
		if (!startRequested && *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(b) + 0x348))
			startNewGame();
		if (onBridgeTick)
			onBridgeTick();
	}

	template <size_t I>
	void bridgeExec(void* context, void* stack, void* result)
	{
		bridgeOriginals[I](context, stack, result);
		if (!bridge)
			bridge = context, loadscreen::progress(50.0f, 55.0f, 2.0f), log("UE bridge object %p (via %s)", context, BridgeNatives[I]);
		if (!startRequested && *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(context) + 0x348))
			startNewGame();
	}

	template <size_t... I>
	void hookBridgeNatives(std::index_sequence<I...>)
	{
		constexpr Exec wrappers[] = { bridgeExec<I>... };
		for (size_t i = 0; i < sizeof...(I); ++i)
		{
			void** slot = mem::nativeSlot(BridgeNatives[i]);
			if (!slot)
			{
				log("native %s not found", BridgeNatives[i]);
				continue;
			}
			bridgeOriginals[i] = reinterpret_cast<Exec>(*slot);
			DWORD old;
			VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old);
			*slot = reinterpret_cast<void*>(wrappers[i]);
			VirtualProtect(slot, sizeof(void*), old, &old);
		}
	}
}

namespace
{
	// SA's CPool: entity array and a byte of handle generation per slot.
	struct Pool
	{
		uint8_t* objects;
		int8_t* flags;
	};
	Pool** pedPool;
	Pool** vehiclePool;
	Pool** objectPool;
	uint8_t* activeCamIndex;
	uint8_t* cams; // CCamera::Cams[3], 0x1B8 bytes each

	uint8_t* fromHandle(Pool** pool, size_t size, int32_t handle)
	{
		if (!pool || !*pool || handle < 0)
			return nullptr;
		const int32_t index = handle >> 8;
		return (*pool)->flags[index] == int8_t(handle & 0xFF) ? (*pool)->objects + size_t(index) * size : nullptr;
	}
}

uint8_t* pedPtr(int32_t handle)
{
	return fromHandle(pedPool, 0xB10, handle);
}

uint8_t* vehiclePtr(int32_t handle)
{
	return fromHandle(vehiclePool, 0xDB8, handle);
}

uint8_t* objectPtr(int32_t handle)
{
	return fromHandle(objectPool, 0x248, handle);
}

uint8_t* activeCam()
{
	return cams + size_t(*activeCamIndex) * 0x1B8;
}

Matrix* matrixOf(uint8_t* entity)
{
	return entity ? *reinterpret_cast<Matrix**>(entity + 0x18) : nullptr;
}

const uint8_t* colModelOf(uint8_t* entity)
{
	return entity && getColModel ? getColModel(entity) : nullptr;
}

Vec* moveSpeed(uint8_t* entity)
{
	return reinterpret_cast<Vec*>(entity + 0x7C);
}

Vec* turnSpeed(uint8_t* entity)
{
	return reinterpret_cast<Vec*>(entity + 0x88);
}

void* scriptsProcess()
{
	return theScriptsProcess;
}

void screenSize(int& w, int& h)
{
	w = getScreenW ? getScreenW() : 0;
	h = getScreenH ? getScreenH() : 0;
}

float measureFontText(uint8_t style, float scaleX, const wchar_t* text, bool proportional)
{
	if (!fontBase || !fontSetStyle || !fontGetStringWidth || !text || !*text || style >= 4)
		return 0.0f;
	*reinterpret_cast<float*>(fontBase + 0x04) = scaleX;
	*reinterpret_cast<uint8_t*>(fontBase + 0x1D) = proportional ? 1 : 0;
	fontSetStyle(style);
	return fontGetStringWidth(text, true, false);
}

void drawFontText(float x, float y, float scaleX, float scaleY, uint8_t style, uint8_t orient, uint32_t color, uint32_t dropColor,
	uint8_t edge, float wrap, const wchar_t* text, uint8_t shadow, bool proportional)
{
	if (!fontBase || !fontPrintString || !fontRenderBuffer || !fontSetStyle || !fontSetOrient || !fontSetColor || !fontSetDropColor || !text || !*text)
		return;
	fontRenderBuffer();
	*reinterpret_cast<float*>(fontBase + 0x04) = scaleX;
	*reinterpret_cast<float*>(fontBase + 0x08) = scaleY;
	*reinterpret_cast<uint8_t*>(fontBase + 0x18) = 0;      // justify off
	*reinterpret_cast<uint8_t*>(fontBase + 0x1B) = 0;      // background off
	*reinterpret_cast<uint8_t*>(fontBase + 0x1C) = 0;      // backgroundOnlyText off
	*reinterpret_cast<uint8_t*>(fontBase + 0x1D) = proportional ? 1 : 0;
	*reinterpret_cast<float*>(fontBase + 0x20) = 255.0f; // alphaFade neutral
	*reinterpret_cast<float*>(fontBase + 0x28) = wrap;   // wrapX
	*reinterpret_cast<float*>(fontBase + 0x2C) = wrap;   // centreSize
	*reinterpret_cast<float*>(fontBase + 0x30) = 0.0f;   // rightJustifyWrap
	*reinterpret_cast<uint8_t*>(fontBase + 0x36) = edge ? 0 : shadow;
	fontSetStyle(style);
	fontSetOrient(orient);
	*reinterpret_cast<uint8_t*>(fontBase + 0x3B) = edge;
	*reinterpret_cast<uint8_t*>(fontBase + 0x3C) = edge;
	fontSetDropColor(dropColor);
	fontSetColor(color);
	fontPrintString(x, y, text);
	fontRenderBuffer();
}

static void drawQuad(void* tex, float left, float top, float right, float bottom, uint32_t color)
{
	if (!spriteSetVertices || !spriteRender2d || !spriteVerts || !spriteRaster || !(color >> 24))
		return;
	if (fontRenderBuffer)
		fontRenderBuffer();
	*spriteRaster = tex;
	// CRect in RenderWare/GTA is { left, bottom, right, top }; passing top/bottom flipped inverts UVs on sprites.
	const float rect[4] = { left, bottom, right, top };
	spriteSetVertices(rect, &color, &color, &color, &color);
	spriteRender2d(nullptr, spriteVerts);
	*spriteRaster = nullptr;
}

void drawRect(float left, float top, float right, float bottom, uint32_t color)
{
	drawQuad(nullptr, left, top, right, bottom, color);
}

void* loadSpriteTexture(const char* name)
{
	if (!name || !*name || !uiManagerPtr || !*uiManagerPtr || !findUiTexture || !uiTexMapOffset || !uiCreateRwTexVtblOffset)
		return nullptr;
	uint8_t* mgr = static_cast<uint8_t*>(*uiManagerPtr);
	void* map = *reinterpret_cast<void**>(mgr + uiTexMapOffset);
	if (!map)
		return nullptr;
	void* tex = findUiTexture(map, name);
	if (!tex)
		return nullptr;
	auto* vtbl = *reinterpret_cast<uint8_t***>(mgr);
	auto createRwTex = reinterpret_cast<void* (*)(void*, void*, const char*)>(*reinterpret_cast<void**>(vtbl + uiCreateRwTexVtblOffset / sizeof(void*)));
	return createRwTex ? createRwTex(mgr, tex, name) : nullptr;
}

void drawSprite(void* tex, float left, float top, float right, float bottom, uint32_t color)
{
	if (tex)
		drawQuad(tex, left, top, right, bottom, color);
}

bool init()
{
	theScriptsProcess = mem::find("48 8B C4 48 89 58 08 48 89 68 10 48 89 70 18 48 89 78 20 41 56 48 81 EC 90 00 00 00 F3 0F 10 05 ? ? ? ?");
	auto* runningScriptProcess = mem::find("48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 41 56 48 83 EC 20 33 FF 48 8D 35 ? ? ? ?");
	auto* dispatch = mem::find("49 8B 84 D6 ? ? ? ? 41 8B D0 48 8B CB");
	// CRunningScript::Init: without it the fake script reads as a ped brain (external type 0, not -1) and
	// task commands treat local 0 as that ped's handle.
	if (auto* scriptInit = mem::find("8B 05 ? ? ? ? 0F 57 C0 89 41 10 45 33 C0 0F B7 05 ? ? ? ?"))
		reinterpret_cast<void (*)(void*)>(scriptInit)(fakeScript), scriptReady = true;
	if (dispatch)
		commandHandlers = reinterpret_cast<CommandHandler*>(reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr)) + *reinterpret_cast<uint32_t*>(dispatch + 4));

	// Script handle lookups (handle >> 8 = slot) all index the pools the same way.
	// Peds are 0xB10 bytes, vehicles 0xDB8.
	pedPool = reinterpret_cast<Pool**>(mem::global("4C 8B 05 ? ? ? ? 48 8B CA 48 C1 F9 08 49 8B 40 08 38 14 01 75 ? 48 69 D9 10 0B 00 00", 3));
	vehiclePool = reinterpret_cast<Pool**>(mem::global("4C 8B 05 ? ? ? ? 48 8B CA 48 C1 F9 08 49 8B 40 08 38 14 01 75 ? 48 69 D9 B8 0D 00 00", 3));
	objectPool = reinterpret_cast<Pool**>(mem::global("4C 8B 05 ? ? ? ? 48 8B CA 48 C1 F9 08 49 8B 40 08 38 14 01 75 ? 48 69 D9 48 02 00 00", 3));

	// CCamera: ActiveCam byte at +0x5B, Cams at +0x188.
	activeCamIndex = mem::global("0F B6 05 ? ? ? ? 48 69 C8 B8 01 00 00 48 8D 05", 3);
	cams = activeCamIndex ? activeCamIndex + (0x188 - 0x5B) : nullptr;

	if (void** slot = mem::nativeSlot("StartNewGameFromMenu"))
	{
		startNewGameThunk = *slot;
		// jmp qword ptr [rax + disp32] ends the thunk: the virtual's vtable offset.
		startNewGameVtblOffset = *reinterpret_cast<int32_t*>(static_cast<uint8_t*>(startNewGameThunk) + 27);
	}

	auto* placeOnRoad = mem::find(
		"48 8B C4 48 89 58 10 48 89 70 18 55 57 41 54 41 56 41 57 48 8D A8 48 FF FF FF 48 81 EC 90 01 00 00 0F 29 70 C8 0F 29 78 B8 44 0F 29 40 A8 44 0F 29 48 98");
	auto* drawAreaName = mem::find("48 8B C4 48 81 EC D8 00 00 00 4C 8B 05 ? ? ? ? 4D 85 C0 0F 84 ? ? ? ? 4C 8B 0D ? ? ? ? 8B 0D ? ? ? ?");
	if (drawAreaName)
	{
		zoneNamePtr = reinterpret_cast<void**>(drawAreaName + 17 + *reinterpret_cast<const int32_t*>(drawAreaName + 13));
		lastZoneNamePtr = reinterpret_cast<void**>(drawAreaName + 33 + *reinterpret_cast<const int32_t*>(drawAreaName + 29));
		zoneState = reinterpret_cast<int32_t*>(drawAreaName + 39 + *reinterpret_cast<const int32_t*>(drawAreaName + 35));
		zoneFadeTimer = reinterpret_cast<int32_t*>(drawAreaName + 0x81 + *reinterpret_cast<const int32_t*>(drawAreaName + 0x7D));
	}
	getColModel = reinterpret_cast<uint8_t* (*)(const uint8_t*)>(mem::find("40 53 48 83 EC 30 0F B6 41 6A"));
	auto* drawAfterFade = mem::find("48 83 EC 28 80 3D ? ? ? ? 00 75 70");
	getScreenW = reinterpret_cast<int (*)()>(mem::find("40 53 48 83 EC 30 48 8B 05 ? ? ? ? 0F 29 74 24 20"));
	getScreenH = reinterpret_cast<int (*)()>(mem::find("40 53 48 83 EC 20 48 8B 05 ? ? ? ? 48 8B 98 80 07 00 00 48 8B 8B E0 00 00 00"));
	fontRenderBuffer = reinterpret_cast<void (*)()>(
		mem::find("4C 8B DC 55 49 8D AB 68 FE FF FF 48 81 EC 90 02 00 00 48 8B 05 ? ? ? ? 48 33 C4 48 89 85 10 01 00 00"));
	fontPrintString = reinterpret_cast<void (*)(float, float, const wchar_t*)>(mem::find("40 53 48 83 EC 70 41 0F B7 00"));
	auto* setColorFn = mem::find(
		"F3 0F 10 0D ? ? ? ? 8B C1 C1 E8 08 88 05 ? ? ? ? 8B C1 C1 E8 10 88 0D ? ? ? ? C1 E9 18 0F 2F 0D ? ? ? ? 88 05 ? ? ? ? 88 0D ? ? ? ? 73 1D");
	fontSetColor = reinterpret_cast<void (*)(uint32_t)>(setColorFn);
	fontSetDropColor = reinterpret_cast<void (*)(uint32_t)>(mem::find(
		"F3 0F 10 0D ? ? ? ? 8B C1 C1 E8 08 88 05 ? ? ? ? 8B C1 C1 E8 10 88 0D ? ? ? ? C1 E9 18 0F 2F 0D ? ? ? ? 88 05 ? ? ? ? 88 0D ? ? ? ? 73 24"));
	fontSetStyle = reinterpret_cast<void (*)(uint8_t)>(mem::find("40 53 48 83 EC 20 0F B6 D9 45 33 C0"));
	fontSetOrient = reinterpret_cast<void (*)(uint8_t)>(mem::find("40 53 48 83 EC 20 0F B6 D9 84 C9"));
	fontBase = setColorFn ? mem::rip(setColorFn + 0x1A) : nullptr;
	auto* getWidthTail = mem::find("C7 44 24 20 02 00 00 00 E8 ? ? ? ? F3 0F 2C 44 24 48 66 0F 6E F0 0F 5B F6");
	fontGetStringWidth = getWidthTail ? reinterpret_cast<float (*)(const wchar_t*, bool, bool)>(getWidthTail - 0x1C5) : nullptr;
	auto* setVertsFn = mem::find("48 89 5C 24 08 F3 0F 10 01");
	spriteSetVertices = reinterpret_cast<decltype(spriteSetVertices)>(setVertsFn);
	spriteVerts = setVertsFn ? mem::rip(setVertsFn + 0x1B) : nullptr;
	spriteRender2d = reinterpret_cast<decltype(spriteRender2d)>(
		mem::find("48 89 5C 24 08 55 48 8D 6C 24 A9 48 81 EC 90 00 00 00 48 8B 05 ? ? ? ? 48 33 C4 48 89 45 47"));
	spriteRaster = fontPrintString ? reinterpret_cast<void**>(mem::rip(reinterpret_cast<uint8_t*>(fontPrintString) + 0x10D, 4)) : nullptr;
	uiManagerPtr = reinterpret_cast<void**>(mem::global(
		"48 8B 0D ? ? ? ? 48 8D 15 ? ? ? ? 48 8B 89 68 01 00 00 E8 ? ? ? ? 48 85 C0 74 ? 48 8B 0D ? ? ? ? 4C 8D 05 ? ? ? ? 48 8B D0 4C 8B 09 41 FF 91 E8 02 00 00",
		3));
	uiTexMapOffset = uiManagerPtr ? 0x168 : 0;
	uiCreateRwTexVtblOffset = uiManagerPtr ? 0x2E8 : 0;
	findUiTexture = reinterpret_cast<decltype(findUiTexture)>(mem::find(
		"48 89 5C 24 18 55 56 57 41 56 41 57 48 8D AC 24 70 FF FF FF 48 81 EC 90 01 00 00 48 8B 05 ? ? ? ? 48 33 C4 48 89 85 80 00 00 00 45 33 FF"));
	auto* updatePlayerInfo = mem::find("48 89 5C 24 10 48 89 6C 24 18 57 41 56 41 57 48 81 EC 90 00 00 00 45 8B F1");
	if (updatePlayerInfo)
	{
		isWidgetValid = reinterpret_cast<decltype(isWidgetValid)>(mem::rip(updatePlayerInfo + 0x3B));
		resolveWidget = reinterpret_cast<decltype(resolveWidget)>(mem::rip(updatePlayerInfo + 0x92));
		uint8_t* ftextFromStr = mem::rip(updatePlayerInfo + 0x15F);
		emptyFText = reinterpret_cast<decltype(emptyFText)>(ftextFromStr ? mem::rip(ftextFromStr + 0x28) : nullptr);
		setContentText = reinterpret_cast<decltype(setContentText)>(mem::rip(updatePlayerInfo + 0x16F));
	}

	auto* camProcessVis = mem::find("4C 8B DC 55 56 49 8D AB 78 FE FF FF 48 81 EC 78 02 00 00");
	auto* camFollowPed = mem::find(
		"F3 0F 11 5C 24 20 F3 0F 11 54 24 18 4C 8B DC 49 89 53 10 55 53 57 48 8D 6C 24 80 48 81 EC 80 01 00 00");
	if (camFollowPed)
		cpad0 = mem::rip(camFollowPed + 0x4E);
	auto* splashShow = mem::find("48 8B C4 55 48 8D 68 A1 48 81 EC A0 00 00 00 48 83 3D ? ? ? ? 00");
	auto* movieSetup = mem::find("48 8B C4 48 89 48 08 55 41 55 48 8D 68 A1 48 81 EC B8 00 00 00 48 83 B9 A0 00 00 00 00");
	auto* startIntroMovie = mem::find("40 53 48 83 EC 40 48 83 B9 98 07 00 00 00");
	auto* showingLegal = mem::find("40 56 48 83 EC 40 48 8B 05 ? ? ? ?");
	auto* startLoadTransition = mem::find("48 89 5C 24 18 48 89 74 24 20 55 57 41 54 41 55 41 57 48 8B EC 48 83 EC 50 45 33 E4");
	auto* bridgeTick = mem::find("4C 8B DC 55 57 41 54 48 8D 6C 24 80");
	auto* winInit = mem::find("48 8B C4 48 89 58 10 55 56 57 41 54 41 55 41 56 41 57 48 81 EC D0 00 00 00");
	auto* winShow = mem::find("0F B6 81 A4 00 00 00 A8 01 75 73");
	auto* computeDamageResponse = mem::find("48 8B C4 48 89 58 18 48 89 70 20 55 57 41 56 48 8D 68 A1 48 81 EC A0 00 00 00 41 80 78 0A 00");
	auto* doBulletImpact = mem::find("4C 89 4C 24 20 55 53 57 41 54 41 55");
	weaponProcessLineOfSight = reinterpret_cast<decltype(weaponProcessLineOfSight)>(
		mem::find("48 8B C4 48 89 58 08 48 89 70 10 48 89 78 18 4C 89 60 20 55 41 56 41 57 48 8D 68 E1"));
	addGunflashAndSmoke = reinterpret_cast<decltype(addGunflashAndSmoke)>(mem::find("48 8B C4 48 89 48 08 55 53 41 56 48 8D 68 C8"));
	addMuzzleFlash = reinterpret_cast<decltype(addMuzzleFlash)>(
		mem::find("48 85 D2 0F 84 ? ? ? ? 48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18"));
	weaponAudioFire = reinterpret_cast<decltype(weaponAudioFire)>(mem::find("80 B9 E0 00 00 00 00 44 8B CA"));
	if (auto* pIgnoreSite = mem::find("48 89 0D ? ? ? ? C6 05 ? ? ? ? 01 4C 8D 4D 80"))
	{
		pIgnoreEntity = reinterpret_cast<uint8_t**>(mem::rip(pIgnoreSite + 3));
		bIncludeCarTyres = mem::rip(pIgnoreSite + 9, 1);
	}
	gameEnginePtr = reinterpret_cast<uint8_t**>(mem::global("4C 8B DC 53 55 57 48 83 EC 60 48 8B 05 ? ? ? ? 0F B6 DA", 13));
	findTaskByType = reinterpret_cast<decltype(findTaskByType)>(
		mem::find("48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 79 20 33 DB"));
	scannerReport = reinterpret_cast<decltype(scannerReport)>(
		mem::find("4C 8B DC 55 53 56 57 41 56 48 8B EC 48 83 EC 60 48 8B 05 ? ? ? ? 48 33 C4 48 89 45 F0 66 0F 6F 05 ? ? ? ? 40 32 FF 49 63 D8"));
	scannerPlayerSite = mem::find("48 8B 05 ? ? ? ? 48 05 ? ? ? ? 49 3B C6 48 8B 05 ? ? ? ? 48 0F 44 1D ? ? ? ? 48 05 ? ? ? ? 49 3B C6 48 0F 44 1D ? ? ? ? "
								  "48 85 DB 0F 84 ? ? ? ? F7 83 ? ? ? ? 00 01 00 00 0F 84 ? ? ? ? 48 8B 9B ? ? ? ? 48 85 DB 0F 84 ? ? ? ? 48 0F BE 8B ? ? ? ? 80 F9 2D");
	if (scannerPlayerSite)
		playerInfo0 = reinterpret_cast<uint8_t**>(mem::rip(scannerPlayerSite + 27));
	if (auto* audioSite = mem::find("48 2D 90 01 00 00 48 8D 0C 80 41 0F 10 84 CF")) // tVehicleAudioSettings[model - 400], image-relative
		vehAudioSettings = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr)) + *reinterpret_cast<const int32_t*>(audioSite + 15);
	if (auto* stuntSite = mem::find("48 89 1D ? ? ? ? C6 05 ? ? ? ? 01 89 2D ? ? ? ?"))
		stuntBonusActive = mem::rip(stuntSite + 9, 1);
	auto* vehCollision = mem::find("48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 55 48 8D 6C 24 C1 48 81 EC");
	auto* pedCollision = mem::find("48 8B C4 48 89 58 18 55 57 41 57 48 8D 68 B9 48 81 EC");

	if (uint8_t* fn = mem::find("33 C9 48 8D 05 ? ? ? ? 48 8D 15 ? ? ? ? F6 40 FF 02 74 05 F6 00 40"))
		radarTraceBase = mem::rip(fn + 5) - 0x2A;
	if (uint8_t* fn = mem::find("48 89 5C 24 08 57 48 83 EC 20 48 63 FA 48 8B D9 83 FF FF"))
	{
		pedWeaponSlotOffset = *reinterpret_cast<const int32_t*>(fn + 0x1D);
		pedWeaponsOffset = *reinterpret_cast<const int32_t*>(fn + 0x8B);
	}
	if (uint8_t* fn = mem::find("48 83 EC 28 33 C0 C6 05 ? ? ? ? 00 89 05"))
	{
		gameTimeMs = reinterpret_cast<uint32_t*>(mem::rip(fn + 0x2D));
		prevGameTimeMs = reinterpret_cast<uint32_t*>(mem::rip(fn + 0x33));
	}

	log("CTheScripts::Process %p, command handlers %p, StartNewGameFromMenu %p (vtbl +%X), pools %p %p %p, cams %p, placeOnRoad %p, drawAreaName %p, camVis %p, playerInfo %p, CFont %p, rect %p/%p, uiMgr %p/%p, gameEngine %p, dmg %p, bullet %p/%p, crime %p/%p/%p, radarTrace %p, boot %p/%p/%p/%p/%p/%p/%p/%p",
		theScriptsProcess, commandHandlers, startNewGameThunk, startNewGameVtblOffset, pedPool, vehiclePool, objectPool, cams, placeOnRoad, drawAreaName, camProcessVis, updatePlayerInfo, fontBase, spriteSetVertices, spriteRender2d, uiManagerPtr, findUiTexture, gameEnginePtr, computeDamageResponse,
		doBulletImpact, weaponProcessLineOfSight, scannerReport, playerInfo0, vehAudioSettings, radarTraceBase,
		splashShow, movieSetup, startIntroMovie, showingLegal, startLoadTransition, bridgeTick, winInit, winShow);
	if (!pedPool || !vehiclePool || !objectPool || !activeCamIndex || !cams || !theScriptsProcess || !runningScriptProcess || !commandHandlers || !scriptReady || !startNewGameThunk)
		return false;

	hookBridgeNatives(std::make_index_sequence<std::size(BridgeNatives)>());
	if (splashShow)
		splashShowHook = safetyhook::create_inline(splashShow, hookedSplashShow);
	if (movieSetup)
		movieSetupHook = safetyhook::create_inline(movieSetup, hookedMovieSetup);
	if (startIntroMovie)
		startIntroMovieHook = safetyhook::create_inline(startIntroMovie, hookedStartIntroMovie);
	if (showingLegal)
		showingLegalHook = safetyhook::create_inline(showingLegal, hookedShowingLegal);
	if (startLoadTransition)
		startLoadTransitionHook = safetyhook::create_inline(startLoadTransition, hookedStartLoadTransition);
	if (bridgeTick)
		bridgeTickHook = safetyhook::create_inline(bridgeTick, hookedBridgeTick);
	if (winInit)
		winInitHook = safetyhook::create_inline(winInit, hookedWinInit);
	if (winShow)
		winShowHook = safetyhook::create_inline(winShow, hookedWinShow);
	scriptsProcessHook = safetyhook::create_inline(theScriptsProcess, hookedScriptsProcess);
	runningScriptProcessHook = safetyhook::create_inline(runningScriptProcess, blockedRunningScriptProcess);
	if (placeOnRoad)
		placeOnRoadHook = safetyhook::create_inline(placeOnRoad, hookedPlaceOnRoad);
	if (drawAreaName)
		drawAreaNameHook = safetyhook::create_inline(drawAreaName, hookedDrawAreaName);
	if (drawAfterFade)
		drawAfterFadeHook = safetyhook::create_inline(drawAfterFade, hookedDrawAfterFade);
	if (camProcessVis)
		camProcessVisHook = safetyhook::create_inline(camProcessVis, hookedCamProcessVis);
	if (camFollowPed)
		camFollowPedHook = safetyhook::create_inline(camFollowPed, hookedCamFollowPed);
	if (updatePlayerInfo)
		updatePlayerInfoHook = safetyhook::create_inline(updatePlayerInfo, hookedUpdatePlayerInfo);
	if (computeDamageResponse)
		computeDamageResponseHook = safetyhook::create_inline(computeDamageResponse, hookedComputeDamageResponse);
	if (doBulletImpact)
		doBulletImpactHook = safetyhook::create_inline(doBulletImpact, hookedDoBulletImpact);
	if (vehCollision)
		vehCollisionHook = safetyhook::create_inline(vehCollision, hookedVehCollision);
	if (pedCollision)
		pedCollisionHook = safetyhook::create_inline(pedCollision, hookedPedCollision);
	return scriptsProcessHook && runningScriptProcessHook;
}

bool command(uint16_t opcode, std::initializer_list<Arg> args)
{
	uint8_t* p = bytecode;
	uint16_t local = 0;
	for (const Arg& a : args)
	{
		switch (a.kind)
		{
		case Arg::Int: *p++ = 0x01, std::memcpy(p, &a.i, 4), p += 4; break;
		case Arg::Float: *p++ = 0x06, std::memcpy(p, &a.f, 4), p += 4; break;
		case Arg::String:
		{
			const size_t len = std::min<size_t>(std::strlen(a.s), 127);
			*p++ = 0x0E, *p++ = uint8_t(len), std::memcpy(p, a.s, len), p += len; // length-prefixed string
			break;
		}
		case Arg::OutInt:
		case Arg::OutFloat: *p++ = 0x03, std::memcpy(p, &local, 2), p += 2, ++local; break;
		}
	}
	*reinterpret_cast<uint8_t**>(fakeScript + ScriptBaseIp) = bytecode;
	*reinterpret_cast<uint8_t**>(fakeScript + ScriptIp) = bytecode;
	fakeScript[ScriptNotFlag] = 0;
	fakeScript[ScriptCondResult] = 0;
	commandHandlers[opcode / 100](fakeScript, opcode);

	local = 0;
	for (const Arg& a : args)
	{
		if (a.kind == Arg::OutInt)
			std::memcpy(a.outI, fakeScript + ScriptLocals + 4 * local++, 4);
		else if (a.kind == Arg::OutFloat)
			std::memcpy(a.outF, fakeScript + ScriptLocals + 4 * local++, 4);
	}
	return fakeScript[ScriptCondResult] != 0;
}

void startNewGame()
{
	if (startRequested || !bridge)
		return;
	startRequested = true;
	log("starting new game via bridge %p", bridge);
	loadscreen::progress(55.0f, 65.0f, 1.0f);
	auto* vtbl = *reinterpret_cast<uint8_t**>(bridge);
	reinterpret_cast<void (*)(void*)>(*reinterpret_cast<void**>(vtbl + startNewGameVtblOffset))(bridge);
}

int32_t localPed()
{
	int32_t ped = -1;
	command(0x01F5, { 0, &ped }); // GET_PLAYER_CHAR
	return ped;
}

void loadModel(int32_t model)
{
	command(0x0247, { model }); // REQUEST_MODEL
	command(0x038B);            // LOAD_ALL_MODELS_NOW
}

void setZoneNames(bool enabled)
{
	zoneNamesAllowed = enabled;
}

void setHiddenPed(int32_t ped)
{
	hiddenPed = ped;
}

void setClock(bool enabled)
{
	clockAllowed = enabled;
}

float radioVolume()
{
	if (!gameEnginePtr || !*gameEnginePtr)
		return 1.0f;
	const auto* u1 = *reinterpret_cast<const uint8_t* const*>(*gameEnginePtr + 0x280);
	const auto* settings = u1 ? *reinterpret_cast<const uint8_t* const*>(u1 + 0x28) : nullptr;
	if (!settings)
		return 1.0f;
	const float pct = *reinterpret_cast<const float*>(settings + 0x24C);
	return std::clamp(pct * 0.01f, 0.0f, 1.0f);
}

bool hasTask(int32_t pedHandle, int32_t taskId)
{
	uint8_t* p = pedPtr(pedHandle);
	void* intel = p ? *reinterpret_cast<void**>(p + 0x5E8) : nullptr;
	return intel && findTaskByType && findTaskByType(intel, taskId) != nullptr;
}

// Like samp.dll: the scanner describes the vehicle of a fake local ped (type and colour from the given model) or nobody
// on foot, without touching the real player or wanted level.
void playCrimeReport(int32_t crime, const Vec& pos, bool inVehicle, int32_t model, int32_t colour)
{
	if (!scannerReport || !playerInfo0 || !vehAudioSettings || !playerInfo0[1])
		return;
	auto off = [](int at) { return *reinterpret_cast<const int32_t*>(scannerPlayerSite + at); };
	const int32_t scanner = off(9), flags = off(0x3B), vehicle = off(0x4C), type = off(0x5D), colourAt = off(0xCB);
	alignas(16) static uint8_t fakePed[0x1000], fakeVeh[0x1000];
	if (std::max(flags, vehicle) + 8 > int32_t(sizeof(fakePed)) || std::max(type, colourAt) >= int32_t(sizeof(fakeVeh)))
		return;
	std::memset(fakePed, 0, sizeof(fakePed));
	std::memset(fakeVeh, 0, sizeof(fakeVeh));
	*reinterpret_cast<uint32_t*>(fakePed + flags) = 0x100; // in vehicle; a null vehicle skips the description
	if (inVehicle && model >= 400 && model < 612)
	{
		*reinterpret_cast<uint8_t**>(fakePed + vehicle) = fakeVeh;
		fakeVeh[type] = vehAudioSettings[(model - 400) * 0x28 + 0x1C];
		fakeVeh[colourAt] = uint8_t(colour);
	}
	uint8_t* real = playerInfo0[0];
	playerInfo0[0] = fakePed;
	scannerReport(playerInfo0[1] + scanner, 0xA4, crime, &pos);
	playerInfo0[0] = real;
}

void fireBulletVisual(uint8_t* ped, uint8_t weapon, const Vec& origin, const Vec& hitPos)
{
	if (!ped || !doBulletImpactHook || !weaponProcessLineOfSight)
		return;
	const bool miss = hitPos.x == 0.0f && hitPos.y == 0.0f && hitPos.z == 0.0f;
	Vec dir { hitPos.x - origin.x, hitPos.y - origin.y, hitPos.z - origin.z };
	const float len = miss ? 0.0f : std::hypot(dir.x, dir.y, dir.z);
	if (len < 1e-4f)
	{
		if (const Matrix* m = matrixOf(ped))
			dir = m->forward;
		else
			dir = { 0.0f, 1.0f, 0.0f };
	}
	else
	{
		dir = { dir.x / len, dir.y / len, dir.z / len };
	}
	const Vec target = miss
		? Vec { origin.x + dir.x * 50.0f, origin.y + dir.y * 50.0f, origin.z + dir.z * 50.0f }
		: Vec { hitPos.x + dir.x * 0.25f, hitPos.y + dir.y * 0.25f, hitPos.z + dir.z * 0.25f };

	int32_t tmpWeapon[10] {};
	tmpWeapon[0] = int32_t(weapon);
	if (addGunflashAndSmoke)
	{
		void* weaponObj = *reinterpret_cast<void**>(ped + 0x700);
		const bool flash = !weaponObj || *reinterpret_cast<void* const*>(static_cast<uint8_t*>(weaponObj) + 0x2A0) == nullptr;
		addGunflashAndSmoke(nullptr, *reinterpret_cast<uint8_t**>(ped + 0x20), &origin, &dir, flash, weaponObj);
	}
	if (addMuzzleFlash)
	{
		const float fwd[2] { dir.x, dir.y };
		addMuzzleFlash(tmpWeapon, ped, &origin, fwd, 0.2f);
	}
	if (weaponAudioFire && ped[0x4F8 + 0xE0] && *reinterpret_cast<void* const*>(ped + 0x4F8 + 0xE8))
		weaponAudioFire(ped + 0x4F8, 0x91);

	ColPoint col {};
	uint8_t* hitEntity = nullptr;
	if (!miss)
	{
		uint8_t* oldIgnore = pIgnoreEntity ? *pIgnoreEntity : nullptr;
		if (pIgnoreEntity)
			*pIgnoreEntity = ped;
		if (bIncludeCarTyres)
			*bIncludeCarTyres = 1;
		if (!weaponProcessLineOfSight(&origin, &target, &col, &hitEntity))
			hitEntity = nullptr;
		if (pIgnoreEntity)
			*pIgnoreEntity = oldIgnore;
		if (bIncludeCarTyres)
			*bIncludeCarTyres = 0;
	}
	doBulletImpactHook.call(tmpWeapon, ped, hitEntity, &origin, &target, &col, 0);
}

bool waypoint(int32_t& handle, Vec& pos)
{
	if (!radarTraceBase)
		return false;
	for (int32_t i = 0; i < 250; ++i)
	{
		const uint8_t* entry = radarTraceBase + size_t(i) * 0x30;
		if ((entry[0x29] & 2) && (entry[0x2A] & 0x40))
		{
			const uint16_t counter = *reinterpret_cast<const uint16_t*>(entry + 0x14);
			handle = (int32_t(counter) << 16) | i;
			pos = *reinterpret_cast<const Vec*>(entry + 0x08);
			return true;
		}
	}
	return false;
}

bool setBlipPos(int32_t handle, const Vec& pos)
{
	if (!radarTraceBase || handle < 0)
		return false;
	const int32_t index = handle & 0xFFFF;
	const uint16_t counter = uint16_t(handle >> 16);
	if (index >= 250)
		return false;
	uint8_t* entry = radarTraceBase + size_t(index) * 0x30;
	if (!(entry[0x29] & 2) || *reinterpret_cast<const uint16_t*>(entry + 0x14) != counter)
		return false;
	*reinterpret_cast<Vec*>(entry + 0x08) = pos;
	return true;
}

uint8_t* vehicleOf(uint8_t* ped)
{
	return ped && (*reinterpret_cast<const uint32_t*>(ped + 0x634) & 0x100) ? *reinterpret_cast<uint8_t* const*>(ped + 0x7C8) : nullptr;
}

bool lastDamage(int32_t pedHandle, uint8_t& weapon, uint8_t*& killerEntity)
{
	uint8_t* p = pedPtr(pedHandle);
	if (!p)
		return false;
	weapon = p[0xA6C];
	killerEntity = *reinterpret_cast<uint8_t* const*>(p + 0xA70);
	return true;
}

void clearLastDamage(int32_t pedHandle)
{
	command(0x054E, { pedHandle }); // CLEAR_CHAR_LAST_DAMAGE_ENTITY
	if (uint8_t* p = pedPtr(pedHandle))
		p[0xA6C] = 0xFF;
}

void setStuntBonus(bool enabled)
{
	if (stuntBonusActive)
		*stuntBonusActive = enabled ? 1 : 0;
}

void setVehicleCollisionsDisabled(bool disabled, uint8_t* localPed, uint8_t* localVeh)
{
	vehCollisionsDisabled = disabled;
	colLocalPed = localPed;
	colLocalVeh = localVeh;
}

bool weaponSlot(int32_t pedHandle, uint8_t slot, uint8_t& weapon, uint16_t& ammo)
{
	uint8_t* p = pedPtr(pedHandle);
	if (!p || !pedWeaponsOffset || slot >= 13)
		return false;
	const uint8_t* w = p + pedWeaponsOffset + size_t(slot) * 0x28;
	const uint32_t type = *reinterpret_cast<const uint32_t*>(w + 0x00);
	const uint32_t total = *reinterpret_cast<const uint32_t*>(w + 0x0C);
	weapon = type <= 46 ? uint8_t(type) : 0;
	ammo = weapon ? uint16_t(std::min<uint32_t>(total, 0xFFFFu)) : 0;
	return true;
}

uint8_t localWeaponState()
{
	uint8_t* p = pedPtr(localPed());
	if (!p || !pedWeaponsOffset || !pedWeaponSlotOffset)
		return 0;
	const int8_t slot = *reinterpret_cast<const int8_t*>(p + pedWeaponSlotOffset);
	if (slot < 0 || slot >= 13)
		return 0;
	const uint8_t* w = p + pedWeaponsOffset + size_t(slot) * 0x28;
	const uint32_t weapon = *reinterpret_cast<const uint32_t*>(w + 0x00);
	const uint32_t state = *reinterpret_cast<const uint32_t*>(w + 0x04);
	const uint32_t clip = *reinterpret_cast<const uint32_t*>(w + 0x08);
	const uint32_t total = *reinterpret_cast<const uint32_t*>(w + 0x0C);
	if (weapon == 0 || weapon <= 15 || (weapon >= 40 && weapon != 41 && weapon != 42) || total == 0)
		return 0;
	if (state == 2)
		return 3; // reloading
	if (clip > 1)
		return 2; // more bullets
	return (clip == 1 || total == 1) ? 1 : 0;
}

void setGameTime(uint32_t ms)
{
	if (gameTimeMs)
		*gameTimeMs = ms;
	if (prevGameTimeMs)
		*prevGameTimeMs = ms;
}
}
