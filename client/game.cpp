#include "game.hpp"

#include "config.hpp"
#include "custom_models.hpp"
#include "loadscreen.hpp"
#include "loadwindow.hpp"
#include "log.hpp"
#include "materials.hpp"
#include "memory.hpp"
#include "preview.hpp"
#include "vehicle_audio.hpp"

#include <anims.hpp>
#include <safetyhook.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace sampde::game
{
void (*onEarlyInit)();
void (*onScriptsProcess)();
void (*onHudDraw)();
bool (*onPedDamagePre)(uint8_t* victim, uint8_t* attacker, float rawDamage, uint32_t weapon, uint32_t bodypart);
void (*onPedDamagePost)(uint8_t* victim, uint8_t* attacker, float damage, uint32_t weapon, uint32_t bodypart);
bool (*isSameTeam)(uint8_t* pedA, uint8_t* pedB);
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
	SafetyHookInline gtaHudDrawHook;
	SafetyHookInline executeCanvasScopeHook;
	SafetyHookInline endDrawingViewportHook;
	uint8_t** sanAndreasInterface;
	void* (*fmemoryRealloc)(void* ptr, size_t newSize, uint32_t alignment);
	void** gDynamicRhi;
	void* canvasBeginRenderThunk;
	void (*rhiTransition)(void* rhiCmdList, const void* transitionSpan);
	void (*releaseRefCountPtr)(void** ptr);

	// Proxy FRenderTarget whose backing texture is bound to Slate's swapchain BackBuffer on the render thread
	// right before FRHICommandList::EndDrawingViewport, so SA-MP's native CFont/CSprite2d pass draws above UMG (UI_HUD_Radar).
	struct IntPoint
	{
		int32_t x, y;
	};
	struct PostSlateRenderTarget
	{
		void** vtbl;
		void* tex;
		std::atomic<int32_t> sizeX;
		std::atomic<int32_t> sizeY;
		std::atomic<float> gamma;
	};
	void postSlateRtDtor(void*) {}
	void* const& postSlateRtGetTexture(void* self)
	{
		return static_cast<const PostSlateRenderTarget*>(self)->tex;
	}
	void** postSlateRtGetUav(void*, void** out)
	{
		*out = nullptr;
		return out;
	}
	IntPoint* postSlateRtGetSize(void* self, IntPoint* out)
	{
		const auto* rt = static_cast<const PostSlateRenderTarget*>(self);
		out->x = rt->sizeX.load(std::memory_order_relaxed);
		out->y = rt->sizeY.load(std::memory_order_relaxed);
		return out;
	}
	float postSlateRtGetGamma(void* self)
	{
		return static_cast<const PostSlateRenderTarget*>(self)->gamma.load(std::memory_order_relaxed);
	}
	void* postSlateRtVtbl[5] = {
		reinterpret_cast<void*>(&postSlateRtDtor),
		reinterpret_cast<void*>(&postSlateRtGetTexture),
		reinterpret_cast<void*>(&postSlateRtGetUav),
		reinterpret_cast<void*>(&postSlateRtGetSize),
		reinterpret_cast<void*>(&postSlateRtGetGamma),
	};
	PostSlateRenderTarget postSlateRT { postSlateRtVtbl, nullptr, 1280, 720, 2.2f };

	struct Draw2DArray
	{
		uint8_t* data;
		int32_t num;
		int32_t max;
	};
	static_assert(sizeof(Draw2DArray) == 16);
	Draw2DArray sampDraw2DQueue {};
	std::vector<void*> deferredCanvasScopes;
	bool flushingPostSlate = false;
	std::atomic<int32_t> postSlateInFlight { 0 };
	bool postSlateReady = false;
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
	void (*fireExtinguish)(void*) = nullptr;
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
	SafetyHookInline runStartupGpuBenchmarkHook;
	SafetyHookInline computeDamageResponseHook;
	SafetyHookInline vehInflictDamageHook;
	SafetyHookInline doBulletImpactHook;
	SafetyHookInline vehCollisionHook;
	SafetyHookInline pedCollisionHook;
	SafetyHookInline wantedUpdateHook;
	SafetyHookInline wantedUpdateLevelHook;
	SafetyHookInline wantedRegisterCrimeHook;
	SafetyHookInline wantedRegisterCrimeImmHook;
	SafetyHookInline forbiddenTerritoriesHook;
	SafetyHookInline samSiteBehaviourHook;
	SafetyHookInline planeGenRemovalHook;
	SafetyHookInline heliUpdateHook;
	SafetyHookInline getColModelHook;
	SafetyHookInline setColModelHook;
	void* fallbackColModel;
	SafetyHookInline awardAchievementHook;
	SafetyHookInline processAchievementsHook;
	SafetyHookInline unlockScAchievementHook;
	SafetyHookInline syncAchievementsHook;
	SafetyHookInline statUpdatePopupHook;
	SafetyHookInline setHelpMessageHook;
	SafetyHookInline helpBoxAddHook;
	SafetyHookInline helpBoxUpdateHook;
	void (*helpBoxClearMessages)(void*, bool) = nullptr;
	SafetyHookInline generateRandomCarsHook;
	SafetyHookInline generateEmergencyServicesCarHook;
	SafetyHookInline carGeneratorDoInternalProcessingHook;
	SafetyHookInline carGeneratorCheckRangeHook;
	SafetyHookInline trainsUpdateHook;
	SafetyHookInline roadBlocksGenerateHook;
	SafetyHookInline garagesUpdateHook;
	SafetyHookInline stuntJumpUpdateHook;
	SafetyHookInline streamVehiclesAndPedsHook;
	SafetyHookInline streamOneNewCarHook;
	SafetyHookInline addToPopulationHook;
	SafetyHookInline populationUpdateHook;
	void (*manageAllPopulation)() = nullptr;
	SafetyHookInline managePedHook;
	SafetyHookInline addPedsAtAttractorHook;
	SafetyHookInline entryExitAmbientPedsHook;
	SafetyHookInline gangWarsUpdateHook;
	SafetyHookInline roadBlockCopsHook;
	SafetyHookInline interiorPeds0Hook;
	SafetyHookInline interiorPeds1Hook;
	SafetyHookInline interiorPeds2Hook;
	SafetyHookInline deadPedWeaponPickupsHook;
	SafetyHookInline createSomeMoneyHook;
	SafetyHookInline cheatAddToStringHook;
	SafetyHookInline cheatApplyHook;
	void (*cheatResetCheats)() = nullptr;
	SafetyHookInline startNewGameMenuHook;
	SafetyHookInline loadDataInSlotHook;
	SafetyHookInline saveDataInSlotHook;
	bool allowInternalStartNewGame = false;
	SafetyHookInline restorePlayerStuffHook;
	uint8_t* getOutOfHospitalFree = nullptr;
	uint8_t* animBlocksBase = nullptr;
	bool vehicleFriendlyFire = false;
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
	uint8_t* (*findActiveTaskByType)(uint8_t* taskMgr, int32_t taskId) = nullptr;
	uint8_t* animHierarchiesBase = nullptr;
	void* (*blendAnimation)(uint8_t* clump, uint8_t* hier, int32_t flags, float delta) = nullptr;
	void (*scannerReport)(uint8_t* scanner, int64_t event, int32_t crime, const Vec* pos);
	uint8_t* scannerPlayerSite; // the scanner's inlined FindPlayerPed; struct offsets are read from it
	uint8_t** playerInfo0;      // CPlayerInfo[0]: ped at +0, CWanted* at +8
	const uint8_t* vehAudioSettings;
	uint8_t* radarTraceBase;
	uint8_t* stuntBonusActive;
	int32_t pedWeaponSlotOffset;
	int32_t pedWeaponsOffset;
	void (*pedSetCurrentWeapon)(uint8_t* ped, int32_t slot);
	uint32_t* gameTimeMs;
	uint32_t* prevGameTimeMs;
	float* statTypesFloat = nullptr;

	// Remote CPlayerPed engine symbols and hooks.
	constexpr size_t MaxRemoteSlots = 128;
	constexpr size_t PlayerInfoSize = 0x1C0;
	constexpr size_t PedGroupSize = 0x4A0;
	enum : uint16_t { KeyAction = 1, KeyCrouch = 2, KeyFire = 4, KeySprint = 8, KeySecondaryAttack = 16, KeyJump = 32, KeyAim = 128, KeyWalk = 1024 };

	struct alignas(16) RemoteSlot
	{
		uint8_t info[PlayerInfoSize] {};
		uint8_t* ped = nullptr;
		bool inUse = false;
		RemotePadState pad {};
		uint16_t prevKeys = 0;
		std::array<float, 11> weaponSkills {};
		uint16_t customSkillMask = 0;
	};
	RemoteSlot remoteSlots[MaxRemoteSlots];
	RemoteSlot* activeRemote = nullptr;
	uint8_t* processingPlayerPed = nullptr;

	// UE4 UGTAMeshVariation / FNextVariationData (ped skin visual variations).
	template <typename T>
	struct UeTArray
	{
		T* data;
		int32_t num;
		int32_t max;
	};
	struct FLinearColor
	{
		float r, g, b, a;
	};
	struct FVariationAttachment
	{
		void* mesh;
		float weight;
		uint32_t pad;
	};
	struct FNextVariationData
	{
		UeTArray<void*> skinBaseColors;             // +0x00
		UeTArray<void*> skinAdditionalBaseColors;   // +0x10
		UeTArray<void*> clothingBaseColors;         // +0x20
		UeTArray<void*> eyeMaterials;               // +0x30
		UeTArray<FLinearColor> hairColors;          // +0x40
		UeTArray<void*> accessoryMaterials;         // +0x50
		UeTArray<FVariationAttachment> attachments; // +0x60
		uint64_t slotNames[6];                      // +0x70..+0x9F (FName[6])
		int32_t skinSlotIndex;                      // +0xA0
		int32_t additionalSkinSlotIndex;            // +0xA4
		int32_t clothingSlotIndex;                  // +0xA8
		int32_t eyeSlotIndex;                       // +0xAC
		int32_t hairSlotIndex;                      // +0xB0
		int32_t accessorySlotIndex;                 // +0xB4
	};
	static_assert(offsetof(FNextVariationData, attachments) == 0x60);
	static_assert(offsetof(FNextVariationData, skinSlotIndex) == 0xA0);
	static_assert(offsetof(FNextVariationData, accessorySlotIndex) == 0xB4);
	static_assert(sizeof(FNextVariationData) == 0xB8);

	SafetyHookInline nextVariationApplyHook;
	void* (*getMeshVariationFn)(void* skelMeshPlus68) = nullptr;
	void* (*staticMeshCompStaticClassFn)() = nullptr;
	void (*actorGetComponentsByClassFn)(void* actor, void* compClass, UeTArray<void*>* out) = nullptr;
	void (*ueMemoryFreeFn)(void* ptr) = nullptr;

	int32_t variationCountFromData(const FNextVariationData* d)
	{
		if (!d)
			return 1;
		int32_t maxMat = 0;
		auto checkMat = [&](int32_t num, int32_t slotIdx) {
			if (slotIdx >= 0 && num > 1)
				maxMat = std::max(maxMat, num);
		};
		checkMat(d->skinBaseColors.num, d->skinSlotIndex);
		checkMat(d->skinAdditionalBaseColors.num, d->additionalSkinSlotIndex);
		checkMat(d->clothingBaseColors.num, d->clothingSlotIndex);
		checkMat(d->eyeMaterials.num, d->eyeSlotIndex);
		checkMat(d->hairColors.num, d->hairSlotIndex);
		checkMat(d->accessoryMaterials.num, d->accessorySlotIndex);

		const int32_t attNum = d->attachments.num;
		int32_t maxVar = 0;
		if (maxMat >= 2)
			maxVar = std::max(maxMat - 1, attNum > 1 ? attNum - 1 : 0);
		else if (attNum >= 2)
			maxVar = attNum - 1;
		else if (attNum == 1 && d->attachments.data && d->attachments.data[0].mesh != nullptr)
			maxVar = 1;
		return maxVar + 1; // total count N (valid indices 0..N-1; 0 = canonical default)
	}

	void hookedNextVariationApply(FNextVariationData* data, uint8_t* actor, int32_t forcedIndex)
	{
		if (forcedIndex == -1)
		{
			if (!data || !actor)
				return;
			const int32_t skinId = int32_t(*reinterpret_cast<const uint32_t*>(actor + 0x220));
			if (skinId <= 0)
				return; // Never alter CJ (skin 0)
			const auto saved = config::skinVariation(skinId);
			if (!saved || *saved <= 0)
				return; // Default 0 = canonical SA-MP var0 (skip Apply)
			const int32_t count = variationCountFromData(data);
			if (count <= 1)
				return;
			const int32_t clamped = std::min(*saved, count - 1);
			nextVariationApplyHook.call(data, actor, clamped);
			return;
		}
		nextVariationApplyHook.call(data, actor, forcedIndex);
	}

	uint8_t* pedActorOf(uint8_t* ped)
	{
		return ped ? *reinterpret_cast<uint8_t**>(ped + 0x20) : nullptr;
	}

	int32_t pedModelOf(uint8_t* ped)
	{
		return ped ? int32_t(*reinterpret_cast<const uint16_t*>(ped + 0x3A)) : -1;
	}

	FNextVariationData* nextVariationDataOfActor(uint8_t* actor)
	{
		if (!actor || !getMeshVariationFn)
			return nullptr;
		auto* vtbl = *reinterpret_cast<void***>(actor);
		if (!vtbl)
			return nullptr;
		auto* skelMesh = reinterpret_cast<uint8_t* (*)(void*)>(vtbl[0x6C8 / 8])(actor);
		if (!skelMesh)
			return nullptr;
		auto* varObj = reinterpret_cast<uint8_t*>(getMeshVariationFn(skelMesh + 0x68));
		if (!varObj || varObj[0x44] == 0)
			return nullptr;
		return reinterpret_cast<FNextVariationData*>(varObj + 0x48);
	}

	void destroyVariationAttachments(uint8_t* actor)
	{
		if (!actor || !staticMeshCompStaticClassFn || !actorGetComponentsByClassFn)
			return;
		void* smClass = staticMeshCompStaticClassFn();
		if (!smClass)
			return;
		UeTArray<void*> comps { nullptr, 0, 0 };
		actorGetComponentsByClassFn(actor, smClass, &comps);
		if (comps.data && comps.num > 0)
		{
			for (int32_t i = 0; i < comps.num; ++i)
			{
				void* comp = comps.data[i];
				if (!comp)
					continue;
				auto* compVtbl = *reinterpret_cast<void***>(comp);
				if (compVtbl)
					reinterpret_cast<void (*)(void*, bool)>(compVtbl[0x3B8 / 8])(comp, false); // DestroyComponent(false)
			}
		}
		if (comps.data && ueMemoryFreeFn)
			ueMemoryFreeFn(comps.data);
	}

	void resetVariationMaterials(uint8_t* actor, const FNextVariationData* data)
	{
		if (!actor || !data)
			return;
		auto* meshComp = *reinterpret_cast<uint8_t**>(actor + 0x298);
		if (!meshComp)
			return;
		auto* vtbl = *reinterpret_cast<void***>(meshComp);
		if (!vtbl)
			return;
		auto setMaterial = reinterpret_cast<void (*)(void*, int32_t, void*)>(vtbl[0x568 / 8]);
		const int32_t slots[6] = {
			data->skinSlotIndex,
			data->additionalSkinSlotIndex,
			data->clothingSlotIndex,
			data->eyeSlotIndex,
			data->hairSlotIndex,
			data->accessorySlotIndex,
		};
		for (int i = 0; i < 6; ++i)
		{
			const int32_t slot = slots[i];
			if (slot < 0)
				continue;
			bool seen = false;
			for (int j = 0; j < i; ++j)
			{
				if (slots[j] == slot)
				{
					seen = true;
					break;
				}
			}
			if (!seen)
				setMaterial(meshComp, slot, nullptr);
		}
	}

	bool applyVariationToPedPtr(uint8_t* ped, int32_t varIdx)
	{
		if (!ped || !nextVariationApplyHook)
			return false;
		const int32_t skinId = pedModelOf(ped);
		if (skinId <= 0)
			return false; // Never alter CJ (skin 0)
		uint8_t* actor = pedActorOf(ped);
		if (!actor)
			return false;
		FNextVariationData* data = nextVariationDataOfActor(actor);
		if (!data)
			return false;
		const int32_t count = variationCountFromData(data);
		const int32_t clamped = varIdx <= 0 ? 0 : std::min(varIdx, std::max<int32_t>(0, count - 1));
		destroyVariationAttachments(actor);
		resetVariationMaterials(actor, data);
		if (clamped > 0 && count > 1)
			nextVariationApplyHook.call(data, actor, clamped);
		return true;
	}

	uint8_t* (*pedOpNew)();
	uint8_t* (*playerPedCtor)(uint8_t* mem, int32_t playerIndex);
	void (*entityPreAdd)(uint8_t* entity);
	void (*pedSetCreatedBy)(uint8_t* ped, uint8_t createdBy);
	void (*processLogicAdd)(uint8_t* entity);
	void (*requestSpecialModel)(int32_t modelId, const char* name, int32_t flags);
	// SA-MP 0.3.7 special character skins (model IDs 290..299 -> special slots 1..10).
	constexpr const char* SpecialSkins[10] = {
		"rose", "paul", "cesar", "ogloc", "wuzimu",
		"torino", "jizzy", "maddogg", "cat", "claude",
	};
	bool specialBound[10];

	// The 23 valid SA-MP skins in 0..289 absent from DE's peds.ide and empty in GTASA_ModelData[0..289]
	// (slot 1 holds cutscene csplay). DE ships their skeletal meshes in the trailing special entries
	// (18631..18918, relocated to 20000..20287 by custom_models).
	struct StorySkin
	{
		int32_t id;
		const char* deName;
	};
	constexpr StorySkin StorySkins[] = {
		{ 1, "truth" },
		{ 2, "maccer" },
		{ 3, "andre" },
		{ 4, "bbthin" },
		{ 5, "bbthin" },   // DE does not ship fat SK_bb; fall back to Big Bear's 32-bone ped SK_bbthin
		{ 6, "emmet" },
		{ 8, "janitor" },
		{ 42, "jethro" },
		{ 65, "kendl" },
		{ 86, "ryder3" },
		{ 119, "sindaco" },
		{ 149, "smokev" },
		{ 208, "CsSuzie" }, // DE ships only cutscene SK_cssuzie (same pattern as 299 csclaude)
		{ 265, "tenpen" },
		{ 266, "pulaski" },
		{ 267, "hern" },
		{ 268, "dwayne" },
		{ 269, "smoke" },
		{ 270, "sweet" },
		{ 271, "ryder2" }, // DE ships SK_ryder2 (32-bone ped) without SK_ryder
		{ 272, "forelli" },
		{ 273, "tbone" },
		{ 289, "zero" },
	};
	constexpr size_t ModelDataStride = 0xA0;
	constexpr int32_t BaseSpecialStart = 18631;
	constexpr int32_t BaseSpecialEnd = 18919;
	uint8_t** modelInfoPtrs = nullptr;
	uint8_t* pedStoreArray = nullptr;
	uint8_t* pedColModel = nullptr;
	uint32_t (*getUppercaseKey)(const char* str) = nullptr;
	std::array<std::array<uint8_t, 0x98>, std::size(StorySkins)> storyPedSlots {};
	bool storyModelInfosReady = false;
	bool storyModelDataReady = false;

	bool iequalsWideAscii(const wchar_t* w, int32_t wlenWithNull, const char* a)
	{
		if (!w || !a || wlenWithNull <= 1)
			return false;
		const size_t alen = std::strlen(a);
		if (size_t(wlenWithNull - 1) != alen)
			return false;
		for (size_t i = 0; i < alen; ++i)
		{
			if (w[i] > 127 || std::tolower(uint8_t(w[i])) != std::tolower(uint8_t(a[i])))
				return false;
		}
		return true;
	}

	const uint8_t* findTrailingSpecialModelData(const uint8_t* entries, int32_t count, const char* deName)
	{
		for (int32_t idx = count - 1; idx >= BaseSpecialStart; --idx)
		{
			const uint8_t* e = entries + size_t(idx) * ModelDataStride;
			if (*reinterpret_cast<const uint64_t*>(e + 0x28) == 0)
				continue;
			const auto* wname = *reinterpret_cast<const wchar_t* const*>(e + 0x00);
			const int32_t wlen = *reinterpret_cast<const int32_t*>(e + 0x08);
			if (iequalsWideAscii(wname, wlen, deName))
				return e;
		}
		return nullptr;
	}
	uint8_t* playerInFocus;
	uint8_t* pads0;
	uint8_t* pads1;
	int32_t* oobTimer;
	uint8_t* pedGroupsBase;
	uint8_t* pedGroupsActive;
	float* timeScalePtr;
	float* drunkEffectPtr;
	float* camOrientation;

	SafetyHookInline playerPedProcessControlHook;
	SafetyHookInline playerBoneAdjustHook;
	SafetyHookInline ueSetPlayerPosHook;
	SafetyHookInline padGetWalkLRHook;
	SafetyHookInline padGetWalkUDHook;
	SafetyHookInline padGetSprintHook;
	SafetyHookInline padJumpJustDownHook;
	SafetyHookInline padGetJumpHook;
	SafetyHookInline padDuckJustDownHook;
	SafetyHookInline padGetWeaponHook;
	SafetyHookInline padGetMeleeAttackHook;
	SafetyHookInline padGetTargetHook;
	SafetyHookInline padGetEnterExitHook;
	SafetyHookInline padAimRollHook;
	SafetyHookInline padMeleeAttackHook;
	SafetyHookInline hidGetBoolHook;
	SafetyHookInline hidGetJustDownHook;
	SafetyHookInline hidGetPressedHook;
	SafetyHookInline gameLogicUpdateHook;
	SafetyHookInline automobileProcessControlHook;
	SafetyHookInline bikeProcessControlHook;
	SafetyHookInline boatProcessControlHook;
	SafetyHookInline padGetSteeringLRHook;
	SafetyHookInline padGetSteeringUDHook;
	SafetyHookInline padGetAccelerateHook;
	SafetyHookInline padGetBrakeHook;
	SafetyHookInline padGetHandBrakeHook;
	SafetyHookInline padGetHornHook;
	SafetyHookInline padGetCarGunFiredHook;
	SafetyHookInline vehicleAudioServiceHook;
	SafetyHookInline turnOffRadioForVehicleHook;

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

	void blockedWantedUpdate(void*) {}
	void blockedWantedUpdateLevel(void*) {}
	void blockedWantedRegisterCrime(void*, int32_t, const Vec*, uint32_t, bool) {}
	void blockedWantedRegisterCrimeImm(void*, int32_t, const Vec*, bool) {}
	void blockedForbiddenTerritories(bool) {}
	void blockedSamSiteBehaviour(void*) {}
	void blockedPlaneGenRemoval() {}
	void blockedHeliUpdate() {}
	void* hookedGetColModel(int32_t model)
	{
		if (model < 0 || model >= 20000)
			return fallbackColModel;
		void* col = getColModelHook.call<void*>(model);
		return col ? col : fallbackColModel;
	}
	// Never leave a model with live entity references (m_nRefCount > 0) holding a null m_pColModel when CColStore unloads an interior .col.
	void hookedSetColModel(uint8_t* mi, void* col, bool own)
	{
		if (!col && fallbackColModel && mi && *reinterpret_cast<const int16_t*>(mi + 0x22) > 0)
		{
			setColModelHook.call(mi, fallbackColModel, false);
			return;
		}
		setColModelHook.call(mi, col, own);
	}
	// Interior/col-less models (e.g. 3089 ab_casdorlock) have m_pColModel == nullptr outside their interior;
	// direct virtual mi->GetColModel() calls in CRenderer::SetupEntityVisibility crash on null without this.
	void ensureModelHasCol(int32_t model)
	{
		if (!modelInfoPtrs || !fallbackColModel || model < 0 || model >= 20000)
			return;
		uint8_t* mi = modelInfoPtrs[model];
		if (mi && !*reinterpret_cast<void**>(mi + 0x30))
		{
			*reinterpret_cast<uint16_t*>(mi + 0x2A) &= uint16_t(~0x0080); // bDoWeOwnTheColModel = false
			*reinterpret_cast<void**>(mi + 0x30) = fallbackColModel;
		}
	}
	void blockedAwardAchievement(int32_t) {}
	void blockedProcessAchievements() {}
	bool blockedUnlockScAchievement(int32_t) { return false; }
	void blockedSyncAchievements() {}
	void blockedStatUpdatePopup(uint8_t, uint16_t, float, float) {}
	// SA-MP 0.3.7 parity: suppress native SP help boxes & stat-upgrade banners (and their audio chime) during multiplayer,
	// including inlined CStats::CheckForStatsMessage queue insertions, while preserving weapon-skill stat updates & dual-wield refreshes.
	void hookedSetHelpMessage(const void* text, bool quick, bool permanent, bool addToBrief)
	{
		if (startRequested)
			return;
		setHelpMessageHook.call(text, quick, permanent, addToBrief);
	}
	void hookedHelpBoxAdd(void* self, const void* text, bool permanent, uint16_t statId, float diff, float maxVal)
	{
		if (startRequested)
			return;
		helpBoxAddHook.call(self, text, permanent, statId, diff, maxVal);
	}
	void hookedHelpBoxUpdate(void* self)
	{
		if (startRequested)
		{
			if (self && helpBoxClearMessages)
			{
				const auto* bytes = static_cast<const uint8_t*>(self);
				const int32_t state = *reinterpret_cast<const int32_t*>(bytes + 0x17C);
				const int32_t slot0Len = *reinterpret_cast<const int32_t*>(bytes + 0x198);
				if (state != 0 || slot0Len > 0)
					helpBoxClearMessages(self, true);
			}
			return;
		}
		helpBoxUpdateHook.call(self);
	}
	void blockedGenerateRandomCars(bool) {}
	void blockedGenerateEmergencyServicesCar() {}
	void blockedCarGeneratorDoInternalProcessing(void*) {}
	bool blockedCarGeneratorCheckRange(void*) { return false; }
	void blockedTrainsUpdate() {}
	void blockedRoadBlocksGenerate() {}
	void blockedGaragesUpdate() {}
	void blockedStuntJumpUpdate() {}
	void blockedStreamVehiclesAndPeds() {}
	void blockedStreamOneNewCar() {}
	bool blockedAddToPopulation(float, float, float, float) { return false; }
	// Keep CPopulation::ManageAllPopulation active so nearby CDummyObjects (street lamps, hydrants, traffic lights)
	// convert to physical CObjects with collision, while skipping SP ambient ped population and ManagePed despawns.
	void hookedPopulationUpdate()
	{
		if (manageAllPopulation)
			manageAllPopulation();
	}
	void blockedManagePed(void*, const void*) {}
	int32_t blockedAddPedsAtAttractor(const void*, float, float, float, float, int32_t, int32_t) { return 0; }
	void blockedEntryExitAmbientPeds(void*, const void*) {}
	void blockedGangWarsUpdate() {}
	void blockedRoadBlockCops(void*, int32_t, int32_t) {}
	void blockedInteriorPeds(void*) {}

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
		if (!postSlateReady && onHudDraw)
			onHudDraw();
	}

	// Runs SA-MP's CFont/CSprite2d HUD draw in a second AGTAHUD::DrawHUD pass targeting postSlateRT,
	// whose FCanvasRenderThreadScope is intercepted on the render thread and flushed right after Slate
	// draws UI_HUD_Radar (before FRHICommandList::EndDrawingViewport).
	void hookedGtaHudDraw(uint8_t* hud)
	{
		gtaHudDrawHook.call(hud);
		if (!onHudDraw || !sanAndreasInterface || !*sanAndreasInterface || postSlateInFlight.load(std::memory_order_acquire) >= 4)
			return;
		uint8_t* ucanvas = *reinterpret_cast<uint8_t**>(hud + 0x270);
		if (!ucanvas)
			return;
		uint8_t* fcanvas = *reinterpret_cast<uint8_t**>(ucanvas + 0x268);
		if (!fcanvas)
			return;
		void* origRT = *reinterpret_cast<void**>(fcanvas + 0x58);
		if (!origRT)
			return;

		uint8_t* sai = *sanAndreasInterface;
		auto* saiQueue = reinterpret_cast<Draw2DArray*>(sai + 0x368);
		const Draw2DArray savedQueue = *saiQueue;
		const uint8_t savedClear = sai[0x378];
		*saiQueue = sampDraw2DQueue;
		sai[0x378] = 0;

		onHudDraw();
		if (fontRenderBuffer)
			fontRenderBuffer();
		sampDraw2DQueue = *saiQueue;

		if (sampDraw2DQueue.num > 0)
		{
			auto* origVtbl = *reinterpret_cast<void***>(origRT);
			auto getSize = reinterpret_cast<IntPoint* (*)(void*, IntPoint*)>(origVtbl[0x18 / sizeof(void*)]);
			auto getGamma = reinterpret_cast<float (*)(void*)>(origVtbl[0x20 / sizeof(void*)]);
			IntPoint sz { 1280, 720 };
			if (getSize)
				getSize(origRT, &sz);
			postSlateRT.sizeX.store(sz.x > 0 ? sz.x : 1280, std::memory_order_relaxed);
			postSlateRT.sizeY.store(sz.y > 0 ? sz.y : 720, std::memory_order_relaxed);
			postSlateRT.gamma.store(getGamma ? getGamma(origRT) : 2.2f, std::memory_order_relaxed);

			*reinterpret_cast<void**>(fcanvas + 0x58) = &postSlateRT;
			postSlateInFlight.fetch_add(1, std::memory_order_release);
			gtaHudDrawHook.call(hud);
			*reinterpret_cast<void**>(fcanvas + 0x58) = origRT;
		}

		// Free per-item FString text buffers (at +0x60 in each 0xA0-byte 2D draw item) while keeping array capacity.
		if (sampDraw2DQueue.data && fmemoryRealloc)
		{
			for (int32_t i = 0; i < sampDraw2DQueue.num; ++i)
			{
				uint8_t* strField = sampDraw2DQueue.data + size_t(i) * 0xA0 + 0x60;
				if (void* strBuf = *reinterpret_cast<void**>(strField))
					fmemoryRealloc(strBuf, 0, 0);
				std::memset(strField, 0, 16);
			}
		}
		sampDraw2DQueue.num = 0;
		*saiQueue = savedQueue;
		sai[0x378] = savedClear;
	}

	void hookedExecuteCanvasScope(void** scopePtr, void* rhiCmdList)
	{
		if (!flushingPostSlate && scopePtr && *scopePtr && canvasBeginRenderThunk)
		{
			auto* scope = static_cast<uint8_t*>(*scopePtr);
			auto* data = *reinterpret_cast<uint8_t**>(scope + 0x00);
			const int32_t num = *reinterpret_cast<int32_t*>(scope + 0x08);
			if (data && num > 0 && *reinterpret_cast<void**>(data + 0x00) == canvasBeginRenderThunk)
			{
				auto* storage = *reinterpret_cast<uint8_t**>(data + 0x10);
				if (storage && *reinterpret_cast<void**>(storage + 0x28) == &postSlateRT)
				{
					deferredCanvasScopes.push_back(scope);
					return;
				}
			}
		}
		executeCanvasScopeHook.call(scopePtr, rhiCmdList);
	}

	void hookedEndDrawingViewport(void* rhiCmdList, void* viewportRHI, bool bPresent, bool bLockToVsync)
	{
		if (bPresent && !deferredCanvasScopes.empty())
		{
			void* backBuf = nullptr;
			if (gDynamicRhi && *gDynamicRhi && viewportRHI)
			{
				void* rhi = *gDynamicRhi;
				auto* vtbl = *reinterpret_cast<void***>(rhi);
				auto getBackBuffer = reinterpret_cast<void** (*)(void*, void**, void*)>(vtbl[0x350 / sizeof(void*)]);
				if (getBackBuffer)
					getBackBuffer(rhi, &backBuf, viewportRHI);
			}
			if (backBuf)
			{
				postSlateRT.tex = backBuf;
				flushingPostSlate = true;
				for (void* scope : deferredCanvasScopes)
					executeCanvasScopeHook.call(&scope, rhiCmdList);
				flushingPostSlate = false;
				postSlateRT.tex = nullptr;

				// Transition BackBuffer from SRVMask (left by FCanvas end-render) back to ERHIAccess::Present (0x20).
				if (rhiTransition)
				{
					struct alignas(8) RhiTransitionInfo
					{
						uint64_t subresourceA;
						uint32_t subresourceB;
						uint32_t pad0;
						void* resource;
						uint8_t type;
						uint8_t pad1[3];
						uint32_t accessBefore;
						uint64_t accessAfter;
					};
					static_assert(sizeof(RhiTransitionInfo) == 0x28);
					RhiTransitionInfo info { ~uint64_t(0), ~uint32_t(0), 0, backBuf, 1, {}, 0, 0x20 };
					struct
					{
						RhiTransitionInfo* data;
						int32_t num;
						int32_t pad;
					} span { &info, 1, 0 };
					rhiTransition(rhiCmdList, &span);
				}
				if (releaseRefCountPtr)
					releaseRefCountPtr(&backBuf);
			}
			// Always clear deferred scopes on Present so stale FCanvas lambdas cannot survive across frames
			// and dereference textures/RHI resources freed by a later FlushPendingDeletes.
			deferredCanvasScopes.clear();
		}
		if (bPresent)
			postSlateInFlight.store(0, std::memory_order_release);
		endDrawingViewportHook.call(rhiCmdList, viewportRHI, bPresent, bLockToVsync);
	}

	// CCamera::Process resets FindPlayerPed()->bIsVisible every frame outside MODE_FIXED; keep the local ped hidden while spectating,
	// and keep CPad0.LastTimeTouched fresh / m_bForceCinemaCam cleared so SP's 30s idle cinematic camera never takes over.
	void hookedCamProcessVis(void* cam)
	{
		if (cpad0 && gameTimeMs)
			*reinterpret_cast<uint32_t*>(cpad0 + 0x164) = *gameTimeMs;
		if (cam)
			static_cast<uint8_t*>(cam)[0xBAC] = 0;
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
			if (savedType != 0)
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
		float preDamage = calc->damageFactor;
		if (onPedDamagePre && victim != pedPtr(localPed()))
		{
			// Compute GTA SA's exact weapon/bodypart damage on a scratch response without clamping to stale remote HP.
			float savedHp = 0.0f, savedArm = 0.0f;
			std::memcpy(&savedHp, victim + 0x76C, sizeof(savedHp));
			std::memcpy(&savedArm, victim + 0x774, sizeof(savedArm));
			constexpr float ScratchHp = 10000.0f;
			constexpr float ZeroArm = 0.0f;
			std::memcpy(victim + 0x76C, &ScratchHp, sizeof(ScratchHp));
			std::memcpy(victim + 0x774, &ZeroArm, sizeof(ZeroArm));
			DamageResponse scratch {};
			computeDamageResponseHook.call(calc, victim, &scratch, false);
			std::memcpy(victim + 0x76C, &savedHp, sizeof(savedHp));
			std::memcpy(victim + 0x774, &savedArm, sizeof(savedArm));
			const float computed = scratch.damageHealth + scratch.damageArmour;
			if (computed > 0.0f)
				preDamage = computed;
		}
		if (onPedDamagePre && !onPedDamagePre(victim, attacker, preDamage, weapon, bodypart))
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

	// Suppress weapon/explosion damage to teammate-driven vehicles when EnableVehicleFriendlyFire is active.
	char hookedVehInflictDamage(uint8_t* vehicle, uint8_t* damager, uint32_t weapon, float intensity, float* coords)
	{
		if (vehicleFriendlyFire && vehicle && isSameTeam)
		{
			uint8_t* driver = *reinterpret_cast<uint8_t**>(vehicle + 0x6A8);
			uint8_t* attacker = damager;
			if (attacker && (attacker[0x6A] & 7) == 2) // CVehicle -> driver CPed
				attacker = *reinterpret_cast<uint8_t**>(attacker + 0x6A8);
			if (driver && attacker && attacker != driver && (driver[0x6A] & 7) == 3 && (attacker[0x6A] & 7) == 3
				&& isSameTeam(driver, attacker))
				return 0;
		}
		return vehInflictDamageHook.call<char>(vehicle, damager, weapon, intensity, coords);
	}

	// Block ambient SP dead-ped weapon and money drops without affecting server-created pickups (CREATE_PICKUP / CPickups::GenerateNewOne).
	void blockedDeadPedWeaponPickups(uint8_t*) {}
	void blockedCreateSomeMoney(float*, int32_t) {}

	// Suppress SP cheat string parsing and cheat dispatch (HESOYAM, ROCKETMAN, UZUMYMW, BAGUVIX, etc.) in multiplayer.
	void blockedCheatAddToString(char, bool) {}
	void blockedCheatApply(int32_t, bool, bool) {}

	// Block SP ESC pause menu "Start New Game", "Load Game", and "Save Game" once multiplayer has started.
	void hookedStartNewGameFromMenu(void* self)
	{
		if (startRequested && !allowInternalStartNewGame)
		{
			log("game: blocked SP StartNewGameFromMenu during multiplayer");
			return;
		}
		startNewGameMenuHook.call(self);
	}

	bool hookedLoadDataInSlot(void* self, int32_t slot)
	{
		if (startRequested)
		{
			log("game: blocked SP LoadDataInSlot(%d) during multiplayer", slot);
			return false;
		}
		return loadDataInSlotHook.call<bool>(self, slot);
	}

	void hookedSaveDataInSlot(void* self, int32_t slot)
	{
		if (startRequested)
			return;
		saveDataInSlotHook.call(self, slot);
	}

	// Suppress SP hospital fee (-$100) and weapon strip inside CGameLogic::RestorePlayerStuffDuringResurrection
	// by setting CPlayerInfo[0].m_bGetOutOfHospitalFree = 1 right before resurrection runs.
	// Keeps normal ped resurrection intact so session.cpp's `dead && !IS_CHAR_DEAD` detector is not stranded
	// (until a follow-up session.cpp change drives its own death camera & respawn timer).
	void hookedRestorePlayerStuff(bool arrested)
	{
		if (startRequested && getOutOfHospitalFree)
			*getOutOfHospitalFree = 1;
		restorePlayerStuffHook.call(arrested);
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
		if (vehCollisionsDisabled && self && other && self != other && skip1)
		{
			const uint8_t selfType = self[0x6A] & 7;
			const uint8_t otherType = other[0x6A] & 7;
			// SA-MP DisableRemoteVehicleCollisions only disables vehicle-vs-vehicle collisions involving a remote-driven vehicle,
			// preserving collisions with unoccupied parked vehicles, attached trailers (no driver), and on-foot peds.
			if (selfType == 2 && otherType == 2)
			{
				const bool selfRemoteDriven = self != colLocalVeh && *reinterpret_cast<uint8_t* const*>(self + 0x6A8) != nullptr;
				const bool otherRemoteDriven = other != colLocalVeh && *reinterpret_cast<uint8_t* const*>(other + 0x6A8) != nullptr;
				if ((self == colLocalVeh && otherRemoteDriven) || (other == colLocalVeh && selfRemoteDriven)
					|| (selfRemoteDriven && otherRemoteDriven))
				{
					*skip1 = 1;
					return;
				}
			}
		}
		vehCollisionHook.call(self, other, flag, skip1, skip2, skip3, skip4);
	}

	void hookedPedCollision(uint8_t* self, uint8_t* other, uint8_t flag, uint8_t* skip1, uint8_t* skip2, uint8_t* skip3, uint8_t* skip4)
	{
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

	// UGTAUserSettings startup init unconditionally calls this with skipSave=true before its
	// GPUBenchmarkScore == -1 guard, running a ~2.5 s WorkScale=10 GPU stress test and discarding
	// the result. Skip only the redundant skipSave=true call so first-run and manual auto-detect
	// (skipSave=false) continue working normally.
	void hookedRunStartupGpuBenchmark(void* self, bool skipSave)
	{
		if (skipSave)
		{
			static bool logged = false;
			if (!logged)
			{
				logged = true;
				log("boot: skipped redundant startup GPU benchmark (skipSave=true)");
			}
			return;
		}
		runStartupGpuBenchmarkHook.call(self, skipSave);
	}

	HWND findGameWindowOnThread()
	{
		struct Search
		{
			HWND unreal = nullptr;
			HWND fallback = nullptr;
		} s {};
		EnumThreadWindows(
			GetCurrentThreadId(),
			[](HWND hwnd, LPARAM lp) -> BOOL {
				auto* out = reinterpret_cast<Search*>(lp);
				wchar_t cls[64] {};
				if (GetClassNameW(hwnd, cls, 64) > 0)
				{
					if (std::wcscmp(cls, L"UnrealWindow") == 0)
					{
						out->unreal = hwnd;
						return FALSE;
					}
					if (!out->fallback && std::wcscmp(cls, L"sampde_loading") != 0 && std::wcscmp(cls, L"sampde_dummy") != 0)
					{
						RECT rc {};
						if (GetWindowRect(hwnd, &rc) && (rc.right - rc.left) > 64 && (rc.bottom - rc.top) > 64)
							out->fallback = hwnd;
					}
				}
				return TRUE;
			},
			reinterpret_cast<LPARAM>(&s));
		return s.unreal ? s.unreal : s.fallback;
	}

	void hookedWinInit(void* self, void* def, void* inst, void* hInst, void* parent)
	{
		runEarlyInit("FWindowsWindow::Initialize");
		log("boot: FWindowsWindow::Initialize");
		winInitHook.call(self, def, inst, hInst, parent);
		if (HWND hwnd = findGameWindowOnThread())
			loadwindow::followEarly(hwnd);
	}

	void hookedWinShow(void* self)
	{
		log("boot: FWindowsWindow::Show");
		if (HWND hwnd = findGameWindowOnThread())
			loadwindow::followEarly(hwnd);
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
	// SA's CPool: entity array, handle generation per slot, and pool capacity.
	struct Pool
	{
		uint8_t* objects;
		int8_t* flags;
		int32_t size;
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
		if (index >= (*pool)->size)
			return nullptr;
		return (*pool)->flags[index] == int8_t(handle & 0xFF) ? (*pool)->objects + size_t(index) * size : nullptr;
	}

	bool hasPoolSpace(Pool** pool, int32_t minFree)
	{
		if (!pool || !*pool || !(*pool)->flags || (*pool)->size <= 0)
			return false;
		const int8_t* flags = (*pool)->flags;
		const int32_t n = (*pool)->size;
		int32_t freeSlots = 0;
		for (int32_t i = 0; i < n; ++i)
			if (flags[i] < 0 && ++freeSlots >= minFree)
				return true;
		return false;
	}

	// Matches CGeneral::GetATanOfXY(0, 0, x, y) used by CTaskSimplePlayerOnFoot.
	float atanOfXY(float x, float y)
	{
		constexpr float Pi = 3.14159265358979323846f;
		const float denom = y == 0.0f ? 1e-6f : y;
		const float a = std::atan(x / denom);
		if (y > 0.0f)
			return x > 0.0f ? Pi - a : -Pi - a;
		return -a;
	}

	RemoteSlot* slotOfPed(uint8_t* ped)
	{
		if (!ped)
			return nullptr;
		auto* pdata = *reinterpret_cast<uint8_t* const*>(ped + 0x5F0);
		const uintptr_t base = reinterpret_cast<uintptr_t>(remoteSlots);
		const uintptr_t addr = reinterpret_cast<uintptr_t>(pdata);
		if (addr < base || addr >= base + sizeof(remoteSlots))
			return nullptr;
		RemoteSlot* slot = &remoteSlots[(addr - base) / sizeof(RemoteSlot)];
		return slot->inUse && slot->ped == ped ? slot : nullptr;
	}

	bool pedHasReactionOrPrimaryTask(uint8_t* ped, bool& hasReaction)
	{
		auto* intel = ped ? *reinterpret_cast<uint8_t* const*>(ped + 0x5E8) : nullptr;
		if (!intel)
		{
			hasReaction = false;
			return false;
		}
		auto* const* primary = reinterpret_cast<void* const*>(intel + 0x08);
		hasReaction = primary[0] || primary[1] || primary[2];
		return hasReaction || primary[3];
	}

	// Temporarily exposes a remote slot as CWorld::Players[1] so engine code using FindPlayerSlotWithPedPointer succeeds.
	struct ScopedRemotePlayer1
	{
		RemoteSlot* slot = nullptr;
		int32_t handle = -1;
		uint8_t* player1 = nullptr;
		alignas(16) uint8_t saved[PlayerInfoSize] {};

		ScopedRemotePlayer1(RemoteSlot* s, int32_t pedHandle = -1) : slot(s), handle(pedHandle)
		{
			if (!slot || !slot->ped || !playerInfo0)
				return;
			player1 = reinterpret_cast<uint8_t*>(playerInfo0) + PlayerInfoSize;
			std::memcpy(saved, player1, PlayerInfoSize);
			std::memcpy(player1, slot->info, PlayerInfoSize);
			*reinterpret_cast<uint8_t**>(player1) = slot->ped;
			*reinterpret_cast<uint8_t**>(slot->ped + 0x5F0) = player1 + 8;
		}
		~ScopedRemotePlayer1()
		{
			if (!player1)
				return;
			std::memcpy(slot->info, player1, PlayerInfoSize);
			if (handle == -1 || pedPtr(handle) == slot->ped)
				*reinterpret_cast<uint8_t**>(slot->ped + 0x5F0) = slot->info + 8;
			std::memcpy(player1, saved, PlayerInfoSize);
		}
	};

	bool isCharPlayerInfoOpcode(uint16_t op)
	{
		switch (op)
		{
		case 0x009B: case 0x00A1: case 0x01B2: case 0x01B9: case 0x0223: case 0x035F:
		case 0x0362: case 0x036A: case 0x0430: case 0x048F: case 0x05CA: case 0x05CB:
		case 0x0633: case 0x0792: case 0x07A7: case 0x07FE:
			return true;
		default:
			return false;
		}
	}

	void hookedUeSetPlayerPos(uint8_t* iface, const float* pos, void* rwObj)
	{
		if (activeRemote)
			return;
		ueSetPlayerPosHook.call<void>(iface, pos, rwObj);
	}

	int16_t hookedPadGetWalkLR(void* pad, bool checkWalk, bool unk)
	{
		if (!activeRemote)
			return padGetWalkLRHook.call<int16_t>(pad, checkWalk, unk);
		if (!activeRemote->pad.active)
			return 0;
		float v = float(activeRemote->pad.lr);
		if (checkWalk && (activeRemote->pad.keys & KeyWalk))
			v *= 0.25f;
		return int16_t(v);
	}

	int16_t hookedPadGetWalkUD(void* pad, bool checkWalk, bool unk)
	{
		if (!activeRemote)
			return padGetWalkUDHook.call<int16_t>(pad, checkWalk, unk);
		if (!activeRemote->pad.active)
			return 0;
		float v = float(activeRemote->pad.ud);
		if (checkWalk && (activeRemote->pad.keys & KeyWalk))
			v *= 0.25f;
		return int16_t(v);
	}

	bool hookedPadGetSprint(void* pad, int sprintType, bool unk)
	{
		if (!activeRemote)
			return padGetSprintHook.call<bool>(pad, sprintType, unk);
		return activeRemote->pad.active && (activeRemote->pad.keys & KeySprint) != 0;
	}

	bool hookedPadJumpJustDown(void* pad)
	{
		if (!activeRemote)
			return padJumpJustDownHook.call<bool>(pad);
		return activeRemote->pad.active && (activeRemote->pad.keys & KeyJump) && !(activeRemote->prevKeys & KeyJump);
	}

	bool hookedPadGetJump(void* pad)
	{
		if (!activeRemote)
			return padGetJumpHook.call<bool>(pad);
		return activeRemote->pad.active && (activeRemote->pad.keys & KeyJump) != 0;
	}

	bool hookedPadDuckJustDown(void* pad, void* ped)
	{
		if (!activeRemote)
			return padDuckJustDownHook.call<bool>(pad, ped);
		if (!activeRemote->pad.active)
			return false;
		bool isDucking = false;
		if (auto* intel = *reinterpret_cast<uint8_t* const*>(activeRemote->ped + 0x5E8))
			isDucking = *reinterpret_cast<void* const*>(intel + 0x38) != nullptr;
		if (activeRemote->pad.crouch != isDucking)
			return true;
		return (activeRemote->pad.keys & KeyCrouch) && !(activeRemote->prevKeys & KeyCrouch);
	}

	int32_t hookedPadGetWeapon(void* pad, void* ped, bool unk)
	{
		if (!activeRemote)
			return padGetWeaponHook.call<int32_t>(pad, ped, unk);
		return (activeRemote->pad.active && (activeRemote->pad.keys & KeyFire)) ? 1 : 0;
	}

	uint8_t hookedPadGetMeleeAttack(void* pad, void* ped, uint8_t type)
	{
		if (!activeRemote)
			return padGetMeleeAttackHook.call<uint8_t>(pad, ped, type);
		if (!activeRemote->pad.active)
			return 0;
		if (type == 1)
			return (activeRemote->pad.keys & KeyFire) ? 1 : 0;
		if (type == 2 || type == 3)
			return (activeRemote->pad.keys & KeySecondaryAttack) ? 1 : 0;
		return (activeRemote->pad.keys & (KeyFire | KeySecondaryAttack)) ? 1 : 0;
	}

	bool hookedPadGetTarget(void* pad)
	{
		if (!activeRemote)
			return padGetTargetHook.call<bool>(pad);
		return activeRemote->pad.active && (activeRemote->pad.keys & KeyAim) != 0;
	}

	// CPad::GetEnterExit (0x141159710) takes a 5th Win64 stack arg (const CVector* pos) that is
	// dereferenced whenever a2 (inVehicle) is true; forwarding all 5 args prevents stack-garbage AVs.
	bool hookedPadGetEnterExit(void* pad, bool a2, void* a3, bool a4, const void* a5)
	{
		if (activeRemote)
			return false;
		return padGetEnterExitHook.call<bool>(pad, a2, a3, a4, a5);
	}

	bool hookedPadAimRoll(void* pad)
	{
		if (activeRemote)
			return false;
		return padAimRollHook.call<bool>(pad);
	}

	uint8_t hookedPadMeleeAttack(void* pad)
	{
		if (!activeRemote)
			return padMeleeAttackHook.call<uint8_t>(pad);
		if (!activeRemote->pad.active)
			return 0;
		if (activeRemote->pad.keys & KeyFire)
			return 1;
		if (activeRemote->pad.keys & KeySecondaryAttack)
			return 2;
		return 0;
	}

	bool hookedHidGetBool(int action, float* out)
	{
		if (!activeRemote)
			return hidGetBoolHook.call<bool>(action, out);
		if (out)
			*out = 0.0f;
		if (action == 0x6D)
			return activeRemote->pad.active && (activeRemote->pad.keys & KeyWalk) != 0;
		return false;
	}

	bool hookedHidGetJustDown(int action)
	{
		if (activeRemote)
			return false;
		return hidGetJustDownHook.call<bool>(action);
	}

	bool hookedHidGetPressed(int action)
	{
		if (activeRemote)
			return false;
		return hidGetPressedHook.call<bool>(action);
	}

	int16_t hookedPadGetSteeringLR(void* pad)
	{
		if (activeRemote && activeRemote->pad.hasSync && !activeRemote->pad.active)
			return std::clamp<int16_t>(activeRemote->pad.lr, -128, 128);
		return padGetSteeringLRHook.call<int16_t>(pad);
	}

	int16_t hookedPadGetSteeringUD(void* pad)
	{
		if (activeRemote && activeRemote->pad.hasSync && !activeRemote->pad.active)
			return std::clamp<int16_t>(activeRemote->pad.ud, -128, 128);
		return padGetSteeringUDHook.call<int16_t>(pad);
	}

	int16_t hookedPadGetAccelerate(void* pad)
	{
		if (activeRemote && activeRemote->pad.hasSync && !activeRemote->pad.active)
			return (activeRemote->pad.keys & KeySprint) ? int16_t(255) : int16_t(0);
		return padGetAccelerateHook.call<int16_t>(pad);
	}

	int16_t hookedPadGetBrake(void* pad)
	{
		if (activeRemote && activeRemote->pad.hasSync && !activeRemote->pad.active)
			return (activeRemote->pad.keys & KeyJump) ? int16_t(255) : int16_t(0);
		return padGetBrakeHook.call<int16_t>(pad);
	}

	int16_t hookedPadGetHandBrake(void* pad)
	{
		if (activeRemote && activeRemote->pad.hasSync && !activeRemote->pad.active)
			return (activeRemote->pad.keys & KeyAim) ? int16_t(255) : int16_t(0);
		return padGetHandBrakeHook.call<int16_t>(pad);
	}

	int16_t hookedPadGetHorn(void* pad)
	{
		if (activeRemote && activeRemote->pad.hasSync && !activeRemote->pad.active)
			return (activeRemote->pad.keys & KeyCrouch) ? int16_t(1) : int16_t(0);
		return padGetHornHook.call<int16_t>(pad);
	}

	bool hookedPadGetCarGunFired(void* pad, bool a2, bool a3, bool a4)
	{
		if (activeRemote && activeRemote->pad.hasSync && !activeRemote->pad.active)
			return (activeRemote->pad.keys & (KeyFire | KeyAction)) != 0;
		return padGetCarGunFiredHook.call<bool>(pad, a2, a3, a4);
	}

	void hookedGameLogicUpdate()
	{
		if (startRequested)
			return;
		gameLogicUpdateHook.call<void>();
	}

	void runVehicleProcessControl(SafetyHookInline& hook, uint8_t* veh)
	{
		RemoteSlot* slot = nullptr;
		if (veh)
		{
			if (uint8_t* driver = *reinterpret_cast<uint8_t* const*>(veh + 0x6A8))
			{
				if (RemoteSlot* s = slotOfPed(driver); s && s->pad.hasSync && !s->pad.active)
					slot = s;
			}
		}
		if (!slot)
		{
			hook.call<void>(veh);
			return;
		}
		struct RemoteScope
		{
			RemoteSlot* prev;
			explicit RemoteScope(RemoteSlot* next) : prev(activeRemote) { activeRemote = next; }
			~RemoteScope() { activeRemote = prev; }
		};
		RemoteScope scope(slot);
		hook.call<void>(veh);
	}

	void hookedAutomobileProcessControl(uint8_t* veh) { runVehicleProcessControl(automobileProcessControlHook, veh); }
	void hookedBikeProcessControl(uint8_t* veh) { runVehicleProcessControl(bikeProcessControlHook, veh); }
	void hookedBoatProcessControl(uint8_t* veh) { runVehicleProcessControl(boatProcessControlHook, veh); }

	// Isolate remote CPlayerPed drivers (m_nPedType == PEDTYPE_PLAYER2) inside CAEVehicleAudioEntity::Service
	// so they never hijack s_pPlayerDriver, engine bank slot 40 (0x28), or the local player's radio state.
	void hookedVehicleAudioService(uint8_t* audioEntity)
	{
		uint8_t* const veh = audioEntity ? *reinterpret_cast<uint8_t* const*>(audioEntity + 0x8) : nullptr;
		uint8_t* const driver = veh ? *reinterpret_cast<uint8_t* const*>(veh + 0x6A8) : nullptr;
		uint8_t* const localPedPtr = playerInfo0 ? playerInfo0[0] : nullptr;
		if (driver && localPedPtr)
		{
			auto* const pedType = reinterpret_cast<int32_t*>(driver + 0x7E0);
			const int32_t savedType = *pedType;
			if (sampde::audio::shouldMaskRemoteDriverForAudio(driver, localPedPtr, savedType))
			{
				*pedType = sampde::audio::PedTypeCivMale;
				vehicleAudioServiceHook.call<void>(audioEntity);
				*pedType = savedType;
				return;
			}
		}
		vehicleAudioServiceHook.call<void>(audioEntity);
	}

	// Prevent a remote CPlayerPed (e.g. passenger) exiting the local player's vehicle from killing
	// the local radio or leaving m_bPlayerDriverAboutToExit (+0xF3) set (which silences GetAccelAndBrake).
	void hookedTurnOffRadioForVehicle(uint8_t* audioEntity)
	{
		if (sampde::audio::shouldSuppressRemoteRadioShutdown(activeRemote != nullptr))
		{
			if (audioEntity)
				audioEntity[0xF3] = 0;
			return;
		}
		turnOffRadioForVehicleHook.call<void>(audioEntity);
	}

	// CPlayerPed::ProcessControl casts m_pRwObject to GTAPlayerActor (0x348) for bone overrides at +0x328/+0x338,
	// but non-CJ skins spawn GTASKActor (0x310) / GTABlendableSKActor (0x318).
	void hookedPlayerBoneAdjust(void* animData, void* arrayPtr, float weight)
	{
		if (processingPlayerPed && *reinterpret_cast<const int16_t*>(processingPlayerPed + 0x3A) != 0)
			return;
		playerBoneAdjustHook.call<void>(animData, arrayPtr, weight);
	}

	void hookedPlayerPedProcessControl(uint8_t* ped)
	{
		struct ScopedProcessingPed
		{
			uint8_t* prev;
			explicit ScopedProcessingPed(uint8_t* p) : prev(processingPlayerPed) { processingPlayerPed = p; }
			~ScopedProcessingPed() { processingPlayerPed = prev; }
		} processingGuard(ped);

		if (!playerInfo0 || ped == playerInfo0[0])
		{
			playerPedProcessControlHook.call<void>(ped);
			return;
		}
		RemoteSlot* slot = slotOfPed(ped);
		if (!slot)
		{
			playerPedProcessControlHook.call<void>(ped);
			return;
		}

		// Temporarily expose this remote in CWorld::Players[1] + CPad::Pads[1] while keeping slot 0 untouched.
		const uint8_t savedFocus = *playerInFocus;
		const int32_t savedOob = oobTimer ? *oobTimer : 0;
		uint8_t* const cam = activeCam();
		const float savedCamOrient = camOrientation ? *camOrientation : 0.0f;
		const Vec savedCamFront = cam ? *reinterpret_cast<const Vec*>(cam + 0x110) : Vec {};
		const Vec savedCamSource = cam ? *reinterpret_cast<const Vec*>(cam + 0x11C) : Vec {};
		const int16_t savedCamMode = cam ? *reinterpret_cast<const int16_t*>(cam + 0x28) : 0;
		const int16_t savedCam0Mode = cams ? *reinterpret_cast<const int16_t*>(cams + 0x28) : 0;
		const int16_t savedCamCachedMode = cams ? *reinterpret_cast<const int16_t*>(cams + 0x544) : 0;
		const uint64_t savedCamCachedData = cams ? *reinterpret_cast<const uint64_t*>(cams + 0x548) : 0;
		const Vec savedCamAimTarget = cams ? *reinterpret_cast<const Vec*>(cams + 0x568) : Vec {};
		uint8_t* const uiMgr = uiManagerPtr ? static_cast<uint8_t*>(*uiManagerPtr) : nullptr;
		const float savedUeSpeed = uiMgr ? *reinterpret_cast<const float*>(uiMgr + 0x110) : 0.0f;
		uint16_t savedDpad[4] {};
		if (pads0)
		{
			savedDpad[0] = *reinterpret_cast<uint16_t*>(pads0 + 0x48);
			savedDpad[1] = *reinterpret_cast<uint16_t*>(pads0 + 0x4A);
			savedDpad[2] = *reinterpret_cast<uint16_t*>(pads0 + 0x78);
			savedDpad[3] = *reinterpret_cast<uint16_t*>(pads0 + 0x7A);
			*reinterpret_cast<uint16_t*>(pads0 + 0x48) = 0;
			*reinterpret_cast<uint16_t*>(pads0 + 0x4A) = 0;
			*reinterpret_cast<uint16_t*>(pads0 + 0x78) = 0;
			*reinterpret_cast<uint16_t*>(pads0 + 0x7A) = 0;
		}

		{
			ScopedRemotePlayer1 player1Scope(slot);
			*playerInFocus = 1;
			*reinterpret_cast<float*>(player1Scope.player1 + 8 + 0x5C) = 1000.0f; // remote never runs out of sprint stamina
			player1Scope.player1[8 + 0x58] = 0;
			player1Scope.player1[8 + 0x59] = 0;

			if (pads1)
			{
				*reinterpret_cast<uint16_t*>(pads1 + 0x30) = 0; // DisablePlayerControls
				pads1[0x15E] = 0;
				pads1[0x15F] = 0;
				pads1[0x161] = 0;
				pads1[0x162] = 0;
				*reinterpret_cast<uint16_t*>(pads1 + 0x62) = (slot->pad.active && (slot->pad.keys & KeyWalk)) ? 255 : 0;
			}
			if (slot->pad.active)
			{
				const Vec front = slot->pad.hasAimFront ? slot->pad.aimFront
					: Vec { -std::sin(slot->pad.aimHeading), std::cos(slot->pad.aimHeading), 0.0f };
				const uint8_t cm = slot->pad.camMode;
				const bool aimingMode = cm == 7 || cm == 8 || cm == 46 || cm == 51 || cm == 53 || cm == 55 || cm == 65;
				const bool aiming = (slot->pad.keys & (KeyAim | KeyFire)) != 0 || aimingMode;
				const int16_t remoteCamMode = aimingMode ? int16_t(cm) : 53;
				if (aiming)
					*reinterpret_cast<float*>(player1Scope.player1 + 8 + 0x68) =
						slot->pad.hasAimFront ? slot->pad.aimZ : -std::asin(std::clamp(front.z, -1.0f, 1.0f));
				if (camOrientation)
				{
					if (slot->pad.lr != 0 || slot->pad.ud != 0)
						*camOrientation = atanOfXY(-float(slot->pad.lr), float(slot->pad.ud)) - slot->pad.heading;
					else
						*camOrientation = -slot->pad.aimHeading;
				}
				if (cam)
				{
					*reinterpret_cast<Vec*>(cam + 0x110) = front;
					if (aiming)
					{
						const Matrix* pm = matrixOf(ped);
						const Vec fallbackSrc = pm ? Vec { pm->pos.x - front.x * 2.0f, pm->pos.y - front.y * 2.0f, pm->pos.z + 0.6f } : savedCamSource;
						*reinterpret_cast<Vec*>(cam + 0x11C) = slot->pad.hasAimFront ? slot->pad.aimPos : fallbackSrc;
						*reinterpret_cast<int16_t*>(cam + 0x28) = remoteCamMode;
						*reinterpret_cast<int16_t*>(cams + 0x28) = remoteCamMode;
						*reinterpret_cast<int16_t*>(cams + 0x544) = remoteCamMode;
					}
					else
					{
						*reinterpret_cast<int16_t*>(cam + 0x28) = 4; // MODE_FOLLOWPED
						*reinterpret_cast<int16_t*>(cams + 0x544) = 4;
					}
				}
			}

			const uint16_t skillMask = statTypesFloat ? slot->customSkillMask : 0;
			std::array<float, 11> savedSkills {};
			if (skillMask)
			{
				for (int i = 0; i < 11; ++i)
				{
					if (skillMask & (1u << i))
					{
						savedSkills[size_t(i)] = statTypesFloat[69 + i];
						statTypesFloat[69 + i] = slot->weaponSkills[size_t(i)];
					}
				}
			}
			activeRemote = slot;
			playerPedProcessControlHook.call<void>(ped);
			activeRemote = nullptr;
			if (skillMask)
			{
				for (int i = 0; i < 11; ++i)
				{
					if (skillMask & (1u << i))
						statTypesFloat[69 + i] = savedSkills[size_t(i)];
				}
			}
		}

		*playerInFocus = savedFocus;
		if (oobTimer)
			*oobTimer = savedOob;
		if (camOrientation)
			*camOrientation = savedCamOrient;
		if (cam)
		{
			*reinterpret_cast<Vec*>(cam + 0x110) = savedCamFront;
			*reinterpret_cast<Vec*>(cam + 0x11C) = savedCamSource;
			*reinterpret_cast<int16_t*>(cam + 0x28) = savedCamMode;
		}
		if (cams)
		{
			*reinterpret_cast<int16_t*>(cams + 0x28) = savedCam0Mode;
			*reinterpret_cast<int16_t*>(cams + 0x544) = savedCamCachedMode;
			*reinterpret_cast<uint64_t*>(cams + 0x548) = savedCamCachedData;
			*reinterpret_cast<Vec*>(cams + 0x568) = savedCamAimTarget;
		}
		if (uiMgr)
			*reinterpret_cast<float*>(uiMgr + 0x110) = savedUeSpeed;
		if (pads0)
		{
			*reinterpret_cast<uint16_t*>(pads0 + 0x48) = savedDpad[0];
			*reinterpret_cast<uint16_t*>(pads0 + 0x4A) = savedDpad[1];
			*reinterpret_cast<uint16_t*>(pads0 + 0x78) = savedDpad[2];
			*reinterpret_cast<uint16_t*>(pads0 + 0x7A) = savedDpad[3];
		}

		slot->prevKeys = slot->pad.active ? slot->pad.keys : 0;

		// Smooth position/heading correction when on foot; never snap during a hit reaction, fall, or animation.
		if (!slot->pad.active || !slot->pad.hasSync || vehicleOf(ped))
			return;
		bool hasReaction = false;
		const bool busy = pedHasReactionOrPrimaryTask(ped, hasReaction);
		if (hasReaction)
			return;
		Matrix* m = matrixOf(ped);
		if (!m)
			return;
		const float ex = slot->pad.targetPos.x - m->pos.x;
		const float ey = slot->pad.targetPos.y - m->pos.y;
		const float ez = slot->pad.targetPos.z - m->pos.z;
		const float distXY = std::hypot(ex, ey);
		const float distZ = std::abs(ez);
		if (!busy && (distXY > 12.0f || distZ > 6.0f))
		{
			m->pos = slot->pad.targetPos;
			*moveSpeed(ped) = slot->pad.velocity;
		}
		else if (!busy && (distXY > 0.25f || distZ > 0.40f))
		{
			const float alpha = std::clamp(distXY * 0.06f, 0.05f, 0.20f);
			m->pos.x += ex * alpha;
			m->pos.y += ey * alpha;
			if (ez > 0.40f || ez < -1.5f)
				m->pos.z += ez * 0.12f;
		}
		if (!busy && slot->pad.lr == 0 && slot->pad.ud == 0)
			*reinterpret_cast<float*>(ped + 0x788) = slot->pad.aimHeading;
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

bool isFallbackColModel(const uint8_t* col)
{
	return fallbackColModel != nullptr && col == fallbackColModel;
}

uint32_t physicalFlags(const uint8_t* entity)
{
	return entity ? *reinterpret_cast<const uint32_t*>(entity + 0x78) : 0;
}

Vec* moveSpeed(uint8_t* entity)
{
	return reinterpret_cast<Vec*>(entity + 0x7C);
}

Vec* turnSpeed(uint8_t* entity)
{
	return reinterpret_cast<Vec*>(entity + 0x88);
}

void screenSize(int& w, int& h)
{
	w = getScreenW ? getScreenW() : 0;
	h = getScreenH ? getScreenH() : 0;
}

namespace
{
	constexpr wchar_t StarGlyph = L'\u2605';
	constexpr wchar_t NbspGlyph = L'\u00A0';

	float starAdvance(float scaleX)
	{
		return scaleX * 25.0f;
	}

	const wchar_t* sanitizeNbsp(const wchar_t* text, std::wstring& buf)
	{
		if (!std::wcschr(text, NbspGlyph))
			return text;
		buf.assign(text);
		for (wchar_t& ch : buf)
			if (ch == NbspGlyph)
				ch = L' ';
		return buf.c_str();
	}

	void* starRwTexture()
	{
		static void* rwTex = nullptr;
		static uint8_t* ueTex = nullptr;
		if (rwTex)
			return rwTex;
		if (!materials::isReady())
			return nullptr;
		constexpr int Size = 128;
		ueTex = materials::createBgTexture(Size, Size);
		if (!ueTex)
			return nullptr;

		// Build a crisp 4x4 supersampled white 5-point star (classic golden-ratio inner/outer radius).
		constexpr float Pi = 3.1415926535f;
		constexpr float Cx = float(Size) * 0.5f;
		constexpr float Cy = float(Size) * 0.52f;
		constexpr float OuterR = float(Size) * 0.46f;
		constexpr float InnerR = OuterR * 0.38196601f;
		float vx[10], vy[10];
		for (int k = 0; k < 10; ++k)
		{
			const float a = -Pi * 0.5f + float(k) * (Pi / 5.0f);
			const float r = (k & 1) ? InnerR : OuterR;
			vx[k] = Cx + r * std::cos(a);
			vy[k] = Cy + r * std::sin(a);
		}
		auto insideStar = [&](float px, float py) {
			bool inside = false;
			for (int i = 0, j = 9; i < 10; j = i++)
			{
				if (((vy[i] > py) != (vy[j] > py))
					&& (px < (vx[j] - vx[i]) * (py - vy[i]) / (vy[j] - vy[i]) + vx[i]))
					inside = !inside;
			}
			return inside;
		};

		std::vector<uint32_t> pixels(size_t(Size) * size_t(Size), 0);
		for (int y = 0; y < Size; ++y)
		{
			for (int x = 0; x < Size; ++x)
			{
				int hits = 0;
				for (int sy = 0; sy < 4; ++sy)
					for (int sx = 0; sx < 4; ++sx)
						if (insideStar(float(x) + (float(sx) + 0.5f) * 0.25f, float(y) + (float(sy) + 0.5f) * 0.25f))
							++hits;
				if (hits > 0)
				{
					const uint32_t a = uint32_t((hits * 255 + 8) / 16);
					pixels[size_t(y) * size_t(Size) + size_t(x)] = (a << 24) | 0x00FFFFFFu;
				}
			}
		}
		materials::updateBgTexture(ueTex, Size, Size, pixels.data());
		rwTex = createRwTexture(ueTex, "sampde_glyph_star");
		if (!rwTex)
		{
			ueTex = nullptr;
			return nullptr;
		}
		preview::setRootSet(ueTex, true);
		return rwTex;
	}

	void drawStarGlyph(float x, float y, float scaleX, float scaleY, uint32_t color, uint32_t dropColor, uint8_t edge, uint8_t shadow)
	{
		void* tex = starRwTexture();
		if (!tex)
			return;
		const float w = scaleX * 24.5f;
		const float h = scaleY * 13.5f;
		const float left = x + scaleX * 1.0f;
		const float top = y + scaleY * 3.0f;
		const float right = left + w;
		const float bottom = top + h;
		if (dropColor >> 24)
		{
			if (edge > 0)
			{
				const float off = std::max(1.0f, float(edge) * 1.25f);
				drawSprite(tex, left - off, top, right - off, bottom, dropColor);
				drawSprite(tex, left + off, top, right + off, bottom, dropColor);
				drawSprite(tex, left, top - off, right, bottom - off, dropColor);
				drawSprite(tex, left, top + off, right, bottom + off, dropColor);
			}
			else if (shadow > 0)
			{
				const float off = std::max(1.0f, float(shadow) * 1.25f);
				drawSprite(tex, left + off, top + off, right + off, bottom + off, dropColor);
			}
		}
		drawSprite(tex, left, top, right, bottom, color);
	}

	void drawFontRun(float x, float y, float scaleX, float scaleY, uint8_t style, uint8_t orient, uint32_t color, uint32_t dropColor,
		uint8_t edge, float wrap, const wchar_t* text, uint8_t shadow, bool proportional)
	{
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
		// DE's CFont::RenderFontBuffer ignores +0x36 (dropShadowPosition) and only forwards +0x3B != 0 as UE4's glyph outline toggle.
		const uint8_t stroke = (dropColor >> 24) ? (edge ? edge : shadow) : 0;
		*reinterpret_cast<uint8_t*>(fontBase + 0x36) = edge ? 0 : shadow;
		fontSetStyle(style);
		fontSetOrient(orient);
		*reinterpret_cast<uint8_t*>(fontBase + 0x3B) = stroke;
		*reinterpret_cast<uint8_t*>(fontBase + 0x3C) = stroke;
		fontSetDropColor(dropColor);
		fontSetColor(color);
		fontPrintString(x, y, text);
		fontRenderBuffer();
	}
}

float measureFontText(uint8_t style, float scaleX, const wchar_t* text, bool proportional)
{
	if (!fontBase || !fontSetStyle || !fontGetStringWidth || !text || !*text || style >= 4)
		return 0.0f;
	static std::wstring norm;
	if (!std::wcschr(text, StarGlyph))
	{
		*reinterpret_cast<float*>(fontBase + 0x04) = scaleX;
		*reinterpret_cast<uint8_t*>(fontBase + 0x1D) = proportional ? 1 : 0;
		fontSetStyle(style);
		return fontGetStringWidth(sanitizeNbsp(text, norm), true, false);
	}
	static std::wstring seg;
	float total = 0.0f;
	for (const wchar_t* p = text; *p;)
	{
		if (*p == StarGlyph)
		{
			total += starAdvance(scaleX);
			++p;
			continue;
		}
		const wchar_t* start = p;
		while (*p && *p != StarGlyph)
			++p;
		seg.assign(start, size_t(p - start));
		*reinterpret_cast<float*>(fontBase + 0x04) = scaleX;
		*reinterpret_cast<uint8_t*>(fontBase + 0x1D) = proportional ? 1 : 0;
		fontSetStyle(style);
		total += fontGetStringWidth(sanitizeNbsp(seg.c_str(), norm), true, false);
	}
	return total;
}

void drawFontText(float x, float y, float scaleX, float scaleY, uint8_t style, uint8_t orient, uint32_t color, uint32_t dropColor,
	uint8_t edge, float wrap, const wchar_t* text, uint8_t shadow, bool proportional)
{
	if (!fontBase || !fontPrintString || !fontRenderBuffer || !fontSetStyle || !fontSetOrient || !fontSetColor || !fontSetDropColor || !text || !*text)
		return;
	static std::wstring norm;
	if (!std::wcschr(text, StarGlyph))
	{
		drawFontRun(x, y, scaleX, scaleY, style, orient, color, dropColor, edge, wrap, sanitizeNbsp(text, norm), shadow, proportional);
		return;
	}
	const float totalW = (orient == 0 || orient == 2) ? measureFontText(style, scaleX, text, proportional) : 0.0f;
	float lx = orient == 0 ? x - totalW * 0.5f : orient == 2 ? x - totalW : x;
	static std::wstring seg;
	for (const wchar_t* p = text; *p;)
	{
		if (*p == StarGlyph)
		{
			drawStarGlyph(lx, y, scaleX, scaleY, color, dropColor, edge, shadow);
			lx += starAdvance(scaleX);
			++p;
			continue;
		}
		const wchar_t* start = p;
		while (*p && *p != StarGlyph)
			++p;
		seg.assign(start, size_t(p - start));
		const wchar_t* runText = sanitizeNbsp(seg.c_str(), norm);
		drawFontRun(lx, y, scaleX, scaleY, style, 1 /*OrientLeft*/, color, dropColor, edge, wrap, runText, shadow, proportional);
		lx += measureFontText(style, scaleX, runText, proportional);
	}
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

void* uiWorld()
{
	if (!uiManagerPtr || !*uiManagerPtr)
		return nullptr;
	auto* vtbl = *reinterpret_cast<uint8_t***>(*uiManagerPtr);
	return reinterpret_cast<void* (*)(void*)>(vtbl[0x158 / sizeof(void*)])(*uiManagerPtr);
}

void* createRwTexture(void* ueObj, const char* name)
{
	if (!ueObj || !name || !*name || !uiManagerPtr || !*uiManagerPtr || !uiCreateRwTexVtblOffset)
		return nullptr;
	uint8_t* mgr = static_cast<uint8_t*>(*uiManagerPtr);
	auto* vtbl = *reinterpret_cast<uint8_t***>(mgr);
	auto createRwTex = reinterpret_cast<void* (*)(void*, void*, const char*)>(vtbl[uiCreateRwTexVtblOffset / sizeof(void*)]);
	return createRwTex ? createRwTex(mgr, ueObj, name) : nullptr;
}

void* loadSpriteTexture(const char* name)
{
	if (!name || !*name || !uiManagerPtr || !*uiManagerPtr || !findUiTexture || !uiTexMapOffset)
		return nullptr;
	uint8_t* mgr = static_cast<uint8_t*>(*uiManagerPtr);
	void* map = *reinterpret_cast<void**>(mgr + uiTexMapOffset);
	void* tex = map ? findUiTexture(map, name) : nullptr;
	return createRwTexture(tex, name);
}

void drawSprite(void* tex, float left, float top, float right, float bottom, uint32_t color)
{
	if (tex)
		drawQuad(tex, left, top, right, bottom, color);
}

namespace
{
	int hexNibble(char c) noexcept
	{
		if (c >= '0' && c <= '9')
			return c - '0';
		if (c >= 'A' && c <= 'F')
			return 10 + (c - 'A');
		if (c >= 'a' && c <= 'f')
			return 10 + (c - 'a');
		return 0;
	}

	// Cached .text + stack-parsed + memchr-accelerated IDA pattern scan (5-10x faster than byte-by-byte mem::scan).
	template <typename F>
	void fastScan(std::string_view pattern, F f)
	{
		static const auto text = mem::section(".text");
		int16_t stackBytes[128];
		std::vector<int16_t> heapBytes;
		int16_t* bytes = stackBytes;
		size_t n = 0;
		for (size_t i = 0; i < pattern.size(); ++i)
		{
			if (pattern[i] == ' ')
				continue;
			int16_t val = -1;
			if (pattern[i] == '?')
			{
				if (i + 1 < pattern.size() && pattern[i + 1] == '?')
					++i;
			}
			else if (i + 1 < pattern.size())
			{
				val = int16_t((hexNibble(pattern[i]) << 4) | hexNibble(pattern[i + 1]));
				++i;
			}
			if (n < std::size(stackBytes))
				stackBytes[n++] = val;
			else
			{
				if (heapBytes.empty())
					heapBytes.assign(stackBytes, stackBytes + n);
				heapBytes.push_back(val);
				bytes = heapBytes.data();
				++n;
			}
		}
		if (n == 0 || text.size() < n)
			return;
		size_t firstIdx = 0;
		while (firstIdx < n && bytes[firstIdx] < 0)
			++firstIdx;
		if (firstIdx == n)
			return;
		const uint8_t firstByte = uint8_t(bytes[firstIdx]);
		const uint8_t* data = text.data();
		const size_t limit = text.size() - n;
		size_t pos = 0;
		while (pos <= limit)
		{
			const auto* hit = static_cast<const uint8_t*>(
				std::memchr(data + pos + firstIdx, firstByte, limit - pos + 1));
			if (!hit)
				break;
			const size_t base = size_t(hit - data) - firstIdx;
			size_t j = 0;
			while (j < n && (bytes[j] < 0 || data[base + j] == uint8_t(bytes[j])))
				++j;
			if (j == n)
				f(const_cast<uint8_t*>(data + base));
			pos = base + 1;
		}
	}

	uint8_t* fastFind(std::string_view pattern)
	{
		uint8_t* found = nullptr;
		int count = 0;
		fastScan(pattern, [&](uint8_t* p) { found = p, ++count; });
		return count == 1 ? found : nullptr;
	}

	uint8_t* fastGlobal(std::string_view pattern, size_t at)
	{
		uint8_t* found = nullptr;
		bool agree = true;
		fastScan(pattern, [&](uint8_t* p) {
			uint8_t* g = mem::rip(p + at);
			agree &= !found || found == g;
			found = g;
		});
		return agree ? found : nullptr;
	}

	struct BlockerEntry
	{
		uint8_t* target;
		SafetyHookInline* hook;
		void* detour;
	};
}

bool init()
{
	theScriptsProcess = fastFind("48 8B C4 48 89 58 08 48 89 68 10 48 89 70 18 48 89 78 20 41 56 48 81 EC 90 00 00 00 F3 0F 10 05 ? ? ? ?");
	auto* runningScriptProcess = fastFind("48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 41 56 48 83 EC 20 33 FF 48 8D 35 ? ? ? ?");
	auto* dispatch = fastFind("49 8B 84 D6 ? ? ? ? 41 8B D0 48 8B CB");
	// CRunningScript::Init: without it the fake script reads as a ped brain (external type 0, not -1) and
	// task commands treat local 0 as that ped's handle.
	if (auto* scriptInit = fastFind("8B 05 ? ? ? ? 0F 57 C0 89 41 10 45 33 C0 0F B7 05 ? ? ? ?"))
		reinterpret_cast<void (*)(void*)>(scriptInit)(fakeScript), scriptReady = true;
	if (dispatch)
		commandHandlers = reinterpret_cast<CommandHandler*>(reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr)) + *reinterpret_cast<uint32_t*>(dispatch + 4));

	// Script handle lookups (handle >> 8 = slot) all index the pools the same way.
	// Peds are 0xB10 bytes, vehicles 0xDB8.
	pedPool = reinterpret_cast<Pool**>(fastGlobal("4C 8B 05 ? ? ? ? 48 8B CA 48 C1 F9 08 49 8B 40 08 38 14 01 75 ? 48 69 D9 10 0B 00 00", 3));
	vehiclePool = reinterpret_cast<Pool**>(fastGlobal("4C 8B 05 ? ? ? ? 48 8B CA 48 C1 F9 08 49 8B 40 08 38 14 01 75 ? 48 69 D9 B8 0D 00 00", 3));
	objectPool = reinterpret_cast<Pool**>(fastGlobal("4C 8B 05 ? ? ? ? 48 8B CA 48 C1 F9 08 49 8B 40 08 38 14 01 75 ? 48 69 D9 48 02 00 00", 3));

	// CCamera: ActiveCam byte at +0x5B, Cams at +0x188.
	activeCamIndex = fastGlobal("0F B6 05 ? ? ? ? 48 69 C8 B8 01 00 00 48 8D 05", 3);
	cams = activeCamIndex ? activeCamIndex + (0x188 - 0x5B) : nullptr;

	if (void** slot = mem::nativeSlot("StartNewGameFromMenu"))
	{
		startNewGameThunk = *slot;
		// jmp qword ptr [rax + disp32] ends the thunk: the virtual's vtable offset.
		startNewGameVtblOffset = *reinterpret_cast<int32_t*>(static_cast<uint8_t*>(startNewGameThunk) + 27);
	}

	auto* placeOnRoad = fastFind(
		"48 8B C4 48 89 58 10 48 89 70 18 55 57 41 54 41 56 41 57 48 8D A8 48 FF FF FF 48 81 EC 90 01 00 00 0F 29 70 C8 0F 29 78 B8 44 0F 29 40 A8 44 0F 29 48 98");
	auto* drawAreaName = fastFind("48 8B C4 48 81 EC D8 00 00 00 4C 8B 05 ? ? ? ? 4D 85 C0 0F 84 ? ? ? ? 4C 8B 0D ? ? ? ? 8B 0D ? ? ? ?");
	if (drawAreaName)
	{
		zoneNamePtr = reinterpret_cast<void**>(drawAreaName + 17 + *reinterpret_cast<const int32_t*>(drawAreaName + 13));
		lastZoneNamePtr = reinterpret_cast<void**>(drawAreaName + 33 + *reinterpret_cast<const int32_t*>(drawAreaName + 29));
		zoneState = reinterpret_cast<int32_t*>(drawAreaName + 39 + *reinterpret_cast<const int32_t*>(drawAreaName + 35));
		zoneFadeTimer = reinterpret_cast<int32_t*>(drawAreaName + 0x81 + *reinterpret_cast<const int32_t*>(drawAreaName + 0x7D));
	}
	getColModel = reinterpret_cast<uint8_t* (*)(const uint8_t*)>(fastFind("40 53 48 83 EC 30 0F B6 41 6A"));
	auto* drawAfterFade = fastFind("48 83 EC 28 80 3D ? ? ? ? 00 75 70");
	auto* gtaHudDraw = fastFind(
		"4C 8B DC 55 41 55 49 8D AB 08 FD FF FF 48 81 EC E8 03 00 00 48 8B 05 ? ? ? ? 48 33 C4 48 89 85 78 02 00 00");
	auto* executeCanvasScope = fastFind("40 53 56 57 48 83 EC 20 48 8B 39");
	auto* endDrawingViewport = fastFind(
		"48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 30 4C 8B 51 28");
	rhiTransition = reinterpret_cast<decltype(rhiTransition)>(fastFind(
		"48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 54 41 55 41 56 41 57 48 83 EC 40 48 83 79 18 00"));
	releaseRefCountPtr = reinterpret_cast<decltype(releaseRefCountPtr)>(
		fastFind("40 53 48 83 EC 20 48 8B 19 48 85 DB 74 7D B8 FF FF FF FF"));
	auto* flushCanvas = fastFind("40 55 57 48 8D 6C 24 B8 48 81 EC 48 01 00 00");
	canvasBeginRenderThunk = flushCanvas ? mem::rip(flushCanvas + 0x197) : nullptr;
	gDynamicRhi = reinterpret_cast<void**>(fastGlobal("48 8B 0D ? ? ? ? 48 8B 01 4C 8B 46 50", 3));
	sanAndreasInterface = reinterpret_cast<uint8_t**>(fastGlobal("48 8B 05 ? ? ? ? 45 33 F6 48 8B 88 70 01 00 00", 3));
	fmemoryRealloc = reinterpret_cast<decltype(fmemoryRealloc)>(fastFind(
		"48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B F1 49 8B D8 48 8B 0D ? ? ? ? 48 8B FA 48 85 C9 75 0C E8 ? ? ? ? 48 8B 0D ? ? ? ? 48 8B 01 44 8B CB"));
	if (auto* addAtomicFn = fastFind("48 89 5C 24 08 57 48 83 EC 20 48 63 15 ? ? ? ? 48 8D 05 ? ? ? ?"))
		modelInfoPtrs = reinterpret_cast<uint8_t**>(mem::rip(addAtomicFn + 0x3A));
	if (auto* loadPedFn = fastFind(
			"48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 55 41 56 41 57 48 8D AC 24 40 FF FF FF 48 81 EC C0 01 00 00 48 8B 05 ? ? ? ? 48 33 C4 48 89 85 B8 00 00 00"))
	{
		pedStoreArray = mem::rip(loadPedFn + 0xCE);
		pedColModel = mem::rip(loadPedFn + 0x13E);
	}
	getUppercaseKey = reinterpret_cast<decltype(getUppercaseKey)>(
		fastFind("48 89 5C 24 20 55 56 57 48 8B EC 48 83 EC 40 0F B6 01"));
	getScreenW = reinterpret_cast<int (*)()>(fastFind("40 53 48 83 EC 30 48 8B 05 ? ? ? ? 0F 29 74 24 20"));
	getScreenH = reinterpret_cast<int (*)()>(fastFind("40 53 48 83 EC 20 48 8B 05 ? ? ? ? 48 8B 98 80 07 00 00 48 8B 8B E0 00 00 00"));
	fontRenderBuffer = reinterpret_cast<void (*)()>(
		fastFind("4C 8B DC 55 49 8D AB 68 FE FF FF 48 81 EC 90 02 00 00 48 8B 05 ? ? ? ? 48 33 C4 48 89 85 10 01 00 00"));
	fontPrintString = reinterpret_cast<void (*)(float, float, const wchar_t*)>(fastFind("40 53 48 83 EC 70 41 0F B7 00"));
	auto* setColorFn = fastFind(
		"F3 0F 10 0D ? ? ? ? 8B C1 C1 E8 08 88 05 ? ? ? ? 8B C1 C1 E8 10 88 0D ? ? ? ? C1 E9 18 0F 2F 0D ? ? ? ? 88 05 ? ? ? ? 88 0D ? ? ? ? 73 1D");
	fontSetColor = reinterpret_cast<void (*)(uint32_t)>(setColorFn);
	fontSetDropColor = reinterpret_cast<void (*)(uint32_t)>(fastFind(
		"F3 0F 10 0D ? ? ? ? 8B C1 C1 E8 08 88 05 ? ? ? ? 8B C1 C1 E8 10 88 0D ? ? ? ? C1 E9 18 0F 2F 0D ? ? ? ? 88 05 ? ? ? ? 88 0D ? ? ? ? 73 24"));
	fontSetStyle = reinterpret_cast<void (*)(uint8_t)>(fastFind("40 53 48 83 EC 20 0F B6 D9 45 33 C0"));
	fontSetOrient = reinterpret_cast<void (*)(uint8_t)>(fastFind("40 53 48 83 EC 20 0F B6 D9 84 C9"));
	fontBase = setColorFn ? mem::rip(setColorFn + 0x1A) : nullptr;
	auto* getWidthTail = fastFind("C7 44 24 20 02 00 00 00 E8 ? ? ? ? F3 0F 2C 44 24 48 66 0F 6E F0 0F 5B F6");
	fontGetStringWidth = getWidthTail ? reinterpret_cast<float (*)(const wchar_t*, bool, bool)>(getWidthTail - 0x1C5) : nullptr;
	auto* setVertsFn = fastFind("48 89 5C 24 08 F3 0F 10 01");
	spriteSetVertices = reinterpret_cast<decltype(spriteSetVertices)>(setVertsFn);
	spriteVerts = setVertsFn ? mem::rip(setVertsFn + 0x1B) : nullptr;
	spriteRender2d = reinterpret_cast<decltype(spriteRender2d)>(
		fastFind("48 89 5C 24 08 55 48 8D 6C 24 A9 48 81 EC 90 00 00 00 48 8B 05 ? ? ? ? 48 33 C4 48 89 45 47"));
	spriteRaster = fontPrintString ? reinterpret_cast<void**>(mem::rip(reinterpret_cast<uint8_t*>(fontPrintString) + 0x10D, 4)) : nullptr;
	uiManagerPtr = reinterpret_cast<void**>(fastGlobal(
		"48 8B 0D ? ? ? ? 48 8D 15 ? ? ? ? 48 8B 89 68 01 00 00 E8 ? ? ? ? 48 85 C0 74 ? 48 8B 0D ? ? ? ? 4C 8D 05 ? ? ? ? 48 8B D0 4C 8B 09 41 FF 91 E8 02 00 00",
		3));
	uiTexMapOffset = uiManagerPtr ? 0x168 : 0;
	uiCreateRwTexVtblOffset = uiManagerPtr ? 0x2E8 : 0;
	findUiTexture = reinterpret_cast<decltype(findUiTexture)>(fastFind(
		"48 89 5C 24 18 55 56 57 41 56 41 57 48 8D AC 24 70 FF FF FF 48 81 EC 90 01 00 00 48 8B 05 ? ? ? ? 48 33 C4 48 89 85 80 00 00 00 45 33 FF"));
	auto* updatePlayerInfo = fastFind("48 89 5C 24 10 48 89 6C 24 18 57 41 56 41 57 48 81 EC 90 00 00 00 45 8B F1");
	if (updatePlayerInfo)
	{
		isWidgetValid = reinterpret_cast<decltype(isWidgetValid)>(mem::rip(updatePlayerInfo + 0x3B));
		resolveWidget = reinterpret_cast<decltype(resolveWidget)>(mem::rip(updatePlayerInfo + 0x92));
		uint8_t* ftextFromStr = mem::rip(updatePlayerInfo + 0x15F);
		emptyFText = reinterpret_cast<decltype(emptyFText)>(ftextFromStr ? mem::rip(ftextFromStr + 0x28) : nullptr);
		setContentText = reinterpret_cast<decltype(setContentText)>(mem::rip(updatePlayerInfo + 0x16F));
	}

	auto* camProcessVis = fastFind("4C 8B DC 55 56 49 8D AB 78 FE FF FF 48 81 EC 78 02 00 00");
	auto* camFollowPed = fastFind(
		"F3 0F 11 5C 24 20 F3 0F 11 54 24 18 4C 8B DC 49 89 53 10 55 53 57 48 8D 6C 24 80 48 81 EC 80 01 00 00");
	if (camFollowPed)
		cpad0 = mem::rip(camFollowPed + 0x4E);
	auto* splashShow = fastFind("48 8B C4 55 48 8D 68 A1 48 81 EC A0 00 00 00 48 83 3D ? ? ? ? 00");
	auto* movieSetup = fastFind("48 8B C4 48 89 48 08 55 41 55 48 8D 68 A1 48 81 EC B8 00 00 00 48 83 B9 A0 00 00 00 00");
	auto* startIntroMovie = fastFind("40 53 48 83 EC 40 48 83 B9 98 07 00 00 00");
	auto* showingLegal = fastFind("40 56 48 83 EC 40 48 8B 05 ? ? ? ?");
	auto* startLoadTransition = fastFind("48 89 5C 24 18 48 89 74 24 20 55 57 41 54 41 55 41 57 48 8B EC 48 83 EC 50 45 33 E4");
	auto* bridgeTick = fastFind("4C 8B DC 55 57 41 54 48 8D 6C 24 80");
	auto* winInit = fastFind("48 8B C4 48 89 58 10 55 56 57 41 54 41 55 41 56 41 57 48 81 EC D0 00 00 00");
	auto* winShow = fastFind("0F B6 81 A4 00 00 00 A8 01 75 73");
	auto* runStartupGpuBenchmark = fastFind(
		"48 89 5C 24 08 57 48 81 EC 80 00 00 00 "
		"65 48 8B 04 25 58 00 00 00 48 8B D9 B9 ? ? ? ? 0F B6 FA "
		"4C 8B 00 42 8B 04 01 39 05 ? ? ? ? 0F 8F ? ? ? ? "
		"80 3D ? ? ? ? 00 75 4E "
		"F3 0F 10 15 ? ? ? ? 48 8D 4C 24 30 0F 28 DA BA 0A 00 00 00 E8");
	auto* computeDamageResponse = fastFind("48 8B C4 48 89 58 18 48 89 70 20 55 57 41 56 48 8D 68 A1 48 81 EC A0 00 00 00 41 80 78 0A 00");
	auto* doBulletImpact = fastFind("4C 89 4C 24 20 55 53 57 41 54 41 55");
	weaponProcessLineOfSight = reinterpret_cast<decltype(weaponProcessLineOfSight)>(
		fastFind("48 8B C4 48 89 58 08 48 89 70 10 48 89 78 18 4C 89 60 20 55 41 56 41 57 48 8D 68 E1"));
	addGunflashAndSmoke = reinterpret_cast<decltype(addGunflashAndSmoke)>(fastFind("48 8B C4 48 89 48 08 55 53 41 56 48 8D 68 C8"));
	addMuzzleFlash = reinterpret_cast<decltype(addMuzzleFlash)>(
		fastFind("48 85 D2 0F 84 ? ? ? ? 48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18"));
	weaponAudioFire = reinterpret_cast<decltype(weaponAudioFire)>(fastFind("80 B9 E0 00 00 00 00 44 8B CA"));
	if (auto* pIgnoreSite = fastFind("48 89 0D ? ? ? ? C6 05 ? ? ? ? 01 4C 8D 4D 80"))
	{
		pIgnoreEntity = reinterpret_cast<uint8_t**>(mem::rip(pIgnoreSite + 3));
		bIncludeCarTyres = mem::rip(pIgnoreSite + 9, 1);
	}
	gameEnginePtr = reinterpret_cast<uint8_t**>(fastGlobal("4C 8B DC 53 55 57 48 83 EC 60 48 8B 05 ? ? ? ? 0F B6 DA", 13));
	findTaskByType = reinterpret_cast<decltype(findTaskByType)>(
		fastFind("48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 79 20 33 DB"));
	scannerReport = reinterpret_cast<decltype(scannerReport)>(
		fastFind("4C 8B DC 55 53 56 57 41 56 48 8B EC 48 83 EC 60 48 8B 05 ? ? ? ? 48 33 C4 48 89 45 F0 66 0F 6F 05 ? ? ? ? 40 32 FF 49 63 D8"));
	scannerPlayerSite = fastFind("48 8B 05 ? ? ? ? 48 05 ? ? ? ? 49 3B C6 48 8B 05 ? ? ? ? 48 0F 44 1D ? ? ? ? 48 05 ? ? ? ? 49 3B C6 48 0F 44 1D ? ? ? ? "
								  "48 85 DB 0F 84 ? ? ? ? F7 83 ? ? ? ? 00 01 00 00 0F 84 ? ? ? ? 48 8B 9B ? ? ? ? 48 85 DB 0F 84 ? ? ? ? 48 0F BE 8B ? ? ? ? 80 F9 2D");
	if (scannerPlayerSite)
		playerInfo0 = reinterpret_cast<uint8_t**>(mem::rip(scannerPlayerSite + 27));
	if (auto* audioSite = fastFind("48 2D 90 01 00 00 48 8D 0C 80 41 0F 10 84 CF")) // tVehicleAudioSettings[model - 400], image-relative
		vehAudioSettings = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr)) + *reinterpret_cast<const int32_t*>(audioSite + 15);
	if (auto* stuntSite = fastFind("48 89 1D ? ? ? ? C6 05 ? ? ? ? 01 89 2D ? ? ? ?"))
		stuntBonusActive = mem::rip(stuntSite + 9, 1);
	auto* vehCollision = fastFind("48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 55 48 8D 6C 24 C1 48 81 EC");
	auto* pedCollision = fastFind("48 8B C4 48 89 58 18 55 57 41 57 48 8D 68 B9 48 81 EC");
	auto* wantedUpdate = fastFind("40 53 48 83 EC 30 80 3D ? ? ? ? 00 48 8B D9 0F 85 ? ? ? ?");
	auto* wantedUpdateLevel = fastFind("48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 8B 01 48 8B D9 8B 71 2C");
	auto* wantedRegisterCrime = fastFind("48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 0F B6 74 24 60");
	auto* wantedRegisterCrimeImm = fastFind("48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 80 3D ? ? ? ? 00 49 8B F0");
	auto* forbiddenTerritories = fastFind("40 55 48 83 EC 50 0F B6 E9");
	auto* samSiteBehaviour = fastFind(
		"4C 8B DC 56 57 41 56 48 81 EC 90 00 00 00 41 0F 29 73 D8 45 0F 29 43 B8 48 8B 05 ? ? ? ? 48 33 C4 48 89 44 24 50 45 33 F6 48 8B F1 F7 81 BC 01 00 00 00 04 00 00");
	auto* planeGenRemoval = fastFind(
		"4C 8B DC 55 49 8D 6B B8 48 81 EC 40 01 00 00 48 8B 05 ? ? ? ? 48 33 C4 48 89 45 A0 8B 05 ? ? ? ? 83 E0 1F 3C 1E");
	auto* heliUpdate = fastFind(
		"48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 54 41 56 41 57 48 83 EC 40 44 0F B6 15 ? ? ? ? 4C 8D 25 ? ? ? ? 45 33 F6 49 63 C2 48 69 C8 C0 01 00 00");
	auto* getColModel = fastFind(
		"48 83 EC 28 48 63 C1 48 8D 0D ? ? ? ? 48 8B 0C C1 48 85 C9 75 28 65 48 8B 04 25 58 00 00 00 BA 68 02 00 00 48 8B 08 8B 04 0A 39 05 ? ? ? ? 7F 17 48 8D 05 ? ? ? ? 48 83 C4 28 C3");
	if (getColModel)
		fallbackColModel = mem::rip(getColModel + 0x36);
	auto* setColModel = fastFind(
		"48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B DA 48 8D 3D ? ? ? ? BE 7F FF 00 00 BD 80 00 00 00");
	auto* awardAchievement = fastFind("40 53 48 83 EC 20 48 63 D9 48 8B 0D ? ? ? ?");
	auto* processAchievements = fastFind("40 55 48 8D AC 24 60 F7 FF FF");
	auto* unlockScAchievement = fastFind("40 53 48 81 EC 70 08 00 00");
	auto* syncAchievements = fastFind("48 89 4C 24 08 57 48 83 EC 40 33 FF");
	auto* statUpdatePopup = fastFind("4C 8B DC 49 89 6B 18 56 48 83 EC 70 48 8B 35 ? ? ? ? 0F B7 EA 0F 29 74 24 60 0F 28 F3");
	auto* setHelpMessage = fastFind(
		"48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 55 41 56 41 57 48 8D AC 24 50 FF FF FF 48 81 EC B0 01 00 00 48 8B 05 ? ? ? ? 48 33 C4 48 89 85 A0 00 00 00 48 63 59 08");
	auto* helpBoxAdd = fastFind(
		"48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 81 EC 50 01 00 00 45 0F B7 F1 41 0F B6 E8 48 8B F2 48 8B F9 66 45 85 C9 75 0D E8 ? ? ? ?");
	helpBoxClearMessages = reinterpret_cast<decltype(helpBoxClearMessages)>(fastFind(
		"48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 0F B6 EA 48 8D B9 98 02 00 00 48 8B D9 BE 09 00 00 00"));
	auto* helpBoxUpdate = fastFind(
		"48 89 5C 24 10 48 89 6C 24 18 56 57 41 54 41 56 41 57 48 83 EC 50 48 8B F9 0F 29 74 24 40 8B 89 7C 01 00 00 BE 98 02 00 00 83 F9 03");
	auto* generateRandomCars = fastFind(
		"48 8B C4 55 53 41 54 41 56 48 8D A8 98 FE FF FF 48 81 EC 48 02 00 00 0F 29 70 C8 0F 29 78 B8 44 0F 29 A0 68 FF FF FF");
	auto* generateEmergencyServicesCar = fastFind(
		"48 8B C4 48 81 EC 88 00 00 00 80 3D ? ? ? ? 00 0F 84 ? ? ? ? 83 3D ? ? ? ? 00 0F 85 ? ? ? ? 83 3D ? ? ? ? 02");
	auto* carGeneratorDoInternalProcessing = fastFind(
		"40 55 57 41 54 48 8D 6C 24 C0 48 81 EC 40 01 00 00");
	auto* carGeneratorCheckRange = fastFind(
		"40 56 41 55 41 57 48 81 EC D0 00 00 00 0F 29 B4 24 B0 00 00 00");
	auto* trainsUpdate = fastFind(
		"48 8B C4 55 53 56 57 41 54 41 57 48 8D 68 A1 48 81 EC D8 00 00 00");
	auto* roadBlocksGenerate = fastFind(
		"48 8B C4 48 89 58 08 48 89 70 10 48 89 78 18 55 41 54 41 55 41 56 41 57 48 8D A8 68 FE FF FF 48 81 EC 70 02 00 00");
	auto* garagesUpdate = fastFind(
		"48 83 EC 68 48 83 3D ? ? ? ? 00 74 0E 48 83 3D ? ? ? ? 00 0F 85 ? ? ? ? 48 89 5C 24 70 0F 57 C0");
	auto* stuntJumpUpdate = fastFind(
		"48 8B C4 41 56 48 81 EC A0 01 00 00 4C 8B 35 ? ? ? ? 4D 85 F6 0F 84 ? ? ? ? 0F B6 0D ? ? ? ? 48 89 58 08");
	auto* streamVehiclesAndPeds = fastFind(
		"4C 8B DC 48 81 EC 08 01 00 00 48 8B 05 ? ? ? ? 48 33 C4 48 89 84 24 D0 00 00 00 48 8B 05 ? ? ? ? 48 85 C0 0F 84");
	auto* streamOneNewCar = fastFind(
		"40 53 48 83 EC 20 48 83 3D ? ? ? ? 00 BB FF FF FF FF 0F 84 ? ? ? ? 80 3D ? ? ? ? 00 74 08 8D 43 05");
	auto* addToPopulation = fastFind(
		"48 8B C4 48 89 58 10 48 89 78 18 55 41 54 41 55 41 56 41 57 48 8D A8 E8 FD FF FF 48 81 EC F0 02 00 00 0F 29 78 B8 44 0F 29 48 98");
	auto* populationUpdate = fastFind("40 53 48 83 EC 70 0F BF 0D ? ? ? ?");
	manageAllPopulation = reinterpret_cast<decltype(manageAllPopulation)>(
		fastFind("48 8B C4 53 56 57 41 57 48 81 EC 88 00 00 00 0F B6 0D ? ? ? ? 4C 8B 3D"));
	if (!manageAllPopulation && populationUpdate && populationUpdate[0x35] == 0xE8)
		manageAllPopulation = reinterpret_cast<decltype(manageAllPopulation)>(mem::rip(populationUpdate + 0x36));
	auto* managePed = fastFind("48 89 5C 24 08 57 48 83 EC 20 83 B9 E0 07 00 00 01 48 8B FA 48 8B D9 0F 86");
	auto* addPedsAtAttractor = fastFind("40 55 53 48 8D AC 24 78 EF FF FF");
	auto* entryExitAmbientPeds = fastFind("40 57 48 83 EC 30 83 3D ? ? ? ? 00 48 8B FA");
	auto* gangWarsUpdate = fastFind("40 57 48 83 EC 70 8B 05 ? ? ? ?");
	auto* roadBlockCops = fastFind(
		"48 89 5C 24 20 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 50 FF FF FF 48 81 EC B0 01 00 00 44 0F 29 84 24 80 01 00 00");
	auto* interiorPeds0 = fastFind("40 53 55 56 57 41 56 41 57 48 83 EC 38 4C 8B F9");
	auto* interiorPeds1 = fastFind("40 53 56 41 55 41 57 48 81 EC A8 00 00 00");
	auto* interiorPeds2 = fastFind("48 89 5C 24 10 48 89 6C 24 18 56 57 41 56 48 83 EC 40 80 79 68 00");
	if (auto* fn = fastFind("0F B7 43 46 66 C1 E8 0E A8 01 74 22 48 8B 43 28 48 63 48 14 81 F9 B3 00 00 00"))
		animBlocksBase = mem::rip(fn + 0x22) - 0x12;
	if (auto* fn = fastFind("40 5A 16 00 48 63 4B 14 48 8D 14 89 48 8D 0D ? ? ? ? 4C 8D 04 D1 8B 53 18 8B CE 85 D2 7E 13"))
		animHierarchiesBase = mem::rip(fn + 0x0F);
	blendAnimation = reinterpret_cast<decltype(blendAnimation)>(
		fastFind("48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 54 41 55 41 56 41 57 48 83 EC 40 4C 8B B9 00 03 00 00 41"));
	findActiveTaskByType = reinterpret_cast<decltype(findActiveTaskByType)>(
		fastFind("48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 33 DB 44 8B F2 8B C3 48 8B F1 90 48 8B 3C C1"));

	if (uint8_t* fn = fastFind("33 C9 48 8D 05 ? ? ? ? 48 8D 15 ? ? ? ? F6 40 FF 02 74 05 F6 00 40"))
		radarTraceBase = mem::rip(fn + 5) - 0x2A;
	if (uint8_t* fn = fastFind("48 89 5C 24 08 57 48 83 EC 20 48 63 FA 48 8B D9 83 FF FF"))
	{
		pedSetCurrentWeapon = reinterpret_cast<decltype(pedSetCurrentWeapon)>(fn);
		pedWeaponSlotOffset = *reinterpret_cast<const int32_t*>(fn + 0x1D);
		pedWeaponsOffset = *reinterpret_cast<const int32_t*>(fn + 0x8B);
	}
	if (uint8_t* fn = fastFind("48 83 EC 28 33 C0 C6 05 ? ? ? ? 00 89 05"))
	{
		gameTimeMs = reinterpret_cast<uint32_t*>(mem::rip(fn + 0x2D));
		prevGameTimeMs = reinterpret_cast<uint32_t*>(mem::rip(fn + 0x33));
	}

	if (auto* createPlayer = fastFind("48 89 AC 24 80 00 00 00 BA 04 00 00 00"))
	{
		pedOpNew = reinterpret_cast<decltype(pedOpNew)>(mem::rip(createPlayer + 0x5F));
		entityPreAdd = reinterpret_cast<decltype(entityPreAdd)>(mem::rip(createPlayer + 0x11B));
		pedSetCreatedBy = reinterpret_cast<decltype(pedSetCreatedBy)>(mem::rip(createPlayer + 0x161));
	}
	if (auto* ctor = fastFind("48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 48 63 DA"))
	{
		playerPedCtor = reinterpret_cast<decltype(playerPedCtor)>(ctor);
		pedGroupsBase = mem::rip(ctor + 0x14C);
		pedGroupsActive = mem::rip(ctor + 0x152);
	}
	if (auto* setInit = fastFind("48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 F3 0F 10 0D ? ? ? ?"))
	{
		timeScalePtr = reinterpret_cast<float*>(mem::rip(setInit + 0x28));
		drunkEffectPtr = reinterpret_cast<float*>(mem::rip(setInit + 0x44));
	}
	auto* playerPedProcessControl = fastFind("48 8B C4 48 89 58 20 55 56 57 41 54 41 55 48 8D 68 A1");
	auto* playerBoneAdjust = fastFind("48 8B C4 53 57 41 56 48 81 EC A0 00 00 00 48 8B 1A 48 8B F9 4C 63 72 08 49 C1 E6 05");
	if (playerPedProcessControl)
	{
		playerInFocus = mem::rip(playerPedProcessControl + 0x2DE);
		pads0 = mem::rip(playerPedProcessControl + 0x654);
		pads1 = mem::rip(playerPedProcessControl + 0x660);
		oobTimer = reinterpret_cast<int32_t*>(mem::rip(playerPedProcessControl + 0x5C4));
	}
	processLogicAdd = reinterpret_cast<decltype(processLogicAdd)>(fastFind("40 53 48 83 EC 20 48 83 B9 F0 00 00 00 00"));
	requestSpecialModel = reinterpret_cast<decltype(requestSpecialModel)>(
		fastFind("44 89 44 24 18 56 41 54 41 55 41 56 41 57 48 83 EC 20 4C 63 F1"));
	auto* ueSetPlayerPos = fastFind("48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 30 49 8B F8 48 8B F2");
	camOrientation = activeCamIndex ? reinterpret_cast<float*>(activeCamIndex + (0x160 - 0x5B)) : nullptr;
	uint8_t* padGetWalkLR = nullptr;
	uint8_t* padGetWalkUD = nullptr;
	if (auto* playerMoveTask = fastFind("4C 8B DC 53 55 56 57 41 55 41 56 41 57 48 81 EC 10 01 00 00"))
	{
		padGetWalkLR = mem::rip(playerMoveTask + 0xA5);
		padGetWalkUD = mem::rip(playerMoveTask + 0xC0);
	}
	auto* padGetSprint = fastFind("48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 54 41 56 41 57 48 83 EC 20 0F B6 05 ? ? ? ?");
	// CPad getters (verified 1/1): DuckJustDown (+0x15E), JumpJustDown (+0x162), GetJump (+0x162), GetEnterExit (+0x15D).
	auto* padDuckJustDown = fastFind("48 83 EC 28 66 83 79 30 00 0F 85 ? ? ? ? 80 B9 5E 01 00 00 00");
	auto* padJumpJustDown = fastFind("40 53 48 83 EC 20 66 83 79 30 00 0F 85 ? ? ? ? 80 B9 62 01 00 00 00");
	auto* padGetJump = fastFind("48 83 EC 28 66 83 79 30 00 0F 85 ? ? ? ? 80 B9 62 01 00 00 00");
	auto* padGetWeapon = fastFind("48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 66 83 79 30 00 41 8B F0");
	auto* padGetMeleeAttack = fastFind("48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 66 83 79 30 00 41 0F B6 D8");
	auto* padGetTarget = fastFind("48 89 74 24 18 41 56 48 83 EC 20 66 83 79 30 00");
	auto* padGetEnterExit = fastFind("48 89 5C 24 08 57 48 83 EC 40 66 83 79 30 00 45 0F B6 D1 0F 85 ? ? ? ? 80 B9 5D 01 00 00 00");
	auto* padAimRoll = fastFind("40 53 48 83 EC 20 66 83 79 30 00 0F 85 ? ? ? ? 48 63 15 ? ? ? ?");
	auto* padMeleeAttack = fastFind("48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 41 56 48 83 EC 30 66 83 79 30 00");
	auto* hidGetBool = fastFind("48 8B 05 ? ? ? ? 44 8B C9");
	auto* hidGetJustDown = fastFind(
		"48 8B 05 ? ? ? ? 8B D1 48 85 C0 74 09 83 B8 50 03 00 00 14 7C 1E 48 63 05 ? ? ? ? 48 8D 0D ? ? ? ? 48 8B 0C C1 48 85 C9 74 07 48 8B 01 48 FF 60 28");
	auto* hidGetPressed = fastFind(
		"48 8B 05 ? ? ? ? 8B D1 48 85 C0 74 09 83 B8 50 03 00 00 14 7C 1E 48 63 05 ? ? ? ? 48 8D 0D ? ? ? ? 48 8B 0C C1 48 85 C9 74 07 48 8B 01 48 FF 60 18");
	// Vehicle CPad getters & vehicle ProcessControl (verified 1/1 in SanAndreas.exe).
	auto* padGetSteeringLR = fastFind("40 57 48 83 EC 20 66 83 79 30 00 0F 85 ? ? ? ? 80 B9 4C 01 00 00 00 0F 85 ? ? ? ? F3 0F 10 81 74 01");
	auto* padGetSteeringUD = fastFind("48 89 5C 24 10 57 48 83 EC 20 33 DB 48 8B F9 66 39 59 30 0F 85 ? ? ? ? 48 89 5C 24 30 E8 ? ? ? ? 85");
	auto* padGetAccelerate = fastFind("48 89 5C 24 18 55 56 57 48 83 EC 20 33 F6 48 8B D9 66 39 71 30 0F 85 ? ? ? ? 39 35 ? ? ? ? 0F 85 0B");
	auto* padGetBrake = fastFind("48 89 5C 24 18 55 56 57 48 83 EC 20 33 F6 48 8B D9 66 39 71 30 0F 85 ? ? ? ? 39 35 ? ? ? ? 0F 85 9C");
	auto* padGetHandBrake = fastFind(
		"48 89 5C 24 10 48 89 6C 24 18 48 89 7C 24 20 41 56 48 83 EC 50 0F B6 05 ? ? ? ? 4C 8D 35 ? ? ? ? 48 69 C0 C0 01 00 00");
	auto* padGetHorn = fastFind("48 89 5C 24 08 57 48 83 EC 20 33 DB 66 39 59 30 75 5F 48 8B 0D ? ? ? ? 48 85 C9 74 53 66 39 1D");
	auto* padGetCarGunFired = fastFind("48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 54 41 55 41 56 41 57 48 83 EC 20 0F B6 05 ? ? ? ? 0F");
	// True CEntity::ProcessControl (vtable slot 10, +0x50, 1-arg `void(CVehicle*)`; verified 1/1 in SanAndreas.exe).
	auto* automobileProcessControl = fastFind(
		"48 8B C4 55 53 56 57 41 55 48 8D A8 D8 F6 FF FF 48 81 EC 00 0A 00 00 44 0F 29 40 A8");
	auto* bikeProcessControl = fastFind(
		"40 55 56 57 41 54 41 55 48 8D AC 24 00 FE FF FF 48 81 EC 00 03 00 00 44 0F 29 AC 24 80 02 00 00");
	auto* boatProcessControl = fastFind(
		"48 8B C4 55 53 56 41 54 41 56 48 8D 68 A8 48 81 EC 30 01 00 00 0F 29 78 B8 48 8B D9");
	// CAEVehicleAudioEntity::Service & TurnOffRadioForVehicle (verified 1/1 in SanAndreas.exe).
	auto* vehicleAudioService = fastFind(
		"40 53 48 83 EC 30 80 B9 F0 00 00 00 00 48 8B D9 0F 84 29 02 00 00 80 B9 F1 00 00 00 00");
	auto* turnOffRadioForVehicle = fastFind(
		"40 53 48 83 EC 20 48 8B 41 08 48 8B D9 F6 80 76 06 00 00 10 74 1F");
	fireExtinguish = reinterpret_cast<decltype(fireExtinguish)>(fastFind(
		"40 56 48 83 EC 20 0F B6 01 48 8B F1 A8 01 0F 84 ? ? ? ? 24 F6 48 89 6C 24 38 0C 10 33 ED 89 69 20 88 01"));
	auto* gameLogicUpdate = fastFind(
		"40 55 48 8D AC 24 50 FF FF FF 48 81 EC B0 01 00 00 48 8B 05 ? ? ? ? 48 33 C4 48 89 45 70 8B 05 ? ? ? ? 85 C0 7E");
	auto* vehInflictDamage = fastFind(
		"F3 0F 11 5C 24 20 55 53 57 41 57 48 8D 6C 24 C9 48 81 EC B8 00 00 00 4D 63 F8 4C 8D 4D 9F 45 8B C7 C6 45 9F 00 48 8B FA 48 8B D9 E8 ? ? ? ? 84 C0 0F 84");
	auto* deadPedWeaponPickups = fastFind(
		"48 8B C4 57 48 81 EC C0 00 00 00 F7 81 34 06 00 00 00 01 00 00 48 8B F9 0F 85 ? ? ? ? F7 81 3C 06 00 00 00 02 00 00");
	auto* createSomeMoney = fastFind(
		"4C 8B DC 49 89 5B 20 56 48 81 EC B0 00 00 00 44 8B CA 48 8B D9 B9 07 00 00 00 B8 67 66 66 66 F7 EA");
	auto* cheatAddToString = fastFind(
		"40 53 41 55 41 57 48 83 EC 30 0F B6 05 ? ? ? ? 4C 8D 2D ? ? ? ? 48 69 C0 C0 01 00 00 44 0F B6 FA 0F BE D9");
	auto* cheatApply = fastFind(
		"48 8B C4 55 53 41 54 41 57 48 8D 6C 24 98 48 81 EC 68 01 00 00 48 89 70 10 33 F6 48 89 78 18 4C 89 68 20");
	cheatResetCheats = reinterpret_cast<decltype(cheatResetCheats)>(fastFind(
		"40 53 48 83 EC 20 33 DB 48 8D 0D ? ? ? ? 8B C3 48 83 F8 75 73 6A 88 1C 08 48 FF C0 48 83 F8 75 7C F2"));
	auto* startNewGameMenu = fastFind(
		"40 55 53 41 57 48 8B EC 48 83 EC 60 48 8B 01 33 D2 48 8B D9 C6 05 ? ? ? ? 00 FF 90 78 07 00 00");
	auto* loadDataInSlot = fastFind(
		"48 83 EC 28 48 8B 01 44 8B C2 33 D2 FF 90 80 05 00 00 32 C0 48 83 C4 28 C3");
	auto* saveDataInSlot = fastFind(
		"48 8B 01 44 8B C2 33 D2 48 FF A0 78 05 00 00");
	auto* restorePlayerStuff = fastFind(
		"48 89 5C 24 10 48 89 74 24 18 55 57 41 56 48 8B EC 48 83 EC 60 48 8B 15 ? ? ? ? 4C 8D 35 ? ? ? ? 33 F6 0F 29 74 24 50 0F 29 7C 24 40 0F B6 F9");
	if (restorePlayerStuff && restorePlayerStuff[0xA0] == 0x40 && restorePlayerStuff[0xA1] == 0x38 && restorePlayerStuff[0xA2] == 0x35)
		getOutOfHospitalFree = mem::rip(restorePlayerStuff + 0xA3);
	auto* trainDerailCheck = fastFind(
		"F3 0F 10 B7 AC 08 00 00 F3 44 0F 10 0D ? ? ? ? 0F 2F F7 73 04 41 0F 57 F4 41 0F 2F F1 0F 86");
	auto* pedMeshVariation = fastFind(
		"66 89 97 86 02 00 00 80 7E 44 00 74 14 48 8D 4E 48 41 B8 FF FF FF FF 48 8B D7 E8 ? ? ? ? EB 37");
	auto* debugCycleVariation = fastFind(
		"48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48 8B F9 48 C7 44 24 20 00 00 00 00 48 C7 44 24 28 00 00 00 00 E8 ? ? ? ? 48 8B D8");
	if (debugCycleVariation)
	{
		staticMeshCompStaticClassFn = reinterpret_cast<decltype(staticMeshCompStaticClassFn)>(mem::rip(debugCycleVariation + 0x25));
		if (debugCycleVariation[0x78] == 0xE8)
			actorGetComponentsByClassFn = reinterpret_cast<decltype(actorGetComponentsByClassFn)>(mem::rip(debugCycleVariation + 0x79));
		constexpr uint8_t freeCheck[11] = {0x48, 0x8B, 0x4C, 0x24, 0x20, 0x48, 0x85, 0xC9, 0x74, 0x05, 0xE8};
		if (std::memcmp(debugCycleVariation + 0x1E4, freeCheck, sizeof(freeCheck)) == 0)
			ueMemoryFreeFn = reinterpret_cast<decltype(ueMemoryFreeFn)>(mem::rip(debugCycleVariation + 0x1EF));
	}
	auto* getWeaponSkill = fastFind(
		"48 83 EC 28 4C 63 C2 41 8D 40 EA 83 F8 0A 0F 87 ? ? ? ? 8B 81 E0 07 00 00 83 F8 01 0F 87 ? ? ? ? 41 8B C8 E8 ? ? ? ? 44 8B D0 4C 8D 0D ? ? ? ? 66 83 F8 52 73 10 41 0F B7 CA F3 41 0F 10 8C 89");
	if (getWeaponSkill)
	{
		// +0x2E: `4C 8D 0D <disp32>` (`lea r9, __ImageBase`), +0x45: disp32 RVA of CStats::StatTypesFloat.
		uint8_t* imgBase = mem::rip(getWeaponSkill + 0x31);
		const uint32_t rva = *reinterpret_cast<const uint32_t*>(getWeaponSkill + 0x45);
		statTypesFloat = reinterpret_cast<float*>(imgBase + rva);
	}

	log("game: parity vehDmg=%p deadPedWep=%p deadPedMoney=%p cheatAdd=%p cheatApply=%p cheatReset=%p menuNew=%p menuLoad=%p menuSave=%p restoreStuff=%p hospFree=%p padJump=%p/%p padDuck=%p padEnter=%p trainDerail=%p pedVariation=%p getWeaponSkill=%p statTypesFloat=%p cpad0=%p gameTimeMs=%p manageAllPopulation=%p managePed=%p helpMsg=%p/%p/%p/%p",
		vehInflictDamage, deadPedWeaponPickups, createSomeMoney, cheatAddToString, cheatApply, reinterpret_cast<void*>(cheatResetCheats),
		startNewGameMenu, loadDataInSlot, saveDataInSlot, restorePlayerStuff, getOutOfHospitalFree,
		padJumpJustDown, padGetJump, padDuckJustDown, padGetEnterExit,
		trainDerailCheck, pedMeshVariation ? pedMeshVariation + 7 : nullptr,
		getWeaponSkill, statTypesFloat, cpad0, gameTimeMs, manageAllPopulation, managePed,
		setHelpMessage, helpBoxAdd, reinterpret_cast<void*>(helpBoxClearMessages), helpBoxUpdate);

	log("CTheScripts::Process %p, command handlers %p, StartNewGameFromMenu %p (vtbl +%X), pools %p %p %p, cams %p, placeOnRoad %p, drawAreaName %p, camVis %p, playerInfo %p, CFont %p, rect %p/%p, uiMgr %p/%p, gameEngine %p, dmg %p, bullet %p/%p, crime %p/%p/%p, wanted %p/%p/%p/%p/%p, air %p/%p/%p, colModel %p/%p/%p, achievements %p/%p/%p/%p, sp %p/%p/%p/%p/%p/%p/%p/%p/%p/%p/%p/%p, spParity %p/%p/%p/%p/%p/%p/%p/%p, animBlocks %p, radarTrace %p, remotePed %p/%p/%p/%p/%p pad %p/%p/%p/%p/%p/%p/%p/%p, boot %p/%p/%p/%p/%p/%p/%p/%p/%p",
		theScriptsProcess, commandHandlers, startNewGameThunk, startNewGameVtblOffset, pedPool, vehiclePool, objectPool, cams, placeOnRoad, drawAreaName, camProcessVis, updatePlayerInfo, fontBase, spriteSetVertices, spriteRender2d, uiManagerPtr, findUiTexture, gameEnginePtr, computeDamageResponse,
		doBulletImpact, weaponProcessLineOfSight, scannerReport, playerInfo0, vehAudioSettings,
		wantedUpdate, wantedUpdateLevel, wantedRegisterCrime, wantedRegisterCrimeImm, forbiddenTerritories,
		samSiteBehaviour, planeGenRemoval, heliUpdate, getColModel, setColModel, fallbackColModel,
		awardAchievement, processAchievements, unlockScAchievement, syncAchievements,
		statUpdatePopup, generateRandomCars, generateEmergencyServicesCar, addToPopulation, populationUpdate, addPedsAtAttractor,
		entryExitAmbientPeds, gangWarsUpdate, roadBlockCops, interiorPeds0, interiorPeds1, interiorPeds2,
		carGeneratorDoInternalProcessing, carGeneratorCheckRange, trainsUpdate, roadBlocksGenerate,
		garagesUpdate, stuntJumpUpdate, streamVehiclesAndPeds, streamOneNewCar,
		animBlocksBase, radarTraceBase,
		pedOpNew, playerPedCtor, playerPedProcessControl, processLogicAdd, ueSetPlayerPos,
		padGetWalkLR, padGetWalkUD, padGetSprint, padJumpJustDown, padDuckJustDown, padGetWeapon, padGetMeleeAttack, padGetTarget,
		splashShow, movieSetup, startIntroMovie, showingLegal, startLoadTransition, bridgeTick, winInit, winShow, runStartupGpuBenchmark);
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
	if (runStartupGpuBenchmark)
		runStartupGpuBenchmarkHook = safetyhook::create_inline(runStartupGpuBenchmark, hookedRunStartupGpuBenchmark);
	scriptsProcessHook = safetyhook::create_inline(theScriptsProcess, hookedScriptsProcess);
	runningScriptProcessHook = safetyhook::create_inline(runningScriptProcess, blockedRunningScriptProcess);
	if (placeOnRoad)
		placeOnRoadHook = safetyhook::create_inline(placeOnRoad, hookedPlaceOnRoad);
	if (drawAreaName)
		drawAreaNameHook = safetyhook::create_inline(drawAreaName, hookedDrawAreaName);
	if (drawAfterFade)
		drawAfterFadeHook = safetyhook::create_inline(drawAfterFade, hookedDrawAfterFade);
	if (gtaHudDraw && executeCanvasScope && endDrawingViewport && rhiTransition && releaseRefCountPtr && canvasBeginRenderThunk && gDynamicRhi &&
		sanAndreasInterface && fmemoryRealloc)
	{
		deferredCanvasScopes.reserve(16);
		gtaHudDrawHook = safetyhook::create_inline(gtaHudDraw, hookedGtaHudDraw);
		executeCanvasScopeHook = safetyhook::create_inline(executeCanvasScope, hookedExecuteCanvasScope);
		endDrawingViewportHook = safetyhook::create_inline(endDrawingViewport, hookedEndDrawingViewport);
		postSlateReady = bool(gtaHudDrawHook) && bool(executeCanvasScopeHook) && bool(endDrawingViewportHook);
		log("game: post-Slate HUD overlay ready=%d (hud=%p scope=%p endVp=%p rhi=%p begin=%p)", int(postSlateReady), gtaHudDraw, executeCanvasScope,
			endDrawingViewport, gDynamicRhi, canvasBeginRenderThunk);
	}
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
	if (getColModel && fallbackColModel)
		getColModelHook = safetyhook::create_inline(getColModel, hookedGetColModel);
	if (setColModel && fallbackColModel)
		setColModelHook = safetyhook::create_inline(setColModel, hookedSetColModel);
	if (populationUpdate)
		populationUpdateHook = safetyhook::create_inline(populationUpdate, hookedPopulationUpdate);
	const BlockerEntry blockers[] = {
		{wantedUpdate, &wantedUpdateHook, reinterpret_cast<void*>(blockedWantedUpdate)},
		{wantedUpdateLevel, &wantedUpdateLevelHook, reinterpret_cast<void*>(blockedWantedUpdateLevel)},
		{wantedRegisterCrime, &wantedRegisterCrimeHook, reinterpret_cast<void*>(blockedWantedRegisterCrime)},
		{wantedRegisterCrimeImm, &wantedRegisterCrimeImmHook, reinterpret_cast<void*>(blockedWantedRegisterCrimeImm)},
		{forbiddenTerritories, &forbiddenTerritoriesHook, reinterpret_cast<void*>(blockedForbiddenTerritories)},
		{samSiteBehaviour, &samSiteBehaviourHook, reinterpret_cast<void*>(blockedSamSiteBehaviour)},
		{planeGenRemoval, &planeGenRemovalHook, reinterpret_cast<void*>(blockedPlaneGenRemoval)},
		{heliUpdate, &heliUpdateHook, reinterpret_cast<void*>(blockedHeliUpdate)},
		{awardAchievement, &awardAchievementHook, reinterpret_cast<void*>(blockedAwardAchievement)},
		{processAchievements, &processAchievementsHook, reinterpret_cast<void*>(blockedProcessAchievements)},
		{unlockScAchievement, &unlockScAchievementHook, reinterpret_cast<void*>(blockedUnlockScAchievement)},
		{syncAchievements, &syncAchievementsHook, reinterpret_cast<void*>(blockedSyncAchievements)},
		{statUpdatePopup, &statUpdatePopupHook, reinterpret_cast<void*>(blockedStatUpdatePopup)},
		{setHelpMessage, &setHelpMessageHook, reinterpret_cast<void*>(hookedSetHelpMessage)},
		{helpBoxAdd, &helpBoxAddHook, reinterpret_cast<void*>(hookedHelpBoxAdd)},
		{helpBoxUpdate, &helpBoxUpdateHook, reinterpret_cast<void*>(hookedHelpBoxUpdate)},
		{generateRandomCars, &generateRandomCarsHook, reinterpret_cast<void*>(blockedGenerateRandomCars)},
		{generateEmergencyServicesCar, &generateEmergencyServicesCarHook, reinterpret_cast<void*>(blockedGenerateEmergencyServicesCar)},
		{carGeneratorDoInternalProcessing, &carGeneratorDoInternalProcessingHook, reinterpret_cast<void*>(blockedCarGeneratorDoInternalProcessing)},
		{carGeneratorCheckRange, &carGeneratorCheckRangeHook, reinterpret_cast<void*>(blockedCarGeneratorCheckRange)},
		{trainsUpdate, &trainsUpdateHook, reinterpret_cast<void*>(blockedTrainsUpdate)},
		{roadBlocksGenerate, &roadBlocksGenerateHook, reinterpret_cast<void*>(blockedRoadBlocksGenerate)},
		{garagesUpdate, &garagesUpdateHook, reinterpret_cast<void*>(blockedGaragesUpdate)},
		{stuntJumpUpdate, &stuntJumpUpdateHook, reinterpret_cast<void*>(blockedStuntJumpUpdate)},
		{streamVehiclesAndPeds, &streamVehiclesAndPedsHook, reinterpret_cast<void*>(blockedStreamVehiclesAndPeds)},
		{streamOneNewCar, &streamOneNewCarHook, reinterpret_cast<void*>(blockedStreamOneNewCar)},
		{addToPopulation, &addToPopulationHook, reinterpret_cast<void*>(blockedAddToPopulation)},
		{managePed, &managePedHook, reinterpret_cast<void*>(blockedManagePed)},
		{addPedsAtAttractor, &addPedsAtAttractorHook, reinterpret_cast<void*>(blockedAddPedsAtAttractor)},
		{entryExitAmbientPeds, &entryExitAmbientPedsHook, reinterpret_cast<void*>(blockedEntryExitAmbientPeds)},
		{gangWarsUpdate, &gangWarsUpdateHook, reinterpret_cast<void*>(blockedGangWarsUpdate)},
		{roadBlockCops, &roadBlockCopsHook, reinterpret_cast<void*>(blockedRoadBlockCops)},
		{interiorPeds0, &interiorPeds0Hook, reinterpret_cast<void*>(blockedInteriorPeds)},
		{interiorPeds1, &interiorPeds1Hook, reinterpret_cast<void*>(blockedInteriorPeds)},
		{interiorPeds2, &interiorPeds2Hook, reinterpret_cast<void*>(blockedInteriorPeds)},
		{deadPedWeaponPickups, &deadPedWeaponPickupsHook, reinterpret_cast<void*>(blockedDeadPedWeaponPickups)},
		{createSomeMoney, &createSomeMoneyHook, reinterpret_cast<void*>(blockedCreateSomeMoney)},
		{cheatAddToString, &cheatAddToStringHook, reinterpret_cast<void*>(blockedCheatAddToString)},
		{cheatApply, &cheatApplyHook, reinterpret_cast<void*>(blockedCheatApply)},
	};
	for (const BlockerEntry& entry : blockers)
		if (entry.target)
			*entry.hook = safetyhook::create_inline(entry.target, entry.detour);
	if (startNewGameMenu)
		startNewGameMenuHook = safetyhook::create_inline(startNewGameMenu, hookedStartNewGameFromMenu);
	if (loadDataInSlot)
		loadDataInSlotHook = safetyhook::create_inline(loadDataInSlot, hookedLoadDataInSlot);
	if (saveDataInSlot)
		saveDataInSlotHook = safetyhook::create_inline(saveDataInSlot, hookedSaveDataInSlot);
	if (restorePlayerStuff)
		restorePlayerStuffHook = safetyhook::create_inline(restorePlayerStuff, hookedRestorePlayerStuff);
	if (playerPedProcessControl && playerInFocus)
		playerPedProcessControlHook = safetyhook::create_inline(playerPedProcessControl, hookedPlayerPedProcessControl);
	if (playerBoneAdjust)
		playerBoneAdjustHook = safetyhook::create_inline(playerBoneAdjust, hookedPlayerBoneAdjust);
	if (ueSetPlayerPos)
		ueSetPlayerPosHook = safetyhook::create_inline(ueSetPlayerPos, hookedUeSetPlayerPos);
	if (padGetWalkLR)
		padGetWalkLRHook = safetyhook::create_inline(padGetWalkLR, hookedPadGetWalkLR);
	if (padGetWalkUD)
		padGetWalkUDHook = safetyhook::create_inline(padGetWalkUD, hookedPadGetWalkUD);
	if (padGetSprint)
		padGetSprintHook = safetyhook::create_inline(padGetSprint, hookedPadGetSprint);
	if (padJumpJustDown)
		padJumpJustDownHook = safetyhook::create_inline(padJumpJustDown, hookedPadJumpJustDown);
	if (padGetJump)
		padGetJumpHook = safetyhook::create_inline(padGetJump, hookedPadGetJump);
	if (padDuckJustDown)
		padDuckJustDownHook = safetyhook::create_inline(padDuckJustDown, hookedPadDuckJustDown);
	if (padGetWeapon)
		padGetWeaponHook = safetyhook::create_inline(padGetWeapon, hookedPadGetWeapon);
	if (padGetMeleeAttack)
		padGetMeleeAttackHook = safetyhook::create_inline(padGetMeleeAttack, hookedPadGetMeleeAttack);
	if (padGetTarget)
		padGetTargetHook = safetyhook::create_inline(padGetTarget, hookedPadGetTarget);
	if (padGetEnterExit)
		padGetEnterExitHook = safetyhook::create_inline(padGetEnterExit, hookedPadGetEnterExit);
	if (padAimRoll)
		padAimRollHook = safetyhook::create_inline(padAimRoll, hookedPadAimRoll);
	if (padMeleeAttack)
		padMeleeAttackHook = safetyhook::create_inline(padMeleeAttack, hookedPadMeleeAttack);
	if (hidGetBool)
		hidGetBoolHook = safetyhook::create_inline(hidGetBool, hookedHidGetBool);
	if (hidGetJustDown)
		hidGetJustDownHook = safetyhook::create_inline(hidGetJustDown, hookedHidGetJustDown);
	if (hidGetPressed)
		hidGetPressedHook = safetyhook::create_inline(hidGetPressed, hookedHidGetPressed);
	if (padGetSteeringLR)
		padGetSteeringLRHook = safetyhook::create_inline(padGetSteeringLR, hookedPadGetSteeringLR);
	if (padGetSteeringUD)
		padGetSteeringUDHook = safetyhook::create_inline(padGetSteeringUD, hookedPadGetSteeringUD);
	if (padGetAccelerate)
		padGetAccelerateHook = safetyhook::create_inline(padGetAccelerate, hookedPadGetAccelerate);
	if (padGetBrake)
		padGetBrakeHook = safetyhook::create_inline(padGetBrake, hookedPadGetBrake);
	if (padGetHandBrake)
		padGetHandBrakeHook = safetyhook::create_inline(padGetHandBrake, hookedPadGetHandBrake);
	if (padGetHorn)
		padGetHornHook = safetyhook::create_inline(padGetHorn, hookedPadGetHorn);
	if (padGetCarGunFired)
		padGetCarGunFiredHook = safetyhook::create_inline(padGetCarGunFired, hookedPadGetCarGunFired);
	if (automobileProcessControl)
		automobileProcessControlHook = safetyhook::create_inline(automobileProcessControl, hookedAutomobileProcessControl);
	if (bikeProcessControl)
		bikeProcessControlHook = safetyhook::create_inline(bikeProcessControl, hookedBikeProcessControl);
	if (boatProcessControl)
		boatProcessControlHook = safetyhook::create_inline(boatProcessControl, hookedBoatProcessControl);
	if (vehicleAudioService)
		vehicleAudioServiceHook = safetyhook::create_inline(vehicleAudioService, hookedVehicleAudioService);
	if (turnOffRadioForVehicle)
		turnOffRadioForVehicleHook = safetyhook::create_inline(turnOffRadioForVehicle, hookedTurnOffRadioForVehicle);
	log("vehAudio hooks: Service=%p TurnOffRadio=%p", vehicleAudioService, turnOffRadioForVehicle);
	if (gameLogicUpdate)
		gameLogicUpdateHook = safetyhook::create_inline(gameLogicUpdate, hookedGameLogicUpdate);
	if (vehInflictDamage)
		vehInflictDamageHook = safetyhook::create_inline(vehInflictDamage, hookedVehInflictDamage);
	if (trainDerailCheck)
	{
		// Replace `jbe rel32` (+0x1E) with unconditional `jmp rel32; nop` so player-driven trains never derail on curves.
		uint8_t* site = trainDerailCheck + 0x1E;
		const int32_t rel32 = *reinterpret_cast<const int32_t*>(site + 2);
		uint8_t patch[6];
		patch[0] = 0xE9;
		const int32_t jmpRel = rel32 + 1;
		std::memcpy(patch + 1, &jmpRel, 4);
		patch[5] = 0x90;
		mem::patch(site, patch, sizeof(patch));
	}
	if (pedMeshVariation)
	{
		// Resolve UGTAMeshVariation lookup & FNextVariationData::Apply from the verified ped variation site.
		constexpr uint8_t getVarCheck[5] = {0x48, 0x8D, 0x48, 0x68, 0xE8};
		if (std::memcmp(pedMeshVariation - 0x8B, getVarCheck, sizeof(getVarCheck)) == 0)
			getMeshVariationFn = reinterpret_cast<decltype(getMeshVariationFn)>(mem::rip(pedMeshVariation - 0x86));

		uint8_t* nextVariationApply = mem::rip(pedMeshVariation + 0x1B);
		if (nextVariationApply)
			nextVariationApplyHook = safetyhook::create_inline(nextVariationApply, hookedNextVariationApply);

		if (nextVariationApplyHook)
		{
			// Keep legacy Variations[] branch suppressed (jmp short +0x35 to post-variation epilogue).
			uint8_t* legacySite = pedMeshVariation + 0x21;
			constexpr uint8_t legacyExpected[4] = {0x44, 0x8B, 0x46, 0x38};
			constexpr uint8_t legacyPatch[2] = {0xEB, 0x35};
			if (std::memcmp(legacySite, legacyExpected, sizeof(legacyExpected)) == 0)
				mem::patch(legacySite, legacyPatch, sizeof(legacyPatch));
			log("game: hooked FNextVariationData::Apply at %p (getVar=%p smClass=%p getComps=%p free=%p)",
				nextVariationApply, reinterpret_cast<void*>(getMeshVariationFn),
				reinterpret_cast<void*>(staticMeshCompStaticClassFn),
				reinterpret_cast<void*>(actorGetComponentsByClassFn),
				reinterpret_cast<void*>(ueMemoryFreeFn));
		}
		else
		{
			// Fallback: skip UE4 UGTAMeshVariation so SA-MP ped skins keep canonical var0 materials.
			uint8_t* site = pedMeshVariation + 7;
			constexpr uint8_t expected[4] = {0x80, 0x7E, 0x44, 0x00};
			constexpr uint8_t patch[4] = {0xEB, 0x4F, 0x90, 0x90};
			if (std::memcmp(site, expected, sizeof(expected)) == 0 && mem::patch(site, patch, sizeof(patch)))
				log("game: patched UE4 ped variation at %p (hook fallback)", site);
		}
	}
	return scriptsProcessHook && runningScriptProcessHook;
}

bool command(uint16_t opcode, std::initializer_list<Arg> args)
{
	if (opcode == 0x09C7 && args.size() >= 2)
	{
		const Arg* skinArg = args.begin() + 1;
		if (skinArg->kind == Arg::Int && (!isValidSkin(skinArg->i) || !isModelLoaded(skinArg->i)))
		{
			log("game: skipping SET_PLAYER_MODEL for invalid/unloaded skin %d", skinArg->i);
			return false;
		}
	}
	// Guard entity creation opcodes against pool exhaustion (the game's script handlers dereference nullptr on full pools).
	if ((opcode == 0x0107 && !hasPoolSpace(objectPool, 8))
		|| (opcode == 0x00A5 && !hasPoolSpace(vehiclePool, 4))
		|| (opcode == 0x009A && !hasPoolSpace(pedPool, 4)))
	{
		for (const Arg& a : args)
			if (a.kind == Arg::OutInt && a.outI)
				*a.outI = -1;
		log("game: skipping opcode 0x%04X because target pool is nearly full", opcode);
		return false;
	}
	if ((opcode == 0x0107 || opcode == 0x0213) && args.size() > 0 && args.begin()->kind == Arg::Int)
		ensureModelHasCol(args.begin()->i);
	std::memset(bytecode, 0, sizeof(bytecode));
	uint8_t* p = bytecode;
	uint8_t* const end = bytecode + sizeof(bytecode);
	uint16_t local = 0;
	// DE's CTimeCycle and UE4 weather map only hold 23 entries (0..22); out-of-range IDs crash CTimeCycle.
	const bool weatherOp = opcode == 0x01B5 || opcode == 0x01B6;
	bool firstArg = true;
	for (const Arg& a : args)
	{
		switch (a.kind)
		{
		case Arg::Int:
		{
			if (static_cast<size_t>(end - p) < 5)
				return false;
			int32_t v = a.i;
			if (weatherOp && firstArg && (v < 0 || v > 22))
			{
				log("game: clamping out-of-range weather %d to 0", v);
				v = 0;
			}
			*p++ = 0x01, std::memcpy(p, &v, 4), p += 4;
			break;
		}
		case Arg::Float:
		{
			if (!std::isfinite(a.f) || static_cast<size_t>(end - p) < 5)
				return false;
			*p++ = 0x06, std::memcpy(p, &a.f, 4), p += 4;
			break;
		}
		case Arg::String:
		{
			const size_t len = std::min<size_t>(std::strlen(a.s), 127);
			if (static_cast<size_t>(end - p) < 2 + len)
				return false;
			*p++ = 0x0E, *p++ = uint8_t(len), std::memcpy(p, a.s, len), p += len; // length-prefixed string
			break;
		}
		case Arg::OutInt:
		case Arg::OutFloat:
			if (static_cast<size_t>(end - p) < 3)
				return false;
			*p++ = 0x03, std::memcpy(p, &local, 2), p += 2, ++local;
			break;
		}
		firstArg = false;
	}
	*reinterpret_cast<uint8_t**>(fakeScript + ScriptBaseIp) = bytecode;
	*reinterpret_cast<uint8_t**>(fakeScript + ScriptIp) = bytecode;
	fakeScript[ScriptNotFlag] = 0;
	fakeScript[ScriptCondResult] = 0;
	RemoteSlot* remoteSlot = nullptr;
	int32_t remoteHandle = -1;
	if (!activeRemote && isCharPlayerInfoOpcode(opcode) && args.size() > 0 && args.begin()->kind == Arg::Int)
	{
		remoteHandle = args.begin()->i;
		remoteSlot = slotOfPed(pedPtr(remoteHandle));
	}
	uint8_t* specCamPed = nullptr;
	int32_t savedSpecPedType = 0;
	if (opcode == 0x0159 && args.size() > 0 && args.begin()->kind == Arg::Int)
	{
		uint8_t* p = pedPtr(args.begin()->i);
		if (slotOfPed(p))
		{
			specCamPed = p;
			savedSpecPedType = *reinterpret_cast<int32_t*>(p + 0x7E0);
			*reinterpret_cast<int32_t*>(p + 0x7E0) = 4; // POINT_CAMERA_AT_CHAR ignores ped <= PLAYER2 and falls back to local player
		}
	}
	{
		ScopedRemotePlayer1 player1Scope(remoteSlot, remoteHandle);
		commandHandlers[opcode / 100](fakeScript, opcode);
	}
	if (specCamPed)
		*reinterpret_cast<int32_t*>(specCamPed + 0x7E0) = savedSpecPedType;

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

void resetCheats()
{
	if (cheatResetCheats)
		cheatResetCheats();
}

void startNewGame()
{
	if (startRequested || !bridge)
		return;
	startRequested = true;
	resetCheats();
	log("starting new game via bridge %p", bridge);
	loadscreen::progress(55.0f, 65.0f, 1.0f);
	auto* vtbl = *reinterpret_cast<uint8_t**>(bridge);
	allowInternalStartNewGame = true;
	reinterpret_cast<void (*)(void*)>(*reinterpret_cast<void**>(vtbl + startNewGameVtblOffset))(bridge);
	allowInternalStartNewGame = false;
}

void sweepAmbientEntities()
{
	int removedVehicles = 0;
	int removedPeds = 0;
	if (vehiclePool && *vehiclePool && (*vehiclePool)->flags && (*vehiclePool)->size > 0)
	{
		Pool* pool = *vehiclePool;
		for (int32_t i = 0; i < pool->size; ++i)
		{
			if (pool->flags[i] < 0)
				continue;
			const int32_t handle = (i << 8) | uint8_t(pool->flags[i]);
			command(0x00A6, { handle }); // DELETE_CAR
			++removedVehicles;
		}
	}
	if (pedPool && *pedPool && (*pedPool)->flags && (*pedPool)->objects && (*pedPool)->size > 0)
	{
		const int32_t me = localPed();
		const uint8_t* localPtr = me != -1 ? pedPtr(me) : (playerInfo0 ? *playerInfo0 : nullptr);
		Pool* pool = *pedPool;
		for (int32_t i = 0; i < pool->size; ++i)
		{
			if (pool->flags[i] < 0)
				continue;
			const int32_t handle = (i << 8) | uint8_t(pool->flags[i]);
			uint8_t* ped = pool->objects + size_t(i) * 0xB10;
			if (handle == me || (localPtr && ped == localPtr) || slotOfPed(ped))
				continue;
			command(0x009B, { handle }); // DELETE_CHAR
			++removedPeds;
		}
	}
	log("game: swept %d ambient vehicles, %d ambient peds", removedVehicles, removedPeds);
}

int32_t localPed()
{
	int32_t ped = -1;
	command(0x01F5, { 0, &ped }); // GET_PLAYER_CHAR
	return ped;
}

void ensureStorySkinsRegistered()
{
	if (!storyModelInfosReady && modelInfoPtrs && getUppercaseKey && modelInfoPtrs[1775])
	{
		uint8_t* refPed = modelInfoPtrs[280] ? modelInfoPtrs[280] : modelInfoPtrs[7];
		if (pedStoreArray || refPed)
		{
			storyModelInfosReady = true;
			int reg = 0;
			for (size_t i = 0; i < std::size(StorySkins); ++i)
			{
				const auto& s = StorySkins[i];
				// Overwrite slot 1 (cutscene csplay) with truth; skip other slots if already registered.
				if (s.id != 1 && modelInfoPtrs[s.id])
					continue;
				auto& slot = storyPedSlots[i];
				slot.fill(0);
				std::memcpy(slot.data(), pedStoreArray ? pedStoreArray : refPed, sizeof(void*));
				uint8_t* mi = slot.data();
				auto* vtbl = *reinterpret_cast<void***>(mi);
				reinterpret_cast<void (*)(uint8_t*)>(vtbl[0x40 / sizeof(void*)])(mi); // Init
				if (refPed)
				{
					std::memcpy(mi + 0x70, refPed + 0x70, 0x98 - 0x70); // animGroup, pedType, radio, driveMask
					*reinterpret_cast<void**>(mi + 0x80) = nullptr;     // m_pHitColModel (never alias refPed)
				}
				if (pedColModel)
					*reinterpret_cast<void**>(mi + 0x30) = pedColModel;
				else if (refPed)
					*reinterpret_cast<void**>(mi + 0x30) = *reinterpret_cast<void**>(refPed + 0x30);
				*reinterpret_cast<float*>(mi + 0x38) = refPed ? *reinterpret_cast<float*>(refPed + 0x38) : 200.0f;
				*reinterpret_cast<uint32_t*>(mi + 0x08) = getUppercaseKey(s.deName);
				char* dstName = reinterpret_cast<char*>(mi + 0x0C);
				const size_t n = std::min<size_t>(std::strlen(s.deName), 21);
				std::memcpy(dstName, s.deName, n);
				dstName[n] = '\0';
				modelInfoPtrs[s.id] = mi;
				++reg;
			}
			log("game: registered %d/%zu story/special CPedModelInfo slots in 0..289", reg, std::size(StorySkins));
		}
	}

	if (!storyModelDataReady && sanAndreasInterface && *sanAndreasInterface && fmemoryRealloc)
	{
		uint8_t* modelData = *reinterpret_cast<uint8_t**>(*sanAndreasInterface + 0x170);
		if (!modelData)
			return;
		uint8_t* entries = *reinterpret_cast<uint8_t**>(modelData + 0x30);
		const int32_t count = *reinterpret_cast<int32_t*>(modelData + 0x38);
		if (!entries || count < BaseSpecialEnd)
			return;
		storyModelDataReady = true;

		int populated = 0;
		for (const auto& s : StorySkins)
		{
			uint8_t* dst = entries + size_t(s.id) * ModelDataStride;
			if (s.id != 1 && *reinterpret_cast<uint64_t*>(dst + 0x28) != 0)
				continue;
			const uint8_t* src = findTrailingSpecialModelData(entries, count, s.deName);
			if (!src)
			{
				log("game: story skin %d (%s) not found in UGTAModelData specials", s.id, s.deName);
				continue;
			}

			// Free any prior heap buffers in dst (e.g. csplay's Name & Frames in slot 1) before overwriting.
			if (void* oldName = *reinterpret_cast<void**>(dst + 0x00))
				fmemoryRealloc(oldName, 0, 0);
			if (void* oldFrames = *reinterpret_cast<void**>(dst + 0x88))
				fmemoryRealloc(oldFrames, 0, 0);
			std::memset(dst, 0, ModelDataStride);

			const size_t len = std::strlen(s.deName);
			const int32_t num = int32_t(len + 1);
			auto* wbuf = static_cast<wchar_t*>(fmemoryRealloc(nullptr, size_t(num) * sizeof(wchar_t), 2));
			for (size_t j = 0; j < len; ++j)
				wbuf[j] = wchar_t(uint8_t(s.deName[j]));
			wbuf[len] = L'\0';
			*reinterpret_cast<wchar_t**>(dst + 0x00) = wbuf;
			*reinterpret_cast<int32_t*>(dst + 0x08) = num;
			*reinterpret_cast<int32_t*>(dst + 0x0C) = num;
			*reinterpret_cast<int32_t*>(dst + 0x10) = s.id;
			*reinterpret_cast<int32_t*>(dst + 0x18) = -1; // Asset FWeakObjectPtr::ObjectIndex
			*reinterpret_cast<uint64_t*>(dst + 0x28) = *reinterpret_cast<const uint64_t*>(src + 0x28);
			*reinterpret_cast<int32_t*>(dst + 0x40) = -1; // Blueprint FWeakObjectPtr::ObjectIndex (clears csplay BP)

			const auto* srcFrames = *reinterpret_cast<const uint8_t* const*>(src + 0x88);
			const int32_t framesNum = *reinterpret_cast<const int32_t*>(src + 0x90);
			if (srcFrames && framesNum > 0)
			{
				const size_t bytes = size_t(framesNum) * 0x20;
				void* copy = fmemoryRealloc(nullptr, bytes, 16);
				std::memcpy(copy, srcFrames, bytes);
				*reinterpret_cast<void**>(dst + 0x88) = copy;
				*reinterpret_cast<int32_t*>(dst + 0x90) = framesNum;
				*reinterpret_cast<int32_t*>(dst + 0x94) = framesNum;
			}
			++populated;
		}
		log("game: populated %d/%zu story/special UGTAModelData entries in 0..289 (count=%d)", populated, std::size(StorySkins), count);
	}
}

bool isValidSkin(int32_t skin)
{
	if (skin < 0 || skin > 311 || skin == 74)
		return false;
	if (skin >= 290 && skin <= 299)
		return true;
	ensureStorySkinsRegistered();
	return custom_models::isValidModel(skin);
}

bool isModelLoaded(int32_t model)
{
	if (model >= 290 && model <= 299)
		return specialBound[model - 290] && command(0x023D, { model - 290 + 1 }); // HAS_SPECIAL_CHARACTER_LOADED
	if (model >= 1 && model <= 289)
		ensureStorySkinsRegistered();
	if (!custom_models::isValidModel(model))
		return false;
	return command(0x0248, { model }); // HAS_MODEL_LOADED
}

void requestModel(int32_t model)
{
	if (model >= 1 && model <= 289)
		ensureStorySkinsRegistered();
	if (!custom_models::isValidModel(model))
		return;
	command(0x0247, { model }); // REQUEST_MODEL
}

void releaseModel(int32_t model)
{
	if (model >= 290 && model <= 299)
		return; // special skins use UNLOAD_SPECIAL_CHARACTER
	if (!custom_models::isValidModel(model))
		return;
	command(0x0249, { model }); // MARK_MODEL_AS_NO_LONGER_NEEDED
}

void loadModel(int32_t model)
{
	if (model >= 290 && model <= 299)
	{
		const int32_t idx = model - 290;
		const int32_t slot = idx + 1;
		if (specialBound[idx] && command(0x023D, { slot }))
			return;
		auto tryLoad = [&](const char* name) {
			if (requestSpecialModel)
				requestSpecialModel(model, name, 0xC); // MISSION_REQUIRED | PRIORITY_REQUEST
			else
				command(0x023C, { slot, name }); // LOAD_SPECIAL_CHARACTER
			command(0x038B); // LOAD_ALL_MODELS_NOW
			return command(0x023D, { slot });
		};
		bool ok = tryLoad(SpecialSkins[idx]);
		if (!ok && model == 299 && requestSpecialModel)
			ok = tryLoad("csclaude"); // DE ships SK_csclaude without SK_claude; 8-char name bypasses 0x023C's 8-byte label limit
		specialBound[idx] = ok;
		if (!ok)
			log("game: special skin %d (%s) failed to load", model, SpecialSkins[idx]);
		return;
	}
	if (model >= 1 && model <= 289)
		ensureStorySkinsRegistered();
	if (!custom_models::isValidModel(model))
		return;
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

// Set HUD-visible wanted stars directly while keeping police dispatch limits zeroed and cops ignoring the player.
void setWantedLevel(uint8_t level)
{
	uint8_t* w = playerInfo0 ? playerInfo0[1] : nullptr;
	if (!w)
		return;
	const int32_t clamped = std::clamp<int32_t>(level, 0, 6);
	*reinterpret_cast<int32_t*>(w + 0x00) = 0; // m_nChaosLevel
	*reinterpret_cast<int32_t*>(w + 0x04) = 0; // m_nChaosLevelBeforeParole
	if (*reinterpret_cast<int32_t*>(w + 0x2C) != clamped && gameTimeMs)
		*reinterpret_cast<uint32_t*>(w + 0x0C) = *gameTimeMs; // m_nTimeOfLastWantedLevelChange
	w[0x18] = 0; // m_nCurrentCops
	w[0x19] = 0; // m_nMaxCopsInPursuit
	w[0x1A] = 0; // m_nMaxCopCarsInPursuit
	*reinterpret_cast<uint16_t*>(w + 0x1C) = 0; // m_nChanceOnRoadBlock
	w[0x1E] |= 0x01; // m_bIgnoredByCops
	*reinterpret_cast<int32_t*>(w + 0x2C) = clamped; // m_nWantedLevel
	*reinterpret_cast<int32_t*>(w + 0x30) = 0; // m_nWantedLevelBeforeParole
}

void fireBulletVisual(uint8_t* ped, uint8_t weapon, const Vec& origin, const Vec& hitPos, uint8_t* forcedHitEntity)
{
	if (!ped || !doBulletImpactHook || !weaponProcessLineOfSight)
		return;
	const bool miss = !forcedHitEntity && hitPos.x == 0.0f && hitPos.y == 0.0f && hitPos.z == 0.0f;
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
	if (forcedHitEntity && hitEntity != forcedHitEntity)
	{
		hitEntity = forcedHitEntity;
		col = {};
		col.point = hitPos;
		col.normal = { -dir.x, -dir.y, -dir.z };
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

void setVehicleFriendlyFire(bool enabled)
{
	vehicleFriendlyFire = enabled;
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

bool localActiveWeapon(uint8_t& weapon, uint32_t& ammoInClip)
{
	uint8_t* p = pedPtr(localPed());
	if (!p || !pedWeaponsOffset || !pedWeaponSlotOffset)
		return false;
	const int8_t slot = *reinterpret_cast<const int8_t*>(p + pedWeaponSlotOffset);
	if (slot < 0 || slot >= 13)
		return false;
	const uint8_t* w = p + pedWeaponsOffset + size_t(slot) * 0x28;
	const uint32_t type = *reinterpret_cast<const uint32_t*>(w + 0x00);
	weapon = type <= 46 ? uint8_t(type) : 0;
	ammoInClip = *reinterpret_cast<const uint32_t*>(w + 0x08);
	return true;
}

uint8_t localChosenWeapon()
{
	uint8_t* p = pedPtr(localPed());
	if (!p || !pedWeaponsOffset)
		return 0;
	const uint8_t* playerData = *reinterpret_cast<uint8_t* const*>(p + 0x5F0);
	if (!playerData)
		return 0;
	const int8_t slot = *reinterpret_cast<const int8_t*>(playerData + 0x2C);
	if (slot < 0 || slot >= 13)
		return 0;
	const uint32_t type = *reinterpret_cast<const uint32_t*>(p + pedWeaponsOffset + size_t(slot) * 0x28);
	return type <= 46 ? uint8_t(type) : 0;
}

bool setPedWeaponSlot(int32_t pedHandle, int32_t slot)
{
	uint8_t* p = pedPtr(pedHandle);
	if (!p || !pedSetCurrentWeapon || slot < 0 || slot >= 13)
		return false;
	pedSetCurrentWeapon(p, slot);
	return true;
}

bool hidDown(int action, float* out)
{
	if (!hidGetBoolHook)
	{
		if (out)
			*out = 0.0f;
		return false;
	}
	return hidGetBoolHook.call<bool>(action, out);
}

bool hidPressed(int action)
{
	return hidGetPressedHook && hidGetPressedHook.call<bool>(action);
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
	if (!gameTimeMs)
		return;
	// Align forward within one 32768 ms traffic-light cycle instead of jumping to huge server uptimes,
	// which break 32-bit float precision in CCamera's 0x0936/0x0920 interpolation timers.
	const uint32_t aligned = *gameTimeMs + ((ms - *gameTimeMs) & 0x7FFFu);
	*gameTimeMs = aligned;
	if (prevGameTimeMs)
		*prevGameTimeMs = aligned;
}

bool pedAnimation(int32_t pedHandle, uint16_t& animId, uint16_t& animFlags)
{
	animId = 0;
	animFlags = 0;
	if (!animBlocksBase)
		return false;
	uint8_t* ped = pedPtr(pedHandle);
	if (!ped)
		return false;
	const uint8_t* clump = *reinterpret_cast<const uint8_t* const*>(ped + 0x20);
	if (!clump)
		return false;
	const uint8_t* animData = *reinterpret_cast<const uint8_t* const*>(clump + 0x300);
	if (!animData)
		return false;

	struct Pick
	{
		uint16_t id = 0;
		uint16_t flags = 0;
		float blend = -1.0f;
		float delta = 0.0f;
		int32_t blockId = -1;
	};
	Pick bestMain, bestPartial;
	const uint8_t* link = *reinterpret_cast<const uint8_t* const*>(animData);
	for (int guard = 0; link && guard < 64; ++guard, link = *reinterpret_cast<const uint8_t* const*>(link))
	{
		const uint8_t* assoc = link - 0x08;
		const uint8_t* hier = *reinterpret_cast<const uint8_t* const*>(assoc + 0x28);
		if (!hier)
			continue;
		const float blend = *reinterpret_cast<const float*>(assoc + 0x30);
		if (!(blend > 0.0f))
			continue;
		const int32_t blockId = *reinterpret_cast<const int32_t*>(hier + 0x14);
		if (blockId < 0 || blockId >= 180)
			continue;
		const char* blockName = reinterpret_cast<const char*>(animBlocksBase + size_t(blockId) * 0x20);
		const uint32_t animHash = *reinterpret_cast<const uint32_t*>(hier + 0x00);
		const uint16_t id = net::lookupAnimId(blockName, animHash, 16);
		if (!id)
			continue;
		const uint16_t flags = *reinterpret_cast<const uint16_t*>(assoc + 0x46);
		const float delta = *reinterpret_cast<const float*>(assoc + 0x34);
		Pick& dst = (flags & 0x0010u) ? bestPartial : bestMain;
		if (blend > dst.blend)
			dst = { id, flags, blend, delta, blockId };
	}

	// Prefer main full-body anim (idle/walk/run/sprint/jump/fall), unless a scripted/partial anim overrides idle or is non-PED.
	const bool usePartial = bestPartial.id != 0
		&& (bestMain.id == 0 || (bestMain.id == 1189 && bestPartial.blend >= 0.5f)
			|| (bestPartial.blockId != 0 && bestPartial.blend >= 0.5f));
	const Pick& chosen = usePartial ? bestPartial : bestMain;
	if (!chosen.id)
		return false;

	const uint8_t frameDelta = (chosen.delta > 0.5f && chosen.delta < 255.0f) ? uint8_t(chosen.delta) : uint8_t(4);
	const bool loop = (chosen.flags & 0x0002u) != 0;
	const bool lockX = (chosen.flags & 0x0040u) != 0;
	const bool lockY = (chosen.flags & 0x0080u) != 0;
	const bool freeze = (chosen.flags & 0x0008u) == 0 && !loop;
	animId = chosen.id;
	animFlags = uint16_t(frameDelta) | uint16_t(loop ? 0x0100u : 0u) | uint16_t(lockX ? 0x0200u : 0u)
		| uint16_t(lockY ? 0x0400u : 0u) | uint16_t(freeze ? 0x0800u : 0u) | 0x8000u;
	return true;
}

bool playPedAnimById(int32_t pedHandle, uint16_t animId, uint16_t animFlags)
{
	if (!animBlocksBase || !animHierarchiesBase || !blendAnimation || animId == 0 || animId > 1812)
		return false;
	uint8_t* ped = pedPtr(pedHandle);
	if (!ped)
		return false;
	uint8_t* clump = *reinterpret_cast<uint8_t* const*>(ped + 0x20);
	if (!clump)
		return false;

	static std::array<uint64_t, 1813> idToKey {};
	static bool tableBuilt = false;
	if (!tableBuilt)
	{
		for (const auto& entry : net::AnimTable)
			if (entry.id > 0 && entry.id < idToKey.size())
				idToKey[entry.id] = entry.key;
		tableBuilt = true;
	}
	const uint64_t key = idToKey[animId];
	if (!key)
		return false;
	const uint32_t blockHash = uint32_t(key >> 32);
	const uint32_t animHash = uint32_t(key & 0xFFFFFFFFu);

	uint8_t* block = nullptr;
	char blockName[17] {};
	for (int b = 0; b < 180; ++b)
	{
		uint8_t* cand = animBlocksBase + size_t(b) * 0x20;
		if (!cand[0])
			continue;
		std::memcpy(blockName, cand, 16);
		blockName[16] = '\0';
		if (net::gtaUppercaseKey(blockName, 16) == blockHash)
		{
			block = cand;
			break;
		}
	}
	if (!block)
		return false;
	if (block[0x10] == 0 && _stricmp(blockName, "PED") != 0)
	{
		command(0x04ED, { blockName }); // REQUEST_ANIMATION (async; no 0x038B stall)
		return false;
	}
	const int32_t startAnim = *reinterpret_cast<const int32_t*>(block + 0x14);
	const int32_t numAnims = *reinterpret_cast<const int32_t*>(block + 0x18);
	if (startAnim < 0 || numAnims <= 0 || startAnim > 8192 || numAnims > 2048)
		return false;
	uint8_t* hier = nullptr;
	for (int32_t i = 0; i < numAnims; ++i)
	{
		uint8_t* h = animHierarchiesBase + size_t(startAnim + i) * 0x28;
		if (*reinterpret_cast<const uint32_t*>(h) == animHash)
		{
			hier = h;
			break;
		}
	}
	if (!hier)
		return false;

	const uint8_t rawDelta = uint8_t(animFlags & 0xFFu);
	const float delta = rawDelta > 0 ? float(rawDelta) : 4.0f;
	const bool loop = (animFlags & 0x0100u) != 0;
	const bool lockX = (animFlags & 0x0200u) != 0;
	const bool lockY = (animFlags & 0x0400u) != 0;
	const bool freeze = (animFlags & 0x0800u) != 0;
	int32_t rwFlags = 0x0001; // ANIMATION_STARTED
	if (loop)
		rwFlags |= 0x0002; // ANIMATION_LOOPED
	if (!loop && !freeze)
		rwFlags |= 0x0008; // ANIMATION_DELETE_FADED_OUT
	if (lockX)
		rwFlags |= 0x0040;
	if (lockY)
		rwFlags |= 0x0080;
	blendAnimation(clump, hier, rwFlags, delta);
	return true;
}

void resurrectLocalPed(int32_t pedHandle, const Vec& pos, float headingDeg)
{
	uint8_t* ped = pedPtr(pedHandle);
	if (!ped)
		return;
	if (uint8_t* fire = *reinterpret_cast<uint8_t* const*>(ped + 0xA30)) // CPed::m_pFire
	{
		*fire &= static_cast<uint8_t>(~0x02u); // clear bCreatedByScript
		if (fireExtinguish)
			fireExtinguish(fire);
	}
	if (playerInfo0)
		reinterpret_cast<uint8_t*>(playerInfo0)[0x110] = 0; // PLAYERSTATE_PLAYING
	*reinterpret_cast<int32_t*>(ped + 0x5FC) = 1; // PEDSTATE_IDLE (clear PEDSTATE_DEAD / PEDSTATE_DIE)
	*reinterpret_cast<float*>(ped + 0x76C) = 100.0f; // m_fHealth
	command(0x0792, { pedHandle });                  // CLEAR_CHAR_TASKS_IMMEDIATELY
	command(0x0223, { pedHandle, 100 });             // SET_CHAR_HEALTH
	if (command(0x00DF, { pedHandle }))              // IS_CHAR_IN_ANY_CAR
		command(0x0362, { pedHandle, pos.x, pos.y, pos.z - 1.0f }); // WARP_CHAR_FROM_CAR_TO_COORD
	else
		command(0x00A1, { pedHandle, pos.x, pos.y, pos.z - 1.0f }); // SET_CHAR_COORDINATES
	command(0x0173, { pedHandle, headingDeg });      // SET_CHAR_HEADING
}

EnterExitTask enterExitVehicleTask(int32_t pedHandle)
{
	EnterExitTask out {};
	uint8_t* ped = pedPtr(pedHandle);
	if (!ped)
		return out;
	uint8_t* intel = *reinterpret_cast<uint8_t* const*>(ped + 0x5E8);
	if (!intel)
		return out;
	auto findTask = [&](int32_t taskId) -> uint8_t* {
		if (findActiveTaskByType)
			return findActiveTaskByType(intel + 0x08, taskId);
		return findTaskByType ? static_cast<uint8_t*>(findTaskByType(intel, taskId)) : nullptr;
	};
	auto vehHandleOf = [&](const uint8_t* v) -> int32_t {
		if (!v || !vehiclePool || !*vehiclePool)
			return -1;
		Pool* pool = *vehiclePool;
		if (!pool->objects || !pool->flags || pool->size <= 0)
			return -1;
		const ptrdiff_t diff = v - pool->objects;
		if (diff < 0 || (diff % 0xDB8) != 0)
			return -1;
		const int32_t index = int32_t(diff / 0xDB8);
		if (index < 0 || index >= pool->size || (pool->flags[index] & 0x80) != 0)
			return -1;
		return (index << 8) | uint8_t(pool->flags[index]);
	};

	if (uint8_t* t = findTask(0x2BD)) // CTaskComplexEnterCarAsDriver (+0x18 = m_pTargetVehicle)
	{
		out.kind = EnterExitTask::Kind::EnterDriver;
		out.vehicleHandle = vehHandleOf(*reinterpret_cast<uint8_t* const*>(t + 0x18));
		return out;
	}
	if (uint8_t* t = findTask(0x2BC)) // CTaskComplexEnterCarAsPassenger (+0x18 = m_pTargetVehicle)
	{
		out.kind = EnterExitTask::Kind::EnterPassenger;
		out.vehicleHandle = vehHandleOf(*reinterpret_cast<uint8_t* const*>(t + 0x18));
		return out;
	}
	if (uint8_t* t = findTask(0x2C1)) // CTaskComplexLeaveCar (+0x18 = m_pTargetVehicle)
	{
		out.kind = EnterExitTask::Kind::Leave;
		out.vehicleHandle = vehHandleOf(*reinterpret_cast<uint8_t* const*>(t + 0x18));
		return out;
	}
	if (uint8_t* t = findTask(0x2C2)) // CTaskComplexLeaveCarAndDie (+0x18 = m_pTargetVehicle)
	{
		out.kind = EnterExitTask::Kind::Leave;
		out.vehicleHandle = vehHandleOf(*reinterpret_cast<uint8_t* const*>(t + 0x18));
		return out;
	}
	if (findTask(0x2CA)) // CTaskComplexLeaveAnyCar (no target ptr; use current vehicle)
	{
		out.kind = EnterExitTask::Kind::Leave;
		out.vehicleHandle = vehHandleOf(vehicleOf(ped));
		return out;
	}
	return out;
}

void applyPedAnimGroup(int32_t pedHandle, int32_t skin, bool usePlayerPedAnims)
{
	uint8_t* ped = pedPtr(pedHandle);
	if (!ped)
		return;
	int32_t group = 0; // ANIM_GROUP_PLAYER (CJ run/sprint)
	if (!usePlayerPedAnims && skin > 0 && modelInfoPtrs && skin < 20000 && modelInfoPtrs[skin])
		group = *reinterpret_cast<const int32_t*>(modelInfoPtrs[skin] + 0x70);
	*reinterpret_cast<int32_t*>(ped + 0x6E0) = group;
}

int32_t createRemotePlayerPed(int32_t skin, const Vec& pos, float headingDeg)
{
	if (!pedPool || !*pedPool || !playerInfo0 || !pedOpNew || !playerPedCtor || !processLogicAdd || !entityPreAdd || !pedSetCreatedBy)
		return -1;
	RemoteSlot* slot = nullptr;
	for (RemoteSlot& s : remoteSlots)
	{
		if (!s.inUse)
		{
			slot = &s;
			break;
		}
	}
	if (!slot)
		return -1;

	loadModel(0);
	bool skinPinned = false;
	if (skin != 0)
	{
		if (!isValidSkin(skin))
		{
			log("remote ped: invalid skin %d, falling back to 0", skin);
			skin = 0;
		}
		else
		{
			if (!isModelLoaded(skin))
			{
				loadModel(skin);
				skinPinned = true;
			}
			if (!isModelLoaded(skin))
			{
				if (skinPinned)
					releaseModel(skin), skinPinned = false;
				log("remote ped: skin %d failed to load, falling back to 0", skin);
				skin = 0;
			}
		}
	}

	uint8_t* ped = pedOpNew();
	if (!ped)
	{
		if (skinPinned)
			releaseModel(skin);
		return -1;
	}

	auto* player1 = reinterpret_cast<uint8_t*>(playerInfo0) + PlayerInfoSize;
	alignas(16) uint8_t savedPlayer1[PlayerInfoSize];
	alignas(16) uint8_t savedGroup0[PedGroupSize];
	std::memcpy(savedPlayer1, player1, PlayerInfoSize);
	const uint8_t savedGroupActive = pedGroupsActive ? *pedGroupsActive : 0;
	if (pedGroupsBase)
		std::memcpy(savedGroup0, pedGroupsBase, PedGroupSize);
	const float savedTimeScale = timeScalePtr ? *timeScalePtr : 1.0f;
	const float savedDrunk = drunkEffectPtr ? *drunkEffectPtr : 0.0f;

	std::memcpy(player1, slot->info, PlayerInfoSize);
	playerPedCtor(ped, 1);
	std::memcpy(slot->info, player1, PlayerInfoSize);

	std::memcpy(player1, savedPlayer1, PlayerInfoSize);
	if (pedGroupsBase)
		std::memcpy(pedGroupsBase, savedGroup0, PedGroupSize);
	if (pedGroupsActive)
		*pedGroupsActive = savedGroupActive;
	if (timeScalePtr)
		*timeScalePtr = savedTimeScale;
	if (drunkEffectPtr)
		*drunkEffectPtr = savedDrunk;

	// Detach from CWorld::Players[1] into our per-remote CPlayerData and inactive group slot 7.
	*reinterpret_cast<uint8_t**>(ped + 0x5F0) = slot->info + 8;
	*reinterpret_cast<int32_t*>(slot->info + 8 + 0x4C) = 7;
	slot->info[8 + 0x58] = 0;
	slot->info[8 + 0x59] = 0;
	slot->info[0x183] = 255; // m_nMaxHealth: prevent SET_CHAR_HEALTH from clamping to 0
	slot->info[0x184] = 255; // m_nMaxArmour
	slot->info[0x187] = 1;   // m_bCanDoDriveBy: checked by CPed::SetCurrentWeaponInCar
	*reinterpret_cast<float*>(ped + 0x76C) = 100.0f;
	*reinterpret_cast<float*>(ped + 0x770) = 100.0f;
	*reinterpret_cast<int32_t*>(ped + 0x7E0) = 1; // PEDTYPE_PLAYER2 -> Pads[1]
	ped[0xA12] = 100;
	pedSetCreatedBy(ped, 2);

	auto* vtbl = *reinterpret_cast<void***>(ped);
	if (skin != 0)
	{
		reinterpret_cast<void (*)(void*)>(vtbl[0x40 / 8])(ped); // DeleteRwObject
		*reinterpret_cast<uint16_t*>(ped + 0x3A) = 0xFFFF;
		reinterpret_cast<void (*)(void*, uint32_t)>(vtbl[0x30 / 8])(ped, uint32_t(skin)); // SetModelIndex
		if (skinPinned)
			releaseModel(skin);
	}
	else
	{
		std::memcpy(player1, slot->info, PlayerInfoSize);
		*reinterpret_cast<uint8_t**>(player1) = ped;
		command(0x087B, { 1, "vest", "vest", 0 });
		command(0x087B, { 1, "jeansdenim", "jeans", 2 });
		command(0x087B, { 1, "sneakerbincblk", "sneaker", 3 });
		command(0x070D, { 1 });
		std::memcpy(slot->info, player1, PlayerInfoSize);
		std::memcpy(player1, savedPlayer1, PlayerInfoSize);
	}

	if (Matrix* m = matrixOf(ped))
		m->pos = pos;
	entityPreAdd(ped);
	reinterpret_cast<void (*)(void*)>(vtbl[0x18 / 8])(ped); // Add()
	if (!(*reinterpret_cast<uint32_t*>(ped + 0x30) & 0x40004))
		processLogicAdd(ped);

	Pool* pool = *pedPool;
	const int32_t index = int32_t((ped - pool->objects) / 0xB10);
	const int32_t handle = (index << 8) | uint8_t(pool->flags[index]);
	slot->ped = ped;
	slot->inUse = true;
	slot->pad = {};
	slot->prevKeys = 0;
	slot->weaponSkills.fill(0.0f);
	slot->customSkillMask = 0;

	command(0x00A1, { handle, pos.x, pos.y, pos.z - 1.0f });
	command(0x0173, { handle, headingDeg });
	command(0x0223, { handle, 100 });
	return handle;
}

bool setRemotePedSkin(int32_t pedHandle, int32_t skin)
{
	if (pedHandle == -1 || !playerInfo0 || !isValidSkin(skin))
		return false;
	uint8_t* ped = pedPtr(pedHandle);
	RemoteSlot* slot = slotOfPed(ped);
	if (!ped || !slot)
		return false;

	bool skinPinned = false;
	if (!isModelLoaded(skin))
	{
		loadModel(skin);
		skinPinned = true;
	}
	if (!isModelLoaded(skin))
	{
		if (skinPinned)
			releaseModel(skin);
		return false;
	}

	auto* vtbl = *reinterpret_cast<void***>(ped);
	reinterpret_cast<void (*)(void*)>(vtbl[0x40 / 8])(ped); // DeleteRwObject
	*reinterpret_cast<uint16_t*>(ped + 0x3A) = 0xFFFF;
	reinterpret_cast<void (*)(void*, uint32_t)>(vtbl[0x30 / 8])(ped, uint32_t(skin)); // SetModelIndex

	if (skin == 0)
	{
		auto* player1 = reinterpret_cast<uint8_t*>(playerInfo0) + PlayerInfoSize;
		alignas(16) uint8_t savedPlayer1[PlayerInfoSize];
		std::memcpy(savedPlayer1, player1, PlayerInfoSize);
		std::memcpy(player1, slot->info, PlayerInfoSize);
		*reinterpret_cast<uint8_t**>(player1) = ped;
		command(0x087B, { 1, "vest", "vest", 0 });
		command(0x087B, { 1, "jeansdenim", "jeans", 2 });
		command(0x087B, { 1, "sneakerbincblk", "sneaker", 3 });
		command(0x070D, { 1 });
		std::memcpy(slot->info, player1, PlayerInfoSize);
		std::memcpy(player1, savedPlayer1, PlayerInfoSize);
	}
	if (skinPinned)
		releaseModel(skin);
	return *reinterpret_cast<const uint16_t*>(ped + 0x3A) == uint16_t(skin);
}

void destroyRemotePlayerPed(int32_t pedHandle)
{
	if (pedHandle == -1)
		return;
	uint8_t* ped = pedPtr(pedHandle);
	RemoteSlot* slot = slotOfPed(ped);
	command(0x009B, { pedHandle }); // DELETE_CHAR -> RemoveThisPed -> ~CPlayerPed(1)
	if (slot)
	{
		slot->ped = nullptr;
		slot->inUse = false;
		slot->pad = {};
		slot->prevKeys = 0;
		slot->weaponSkills.fill(0.0f);
		slot->customSkillMask = 0;
	}
}

void setRemotePad(int32_t pedHandle, const RemotePadState& state)
{
	if (RemoteSlot* slot = slotOfPed(pedPtr(pedHandle)))
		slot->pad = state;
}

void setRemotePedSkillLevel(int32_t pedHandle, int skillType, uint16_t level)
{
	if (skillType < 0 || skillType >= 11)
		return;
	if (RemoteSlot* slot = slotOfPed(pedPtr(pedHandle)))
	{
		slot->weaponSkills[size_t(skillType)] = float(level);
		slot->customSkillMask |= uint16_t(1u << skillType);
	}
}

void clearRemotePedSkills(int32_t pedHandle)
{
	if (RemoteSlot* slot = slotOfPed(pedPtr(pedHandle)))
	{
		slot->customSkillMask = 0;
		slot->weaponSkills.fill(0.0f);
	}
}

int32_t pedSkinVariationCount(int32_t pedHandle)
{
	uint8_t* ped = pedPtr(pedHandle);
	if (!ped)
		return -1;
	const int32_t skinId = pedModelOf(ped);
	if (skinId == 0)
		return 1;
	uint8_t* actor = pedActorOf(ped);
	if (!actor)
		return -1;
	return variationCountFromData(nextVariationDataOfActor(actor));
}

int32_t skinVariationCount(int32_t skinId)
{
	if (skinId == 0)
		return 1;
	if (!isValidSkin(skinId))
		return -1;
	if (uint8_t* local = pedPtr(localPed()); local && pedModelOf(local) == skinId)
	{
		if (uint8_t* actor = pedActorOf(local))
			return variationCountFromData(nextVariationDataOfActor(actor));
	}
	for (const RemoteSlot& s : remoteSlots)
	{
		if (s.inUse && s.ped && pedModelOf(s.ped) == skinId)
		{
			if (uint8_t* actor = pedActorOf(s.ped))
				return variationCountFromData(nextVariationDataOfActor(actor));
		}
	}
	return -1;
}

bool applyConfiguredSkinVariation(int32_t pedHandle)
{
	uint8_t* ped = pedPtr(pedHandle);
	if (!ped)
		return false;
	const int32_t skinId = pedModelOf(ped);
	if (skinId <= 0)
		return false;
	const int32_t varIdx = config::skinVariation(skinId).value_or(0);
	return applyVariationToPedPtr(ped, varIdx);
}

int32_t refreshSkinVariations(int32_t targetSkinId)
{
	int32_t refreshed = 0;
	auto refreshOne = [&](uint8_t* ped) {
		if (!ped)
			return;
		const int32_t skinId = pedModelOf(ped);
		if (skinId <= 0)
			return;
		if (targetSkinId >= 0 && skinId != targetSkinId)
			return;
		const int32_t varIdx = config::skinVariation(skinId).value_or(0);
		if (applyVariationToPedPtr(ped, varIdx))
			++refreshed;
	};
	refreshOne(pedPtr(localPed()));
	for (const RemoteSlot& s : remoteSlots)
	{
		if (s.inUse && s.ped)
			refreshOne(s.ped);
	}
	return refreshed;
}
}
