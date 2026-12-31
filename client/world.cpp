#include "world.hpp"

#include "custom_models.hpp"
#include "far_objects.hpp"
#include "game.hpp"
#include "gametext.hpp"
#include "log.hpp"
#include "map_cache.hpp"
#include "materials.hpp"
#include "memory.hpp"
#include "minimap_overlay.hpp"
#include "objectselect.hpp"
#include "vehicles.hpp"
#include "world_map.hpp"

#include <safetyhook.hpp>

#include <windows.h>
#undef PlaySound // mmsystem macro

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <mutex>
#include <numbers>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sampde::world
{
namespace
{
	using namespace net;
	using game::command;

	constexpr float DegToRad = std::numbers::pi_v<float> / 180.0f;
	constexpr uint32_t MaxAttachedSlots = 10;
	constexpr int MaxMaterialAppliesPerFrame = 24;
	constexpr int MaxTextMaterialAppliesPerFrame = 2;
	constexpr size_t MaxPinnedObjectModels = 64;
	constexpr uint8_t MaxMaterialRetries = 6;
	constexpr std::array<ULONGLONG, MaxMaterialRetries> MaterialRetryBackoffMs = { 50, 150, 350, 700, 700, 700 };
	constexpr uint8_t MaxAttachedSpawnRetries = 5;

	void ensureModelLoaded(int32_t model)
	{
		if (!game::isModelLoaded(model))
			game::loadModel(model);
	}

	enum class Attach : uint8_t { None, Vehicle, Object, Player };

	struct Object
	{
		int32_t handle = -1;
		int32_t model = 0;
		float drawDistance = 0.0f;
		Vec3 pos, rot;
		Vec3 from, to, rotFrom, rotTo;
		ULONGLONG moveStart = 0;
		float moveMs = 0;
		bool rotate = false;
		Attach attach = Attach::None;
		uint16_t attachTarget = 0xFFFF;
		Vec3 attachOffset, attachRot;
		bool attachSyncRot = true;
		bool attached = false;
		std::array<materials::Slot, materials::MaxSlots> materials {};
		uint16_t materialMask = 0;
		uint16_t appliedMask = 0;
		void* appliedActor = nullptr;
		void* ueActor = nullptr;
		uint8_t materialRetries = 0;
		uint8_t minimapMaterialOverride = 0;
		ULONGLONG nextMaterialRetryAt = 0;
		bool pendingSpawn = false;
		bool modelPinned = false;
		bool noCamCol = false;
		bool collisionSuppressed = false;
		ULONGLONG spawnedAtMs = 0;
		ULONGLONG inRangeSinceMs = 0;
		ULONGLONG requestAt = 0;
		ULONGLONG lastRetryAt = 0;
		uint8_t createdInterior = 0;
		bool everMoved = false;
		bool everAttached = false;
		uint8_t posRotMutations = 0;
		uint32_t cacheHandle = map_cache::kInvalidHandle;
		bool expectCachedMaterials = false;
		bool hiddenForHandoff = false;
		bool handoffCompleted = false;
		uint8_t handoffReadyFrames = 0;
		ULONGLONG handoffStartMs = 0;
		Vec3 clearanceOffset {};
		bool hasTransparentText = false;
		bool isPlanarTextObj = false;
		bool clearanceResolved = false;
		ULONGLONG planarRecheckAt = 0;
		uint8_t clearanceRetries = 0;
	};

	struct AttachedSlot
	{
		bool active = false;
		uint32_t model = 0, bone = 0, color1 = 0, color2 = 0;
		Vec3 offset, rot, scale { 1.0f, 1.0f, 1.0f };
		int32_t handle = -1;
		uint8_t spawnRetries = 0;
		bool modelRequested = false;
		ULONGLONG requestAt = 0;
		ULONGLONG lastRetryAt = 0;
		game::Matrix boneMatrix {}; // for EditAttachedObject
	};

	struct CMatrix
	{
		game::Matrix m {};
		void* rwMatrix = nullptr;
		uint64_t flags = 0;
	};
	static_assert(sizeof(CMatrix) == 0x50);

	struct Pickup
	{
		int32_t handle = -1;
		int32_t model, type;
		Vec3 pos;
		bool waitLeave = false; // type 1 comes back once the player walks off it
		bool pendingSpawn = false;
		bool modelPinned = false;
		ULONGLONG requestAt = 0;
		ULONGLONG lastRetryAt = 0;
	};

	constexpr ULONGLONG MaxModelStreamMs = 12000;
	constexpr ULONGLONG ModelStreamRetryMs = 2000;

	struct Checkpoint
	{
		bool active = false;
		Vec3 pos;
		float size = 0;
		int32_t blip = -1;
		int32_t marker = -1;
	};

	struct GangZone
	{
		bool shown = false;
		bool flashing = false;
		float minX = 0, minY = 0, maxX = 0, maxY = 0;
		uint32_t color = 0;
		uint32_t flashColor = 0;
	};

	struct RadarZone
	{
		float minX, minY, minZ;
		float maxX, maxY, maxZ;
		uint32_t color;
		uint32_t colorBlind;
	};
	static_assert(sizeof(RadarZone) == 32);

	struct RadarZoneArray
	{
		RadarZone* data;
		int32_t num;
		int32_t max;
	};

	constexpr uint16_t MaxGangZones = 1024;
	constexpr float DefaultGravity = 0.008f;

	struct WorldBounds
	{
		bool active = false;
		float xMin = -20000.0f, xMax = 20000.0f;
		float yMin = -20000.0f, yMax = 20000.0f;
	};

	struct Actor
	{
		int32_t ped = -1;
		bool invulnerable = true;
	};

	std::unordered_map<uint16_t, Object> objects;
	std::unordered_map<const uint8_t*, uint16_t> ptrToObjectId;
	std::unordered_map<int32_t, bool> scratchLoadedCache;
	std::vector<uint16_t> scratchPendingSnapshot;
	std::unordered_set<const void*> serverObjectActors;
	std::unordered_set<const uint8_t*> noCamColEntities;
	PendingModelRefCounter pendingModelRefs;
	ModelPinLru pinnedObjectModels(MaxPinnedObjectModels);
	std::unordered_map<uint16_t, std::unordered_set<uint16_t>> objectChildren;
	std::unordered_set<uint16_t> pendingSpawnIds;
	std::unordered_set<uint16_t> movingIds;
	std::unordered_set<uint16_t> pendingMaterialIds;
	std::unordered_set<uint16_t> materialObjectIds;
	std::unordered_set<uint16_t> attachedObjectIds;
	std::unordered_set<uint16_t> nullActorWatchIds;
	std::unordered_set<uint16_t> collisionSuppressedIds;
	std::unordered_set<uint16_t> planarTextObjectIds;
	std::unordered_set<uint16_t> transparentTextObjectIds;
	std::unordered_set<uint16_t> pendingClearanceIds;
	std::unordered_set<uint16_t> pendingHandoffIds;
	ULONGLONG lastModelPollAt = 0;
	ULONGLONG lastActorWatchAt = 0;
	ULONGLONG lastTimeSyncAt = 0;
	ULONGLONG lastPickupPollAt = 0;
	uint8_t lastSyncedHour = 255, lastSyncedMinute = 255;
	uint8_t currentInterior = 0;
	std::unordered_map<uint16_t, std::array<AttachedSlot, MaxAttachedSlots>> attachedSlots;
	std::unordered_map<int32_t, Pickup> pickups;
	WeaponPickupSlots<Pickup> weaponPickups;
	std::unordered_map<uint16_t, Actor> actors;
	std::unordered_set<int32_t> loggedUnbackedModels;
	std::unordered_set<int32_t> loggedNullActorModels;
	int32_t emptyDecisionMaker = -1;
	std::array<int32_t, 100> icons;
	std::array<GangZone, MaxGangZones> gangZones;
	std::mutex gangZoneMutex;
	Checkpoint checkpoint, race;
	WorldBounds bounds;
	ULONGLONG lastBoundsWarn = 0;
	uint8_t hour = 12, minute = 0;
	bool clockRuns;
	struct PendingMissionAudio
	{
		bool active = false;
		bool hasPos = false;
		Vec3 pos {};
		ULONGLONG requestedAt = 0;
	};
	PendingMissionAudio pendingMissionAudio;
	float gravity = DefaultGravity;
	bool disableEnterExits = false;
	Client* netClient;
	int32_t (*pedOf)(uint16_t);

	const float* timeStep;
	SafetyHookInline applyFrictionHook;
	SafetyHookInline entryExitUpdateHook;
	SafetyHookInline cameraToIgnoreHook;
	SafetyHookInline physicalAddHook;
	bool oobCheckStillInWorldPatched = false;

	uint8_t** gameInstance;
	void (*resizeZoneArray)(RadarZoneArray*);
	SafetyHookInline gangOverlayHook;

	int32_t (*getBoneIndex)(void* skeleton, int32_t gtaBoneId);
	int32_t (*getNodeIndex)(void* clump, int32_t boneIndex);
	const void* (*getBoneTransform)(void* clump, void* outTransform, int32_t nodeIndex, int32_t mode);
	void (*matrixFromFTransform)(CMatrix* out, const void* inTransform);
	void (*setMatrixRotate)(CMatrix* out, float rx, float ry, float rz);
	CMatrix* (*mulMatrix)(CMatrix* out, const CMatrix* a, const CMatrix* b);
	void (*setEntityMatrix)(uint8_t* entity, const CMatrix* mat);
	void (*updateRwMatrix)(uint8_t* entity);
	void (*setRwScale)(void* rwObject, const Vec3* scale);

	struct Pool
	{
		uint8_t* objects;
		int8_t* flags;
		int32_t size;
		int32_t firstFree;
	};

	struct RemoveRule
	{
		Vec3 pos;
		float radiusSq;
	};

	Pool** buildingPool;
	Pool** dummyPool;
	Pool** objectPool;
	int32_t* numOccluders = nullptr;
	COccluder* occluders = nullptr;
	struct SavedOccluder
	{
		int32_t index;
		int16_t geom[6];
	};
	std::vector<SavedOccluder> savedOccluders;
	std::unordered_set<int32_t> zeroedOccluderIndices;
	void (*worldRemove)(uint8_t* entity);
	SafetyHookInline entityAddHook;
	uint8_t** saInterface;
	uint8_t* (*gtaMeshStaticClass)();
	uint32_t actorHiddenVtblOffset;
	void (*setActorEnableCollision)(void* actor, bool enable);
	void (*setCullDistance)(void* primComp, float newCullDistance);
	SafetyHookInline entityLinkerRegisterHook;
	SafetyHookInline iplBeginPlayHook;
	SafetyHookInline dynIplBeginPlayHook;
	SafetyHookInline gtaMeshBeginPlayHook;
	SafetyHookInline entityCreateRwHook;
	int inClassicCreateRw = 0;
	int inServerCreateObject = 0;
	std::unordered_map<int32_t, std::vector<RemoveRule>> removeRulesByModel;
	std::vector<RemoveRule> removeAllRules;
	RemoveBounds2D removeAllBounds;
	bool removeDirty = false;
	ULONGLONG removeDirtySince = 0;
	bool hasRemoveRules = false;
	constexpr ULONGLONG RemoveDebounceMs = 180;
	constexpr ULONGLONG ModelPollIntervalMs = 16;
	constexpr ULONGLONG ActorWatchIntervalMs = 250;
	constexpr ULONGLONG TimeSyncIntervalMs = 1000;
	constexpr ULONGLONG PickupPollIntervalMs = 75;

	constexpr uint32_t kInternalFlagsInvalid = (1u << 28) | (1u << 29); // Unreachable | PendingKill
	constexpr uint32_t kObjectFlagsSkip = 0x00000010u | 0x00008000u | 0x00010000u; // RF_ClassDefaultObject | RF_BeginDestroyed | RF_FinishDestroyed

	bool isActorA(const uint8_t* obj, const uint8_t* cls)
	{
		if (!obj || !cls)
			return false;
		const uint8_t* objCls = *reinterpret_cast<uint8_t* const*>(obj + 0x10);
		if (!objCls)
			return false;
		const int32_t clsIdx = *reinterpret_cast<const int32_t*>(cls + 0x38);
		const int32_t objMax = *reinterpret_cast<const int32_t*>(objCls + 0x38);
		if (clsIdx < 0 || clsIdx > objMax)
			return false;
		const auto* const* chain = *reinterpret_cast<const uint8_t* const* const*>(objCls + 0x30);
		return chain && chain[clsIdx] == cls + 0x30;
	}

	uint8_t* findActorExecThunk(const char* name)
	{
		auto* str = mem::findBytes(mem::section(".rdata"), name, std::strlen(name) + 1);
		if (!str)
			return nullptr;
		const auto text = mem::section(".text");
		const auto rdata = mem::section(".rdata");
		for (auto* p = rdata.data(); p + 16 <= rdata.data() + rdata.size(); p += 8)
		{
			if (*reinterpret_cast<uint8_t**>(p) != str)
				continue;
			auto* fn = *reinterpret_cast<uint8_t**>(p + 8);
			if (fn < text.data() || fn >= text.data() + text.size())
				continue;
			static constexpr uint8_t rbxCode[] = { 0x48, 0x8B, 0x43, 0x20 };
			if (mem::findBytes({ fn, 48 }, rbxCode, sizeof(rbxCode)))
				return fn;
		}
		return nullptr;
	}

	Vec3 entityPos(uint8_t* entity)
	{
		if (const auto* mat = game::matrixOf(entity))
			return { mat->pos.x, mat->pos.y, mat->pos.z };
		const auto* p = reinterpret_cast<const float*>(entity + 0x08);
		return { p[0], p[1], p[2] };
	}

	bool matchesRemoveRuleModel(int32_t model, const Vec3& pos)
	{
		const auto matches = [&](const std::vector<RemoveRule>& rules) {
			for (const RemoveRule& r : rules)
			{
				const float dx = pos.x - r.pos.x;
				const float dy = pos.y - r.pos.y;
				const float dz = pos.z - r.pos.z;
				if (dx * dx + dy * dy + dz * dz <= r.radiusSq)
					return true;
			}
			return false;
		};
		if (!removeAllRules.empty() && removeAllBounds.contains(pos.x, pos.y) && matches(removeAllRules))
			return true;
		if (removeRulesByModel.empty())
			return false;
		const auto it = removeRulesByModel.find(model);
		return it != removeRulesByModel.end() && matches(it->second);
	}

	bool matchesRemoveRule(const uint8_t* entity, const Vec3& pos)
	{
		return matchesRemoveRuleModel(*reinterpret_cast<const uint16_t*>(entity + 0x3A), pos);
	}

	bool isLiveActor(const uint8_t* actor)
	{
		return materials::isLiveActor(actor) && (*reinterpret_cast<const uint32_t*>(actor + 0x08) & 0x10u) == 0; // !RF_ClassDefaultObject
	}

	void setActorHidden(void* actor, bool hidden)
	{
		if (!actor || !actorHiddenVtblOffset || !isLiveActor(static_cast<const uint8_t*>(actor)))
			return;
		auto* vtbl = *reinterpret_cast<uint8_t***>(actor);
		reinterpret_cast<void (*)(void*, bool)>(vtbl[actorHiddenVtblOffset / sizeof(void*)])(actor, hidden);
	}

	void hideUEActor(void* actor)
	{
		if (!isLiveActor(static_cast<const uint8_t*>(actor)))
			return;
		setActorHidden(actor, true);
		if (setActorEnableCollision)
			setActorEnableCollision(actor, false);
	}

	bool isServerObjectActor(const uint8_t* actor)
	{
		return actor && serverObjectActors.contains(actor);
	}

	uint8_t* hookedEntityCreateRw(uint8_t* entity)
	{
		++inClassicCreateRw;
		uint8_t* actor = entityCreateRwHook.call<uint8_t*>(entity);
		--inClassicCreateRw;
		// Defense-in-depth for DX11: snapshot CPU vertex positions synchronously at actor creation
		// in addition to the UStaticMesh::InitResources hook before RenderThread frees FPositionVertexBuffer.
		if (actor)
			materials::cacheActorMeshPositions(actor);
		// CObject::Init calls CreateRwObject while m_nObjectType (+0x1B8) is still 1 (GAME_OBJECT);
		// CREATE_OBJECT only sets it to 2 (MISSION_OBJECT) afterwards, so also check inServerCreateObject.
		if (actor && entity && (inServerCreateObject > 0 || ((entity[0x6A] & 7) == 4 && entity[0x1B8] != 1))
			&& gtaMeshStaticClass && isActorA(actor, gtaMeshStaticClass()))
			actor[0x284] |= 0x80;
		return actor;
	}

	bool checkHideUEActor(uint8_t* actor)
	{
		if (!actor || !hasRemoveRules || inClassicCreateRw > 0 || inServerCreateObject > 0)
			return false;
		if ((actor[0x284] & 0x80) != 0) // dynamic actor from classic CEntity (e.g. CreateObject)
			return false;
		const int32_t model = *reinterpret_cast<const int32_t*>(actor + 0x220);
		const uint8_t* root = *reinterpret_cast<const uint8_t* const*>(actor + 0x130);
		if (!root)
			return false;
		const auto* ue = reinterpret_cast<const float*>(root + 0x1D0);
		const Vec3 pos { ue[0] * 0.01f, ue[1] * -0.01f, ue[2] * 0.01f };
		if (!matchesRemoveRuleModel(model, pos) || isServerObjectActor(actor))
			return false;
		hideUEActor(actor);
		return true;
	}

	void hideClassicEntity(uint8_t* entity)
	{
		if (worldRemove)
			worldRemove(entity);
		*reinterpret_cast<uint32_t*>(entity + 0x30) &= ~0x81u; // bUsesCollision | bIsVisible
		hideUEActor(*reinterpret_cast<void**>(entity + 0x20));
	}

	void hookedEntityAdd(uint8_t* entity)
	{
		if (entity && hasRemoveRules && inServerCreateObject == 0)
		{
			const uint8_t type = entity[0x6A] & 7;
			if ((type == 1 || type == 5 || (type == 4 && entity[0x1B8] == 1))
				&& matchesRemoveRule(entity, entityPos(entity)))
			{
				*reinterpret_cast<uint32_t*>(entity + 0x30) &= ~0x81u;
				hideUEActor(*reinterpret_cast<void**>(entity + 0x20));
				return;
			}
		}
		entityAddHook.call<void>(entity);
	}

	uint8_t* hookedEntityLinkerRegister(uint8_t* linker, uint8_t* actor)
	{
		uint8_t* ent = entityLinkerRegisterHook.call<uint8_t*>(linker, actor);
		checkHideUEActor(actor);
		return ent;
	}

	void hookedIplBeginPlay(uint8_t* actor)
	{
		iplBeginPlayHook.call<void>(actor);
		checkHideUEActor(actor);
	}

	void hookedDynIplBeginPlay(uint8_t* actor)
	{
		dynIplBeginPlayHook.call<void>(actor);
		checkHideUEActor(actor);
	}

	void hookedGtaMeshBeginPlay(uint8_t* actor)
	{
		gtaMeshBeginPlayHook.call<void>(actor);
		checkHideUEActor(actor);
	}

	void clearOccludersNear(const Vec3& center)
	{
		if (!numOccluders || !occluders)
			return;
		const int32_t count = std::clamp(*numOccluders, 0, 1000);
		for (int32_t i = 0; i < count; ++i)
		{
			if (zeroedOccluderIndices.contains(i))
				continue;
			COccluder& occ = occluders[i];
			if (!isOccluderInRange(occ, center, OccluderClearRadius))
				continue;
			savedOccluders.push_back({ i, { occ.midX, occ.midY, occ.midZ, occ.widthY, occ.widthX, occ.height } });
			zeroedOccluderIndices.insert(i);
			zeroOccluderGeometry(occ);
		}
	}

	void restoreOccluders()
	{
		if (numOccluders && occluders)
		{
			const int32_t count = std::clamp(*numOccluders, 0, 1000);
			for (const SavedOccluder& s : savedOccluders)
			{
				if (s.index < 0 || s.index >= count)
					continue;
				COccluder& occ = occluders[s.index];
				occ.midX = s.geom[0];
				occ.midY = s.geom[1];
				occ.midZ = s.geom[2];
				occ.widthY = s.geom[3];
				occ.widthX = s.geom[4];
				occ.height = s.geom[5];
			}
		}
		savedOccluders.clear();
		zeroedOccluderIndices.clear();
	}

	void applyRemoveBuildings()
	{
		removeDirty = false;
		for (const RemoveRule& r : removeAllRules)
			clearOccludersNear(r.pos);
		for (const auto& [model, rules] : removeRulesByModel)
			for (const RemoveRule& r : rules)
				clearOccludersNear(r.pos);
		const auto scanPool = [](Pool** poolPtr, size_t stride, bool checkGameObject) {
			Pool* p = poolPtr ? *poolPtr : nullptr;
			if (!p || !p->objects || !p->flags)
				return;
			for (int32_t i = 0; i < p->size; ++i)
			{
				if (p->flags[i] < 0)
					continue;
				uint8_t* entity = p->objects + size_t(i) * stride;
				if (checkGameObject && entity[0x1B8] != 1) // GAME_OBJECT only
					continue;
				if (!matchesRemoveRule(entity, entityPos(entity)))
					continue;
				if (checkGameObject)
				{
					if (uint8_t* dummy = *reinterpret_cast<uint8_t**>(entity + 0x200))
						hideClassicEntity(dummy);
				}
				hideClassicEntity(entity);
			}
		};
		scanPool(buildingPool, 0x70, false);
		scanPool(dummyPool, 0x78, false);
		scanPool(objectPool, 0x248, true);

		if (uint8_t* linker = (saInterface && *saInterface) ? *reinterpret_cast<uint8_t**>(*saInterface + 0xE8) : nullptr)
		{
			const int32_t numBits = *reinterpret_cast<const int32_t*>(linker + 0x50);
			const uint8_t* data = *reinterpret_cast<const uint8_t* const*>(linker + 0x28);
			const uint32_t* secBits = *reinterpret_cast<const uint32_t* const*>(linker + 0x48);
			const uint32_t* bits = secBits ? secBits : reinterpret_cast<const uint32_t*>(linker + 0x38);
			if (data && bits && numBits > 0)
			{
				for (int32_t i = 0; i < numBits; ++i)
				{
					if (!((bits[i >> 5] >> (i & 31)) & 1u))
						continue;
					const uint8_t* entry = data + size_t(i) * 0x38;
					uint8_t* actor = *reinterpret_cast<uint8_t* const*>(entry + 0x08);
					if (!actor || (gtaMeshStaticClass && isActorA(actor, gtaMeshStaticClass()) && (actor[0x284] & 0x80) != 0))
						continue;
					const auto* ue = reinterpret_cast<const float*>(entry + 0x18);
					const int32_t model = *reinterpret_cast<const int32_t*>(entry + 0x24);
					const Vec3 pos { ue[0] * 0.01f, ue[1] * -0.01f, ue[2] * 0.01f };
					if (matchesRemoveRuleModel(model, pos) && !isServerObjectActor(actor))
						hideUEActor(actor);
				}
			}
		}

		// Most IPL/static mesh actors never register in EntityLinker; scan active AGTASMActors via GUObjectArray.
		if (uint8_t*** guobjObjects = materials::guobjObjects();
			guobjObjects && *guobjObjects && materials::guobjNumElements() && gtaMeshStaticClass)
		{
			uint8_t* meshCls = gtaMeshStaticClass();
			const int32_t count = *materials::guobjNumElements();
			uint8_t** chunks = *guobjObjects;
			for (int32_t i = 0; i < count; ++i)
			{
				uint8_t* chunk = chunks[i >> 16];
				if (!chunk)
					continue;
				uint8_t* item = chunk + size_t(i & 0xFFFF) * 0x18;
				if ((*reinterpret_cast<const uint32_t*>(item + 8) & kInternalFlagsInvalid) != 0) // Unreachable | PendingKill
					continue;
				uint8_t* obj = *reinterpret_cast<uint8_t**>(item);
				if (!obj || (*reinterpret_cast<const uint32_t*>(obj + 0x08) & kObjectFlagsSkip) != 0)
					continue;
				if (isActorA(obj, meshCls) && (*reinterpret_cast<const uint8_t*>(obj + 0x5C) & 8u) == 0) // bActorIsBeingDestroyed
					checkHideUEActor(obj);
			}
		}
	}

	uint32_t abgrToFColor(uint32_t abgr)
	{
		return materials::abgrToBgra(abgr);
	}

	void hookedDrawRadarGangOverlay(uint8_t param)
	{
		gangOverlayHook.call<void>(param);
		uint8_t* inst = gameInstance ? *gameInstance : nullptr;
		uint8_t* radar = inst ? *reinterpret_cast<uint8_t**>(inst + 0x128) : nullptr;
		if (!radar || !resizeZoneArray)
			return;
		auto* zones = reinterpret_cast<RadarZoneArray*>(radar + 0x4f0);
		const bool flashPhase = (GetTickCount64() / 500) & 1;
		std::lock_guard lock(gangZoneMutex);
		for (const GangZone& gz : gangZones)
		{
			if (!gz.shown)
				continue;
			const uint32_t col = (gz.flashing && flashPhase) ? gz.flashColor : gz.color;
			const int32_t idx = zones->num++;
			if (zones->num > zones->max)
				resizeZoneArray(zones);
			// DE's UE4 radar maps SA world coords to centimeters with Y inverted.
			zones->data[idx] = { gz.minX * 100.0f, gz.minY * -100.0f, 0.0f, gz.maxX * 100.0f, gz.maxY * -100.0f, 0.0f, col, col };
		}
	}

	void initGangOverlayHook()
	{
		if (gangOverlayHook)
			return;
		uint8_t* drawOverlay = mem::find("48 81 EC 18 01 00 00 84 C9 74 18 48 8B 05 ? ? ? ? 48 8B 88 28 01 00 00");
		gameInstance = reinterpret_cast<uint8_t**>(mem::rip(drawOverlay ? drawOverlay + 14 : nullptr));
		resizeZoneArray = reinterpret_cast<void (*)(RadarZoneArray*)>(
			mem::global("3B 43 0C 7E 0B 48 8B CB E8 ? ? ? ? 8B 43 08 48 8B 0B 48 63 D0", 9));
		if (!drawOverlay || !gameInstance || !resizeZoneArray)
		{
			log("gangzones: radar hook signatures not found (%p %p %p)", drawOverlay, gameInstance, resizeZoneArray);
			return;
		}
		gangOverlayHook = safetyhook::create_inline(drawOverlay, hookedDrawRadarGangOverlay);
		log("gangzones: hooked DrawRadarGangOverlay %p", drawOverlay);
	}

	void hookedApplyFriction(uint8_t* phys)
	{
		if (gravity != DefaultGravity && timeStep)
		{
			const uint32_t flags78 = *reinterpret_cast<uint32_t*>(phys + 0x78);
			const uint32_t flags30 = *reinterpret_cast<uint32_t*>(phys + 0x30);
			if ((flags78 & 2) && !(flags78 & 0x20) && !(flags78 & 0x40) && (flags30 & 1))
				game::moveSpeed(phys)->z += *timeStep * (DefaultGravity - gravity);
		}
		applyFrictionHook.call<void>(phys);
	}

	void hookedEntryExitUpdate()
	{
		if (!disableEnterExits)
			entryExitUpdateHook.call<void>();
	}

	bool hookedCameraToIgnoreThisObject(uint8_t* obj)
	{
		if (obj && noCamColEntities.contains(obj))
			return true;
		return cameraToIgnoreHook.call<bool>(obj);
	}

	bool patchBytes(uint8_t* addr, const uint8_t* bytes, size_t size)
	{
		return mem::patch(addr, bytes, size);
	}

	void hookedPhysicalAdd(uint8_t* entity)
	{
		if (!entity)
			return;
		const Vec3 pos = entityPos(entity);
		if (!isValidPhysicalWorldCoord(pos.x, pos.y))
			return;
		physicalAddHook.call<void>(entity);
	}

	void initWorldHooks()
	{
		if (!applyFrictionHook)
		{
			uint8_t* applyFriction = mem::find("40 53 48 83 EC 60 48 8B D9 0F B6 49 6A");
			timeStep = reinterpret_cast<const float*>(mem::global("F3 0F 10 0D ? ? ? ? F3 0F 10 83 84 00 00 00", 4));
			if (applyFriction && timeStep)
				applyFrictionHook = safetyhook::create_inline(applyFriction, hookedApplyFriction);
			log("gravity: ApplyFriction %p timeStep %p", applyFriction, timeStep);
		}
		if (!entryExitUpdateHook)
		{
			if (uint8_t* eeUpdate = mem::find("48 89 74 24 18 55 57 41 54 41 55 41 57 48 8D 6C 24 80 48 81 EC A0 01 00 00 0F 29 BC 24 80 01 00 00"))
				entryExitUpdateHook = safetyhook::create_inline(eeUpdate, hookedEntryExitUpdate);
			log("enterexits: Update %p", entryExitUpdateHook.target_address());
		}
		if (!getBoneIndex)
		{
			getBoneIndex = reinterpret_cast<decltype(getBoneIndex)>(mem::find("8B 81 40 14 00 00 4C 8B D9 3B 81 6C 14 00 00"));
			getNodeIndex = reinterpret_cast<decltype(getNodeIndex)>(mem::find("48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 30 48 8B 01 48 8B F1"));
			getBoneTransform = reinterpret_cast<decltype(getBoneTransform)>(mem::find("48 8B C4 55 53 56 57 41 54 41 56 41 57 48 8D A8 D8 FE FF FF"));
			matrixFromFTransform = reinterpret_cast<decltype(matrixFromFTransform)>(mem::find("48 83 EC 18 33 C0 0F 29 34 24 89 41 0C"));
			setMatrixRotate = reinterpret_cast<decltype(setMatrixRotate)>(
				mem::find("40 53 48 81 EC 80 00 00 00 0F 29 74 24 70 0F 57 C0 0F 29 7C 24 60 F3 0F 10 C1 44 0F 29 44 24 50 0F 57 C9"));
			mulMatrix = reinterpret_cast<decltype(mulMatrix)>(
				mem::find("33 C0 89 41 0C 89 41 1C 89 41 2C 89 41 3C 48 89 41 40 48 89 41 48 F3 0F 10 12"));
			setEntityMatrix = reinterpret_cast<decltype(setEntityMatrix)>(
				mem::find("48 89 5C 24 08 57 48 83 EC 60 48 8B F9 48 8B DA 48 8B 49 18 48 85 C9"));
			updateRwMatrix = reinterpret_cast<decltype(updateRwMatrix)>(
				mem::find("48 89 5C 24 10 57 48 83 EC 70 48 8B 05 ? ? ? ? 48 33 C4 48 89 44 24 60 48 8B 79 20"));
			setRwScale = reinterpret_cast<decltype(setRwScale)>(
				mem::find("40 55 53 57 48 8D AC 24 60 FF FF FF 48 81 EC A0 01 00 00 48 8B 05 ? ? ? ? 48 33 C4 48 89 45 70"));
			log("attach: bone/matrix %p %p %p %p %p %p %p %p %p", getBoneIndex, getNodeIndex, getBoneTransform, matrixFromFTransform,
				setMatrixRotate, mulMatrix, setEntityMatrix, updateRwMatrix, setRwScale);
		}
		if (!buildingPool)
		{
			buildingPool = reinterpret_cast<Pool**>(mem::global("48 8B 05 ? ? ? ? 4C 2B 00 48 B8 25 49 92 24 49 92 24 49", 3));
			dummyPool = reinterpret_cast<Pool**>(mem::global("48 8B 05 ? ? ? ? 4C 2B 00 48 B8 89 88 88 88 88 88 88 88", 3));
			objectPool = reinterpret_cast<Pool**>(mem::global("4C 8B 05 ? ? ? ? 48 8B CA 48 C1 F9 08 49 8B 40 08 38 14 01 75 ? 48 69 D9 48 02 00 00", 3));
			worldRemove = reinterpret_cast<decltype(worldRemove)>(
				mem::find("40 53 48 83 EC 20 48 8B 01 48 8B D9 FF 50 20 0F B6 43 6A 24 07 2C 02 3C 02 77 0D"));
			if (uint8_t* entityAdd = mem::find("40 53 48 83 EC 30 48 8B 01 48 8D 54 24 20 48 8B D9 FF 50 48"))
				entityAddHook = safetyhook::create_inline(entityAdd, hookedEntityAdd);
			saInterface = reinterpret_cast<uint8_t**>(mem::global("48 8B 05 ? ? ? ? 45 33 F6 48 8B 88 70 01 00 00", 3));
			if (uint8_t* hiddenExec = findActorExecThunk("SetActorHiddenInGame"))
			{
				static constexpr uint8_t pat[] = { 0x0F, 0x95, 0xC2, 0xFF, 0x90 };
				if (uint8_t* m = mem::findBytes({ hiddenExec, 240 }, pat, sizeof(pat)))
					actorHiddenVtblOffset = *reinterpret_cast<uint32_t*>(m + sizeof(pat));
			}
			if (uint8_t* colExec = findActorExecThunk("SetActorEnableCollision"))
			{
				static constexpr uint8_t pat[] = { 0x0F, 0x95, 0xC2, 0xE8 };
				if (uint8_t* m = mem::findBytes({ colExec, 240 }, pat, sizeof(pat)))
					setActorEnableCollision = reinterpret_cast<decltype(setActorEnableCollision)>(mem::rip(m + sizeof(pat)));
			}
			if (uint8_t* cullExec = findActorExecThunk("SetCullDistance"))
			{
				static constexpr uint8_t pat[] = { 0x48, 0x8B, 0xCF, 0xE8 };
				if (uint8_t* m = mem::findBytes({ cullExec, 240 }, pat, sizeof(pat)))
					setCullDistance = reinterpret_cast<decltype(setCullDistance)>(mem::rip(m + sizeof(pat)));
			}
			if (uint8_t* reg = mem::find(
					"48 8B C4 48 89 58 10 48 89 70 18 55 57 41 56 48 8D 68 A1 48 81 EC C0 00 00 00 69 BA AC 02 00 00 39 30 00 00"))
				entityLinkerRegisterHook = safetyhook::create_inline(reg, hookedEntityLinkerRegister);
			if (uint8_t* iplCls = mem::global("48 8B 79 20 48 8B D9 48 85 FF 0F 84 ? ? ? ? E8 ? ? ? ? 48 8B 57 10 4C 8D 40 30", 17))
			{
				static constexpr uint8_t superMov[] = { 0x49, 0x89, 0x43, 0xD8 };
				if (uint8_t* m = mem::findBytes({ iplCls, 128 }, superMov, sizeof(superMov)))
					gtaMeshStaticClass = reinterpret_cast<decltype(gtaMeshStaticClass)>(mem::rip(m - 4));
			}
			if (uint8_t* fn = mem::find("48 89 5C 24 20 57 48 83 EC 20 48 8B F9 E8 ? ? ? ? F6 87 B0 02 00 00 20 74"))
				iplBeginPlayHook = safetyhook::create_inline(fn, hookedIplBeginPlay);
			if (uint8_t* fn = mem::find("40 57 48 83 EC 20 48 8B F9 E8 ? ? ? ? F6 87 B0 02 00 00 20 74"))
				dynIplBeginPlayHook = safetyhook::create_inline(fn, hookedDynIplBeginPlay);
			if (uint8_t* fn = mem::find("40 57 48 83 EC 20 48 8B 01 48 8B F9 FF 90 C8 06 00 00 48 85 C0 0F 84"))
				gtaMeshBeginPlayHook = safetyhook::create_inline(fn, hookedGtaMeshBeginPlay);
			if (uint8_t* fn = mem::find("40 57 48 81 EC D0 00 00 00 48 8B 05 ? ? ? ? 48 33 C4 48 89 84 24 B0 00 00 00 48 8B F9 8B 49 34 F6 C1 20 74 09"))
				entityCreateRwHook = safetyhook::create_inline(fn, hookedEntityCreateRw);
			log("removebuilding: pools %p %p %p remove=%p add=%p ue=%p/%X/%p reg=%p gu=%p/%p cls=%p bp=%p/%p/%p rw=%p",
				buildingPool, dummyPool, objectPool, worldRemove, entityAddHook.target_address(), saInterface,
				actorHiddenVtblOffset, setActorEnableCollision, entityLinkerRegisterHook.target_address(), materials::guobjObjects(),
				materials::guobjNumElements(), gtaMeshStaticClass, iplBeginPlayHook.target_address(),
				dynIplBeginPlayHook.target_address(), gtaMeshBeginPlayHook.target_address(), entityCreateRwHook.target_address());

			// Verified SanAndreas.exe CPools::Initialise initial capacities:
			// PtrNodeSingle=75000, PtrNodeDouble=7500, EntryInfoNode=600 (expanded -> 8192 in custom_models.cpp),
			// Ped=1000, Vehicle=1000, Building=14000, Object=1500 (>= SA-MP 1000 MAX_OBJECTS), Dummy=8500, ColModel=10400.
			log("pools: capacity building=%d dummy=%d object=%d",
				(buildingPool && *buildingPool) ? (*buildingPool)->size : -1,
				(dummyPool && *dummyPool) ? (*dummyPool)->size : -1,
				(objectPool && *objectPool) ? (*objectPool)->size : -1);
		}
		if (!occluders)
		{
			if (uint8_t* occAdd = mem::find(
					"4C 63 05 ? ? ? ? 41 81 F8 E8 03 00 00 0F 8D ? ? ? ? 83 BC 24 88 00 00 00 00 4F 8D 0C C0 F3 0F 10 0D ? ? ? ? 48 8D 15 ? ? ? ?"))
			{
				numOccluders = reinterpret_cast<int32_t*>(mem::rip(occAdd + 3));
				uint8_t* imgBase = mem::rip(occAdd + 43);
				if (imgBase && occAdd[0x4F] == 0x66 && occAdd[0x50] == 0x42 && occAdd[0x51] == 0x89
					&& occAdd[0x52] == 0x84 && occAdd[0x53] == 0x4A)
				{
					const uint32_t rva = *reinterpret_cast<const uint32_t*>(occAdd + 0x54);
					occluders = reinterpret_cast<COccluder*>(imgBase + rva);
				}
			}
			log("removebuilding: COcclusion num=%p(%d) arr=%p",
				numOccluders, numOccluders ? *numOccluders : -1, occluders);
		}
		if (!cameraToIgnoreHook)
		{
			if (uint8_t* fn = mem::find(
					"40 53 48 83 EC 20 48 8B D9 0F BF 49 3A E8 ? ? ? ? 84 C0 75 45 80 3D ? ? ? ? 0A 48 8B 83 DC 01 00 00 0F 92 C2 0F B6 48 1E"))
				cameraToIgnoreHook = safetyhook::create_inline(fn, hookedCameraToIgnoreThisObject);
			log("objects: CameraToIgnoreThisObject %p", cameraToIgnoreHook.target_address());
		}
		if (!physicalAddHook)
		{
			uint8_t* physAdd = mem::find(
				"41 56 48 81 EC 90 08 00 00 48 8B 05 ? ? ? ? 48 33 C4 48 89 84 24 60 08 00 00 F7 41 30 00 01 00 00");
			uint8_t* guard = mem::find(
				"8D 42 78 89 4C 24 38 3D F0 00 00 00 0F 87 ? ? ? ? 41 8D 44 24 78 3D F0 00 00 00 0F 87 ? ? ? ? "
				"41 8D 45 78 3D F0 00 00 00 0F 87 ? ? ? ? 8D 41 78 3D F0 00 00 00 0F 87 ? ? ? ?");
			int patched = 0;
			if (physAdd)
				physicalAddHook = safetyhook::create_inline(physAdd, hookedPhysicalAdd);
			// Only NOP the 4 ja instructions if the finite-bounds hook is active so NaN/huge coords stay guarded.
			// Preserve guard+3..6 (89 4C 24 38: mov [rsp+38h], ecx).
			if (physicalAddHook && guard && guard[3] == 0x89 && guard[4] == 0x4C && guard[5] == 0x24 && guard[6] == 0x38)
			{
				static constexpr size_t kGuardJumpOffsets[4] = { 12, 28, 43, 57 };
				bool allJa = true;
				for (size_t off : kGuardJumpOffsets)
					if (guard[off] != 0x0F || guard[off + 1] != 0x87)
						allJa = false;
				if (allJa)
				{
					static constexpr uint8_t kNops[6] = { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 };
					for (size_t off : kGuardJumpOffsets)
						if (patchBytes(guard + off, kNops, sizeof(kNops)))
							++patched;
				}
			}
			log("world: CPhysical::Add OOB hook=%p patched=%d/4",
				reinterpret_cast<void*>(physicalAddHook.target_address()), patched);
		}
		if (!oobCheckStillInWorldPatched)
		{
			uint8_t* xyBounds = mem::find(
				"F3 0F 10 0D ? ? ? ? F3 0F 58 F4 F3 0F 5C E0 0F 2F D9 72 22 F3 0F 10 05 ? ? ? ? "
				"44 0F 2F C0 77 14 0F 2F E9 72 0F 0F 2F F8 77 0A 0F 2F E1");
			uint8_t* patchedAt = nullptr;
			if (xyBounds && xyBounds[0] == 0xF3 && xyBounds[1] == 0x0F && xyBounds[2] == 0x10 && xyBounds[3] == 0x0D)
			{
				// jmp short +0x58 -> skips +-1048576.0 cm XY check (0x14300595F + 2 + 0x58 == 0x1430059B9), leaving KillZ intact.
				static constexpr uint8_t kSkipXyCheck[2] = { 0xEB, 0x58 };
				if (patchBytes(xyBounds, kSkipXyCheck, sizeof(kSkipXyCheck)))
				{
					oobCheckStillInWorldPatched = true;
					patchedAt = xyBounds;
				}
			}
			log("world: UE4 CheckStillInWorld XY bounds patched=%p", patchedAt);
		}
	}

	void enforceBounds(ULONGLONG now)
	{
		if (!bounds.active)
			return;
		const int32_t ped = game::localPed();
		int32_t car = -1, driver = -1;
		uint8_t* ent = nullptr;
		if (command(0x00DF, { ped })) // IS_CHAR_IN_ANY_CAR
		{
			command(0x03C0, { ped, &car }); // GET_CAR_CHAR_IS_USING
			if (car != -1 && (command(0x046C, { car, &driver }), driver == ped)) // GET_DRIVER_OF_CAR
				ent = game::vehiclePtr(car);
		}
		else
		{
			ent = game::pedPtr(ped);
		}
		game::Matrix* m = game::matrixOf(ent);
		if (!m)
			return;
		game::Vec* vel = game::moveSpeed(ent);
		bool outside = false;
		if (m->pos.x > bounds.xMax)
			vel->x = -0.3f, m->pos.x = std::min(m->pos.x, bounds.xMax + 0.5f), outside = true;
		else if (m->pos.x < bounds.xMin)
			vel->x = 0.3f, m->pos.x = std::max(m->pos.x, bounds.xMin - 0.5f), outside = true;
		if (m->pos.y > bounds.yMax)
			vel->y = -0.3f, m->pos.y = std::min(m->pos.y, bounds.yMax + 0.5f), outside = true;
		else if (m->pos.y < bounds.yMin)
			vel->y = 0.3f, m->pos.y = std::max(m->pos.y, bounds.yMin - 0.5f), outside = true;
		if (outside && now - lastBoundsWarn >= 500)
			lastBoundsWarn = now, gametext::show(4, 1000, "~r~Stay within the world boundaries");
	}

	void removeBlip(int32_t& blip)
	{
		if (blip != -1)
			command(0x0164, { blip }); // REMOVE_BLIP
		blip = -1;
	}

	void placeObject(Object& o)
	{
		if (o.handle == -1)
			return;
		command(0x01BC, { o.handle, o.pos.x + o.clearanceOffset.x, o.pos.y + o.clearanceOffset.y, o.pos.z + o.clearanceOffset.z }); // SET_OBJECT_COORDINATES
		command(0x0453, { o.handle, o.rot.x, o.rot.y, o.rot.z }); // SET_OBJECT_ROTATION
	}

	void pinPendingModel(int32_t model)
	{
		pendingModelRefs.add(model);
	}

	void releasePendingModel(int32_t model)
	{
		if (pendingModelRefs.release(model) && !pinnedObjectModels.contains(model))
			game::releaseModel(model);
	}

	void releaseModelIfUnpinned(int32_t model)
	{
		if (pendingModelRefs.count(model) == 0 && !pinnedObjectModels.contains(model))
			game::releaseModel(model);
	}

	void pinObjectModelLru(int32_t model, bool hadPendingRequest)
	{
		const auto pin = pinnedObjectModels.touch(model);
		if (pin.inserted && !hadPendingRequest)
			game::requestModel(model);
		if (pin.evicted)
			releaseModelIfUnpinned(*pin.evicted);
	}

	void setObjectUeActor(Object& o, void* actor)
	{
		if (o.ueActor == actor)
			return;
		if (o.ueActor)
			serverObjectActors.erase(o.ueActor);
		o.ueActor = actor;
		if (actor)
		{
			serverObjectActors.insert(actor);
			materials::cacheActorMeshPositions(actor);
			// Re-evaluate nearby transparent text objects when a static backing mesh finishes streaming in.
			if (!o.hasTransparentText && !transparentTextObjectIds.empty())
			{
				const ULONGLONG recheckAt = GetTickCount64() + 50;
				constexpr float RadiusSq = 20.0f * 20.0f;
				for (uint16_t pid : transparentTextObjectIds)
				{
					const auto pit = objects.find(pid);
					if (pit == objects.end() || !pit->second.hasTransparentText)
						continue;
					Object& po = pit->second;
					const bool hasOffset = std::fabs(po.clearanceOffset.x) > 1e-4f
						|| std::fabs(po.clearanceOffset.y) > 1e-4f
						|| std::fabs(po.clearanceOffset.z) > 1e-4f;
					if (hasOffset && po.clearanceResolved && !po.isPlanarTextObj)
						continue;
					const Vec3& p = po.pos;
					const float dx = p.x - o.pos.x;
					const float dy = p.y - o.pos.y;
					const float dz = p.z - o.pos.z;
					if (dx * dx + dy * dy + dz * dz <= RadiusSq)
					{
						po.clearanceRetries = 0;
						po.clearanceResolved = false;
						po.planarRecheckAt = recheckAt;
						pendingClearanceIds.insert(pid);
					}
				}
			}
		}
	}

	void applyObjectDrawDistance(const Object& o, uint8_t* actor)
	{
		if (!actor || !isLiveActor(actor))
			return;
		const float cullCm = effectiveObjectCullDistanceCm(o.drawDistance);
		const bool disableShadows = (objects.size() > 200) || (o.drawDistance > 0.0f && o.drawDistance < 80.0f);
		if ((!setCullDistance || cullCm <= 0.0f) && !disableShadows)
			return;
		if (uint8_t* meshComp = materials::findMeshComp(actor))
		{
			if (setCullDistance && cullCm > 0.0f)
				setCullDistance(meshComp, cullCm);
			if (disableShadows)
				materials::setPrimitiveCastShadow(meshComp, false);
		}
	}

	bool isObjectMinimapInvisible(const Object& o)
	{
		if (o.materialMask == 0)
			return false;
		for (uint8_t slotIdx = 0; slotIdx < materials::MaxSlots; ++slotIdx)
		{
			if ((o.materialMask & uint16_t(1u << slotIdx)) == 0)
				continue;
			const materials::Slot& slot = o.materials[slotIdx];
			if (!minimap_overlay::isInvisibleTextureSlot(
					slot.type == materials::Slot::Type::Texture, slot.txd, slot.tex, slot.abgr))
				return false;
		}
		return true;
	}

	uint8_t computeMinimapMaterialOverride(const Object& o)
	{
		if (o.materialMask == 0)
			return 0;
		uint8_t counts[static_cast<size_t>(minimap_overlay::SurfaceClass::Count)] {};
		uint8_t slot0Class = 0;
		for (uint8_t slotIdx = 0; slotIdx < materials::MaxSlots; ++slotIdx)
		{
			if ((o.materialMask & uint16_t(1u << slotIdx)) == 0)
				continue;
			const materials::Slot& slot = o.materials[slotIdx];
			if (slot.type != materials::Slot::Type::Texture)
				continue;
			if (minimap_overlay::isInvisibleTextureSlot(true, slot.txd, slot.tex, slot.abgr))
				continue;
			const uint8_t cls = static_cast<uint8_t>(minimap_overlay::classifyMaterialTextureToken(slot.txd, slot.tex));
			if (cls != 0 && cls < static_cast<uint8_t>(minimap_overlay::SurfaceClass::Count))
			{
				if (slotIdx == 0)
					slot0Class = cls;
				++counts[cls];
			}
		}
		if (slot0Class != 0)
			return slot0Class;
		uint8_t bestCls = 0;
		uint8_t bestCount = 0;
		for (uint8_t c = 1; c < static_cast<uint8_t>(minimap_overlay::SurfaceClass::Count); ++c)
		{
			if (counts[c] > bestCount || (counts[c] == bestCount && counts[c] > 0 && c > bestCls))
			{
				bestCount = counts[c];
				bestCls = c;
			}
		}
		return bestCls;
	}

	void syncObjectAttachment(Object& o);
	Vec3 localPos();

	bool lastSpawned = false;

	void harvestModelMesh(int32_t model, uint8_t* actor)
	{
		if (!actor)
			return;
		if (uint8_t* comp = materials::findStaticMeshComp(actor))
		{
			if (uint8_t* mesh = materials::staticMeshOfComp(comp))
				far_objects::registerModelMesh(model, mesh);
		}
	}

	bool hasReadyRenderableMesh(int32_t model, uint8_t* actor)
	{
		if (!actor || !isLiveActor(actor))
			return false;
		if (uint8_t* comp = materials::findStaticMeshComp(actor))
		{
			if (uint8_t* mesh = materials::staticMeshOfComp(comp))
			{
				far_objects::registerModelMesh(model, mesh);
				return true;
			}
			return false;
		}
		return materials::findMeshComp(actor) != nullptr;
	}

	void beginLiveVisualHandoff(uint16_t id, Object& o, uint8_t* actor, ULONGLONG now)
	{
		const bool hasFarProxy = (o.cacheHandle != map_cache::kInvalidHandle)
			&& far_objects::isHandleActive(o.cacheHandle);
		const bool needsMats = (o.materialMask != 0 && (o.appliedMask & o.materialMask) != o.materialMask)
			|| o.expectCachedMaterials;
		if (!hasFarProxy && !needsMats)
		{
			if (o.cacheHandle != map_cache::kInvalidHandle && !o.handoffCompleted)
			{
				o.handoffCompleted = true;
				map_cache::onLiveActorReady(o.cacheHandle);
			}
			return;
		}
		if (o.cacheHandle != map_cache::kInvalidHandle)
			far_objects::onLiveObjectBound(o.cacheHandle, false, now);
		if (actor)
		{
			setActorHidden(actor, true);
			o.hiddenForHandoff = true;
		}
		if (o.handoffStartMs == 0)
			o.handoffStartMs = now;
		o.handoffReadyFrames = 0;
		pendingHandoffIds.insert(id);
	}

	bool isObjectStaticEligible(const Object& o)
	{
		if (o.attach != Attach::None || o.attached || o.everAttached)
			return false;
		if (o.moveStart != 0 || o.everMoved || o.posRotMutations >= 2)
			return false;
		if (o.model == 19300) // SA-MP invisible placeholder
			return false;
		return true;
	}

	bool finalizeObjectSpawn(uint16_t id, Object& o)
	{
		const int32_t spawnModel = custom_models::objectSpawnModel(o.model);
		++inServerCreateObject;
		command(0x0107, { spawnModel, o.pos.x, o.pos.y, o.pos.z, &o.handle }); // CREATE_OBJECT
		if (o.handle == -1)
		{
			--inServerCreateObject;
			const bool release = o.modelPinned;
			o.modelPinned = false;
			o.pendingSpawn = false;
			pendingSpawnIds.erase(id);
			if (release)
				releasePendingModel(spawnModel);
			log("object %u: CREATE_OBJECT failed (model %d)", id, o.model);
			return false;
		}
		o.pendingSpawn = false;
		pendingSpawnIds.erase(id);
		o.spawnedAtMs = GetTickCount64();
		placeObject(o);
		if (uint8_t* objPtr = game::objectPtr(o.handle))
		{
			ptrToObjectId[objPtr] = id;
			if (o.noCamCol)
				noCamColEntities.insert(objPtr);
			if (currentInterior != 0)
				objPtr[0x57] = currentInterior; // CEntity::m_nAreaCode
			if (uint8_t* actor = *reinterpret_cast<uint8_t**>(objPtr + 0x20))
			{
				setObjectUeActor(o, actor);
				if (gtaMeshStaticClass && isActorA(actor, gtaMeshStaticClass()))
					actor[0x284] |= 0x80;
				applyObjectDrawDistance(o, actor);
				harvestModelMesh(o.model, actor);
				beginLiveVisualHandoff(id, o, actor, o.spawnedAtMs);
			}
			else
			{
				// UE4 creates *(objPtr + 0x20) asynchronously on a subsequent tick after CREATE_OBJECT;
				// watch this object in tickObjects() and only suppress collision if still null after 1.5s.
				nullActorWatchIds.insert(id);
			}
		}
		--inServerCreateObject;
		const bool hadPendingPin = o.modelPinned;
		pinObjectModelLru(spawnModel, hadPendingPin);
		if (hadPendingPin)
		{
			o.modelPinned = false;
			releasePendingModel(spawnModel);
		}
		if (o.materialMask != 0)
		{
			materialObjectIds.insert(id);
			if (o.appliedMask != o.materialMask)
				pendingMaterialIds.insert(id);
		}
		syncObjectAttachment(o);
		minimap_overlay::markObjectsDirty();
		return true;
	}

	void detachObject(Object& o)
	{
		if (!o.attached || o.handle == -1)
			return;
		if (uint8_t* objPtr = game::objectPtr(o.handle))
			*reinterpret_cast<uint32_t*>(objPtr + 0x78) &= ~0x40u;
		command(0x0682, { o.handle, o.pos.x, o.pos.y, o.pos.z, 1 }); // DETACH_OBJECT
		o.attached = false;
	}

	void syncObjectAttachment(Object& o)
	{
		if (o.handle == -1 || o.attach == Attach::None)
			return;
		int32_t targetHandle = -1;
		uint8_t* targetPtr = nullptr;
		if (o.attach == Attach::Vehicle)
			targetHandle = vehicles::handleOf(o.attachTarget), targetPtr = game::vehiclePtr(targetHandle);
		else if (o.attach == Attach::Player)
			targetHandle = pedOf ? pedOf(o.attachTarget) : -1, targetPtr = game::pedPtr(targetHandle);
		else if (const auto it = objects.find(o.attachTarget); it != objects.end())
			targetHandle = it->second.handle, targetPtr = game::objectPtr(targetHandle);

		uint8_t* objPtr = game::objectPtr(o.handle);
		if (o.attached)
		{
			if (objPtr && targetPtr && *reinterpret_cast<uint8_t**>(objPtr + 0x160) == targetPtr)
				return;
			detachObject(o);
		}
		if (!targetPtr || targetHandle == -1)
			return;

		if (o.attach == Attach::Vehicle)
		{
			command(0x0382, { o.handle, 0 }); // SET_OBJECT_COLLISION
			command(0x0681, { o.handle, targetHandle, o.attachOffset.x, o.attachOffset.y, o.attachOffset.z, o.attachRot.x, o.attachRot.y, o.attachRot.z }); // ATTACH_OBJECT_TO_CAR
		}
		else if (o.attach == Attach::Player)
		{
			command(0x0382, { o.handle, 0 }); // SET_OBJECT_COLLISION
			command(0x069B, { o.handle, targetHandle, o.attachOffset.x, o.attachOffset.y, o.attachOffset.z, o.attachRot.x, o.attachRot.y, o.attachRot.z }); // ATTACH_OBJECT_TO_CHAR
		}
		else
		{
			if (!o.attachSyncRot && objPtr)
				*reinterpret_cast<uint32_t*>(objPtr + 0x78) |= 0x40;
			command(0x069A, { o.handle, targetHandle, o.attachOffset.x, o.attachOffset.y, o.attachOffset.z, o.attachRot.x, o.attachRot.y, o.attachRot.z }); // ATTACH_OBJECT_TO_OBJECT
		}
		o.attached = true;
	}

	void destroyObject(uint16_t id, map_cache::DestroyReason reason = map_cache::DestroyReason::ServerRpc)
	{
		const auto it = objects.find(id);
		if (it == objects.end())
			return;
		if (const auto cit = objectChildren.find(id); cit != objectChildren.end())
		{
			for (uint16_t cid : cit->second)
				if (const auto oit = objects.find(cid); oit != objects.end())
					detachObject(oit->second);
			objectChildren.erase(cit);
		}
		Object& o = it->second;
		const uint32_t cacheHandle = o.cacheHandle;
		o.cacheHandle = map_cache::kInvalidHandle;
		if (o.attach == Attach::Object)
		{
			if (const auto pit = objectChildren.find(o.attachTarget); pit != objectChildren.end())
			{
				pit->second.erase(id);
				if (pit->second.empty())
					objectChildren.erase(pit);
			}
		}
		detachObject(o);
		if (o.handle != -1)
		{
			if (uint8_t* objPtr = game::objectPtr(o.handle))
			{
				if (const auto pit = ptrToObjectId.find(objPtr); pit != ptrToObjectId.end() && pit->second == id)
					ptrToObjectId.erase(pit);
				noCamColEntities.erase(objPtr);
				if (void* actor = *reinterpret_cast<void**>(objPtr + 0x20))
					serverObjectActors.erase(actor);
			}
			command(0x0108, { o.handle }); // DELETE_OBJECT
		}
		setObjectUeActor(o, nullptr);
		pendingSpawnIds.erase(id);
		movingIds.erase(id);
		pendingMaterialIds.erase(id);
		materialObjectIds.erase(id);
		attachedObjectIds.erase(id);
		nullActorWatchIds.erase(id);
		collisionSuppressedIds.erase(id);
		planarTextObjectIds.erase(id);
		transparentTextObjectIds.erase(id);
		pendingClearanceIds.erase(id);
		pendingHandoffIds.erase(id);
		const bool release = o.pendingSpawn && o.modelPinned;
		const int32_t spawnModel = custom_models::objectSpawnModel(o.model);
		objects.erase(it);
		if (cacheHandle != map_cache::kInvalidHandle)
			map_cache::onLiveDestroyObject(cacheHandle, reason, lastSpawned, localPos(), currentInterior, GetTickCount64());
		minimap_overlay::markObjectsDirty();
		if (release)
			releasePendingModel(spawnModel);
	}

	void clearSlot(AttachedSlot& s)
	{
		if (s.handle != -1)
			command(0x0108, { s.handle }); // DELETE_OBJECT
		const bool release = s.modelRequested;
		const int32_t spawnModel = custom_models::objectSpawnModel(int32_t(s.model));
		s = {};
		if (release)
			releasePendingModel(spawnModel);
	}

	void spawnPickup(Pickup& p, ULONGLONG now = 0)
	{
		if (p.type == 0)
			return;
		// Types 1, 23 (non-disappearing) and 14 (vehicle-only) use native type 1 (PICKUP_IN_SHOP) so GTA SA renders
		// them without collecting, hiding, or playing a sound; proximity is handled in tickPickups.
		static constexpr int32_t Native[] = { 2, 3, 4, 5, 8, 15, 19, 22 };
		int32_t type = 3;
		if (p.type == 1 || p.type == 14 || p.type == 23)
			type = 1;
		else if (std::ranges::find(Native, p.type) != std::end(Native))
			type = p.type;
		if (!game::isModelLoaded(p.model))
		{
			if (!now)
				now = GetTickCount64();
			game::requestModel(p.model);
			if (!p.modelPinned)
				pinPendingModel(p.model);
			p.pendingSpawn = true;
			p.modelPinned = true;
			p.requestAt = now;
			p.lastRetryAt = now;
			return;
		}
		const bool release = p.modelPinned;
		p.pendingSpawn = false;
		p.modelPinned = false;
		command(0x0213, { p.model, type, p.pos.x, p.pos.y, p.pos.z, &p.handle }); // CREATE_PICKUP
		if (release)
			releasePendingModel(p.model);
	}

	void destroyPickup(int32_t id)
	{
		const auto it = pickups.find(id);
		if (it == pickups.end())
			return;
		const bool release = it->second.handle == -1 && it->second.pendingSpawn && it->second.modelPinned;
		const int32_t model = it->second.model;
		if (it->second.handle != -1)
			command(0x0215, { it->second.handle }); // REMOVE_PICKUP
		pickups.erase(it);
		if (release)
			releasePendingModel(model);
	}

	void destroyWeaponPickup(uint8_t slot)
	{
		Pickup removed {};
		if (!weaponPickups.erase(slot, &removed))
			return;
		const bool release = removed.handle == -1 && removed.pendingSpawn && removed.modelPinned;
		if (removed.handle != -1)
			command(0x0215, { removed.handle }); // REMOVE_PICKUP
		if (release)
			releasePendingModel(removed.model);
	}

	void destroyActor(uint16_t id)
	{
		const auto it = actors.find(id);
		if (it == actors.end())
			return;
		if (it->second.ped != -1)
			command(0x009B, { it->second.ped }); // DELETE_CHAR
		actors.erase(it);
	}

	void clearCheckpoint(Checkpoint& cp)
	{
		removeBlip(cp.blip);
		if (cp.marker != -1)
			command(0x06D6, { cp.marker }); // DELETE_CHECKPOINT
		cp = {};
	}

	Vec3 localPos()
	{
		Vec3 p;
		command(0x00A0, { game::localPed(), &p.x, &p.y, &p.z });
		return p;
	}

	float lerp(float a, float b, float t) { return a + (b - a) * t; }

	bool readMaterial(BitStream& bs, uint8_t& index, materials::Slot& slot)
	{
		uint8_t type = 0;
		if (!bs.Read(type) || !bs.Read(index))
			return false;
		if (type == 1)
		{
			slot = {};
			slot.type = materials::Slot::Type::Texture;
			return bs.Read(slot.model) && readStr<uint8_t>(bs, slot.txd) && readStr<uint8_t>(bs, slot.tex)
				&& bs.Read(slot.abgr);
		}
		if (type == 2)
		{
			uint8_t bold = 0;
			slot = {};
			slot.type = materials::Slot::Type::Text;
			const bool ok = bs.Read(slot.materialSize) && readStr<uint8_t>(bs, slot.font) && bs.Read(slot.fontSize)
				&& bs.Read(bold) && bs.Read(slot.fontArgb) && bs.Read(slot.bgArgb) && bs.Read(slot.align)
				&& readCompressedStr(bs, slot.text);
			slot.bold = bold != 0;
			return ok;
		}
		return false;
	}

	bool evaluatePlanarClearance(uint16_t id, Object& o)
	{
		if (o.handle == -1 || !o.hasTransparentText || o.attach != Attach::None || o.attached || o.moveStart != 0)
			return true;
		uint8_t* objPtr = game::objectPtr(o.handle);
		if (!objPtr)
			return false;
		const float basePos[3] { o.pos.x, o.pos.y, o.pos.z };
		constexpr size_t MaxNearby = 64;
		constexpr float NearbyRadiusSq = 20.0f * 20.0f;
		uint8_t* nearby[MaxNearby] {};
		size_t nearbyCount = 0;
		bool anyNearbyUnmaterialized = false;
		for (const auto& [oid, other] : objects)
		{
			if (oid == id || other.isPlanarTextObj || other.hasTransparentText)
				continue;
			const float dx = other.pos.x - o.pos.x;
			const float dy = other.pos.y - o.pos.y;
			const float dz = other.pos.z - o.pos.z;
			if (dx * dx + dy * dy + dz * dz > NearbyRadiusSq)
				continue;
			if (other.pendingSpawn || other.handle == -1)
			{
				anyNearbyUnmaterialized = true;
				continue;
			}
			if (uint8_t* otherPtr = game::objectPtr(other.handle))
			{
				if (!*reinterpret_cast<void**>(otherPtr + 0x20))
					anyNearbyUnmaterialized = true;
				if (nearbyCount < MaxNearby)
					nearby[nearbyCount++] = otherPtr;
			}
		}
		float newOff[3] {};
		bool isPlanar = false;
		const bool resolved = materials::computePlanarTextClearanceOffset(objPtr, basePos, nearby, nearbyCount, newOff, isPlanar);
		if (isPlanar && !o.isPlanarTextObj)
		{
			o.isPlanarTextObj = true;
			planarTextObjectIds.insert(id);
		}
		if (!resolved)
			return false;
		const bool hasNewOff = std::fabs(newOff[0]) > 1e-4f
			|| std::fabs(newOff[1]) > 1e-4f
			|| std::fabs(newOff[2]) > 1e-4f;
		if (!hasNewOff && anyNearbyUnmaterialized && isPlanar)
			return false;
		if (std::fabs(newOff[0] - o.clearanceOffset.x) > 1e-4f
			|| std::fabs(newOff[1] - o.clearanceOffset.y) > 1e-4f
			|| std::fabs(newOff[2] - o.clearanceOffset.z) > 1e-4f)
		{
			o.clearanceOffset = { newOff[0], newOff[1], newOff[2] };
			placeObject(o);
		}
		o.clearanceResolved = true;
		return true;
	}

	void applyObjectMaterials(uint16_t id, Object& o, ULONGLONG now, int& matBudget, int& textBudget)
	{
		if ((matBudget <= 0 && textBudget <= 0) || !o.materialMask)
			return;
		uint8_t* objPtr = game::objectPtr(o.handle);
		void* actor = objPtr ? *reinterpret_cast<void**>(objPtr + 0x20) : nullptr;
		if (!actor)
			return;
		setObjectUeActor(o, actor);
		if (actor != o.appliedActor)
		{
			o.appliedActor = actor;
			o.appliedMask = 0;
			o.materialRetries = 0;
			o.nextMaterialRetryAt = 0;
		}
		const uint64_t actorAgeMs = (o.spawnedAtMs > 0 && now >= o.spawnedAtMs) ? (now - o.spawnedAtMs) : 0;
		bool appliedTransparentText = false;
		for (uint8_t i = 0; i < materials::MaxSlots && (matBudget > 0 || textBudget > 0); ++i)
		{
			const uint16_t bit = uint16_t(1u << i);
			if (!(o.materialMask & bit) || (o.appliedMask & bit))
				continue;
			const bool isText = o.materials[i].type == materials::Slot::Type::Text;
			if (isText)
			{
				if (textBudget <= 0)
					continue;
				--textBudget;
			}
			else
			{
				if (matBudget <= 0)
					continue;
				--matBudget;
			}
			const materials::ApplyResult res = materials::apply(objPtr, i, o.materials[i], o.model, actorAgeMs);
			if (res == materials::ApplyResult::Applied || res == materials::ApplyResult::PermanentFail)
			{
				o.appliedMask |= bit;
				o.materialRetries = 0;
				o.nextMaterialRetryAt = 0;
				if (res == materials::ApplyResult::Applied && isText
					&& materials::effectiveMaterialTextBgArgb(o.materials[i].bgArgb) == 0)
					appliedTransparentText = true;
			}
			else
			{
				if (++o.materialRetries >= MaxMaterialRetries)
				{
					log("object material: model %d slot %u exhausted %u retries", o.model, i, MaxMaterialRetries);
					o.appliedMask = o.materialMask;
					o.nextMaterialRetryAt = 0;
				}
				else
				{
					const size_t backoffIdx = std::min<size_t>(o.materialRetries - 1, MaterialRetryBackoffMs.size() - 1);
					o.nextMaterialRetryAt = now + MaterialRetryBackoffMs[backoffIdx];
				}
				break;
			}
		}
		if (appliedTransparentText)
		{
			o.hasTransparentText = true;
			o.clearanceResolved = false;
			o.clearanceRetries = 0;
			transparentTextObjectIds.insert(id);
			evaluatePlanarClearance(id, o);
			o.planarRecheckAt = now + 250;
			pendingClearanceIds.insert(id);
		}
	}

	void onObjectUeActorReady(uint16_t id, Object& o, uint8_t* actor, bool queueMaterials, ULONGLONG now)
	{
		setObjectUeActor(o, actor);
		if (gtaMeshStaticClass && isActorA(actor, gtaMeshStaticClass()))
			actor[0x284] |= 0x80;
		applyObjectDrawDistance(o, actor);
		harvestModelMesh(o.model, actor);
		beginLiveVisualHandoff(id, o, actor, now);
		if (o.materialMask != 0 && queueMaterials)
			pendingMaterialIds.insert(id);
	}

	void tickPendingHandoffs(ULONGLONG now)
	{
		if (pendingHandoffIds.empty())
			return;
		for (auto it = pendingHandoffIds.begin(); it != pendingHandoffIds.end(); )
		{
			const auto oit = objects.find(*it);
			if (oit == objects.end() || oit->second.handle == -1)
			{
				it = pendingHandoffIds.erase(it);
				continue;
			}
			Object& o = oit->second;
			uint8_t* objPtr = game::objectPtr(o.handle);
			uint8_t* actor = objPtr ? *reinterpret_cast<uint8_t**>(objPtr + 0x20) : nullptr;
			if (actor && actor != o.ueActor)
			{
				setObjectUeActor(o, actor);
				if (o.hiddenForHandoff)
					setActorHidden(actor, true);
			}
			far_objects::LiveHandoffInput in {};
			in.hasValidMesh = hasReadyRenderableMesh(o.model, actor);
			in.materialMask = o.materialMask;
			in.appliedMask = o.appliedMask;
			in.materialsExhausted = (o.materialRetries >= MaxMaterialRetries);
			in.expectCachedMaterials = o.expectCachedMaterials;
			in.readyFrames = o.handoffReadyFrames;
			in.elapsedMs = (now >= o.handoffStartMs) ? (now - o.handoffStartMs) : 0;

			const far_objects::LiveHandoffDecision dec = far_objects::evaluateLiveHandoff(in);
			o.handoffReadyFrames = dec.nextReadyFrames;
			if (dec.complete)
			{
				if (o.hiddenForHandoff && actor)
					setActorHidden(actor, false);
				o.hiddenForHandoff = false;
				o.handoffCompleted = true;
				if (dec.clearStaleCachedMaterials && o.cacheHandle != map_cache::kInvalidHandle)
					map_cache::onLiveUpdateMaterials(o.cacheHandle, o.materials, 0, false);
				o.expectCachedMaterials = false;
				if (o.cacheHandle != map_cache::kInvalidHandle)
					map_cache::onLiveActorReady(o.cacheHandle);
				it = pendingHandoffIds.erase(it);
			}
			else
			{
				++it;
			}
		}
	}

	void tickObjects(ULONGLONG now)
	{
		if (!pendingSpawnIds.empty() && (lastModelPollAt == 0 || now - lastModelPollAt >= ModelPollIntervalMs))
		{
			lastModelPollAt = now;
			scratchLoadedCache.clear();
			scratchPendingSnapshot.assign(pendingSpawnIds.begin(), pendingSpawnIds.end());
			for (uint16_t id : scratchPendingSnapshot)
			{
				const auto it = objects.find(id);
				if (it == objects.end() || !it->second.pendingSpawn || it->second.handle != -1)
				{
					pendingSpawnIds.erase(id);
					continue;
				}
				Object& o = it->second;
				const int32_t spawnModel = custom_models::objectSpawnModel(o.model);
				auto [lit, inserted] = scratchLoadedCache.emplace(spawnModel, false);
				if (inserted)
					lit->second = game::isModelLoaded(spawnModel);
				if (lit->second)
				{
					if (!finalizeObjectSpawn(id, o))
					{
						destroyObject(id, map_cache::DestroyReason::ClientReset);
						continue;
					}
				}
				else if (now >= o.requestAt && now - o.requestAt >= MaxModelStreamMs)
				{
					const int32_t model = o.model;
					const ULONGLONG elapsed = now - o.requestAt;
					log("object %u: model %d stream timed out after %llums", id, model, static_cast<unsigned long long>(elapsed));
					destroyObject(id, map_cache::DestroyReason::ClientReset);
				}
				else if (now >= o.lastRetryAt && now - o.lastRetryAt >= ModelStreamRetryMs)
				{
					game::requestModel(spawnModel);
					o.lastRetryAt = now;
				}
			}
		}

		if (!attachedObjectIds.empty())
		{
			for (auto it = attachedObjectIds.begin(); it != attachedObjectIds.end(); )
			{
				const auto oit = objects.find(*it);
				if (oit == objects.end() || oit->second.attach == Attach::None)
				{
					it = attachedObjectIds.erase(it);
					continue;
				}
				if (oit->second.handle != -1)
					syncObjectAttachment(oit->second);
				++it;
			}
		}

		// Poll newly spawned objects every tick so cacheActorMeshPositions() snapshots CPU
		// FPositionVertexBuffer floats on the very first frame the UE actor appears (before DX11 InitRHI frees them).
		if (!nullActorWatchIds.empty())
		{
			const Vec3 refPos = localPos();
			constexpr float NullActorRangeSq = 250.0f * 250.0f;
			for (auto it = nullActorWatchIds.begin(); it != nullActorWatchIds.end(); )
			{
				const auto oit = objects.find(*it);
				if (oit == objects.end() || oit->second.handle == -1 || oit->second.collisionSuppressed)
				{
					it = nullActorWatchIds.erase(it);
					continue;
				}
				Object& o = oit->second;
				uint8_t* objPtr = game::objectPtr(o.handle);
				if (uint8_t* actor = objPtr ? *reinterpret_cast<uint8_t**>(objPtr + 0x20) : nullptr)
				{
					onObjectUeActorReady(*it, o, actor, actor != o.appliedActor, now);
					o.inRangeSinceMs = 0;
					it = nullActorWatchIds.erase(it);
					continue;
				}
				const float dx = o.pos.x - refPos.x;
				const float dy = o.pos.y - refPos.y;
				const float dz = o.pos.z - refPos.z;
				const bool inRange = lastSpawned && o.createdInterior == currentInterior
					&& (dx * dx + dy * dy + dz * dz) < NullActorRangeSq;
				if (!inRange)
				{
					o.inRangeSinceMs = 0;
					++it;
					continue;
				}
				if (o.inRangeSinceMs == 0)
					o.inRangeSinceMs = now;
				if (objPtr && shouldSuppressNullActorCollision(now, o.inRangeSinceMs, false, o.collisionSuppressed))
				{
					command(0x0382, { o.handle, 0 }); // SET_OBJECT_COLLISION
					objPtr[0x30] &= ~0x01u;           // CEntity::bUsesCollision
					o.collisionSuppressed = true;
					collisionSuppressedIds.insert(*it);
					if (loggedNullActorModels.insert(o.model).second)
						log("object %u: model %d still has null UE actor after %llums in range, disabling collision",
							*it, o.model, static_cast<unsigned long long>(now - o.inRangeSinceMs));
					it = nullActorWatchIds.erase(it);
					continue;
				}
				++it;
			}
		}

		if ((!materialObjectIds.empty() || !collisionSuppressedIds.empty()) && (lastActorWatchAt == 0 || now - lastActorWatchAt >= ActorWatchIntervalMs))
		{
			lastActorWatchAt = now;
			for (auto it = materialObjectIds.begin(); it != materialObjectIds.end(); )
			{
				const auto oit = objects.find(*it);
				if (oit == objects.end() || oit->second.materialMask == 0)
				{
					it = materialObjectIds.erase(it);
					continue;
				}
				Object& o = oit->second;
				if (o.handle != -1)
				{
					uint8_t* objPtr = game::objectPtr(o.handle);
					void* actor = objPtr ? *reinterpret_cast<void**>(objPtr + 0x20) : nullptr;
					if (actor && actor != o.appliedActor)
					{
						setObjectUeActor(o, actor);
						pendingMaterialIds.insert(*it);
					}
				}
				++it;
			}
			for (auto it = collisionSuppressedIds.begin(); it != collisionSuppressedIds.end(); )
			{
				const auto oit = objects.find(*it);
				if (oit == objects.end() || !oit->second.collisionSuppressed || oit->second.handle == -1)
				{
					it = collisionSuppressedIds.erase(it);
					continue;
				}
				Object& o = oit->second;
				uint8_t* objPtr = game::objectPtr(o.handle);
				if (uint8_t* actor = objPtr ? *reinterpret_cast<uint8_t**>(objPtr + 0x20) : nullptr)
				{
					if (o.attach != Attach::Vehicle && o.attach != Attach::Player)
					{
						command(0x0382, { o.handle, 1 }); // SET_OBJECT_COLLISION
						objPtr[0x30] |= 0x01u;            // CEntity::bUsesCollision
					}
					o.collisionSuppressed = false;
					onObjectUeActorReady(*it, o, actor, true, now);
					it = collisionSuppressedIds.erase(it);
					continue;
				}
				++it;
			}
		}

		if (!pendingMaterialIds.empty())
		{
			int matBudget = MaxMaterialAppliesPerFrame;
			int textBudget = MaxTextMaterialAppliesPerFrame;
			for (auto it = pendingMaterialIds.begin(); it != pendingMaterialIds.end() && (matBudget > 0 || textBudget > 0); )
			{
				const auto oit = objects.find(*it);
				if (oit == objects.end() || oit->second.materialMask == 0)
				{
					it = pendingMaterialIds.erase(it);
					continue;
				}
				Object& o = oit->second;
				if (o.handle == -1 || (o.nextMaterialRetryAt != 0 && now < o.nextMaterialRetryAt))
				{
					++it;
					continue;
				}
				applyObjectMaterials(*it, o, now, matBudget, textBudget);
				if (o.appliedMask == o.materialMask)
					it = pendingMaterialIds.erase(it);
				else
					++it;
			}
		}

		tickPendingHandoffs(now);

		if (!pendingClearanceIds.empty())
		{
			int clearanceBudget = 8;
			for (auto it = pendingClearanceIds.begin(); it != pendingClearanceIds.end() && clearanceBudget > 0; )
			{
				const auto oit = objects.find(*it);
				if (oit == objects.end() || !oit->second.hasTransparentText)
				{
					it = pendingClearanceIds.erase(it);
					continue;
				}
				Object& o = oit->second;
				if (o.handle == -1)
				{
					it = pendingClearanceIds.erase(it);
					continue;
				}
				if (o.planarRecheckAt != 0 && now < o.planarRecheckAt)
				{
					++it;
					continue;
				}
				o.planarRecheckAt = 0;
				const bool resolved = evaluatePlanarClearance(*it, o);
				--clearanceBudget;
				if (!resolved && o.clearanceRetries < 25)
				{
					++o.clearanceRetries;
					o.planarRecheckAt = now + 200;
					++it;
				}
				else
				{
					o.clearanceRetries = 0;
					it = pendingClearanceIds.erase(it);
				}
			}
		}

		if (!movingIds.empty())
		{
			for (auto it = movingIds.begin(); it != movingIds.end(); )
			{
				const auto oit = objects.find(*it);
				if (oit == objects.end() || !oit->second.moveStart)
				{
					it = movingIds.erase(it);
					continue;
				}
				Object& o = oit->second;
				const float t = now <= o.moveStart ? 0.0f : std::min(float(now - o.moveStart) / o.moveMs, 1.0f);
				o.pos = { lerp(o.from.x, o.to.x, t), lerp(o.from.y, o.to.y, t), lerp(o.from.z, o.to.z, t) };
				if (o.rotate)
				{
					if (t >= 1.0f)
						o.rot = o.rotTo;
					else
						o.rot = {
							o.rotFrom.x + std::remainder(o.rotTo.x - o.rotFrom.x, 360.0f) * t,
							o.rotFrom.y + std::remainder(o.rotTo.y - o.rotFrom.y, 360.0f) * t,
							o.rotFrom.z + std::remainder(o.rotTo.z - o.rotFrom.z, 360.0f) * t,
						};
				}
				placeObject(o);
				if (t >= 1.0f)
				{
					o.moveStart = 0;
					it = movingIds.erase(it);
					minimap_overlay::markObjectsDirty();
				}
				else
				{
					++it;
				}
			}
		}
	}

	void tickAttachedObjects(ULONGLONG now)
	{
		// SA-MP bone id (1..18) -> GTA SA PedBoneTag (same mapping as SanAndreas.exe 0x140ff4660).
		static constexpr int32_t BoneMap[19] = { -1, 3, 5, 32, 22, 34, 24, 41, 51, 43, 53, 42, 52, 33, 23, 31, 21, 4, 8 };
		const bool canResolve = getBoneIndex && getNodeIndex && getBoneTransform && matrixFromFTransform && setMatrixRotate
			&& mulMatrix && setEntityMatrix && updateRwMatrix && setRwScale;

		for (auto& [playerId, slots] : attachedSlots)
		{
			const int32_t ped = pedOf ? pedOf(playerId) : -1;
			uint8_t* pedPtr = game::pedPtr(ped);
			uint8_t* clump = pedPtr ? *reinterpret_cast<uint8_t**>(pedPtr + 0x20) : nullptr;
			void* skel = clump ? *reinterpret_cast<void**>(clump + 0x300) : nullptr;

			for (AttachedSlot& s : slots)
			{
				if (!s.active)
					continue;
				const int32_t spawnModel = custom_models::objectSpawnModel(int32_t(s.model));
				if (!pedPtr || !clump || !skel)
				{
					if (s.handle != -1)
						command(0x0108, { s.handle }), s.handle = -1;
					if (s.modelRequested)
					{
						s.modelRequested = false;
						releasePendingModel(spawnModel);
					}
					continue;
				}
				if (s.handle == -1)
				{
					if (s.spawnRetries >= MaxAttachedSpawnRetries)
						continue;
					if (!game::isModelLoaded(spawnModel))
					{
						if (!s.modelRequested)
						{
							game::requestModel(spawnModel);
							pinPendingModel(spawnModel);
							s.modelRequested = true;
							s.requestAt = now;
							s.lastRetryAt = now;
						}
						else if (now >= s.requestAt && now - s.requestAt >= MaxModelStreamMs)
						{
							s.modelRequested = false;
							s.spawnRetries = MaxAttachedSpawnRetries;
							releasePendingModel(spawnModel);
							log("attached object (player %u): model %u stream timed out after %llums",
								playerId, s.model, static_cast<unsigned long long>(now - s.requestAt));
						}
						else if (now >= s.lastRetryAt && now - s.lastRetryAt >= ModelStreamRetryMs)
						{
							game::requestModel(spawnModel);
							s.lastRetryAt = now;
						}
						continue;
					}
					Vec3 p;
					command(0x00A0, { ped, &p.x, &p.y, &p.z });
					++inServerCreateObject;
					command(0x0107, { spawnModel, p.x, p.y, p.z, &s.handle }); // CREATE_OBJECT
					--inServerCreateObject;
					if (s.modelRequested)
					{
						s.modelRequested = false;
						releasePendingModel(spawnModel);
					}
					if (s.handle == -1)
					{
						++s.spawnRetries;
						continue;
					}
					if (uint8_t* objPtr = game::objectPtr(s.handle))
						if (uint8_t* actor = *reinterpret_cast<uint8_t**>(objPtr + 0x20))
							if (gtaMeshStaticClass && isActorA(actor, gtaMeshStaticClass()))
								actor[0x284] |= 0x80;
					s.spawnRetries = 0;
					command(0x0382, { s.handle, 0 }); // SET_OBJECT_COLLISION
				}
				uint8_t* objPtr = game::objectPtr(s.handle);
				if (!objPtr || !canResolve || s.bone < 1 || s.bone > 18)
					continue;
				const int32_t boneIdx = getBoneIndex(skel, BoneMap[s.bone]);
				if (boneIdx < 0)
					continue;
				const int32_t nodeIdx = getNodeIndex(clump, boneIdx);
				alignas(16) uint8_t ftBuf[0x30] {};
				const void* ft = getBoneTransform(clump, ftBuf, nodeIdx, 3);
				CMatrix boneMat, localMat, worldMat;
				matrixFromFTransform(&boneMat, ft);
				setMatrixRotate(&localMat, s.rot.x * DegToRad, s.rot.y * DegToRad, s.rot.z * DegToRad);
				localMat.m.pos = { s.offset.x, s.offset.y, s.offset.z };
				mulMatrix(&worldMat, &boneMat, &localMat);
				s.boneMatrix = boneMat.m;
				setEntityMatrix(objPtr, &worldMat);
				updateRwMatrix(objPtr);
				if (void* rw = *reinterpret_cast<void**>(objPtr + 0x20))
					setRwScale(rw, &s.scale);
			}
		}
	}

	void tickPickups(const Vec3& me, ULONGLONG now)
	{
		if (pickups.empty() && weaponPickups.empty())
			return;
		const bool inVehicle = command(0x00DF, { game::localPed() }); // IS_CHAR_IN_ANY_CAR
		const bool pollCollected = lastPickupPollAt == 0 || now - lastPickupPollAt >= PickupPollIntervalMs;
		if (pollCollected)
			lastPickupPollAt = now;
		for (auto& [id, p] : pickups)
		{
			if (p.pendingSpawn && p.handle == -1)
			{
				if (game::isModelLoaded(p.model))
					spawnPickup(p, now);
				else if (now >= p.requestAt && now - p.requestAt >= MaxModelStreamMs)
				{
					const bool release = p.modelPinned;
					p.pendingSpawn = false;
					p.modelPinned = false;
					if (release)
						releasePendingModel(p.model);
					log("pickup %d: model %d stream timed out after %llums", id, p.model, static_cast<unsigned long long>(now - p.requestAt));
				}
				else if (now >= p.lastRetryAt && now - p.lastRetryAt >= ModelStreamRetryMs)
				{
					game::requestModel(p.model);
					p.lastRetryAt = now;
				}
				continue;
			}
			if (p.handle == -1)
				continue;
			const float dx = me.x - p.pos.x, dy = me.y - p.pos.y, dz = me.z - p.pos.z;
			const float distSq = dx * dx + dy * dy + dz * dz;
			if (p.type == 1 || p.type == 23)
			{
				if (p.waitLeave)
				{
					if (distSq > 9.0f)
						p.waitLeave = false;
					continue;
				}
				if (!inVehicle && distSq <= 2.25f)
				{
					BitStream bs;
					bs.Write(id);
					netClient->rpc(Rpc::PickedUpPickup, &bs);
					p.waitLeave = true;
				}
				continue;
			}
			if (p.type == 14)
			{
				if (inVehicle && distSq <= 9.0f)
				{
					BitStream bs;
					bs.Write(id);
					netClient->rpc(Rpc::PickedUpPickup, &bs);
					command(0x0215, { p.handle }); // REMOVE_PICKUP
					p.handle = -1;
				}
				continue;
			}
			if (!pollCollected || !command(0x0214, { p.handle })) // HAS_PICKUP_BEEN_COLLECTED
				continue;
			BitStream bs;
			bs.Write(id);
			netClient->rpc(Rpc::PickedUpPickup, &bs);
		}
		if (!weaponPickups.empty())
		{
			std::vector<uint8_t> collectedSlots;
			for (auto& [slot, p] : weaponPickups)
			{
				if (p.pendingSpawn && p.handle == -1)
				{
					if (game::isModelLoaded(p.model))
						spawnPickup(p, now);
					else if (now >= p.requestAt && now - p.requestAt >= MaxModelStreamMs)
					{
						const bool release = p.modelPinned;
						p.pendingSpawn = false;
						p.modelPinned = false;
						if (release)
							releasePendingModel(p.model);
					}
					else if (now >= p.lastRetryAt && now - p.lastRetryAt >= ModelStreamRetryMs)
					{
						game::requestModel(p.model);
						p.lastRetryAt = now;
					}
					continue;
				}
				if (p.handle == -1 || !pollCollected || !command(0x0214, { p.handle })) // HAS_PICKUP_BEEN_COLLECTED
					continue;
				BitStream bs;
				bs.Write(uint16_t(slot));
				netClient->rpc(net::Rpc::PickedUpWeapon, &bs);
				collectedSlots.push_back(slot);
			}
			for (uint8_t slot : collectedSlots)
				destroyWeaponPickup(slot);
		}
	}
}

void registerHandlers(Client& client, int32_t (*pedOfPlayer)(uint16_t))
{
	netClient = &client;
	pedOf = pedOfPlayer;
	icons.fill(-1);
	initGangOverlayHook();
	materials::init();
	minimap_overlay::init();
	world_map::init();
	initWorldHooks();
	client.on(Rpc::GivePlayerMoney, [](BitStream& bs) {
		int32_t money;
		if (bs.Read(money))
			command(0x0109, { 0, money }); // ADD_SCORE
	});
	client.on(Rpc::ResetPlayerMoney, [](BitStream&) {
		int32_t money = 0;
		command(0x010B, { 0, &money }); // GET_SCORE
		command(0x0109, { 0, -money });
	});
	client.on(Rpc::GivePlayerWeapon, [](BitStream& bs) {
		uint32_t weapon, ammo;
		if (!bs.Read(weapon) || !bs.Read(ammo) || weapon > 46)
			return;
		int32_t model = -1;
		command(0x0781, { int32_t(weapon), &model }); // GET_WEAPONTYPE_MODEL
		const bool wasLoaded = model > 0 && game::isModelLoaded(model);
		if (model > 0 && !wasLoaded)
			ensureModelLoaded(model);
		command(0x01B2, { game::localPed(), int32_t(weapon), int32_t(ammo) }); // GIVE_WEAPON_TO_CHAR
		if (model > 0 && !wasLoaded)
			releaseModelIfUnpinned(model);
	});
	client.on(Rpc::ResetPlayerWeapons, [](BitStream&) {
		command(0x048F, { game::localPed() }); // REMOVE_ALL_CHAR_WEAPONS
	});
	client.on(Rpc::SetArmedWeapon, [](BitStream& bs) {
		uint32_t weapon;
		if (bs.Read(weapon) && weapon <= 46)
			command(0x01B9, { game::localPed(), int32_t(weapon) }); // SET_CURRENT_CHAR_WEAPON
	});
	client.on(Rpc::SetPlayerAmmo, [](BitStream& bs) {
		uint8_t weapon;
		uint16_t ammo;
		if (bs.Read(weapon) && bs.Read(ammo) && weapon <= 46)
		{
			const int32_t ped = game::localPed();
			int32_t prevWeapon = 0;
			uint8_t chosenWeapon = 0;
			if (ammo == 0 && weapon != 0)
			{
				command(0x0470, { ped, &prevWeapon }); // GET_CURRENT_CHAR_WEAPON
				chosenWeapon = game::localChosenWeapon();
			}
			command(0x017B, { ped, int32_t(weapon), int32_t(ammo) }); // SET_CHAR_AMMO
			if (ammo == 0 && weapon != 0 && (prevWeapon == int32_t(weapon) || chosenWeapon == weapon))
			{
				// 0x01B9 on PLAYER1 only updates m_pPlayerData->m_nChosenWeapon (+0x2C) and leaves
				// m_nActiveWeaponSlot (+0xA10) on the zero-ammo slot, causing CPlayerPed::ProcessWeaponSwitch
				// on the next frame to auto-switch to another owned slot (e.g. slot 4 MP5).
				// Calling CPed::SetCurrentWeapon(ped, 0) updates BOTH m_nActiveWeaponSlot and
				// m_nChosenWeapon immediately and removes the weapon model cleanly.
				if (!game::setPedWeaponSlot(ped, 0))
					command(0x01B9, { ped, 0 });
			}
		}
	});
	client.on(Rpc::SetPlayerTime, [](BitStream& bs) {
		if (bs.Read(hour) && bs.Read(minute))
		{
			hour %= 24, minute %= 60;
			command(0x00C0, { int32_t(hour), int32_t(minute) }); // SET_TIME_OF_DAY
			lastSyncedHour = hour;
			lastSyncedMinute = minute;
			lastTimeSyncAt = GetTickCount64();
		}
	});
	client.on(Rpc::SetWorldTime, [](BitStream& bs) {
		if (bs.Read(hour))
		{
			hour %= 24, minute = 0;
			command(0x00C0, { int32_t(hour), 0 });
			lastSyncedHour = hour;
			lastSyncedMinute = 0;
			lastTimeSyncAt = GetTickCount64();
		}
	});
	client.on(Rpc::TogglePlayerClock, [](BitStream& bs) {
		uint8_t on;
		if (!bs.Read(on))
			return;
		const bool next = on != 0;
		if (clockRuns && !next)
		{
			int32_t h = hour, m = minute;
			command(0x00BF, { &h, &m }); // GET_TIME_OF_DAY
			hour = uint8_t(h), minute = uint8_t(m);
		}
		clockRuns = next;
		game::setClock(next);
	});
	client.on(Rpc::UpdateTime, [](BitStream& bs) {
		uint32_t ms = 0;
		if (bs.Read(ms))
			game::setGameTime(ms);
	});
	client.on(Rpc::SetPlayerWeather, [](BitStream& bs) {
		uint8_t weather;
		if (bs.Read(weather))
			command(0x01B6, { int32_t(weather) }); // FORCE_WEATHER_NOW
	});
	client.on(Rpc::SetPlayerGravity, [](BitStream& bs) {
		float g;
		if (bs.Read(g))
			gravity = g;
	});
	client.on(Rpc::SetWorldBounds, [](BitStream& bs) {
		float xMax, xMin, yMax, yMin;
		if (!bs.Read(xMax) || !bs.Read(xMin) || !bs.Read(yMax) || !bs.Read(yMin))
			return;
		const auto [xn, xx] = std::minmax(xMin, xMax);
		const auto [yn, yx] = std::minmax(yMin, yMax);
		const bool cleared = xn <= -20000.0f && xx >= 20000.0f && yn <= -20000.0f && yx >= 20000.0f;
		bounds = { !cleared, xn, xx, yn, yx };
	});
	client.on(Rpc::CreateExplosion, [](BitStream& bs) {
		Vec3 pos;
		uint32_t type;
		float radius;
		if (read(bs, pos) && bs.Read(type) && bs.Read(radius) && type <= 12)
		{
			// Never pass SA-MP blast radius to 0x0948 (whose 5th arg is fCameraShake, not radius).
			(void)radius;
			command(0x020C, { pos.x, pos.y, pos.z, int32_t(type) }); // ADD_EXPLOSION
		}
	});
	client.on(Rpc::PlaySound, [](BitStream& bs) {
		uint32_t sound;
		Vec3 pos;
		if (!bs.Read(sound) || !read(bs, pos))
			return;
		if (sound == 0 || sound == 1)
		{
			pendingMissionAudio = {};
			command(0x040D, { 1 }); // CLEAR_MISSION_AUDIO
		}
		else if (sound >= 2000)
		{
			command(0x040D, { 1 }); // CLEAR_MISSION_AUDIO
			command(0x03CF, { 1, int32_t(sound) }); // LOAD_MISSION_AUDIO
			const bool hasPos = pos.x != 0.0f || pos.y != 0.0f || pos.z != 0.0f;
			if (command(0x03D0, { 1 })) // HAS_MISSION_AUDIO_LOADED
			{
				pendingMissionAudio = {};
				if (hasPos)
					command(0x03D7, { 1, pos.x, pos.y, pos.z }); // SET_MISSION_AUDIO_POSITION
				command(0x03D1, { 1 }); // PLAY_MISSION_AUDIO
			}
			else
			{
				pendingMissionAudio = { true, hasPos, pos, GetTickCount64() };
			}
		}
		else
		{
			command(0x018C, { pos.x, pos.y, pos.z, int32_t(sound) }); // ADD_ONE_OFF_SOUND
		}
	});
	client.on(Rpc::SetPlayerVelocity, [](BitStream& bs) {
		Vec3 v;
		if (!read(bs, v))
			return;
		if (uint8_t* ped = game::pedPtr(game::localPed()))
			*game::moveSpeed(ped) = { v.x, v.y, v.z }; // both in units per 20 ms step
	});
	client.on(Rpc::ToggleWidescreen, [](BitStream& bs) {
		uint8_t on;
		if (bs.Read(on))
			command(0x02A3, { int32_t(on != 0) }); // SWITCH_WIDESCREEN
	});

	client.on(Rpc::CreateObject, [](BitStream& bs) {
		uint16_t id, attachVeh = 0xFFFF, attachObj = 0xFFFF;
		int32_t model;
		float drawDist = 0;
		uint8_t noCamCol = 0, syncRot = 1;
		Object o;
		if (!bs.Read(id) || !bs.Read(model) || !read(bs, o.pos) || !read(bs, o.rot))
			return;
		if (bs.Read(drawDist) && bs.Read(noCamCol) && bs.Read(attachVeh) && bs.Read(attachObj))
		{
			if (attachVeh != 0xFFFF || attachObj != 0xFFFF)
			{
				if (!read(bs, o.attachOffset) || !read(bs, o.attachRot) || !bs.Read(syncRot))
					return;
				o.attach = attachVeh != 0xFFFF ? Attach::Vehicle : Attach::Object;
				o.attachTarget = attachVeh != 0xFFFF ? attachVeh : attachObj;
				o.attachSyncRot = syncRot != 0;
			}
			uint8_t matCount = 0;
			if (bs.Read(matCount))
			{
				for (uint8_t i = 0; i < matCount; ++i)
				{
					uint8_t index = 0;
					materials::Slot slot;
					if (!readMaterial(bs, index, slot))
						break;
					if (index < materials::MaxSlots)
					{
						o.materials[index] = std::move(slot);
						o.materialMask |= uint16_t(1u << index);
					}
				}
				o.minimapMaterialOverride = computeMinimapMaterialOverride(o);
			}
		}
		destroyObject(id, map_cache::DestroyReason::ReplacedByCreate);
		if (!custom_models::isValidModel(model))
			return log("object %u: model %d not supported yet", id, model);
		const int32_t spawnModel = custom_models::objectSpawnModel(model);
		if (!custom_models::hasModelAsset(spawnModel))
		{
			if (loggedUnbackedModels.insert(model).second)
				log("object %u: model %d has no DE asset, skipping", id, model);
			return;
		}
		o.model = model;
		o.drawDistance = drawDist;
		o.noCamCol = noCamCol != 0;
		o.createdInterior = currentInterior;
		o.everAttached = (o.attach != Attach::None);
		if (o.attach != Attach::None)
		{
			attachedObjectIds.insert(id);
			if (o.attach == Attach::Object)
				objectChildren[o.attachTarget].insert(id);
		}
		const ULONGLONG now = GetTickCount64();
		o.cacheHandle = map_cache::onLiveCreateObject(
			o.model, o.pos, o.rot, o.drawDistance, o.createdInterior,
			isObjectStaticEligible(o), o.materials, o.materialMask,
			isObjectMinimapInvisible(o), false);
		o.expectCachedMaterials = (o.materialMask == 0) && map_cache::hasPersistedMaterials(o.cacheHandle);
		if (!game::isModelLoaded(spawnModel))
		{
			game::requestModel(spawnModel);
			pinPendingModel(spawnModel);
			o.pendingSpawn = true;
			o.modelPinned = true;
			o.requestAt = now;
			o.lastRetryAt = now;
			objects[id] = std::move(o);
			pendingSpawnIds.insert(id);
			return;
		}
		Object& stored = objects[id] = std::move(o);
		if (!finalizeObjectSpawn(id, stored))
			destroyObject(id, map_cache::DestroyReason::ClientReset);
	});
	client.on(Rpc::SetObjectMaterial, [](BitStream& bs) {
		uint16_t id;
		uint8_t index = 0;
		materials::Slot slot;
		if (!bs.Read(id) || !readMaterial(bs, index, slot) || index >= materials::MaxSlots)
			return;
		const auto it = objects.find(id);
		if (it == objects.end())
			return;
		const bool wasInvisible = isObjectMinimapInvisible(it->second);
		const uint8_t prevOverride = it->second.minimapMaterialOverride;
		it->second.materials[index] = std::move(slot);
		const uint16_t bit = uint16_t(1u << index);
		it->second.materialMask |= bit;
		it->second.appliedMask &= ~bit;
		it->second.materialRetries = 0;
		it->second.nextMaterialRetryAt = 0;
		it->second.expectCachedMaterials = false;
		if (pendingHandoffIds.contains(id))
			it->second.handoffReadyFrames = 0;
		it->second.minimapMaterialOverride = computeMinimapMaterialOverride(it->second);
		if (it->second.handle != -1)
		{
			materialObjectIds.insert(id);
			pendingMaterialIds.insert(id);
		}
		const bool isInvisible = isObjectMinimapInvisible(it->second);
		if (it->second.cacheHandle != map_cache::kInvalidHandle)
			map_cache::onLiveUpdateMaterials(it->second.cacheHandle, it->second.materials, it->second.materialMask, isInvisible);
		if (wasInvisible != isInvisible || prevOverride != it->second.minimapMaterialOverride)
			minimap_overlay::markObjectsDirty();
	});
	client.on(Rpc::AttachObjectToPlayer, [](BitStream& bs) {
		uint16_t id, playerId;
		Vec3 offset, rot;
		if (!bs.Read(id) || !bs.Read(playerId) || !read(bs, offset) || !read(bs, rot))
			return;
		const auto it = objects.find(id);
		if (it == objects.end())
			return;
		Object& o = it->second;
		o.everAttached = true;
		if (o.cacheHandle != map_cache::kInvalidHandle)
		{
			map_cache::onLiveMarkDynamic(o.cacheHandle);
			o.cacheHandle = map_cache::kInvalidHandle;
		}
		o.moveStart = 0;
		movingIds.erase(id);
		if (o.attach == Attach::Object)
		{
			if (const auto pit = objectChildren.find(o.attachTarget); pit != objectChildren.end())
			{
				pit->second.erase(id);
				if (pit->second.empty())
					objectChildren.erase(pit);
			}
		}
		detachObject(o);
		if (playerId == 0xFFFF)
		{
			o.attach = Attach::None;
			o.attachTarget = 0xFFFF;
			attachedObjectIds.erase(id);
			minimap_overlay::markObjectsDirty();
			return;
		}
		o.attach = Attach::Player;
		o.attachTarget = playerId;
		o.attachOffset = offset;
		o.attachRot = rot;
		o.attachSyncRot = true;
		attachedObjectIds.insert(id);
		syncObjectAttachment(o);
		minimap_overlay::markObjectsDirty();
	});
	client.on(Rpc::SetPlayerAttachedObject, [](BitStream& bs) {
		uint16_t playerId;
		uint32_t index;
		bool create = false;
		if (!bs.Read(playerId) || !bs.Read(index) || !bs.Read(create) || index >= MaxAttachedSlots)
			return;
		auto& slots = attachedSlots[playerId];
		clearSlot(slots[index]);
		if (!create)
		{
			if (std::ranges::none_of(slots, &AttachedSlot::active))
				attachedSlots.erase(playerId);
			return;
		}
		AttachedSlot s;
		if (!bs.Read(s.model) || !bs.Read(s.bone) || !read(bs, s.offset) || !read(bs, s.rot) || !read(bs, s.scale)
			|| !bs.Read(s.color1) || !bs.Read(s.color2))
			return;
		if (s.bone < 1 || s.bone > 18 || !custom_models::isValidModel(int32_t(s.model)))
			return log("attached object %u[%u]: unsupported model %u bone %u", playerId, index, s.model, s.bone);
		if (!custom_models::hasModelAsset(custom_models::objectSpawnModel(int32_t(s.model))))
		{
			if (loggedUnbackedModels.insert(int32_t(s.model)).second)
				log("attached object %u[%u]: model %u has no DE asset, skipping", playerId, index, s.model);
			return;
		}
		s.active = true;
		slots[index] = s;
	});
	client.on(Rpc::RemoveBuilding, [](BitStream& bs) {
		int32_t model;
		Vec3 pos;
		float radius;
		if (!bs.Read(model) || !read(bs, pos) || !bs.Read(radius) || radius < 0.0f || !std::isfinite(radius))
			return;
		const RemoveRule rule { pos, radius * radius };
		auto addUnique = [&](std::vector<RemoveRule>& list) {
			for (const RemoveRule& existing : list)
				if (existing.pos.x == rule.pos.x && existing.pos.y == rule.pos.y && existing.pos.z == rule.pos.z
					&& existing.radiusSq == rule.radiusSq)
					return false;
			list.push_back(rule);
			return true;
		};
		bool added = false;
		if (model == -1)
		{
			added = addUnique(removeAllRules);
			if (added)
				removeAllBounds.expand(pos.x, pos.y, radius);
		}
		else if (model >= 0 && model <= 0xFFFF)
			added = addUnique(removeRulesByModel[model]);
		else
			return;
		if (!added)
			return;
		clearOccludersNear(pos);
		hasRemoveRules = true;
		removeDirty = true;
		removeDirtySince = GetTickCount64();
	});
	client.on(net::Rpc::SetObjectNoCameraCol, [](BitStream& bs) {
		uint16_t id;
		if (!bs.Read(id))
			return;
		const auto it = objects.find(id);
		if (it == objects.end())
			return;
		it->second.noCamCol = true;
		if (it->second.handle != -1)
			if (const uint8_t* objPtr = game::objectPtr(it->second.handle))
				noCamColEntities.insert(objPtr);
	});
	client.on(Rpc::DestroyObject, [](BitStream& bs) {
		uint16_t id;
		if (bs.Read(id))
			destroyObject(id, map_cache::DestroyReason::ServerRpc);
	});
	client.on(Rpc::SetObjectPos, [](BitStream& bs) {
		uint16_t id;
		Vec3 pos;
		if (bs.Read(id) && read(bs, pos) && objects.contains(id))
		{
			Object& o = objects[id];
			o.pos = pos, o.moveStart = 0;
			o.clearanceOffset = {};
			if (o.posRotMutations < 255)
				++o.posRotMutations;
			if (o.posRotMutations >= 2 && o.cacheHandle != map_cache::kInvalidHandle)
			{
				map_cache::onLiveMarkDynamic(o.cacheHandle);
				o.cacheHandle = map_cache::kInvalidHandle;
			}
			movingIds.erase(id);
			placeObject(o);
			if (o.hasTransparentText)
			{
				o.clearanceResolved = false;
				o.clearanceRetries = 0;
				o.planarRecheckAt = GetTickCount64() + 50;
				pendingClearanceIds.insert(id);
			}
			minimap_overlay::markObjectsDirty();
		}
	});
	client.on(Rpc::SetObjectRot, [](BitStream& bs) {
		uint16_t id;
		Vec3 rot;
		if (bs.Read(id) && read(bs, rot) && objects.contains(id))
		{
			Object& o = objects[id];
			o.rot = rot;
			o.clearanceOffset = {};
			placeObject(o);
			if (o.hasTransparentText)
			{
				o.clearanceResolved = false;
				o.clearanceRetries = 0;
				o.planarRecheckAt = GetTickCount64() + 50;
				pendingClearanceIds.insert(id);
			}
			if (o.posRotMutations < 255)
				++o.posRotMutations;
			if (o.posRotMutations >= 2 && o.cacheHandle != map_cache::kInvalidHandle)
			{
				map_cache::onLiveMarkDynamic(o.cacheHandle);
				o.cacheHandle = map_cache::kInvalidHandle;
			}
			minimap_overlay::markObjectsDirty();
		}
	});
	client.on(Rpc::MoveObject, [](BitStream& bs) {
		uint16_t id;
		Vec3 cur, to, rot;
		float speed;
		if (!bs.Read(id) || !read(bs, cur) || !read(bs, to) || !bs.Read(speed) || !read(bs, rot) || !objects.contains(id)
			|| !std::isfinite(speed) || speed <= 0.0f)
			return;
		if (objectselect::isEditingObject(id))
			return;
		Object& o = objects[id];
		if (o.moveStart && o.rotate)
			o.rot = o.rotTo;
		o.everMoved = true;
		if (o.cacheHandle != map_cache::kInvalidHandle)
		{
			map_cache::onLiveMarkDynamic(o.cacheHandle);
			o.cacheHandle = map_cache::kInvalidHandle;
		}
		o.pos = o.from = cur;
		o.clearanceOffset = {};
		o.to = to;
		o.rotFrom = o.rot;
		o.rotTo = rot;
		o.rotate = std::isfinite(rot.x) && std::isfinite(rot.y) && std::isfinite(rot.z)
			&& rot.x > -999.0f && rot.y > -999.0f && rot.z > -999.0f;
		o.moveMs = std::max(std::hypot(to.x - cur.x, to.y - cur.y, to.z - cur.z) / speed * 1000.0f, 1.0f);
		o.moveStart = GetTickCount64();
		movingIds.insert(id);
		minimap_overlay::markObjectsDirty();
	});
	client.on(Rpc::StopObject, [](BitStream& bs) {
		uint16_t id;
		if (bs.Read(id) && objects.contains(id))
		{
			objects[id].moveStart = 0, movingIds.erase(id);
			minimap_overlay::markObjectsDirty();
		}
	});

	client.on(Rpc::CreatePickup, [](BitStream& bs) {
		int32_t id;
		Pickup p;
		if (!bs.Read(id) || !bs.Read(p.model) || !bs.Read(p.type) || !read(bs, p.pos))
			return;
		destroyPickup(id);
		if (!custom_models::isValidModel(p.model))
			return;
		if (!custom_models::hasModelAsset(p.model))
		{
			if (loggedUnbackedModels.insert(p.model).second)
				log("pickup %d: model %d has no DE asset, skipping", id, p.model);
			return;
		}
		spawnPickup(p);
		pickups[id] = p;
	});
	client.on(Rpc::DestroyPickup, [](BitStream& bs) {
		int32_t id;
		if (bs.Read(id))
			destroyPickup(id);
	});
	client.on(net::Rpc::DestroyWeaponPickup, [](BitStream& bs) {
		uint8_t slot;
		if (bs.Read(slot))
			destroyWeaponPickup(slot);
	});

	client.on(Rpc::SetMapIcon, [](BitStream& bs) {
		uint8_t id, type, style;
		Vec3 pos;
		uint32_t color;
		if (!bs.Read(id) || !read(bs, pos) || !bs.Read(type) || !bs.Read(color) || !bs.Read(style) || id >= icons.size() || type > 63)
			return;
		removeBlip(icons[id]);
		const bool isGlobal = (style == 1 || style == 3);
		const bool hasCheckpoint = (style == 2 || style == 3);
		if (type == 0)
		{
			if (isGlobal)
				command(0x018A, { pos.x, pos.y, pos.z, &icons[id] }); // ADD_BLIP_FOR_COORD
			else
				command(0x04CE, { pos.x, pos.y, pos.z, 0, &icons[id] }); // ADD_SHORT_RANGE_SPRITE_BLIP_FOR_COORD (sprite 0 = square)
			command(0x0165, { icons[id], int32_t(color) });              // CHANGE_BLIP_COLOUR (RGBA)
			command(0x018B, { icons[id], hasCheckpoint ? 3 : 2 });       // CHANGE_BLIP_DISPLAY (BOTH vs BLIP_ONLY)
		}
		else
		{
			// Styles 0/2 are local, 1/3 global; 2/3 also show a 3D checkpoint marker.
			command(isGlobal ? 0x02A8 : 0x04CE, { pos.x, pos.y, pos.z, int32_t(type), &icons[id] }); // ADD_(SHORT_RANGE_)SPRITE_BLIP_FOR_COORD
			if (hasCheckpoint)
				command(0x018B, { icons[id], 3 }); // CHANGE_BLIP_DISPLAY (BOTH)
		}
	});
	client.on(Rpc::RemovePlayerMapIcon, [](BitStream& bs) {
		uint8_t id;
		if (bs.Read(id) && id < icons.size())
			removeBlip(icons[id]);
	});

	client.on(Rpc::SetCheckpoint, [](BitStream& bs) {
		Vec3 pos;
		float size;
		if (!read(bs, pos) || !bs.Read(size))
			return;
		clearCheckpoint(checkpoint);
		checkpoint = { true, pos, size };
		command(0x018A, { pos.x, pos.y, pos.z, &checkpoint.blip }); // ADD_BLIP_FOR_COORD
	});
	client.on(Rpc::DisableCheckpoint, [](BitStream&) { clearCheckpoint(checkpoint); });
	client.on(Rpc::SetRaceCheckpoint, [](BitStream& bs) {
		uint8_t type;
		Vec3 pos, next;
		float size;
		if (!bs.Read(type) || !read(bs, pos) || !read(bs, next) || !bs.Read(size) || type > 8)
			return;
		clearCheckpoint(race);
		race = { true, pos, size };
		command(0x06D5, { int32_t(type), pos.x, pos.y, pos.z, next.x, next.y, next.z, size, &race.marker }); // CREATE_CHECKPOINT
		command(0x018A, { pos.x, pos.y, pos.z, &race.blip });
	});
	client.on(Rpc::DisableRaceCheckpoint, [](BitStream&) { clearCheckpoint(race); });

	client.on(Rpc::ShowGangZone, [](BitStream& bs) {
		int16_t id;
		float minX, minY, maxX, maxY;
		uint32_t abgr;
		if (!bs.Read(id) || !bs.Read(minX) || !bs.Read(minY) || !bs.Read(maxX) || !bs.Read(maxY) || !bs.Read(abgr))
			return;
		if (id < 0 || id >= MaxGangZones)
			return;
		const auto [x1, x2] = std::minmax(minX, maxX);
		const auto [y1, y2] = std::minmax(minY, maxY);
		std::lock_guard lock(gangZoneMutex);
		gangZones[id] = { true, false, x1, y1, x2, y2, abgrToFColor(abgr), 0 };
	});
	client.on(Rpc::HideGangZone, [](BitStream& bs) {
		int16_t id;
		if (!bs.Read(id) || id < 0 || id >= MaxGangZones)
			return;
		std::lock_guard lock(gangZoneMutex);
		gangZones[id] = {};
	});
	client.on(Rpc::FlashGangZone, [](BitStream& bs) {
		int16_t id;
		uint32_t abgr;
		if (!bs.Read(id) || !bs.Read(abgr) || id < 0 || id >= MaxGangZones)
			return;
		std::lock_guard lock(gangZoneMutex);
		if (gangZones[id].shown)
			gangZones[id].flashing = true, gangZones[id].flashColor = abgrToFColor(abgr);
	});
	client.on(Rpc::StopFlashGangZone, [](BitStream& bs) {
		int16_t id;
		if (!bs.Read(id) || id < 0 || id >= MaxGangZones)
			return;
		std::lock_guard lock(gangZoneMutex);
		gangZones[id].flashing = false;
	});

	client.on(Rpc::ShowActor, [](BitStream& bs) {
		uint16_t id;
		uint32_t skin;
		Vec3 pos;
		float angle, health;
		uint8_t invulnerable;
		if (!bs.Read(id) || !bs.Read(skin) || !read(bs, pos) || !bs.Read(angle) || !bs.Read(health) || !bs.Read(invulnerable))
			return;
		destroyActor(id);
		if (!game::isValidSkin(int32_t(skin)))
			return log("actor %u: skin %u not supported", id, skin);
		const bool needLoad = !game::isModelLoaded(int32_t(skin));
		if (needLoad)
			game::loadModel(int32_t(skin));
		if (!game::isModelLoaded(int32_t(skin)))
		{
			if (needLoad)
				releaseModelIfUnpinned(int32_t(skin));
			return log("actor %u: skin %u failed to load", id, skin);
		}
		int32_t ped = -1;
		command(0x009A, { 4, int32_t(skin), pos.x, pos.y, pos.z - 1.0f, &ped }); // CREATE_CHAR
		if (needLoad)
			releaseModelIfUnpinned(int32_t(skin));
		if (ped == -1)
			return;
		if (emptyDecisionMaker == -1)
			command(0x060A, { 0, &emptyDecisionMaker }); // LOAD_CHAR_DECISION_MAKER
		command(0x060B, { ped, emptyDecisionMaker });         // SET_CHAR_DECISION_MAKER
		command(0x00A1, { ped, pos.x, pos.y, pos.z - 1.0f }); // SET_CHAR_COORDINATES
		command(0x0173, { ped, angle });                      // SET_CHAR_HEADING
		command(0x0446, { ped, 0 });                          // SET_CHAR_SUFFERS_CRITICAL_HITS
		command(0x0350, { ped, 1 });                          // SET_CHAR_STAY_IN_SAME_PLACE
		const int32_t proof = invulnerable ? 1 : 0;
		command(0x02AB, { ped, proof, proof, proof, proof, proof }); // SET_CHAR_PROOFS
		command(0x0223, { ped, health > 0.0f ? std::max(1, int32_t(health)) : 0 }); // SET_CHAR_HEALTH
		command(0x0860, { ped, int32_t(currentInterior) });   // SET_CHAR_AREA_VISIBLE
		actors[id] = { ped, invulnerable != 0 };
	});
	client.on(Rpc::HideActor, [](BitStream& bs) {
		uint16_t id;
		if (bs.Read(id))
			destroyActor(id);
	});
	client.on(Rpc::ApplyActorAnimation, [](BitStream& bs) {
		uint16_t id;
		std::string lib, name;
		float delta;
		bool loop, lockX, lockY, freeze;
		uint32_t time;
		if (!bs.Read(id) || !readStr<uint8_t>(bs, lib) || !readStr<uint8_t>(bs, name) || !bs.Read(delta) || !bs.Read(loop)
			|| !bs.Read(lockX) || !bs.Read(lockY) || !bs.Read(freeze) || !bs.Read(time) || lib.empty() || name.empty()
			|| lib.size() > 15 || name.size() > 23)
			return;
		const auto it = actors.find(id);
		if (it == actors.end())
			return;
		const bool isPed = _stricmp(lib.c_str(), "PED") == 0;
		if (!isPed && !command(0x04EE, { lib.c_str() })) // HAS_ANIMATION_LOADED
		{
			command(0x04ED, { lib.c_str() }); // REQUEST_ANIMATION
			command(0x038B);                  // LOAD_ALL_MODELS_NOW
			if (!command(0x04EE, { lib.c_str() }))
				return;
		}
		command(0x0605, { it->second.ped, name.c_str(), lib.c_str(), delta, int32_t(loop), int32_t(lockX), int32_t(lockY), int32_t(freeze),
			int32_t(time) }); // TASK_PLAY_ANIM
	});
	client.on(Rpc::ClearActorAnimations, [](BitStream& bs) {
		uint16_t id;
		if (bs.Read(id) && actors.contains(id))
			command(0x0792, { actors[id].ped }); // CLEAR_CHAR_TASKS_IMMEDIATELY
	});
	client.on(Rpc::SetActorFacingAngle, [](BitStream& bs) {
		uint16_t id;
		float angle;
		if (bs.Read(id) && bs.Read(angle) && actors.contains(id))
			command(0x0173, { actors[id].ped, angle }); // SET_CHAR_HEADING
	});
	client.on(Rpc::SetActorPos, [](BitStream& bs) {
		uint16_t id;
		Vec3 pos;
		if (bs.Read(id) && read(bs, pos) && actors.contains(id))
			command(0x00A1, { actors[id].ped, pos.x, pos.y, pos.z - 1.0f }); // SET_CHAR_COORDINATES
	});
	client.on(Rpc::SetActorHealth, [](BitStream& bs) {
		uint16_t id;
		float health;
		if (bs.Read(id) && bs.Read(health) && actors.contains(id))
			command(0x0223, { actors[id].ped, health > 0.0f ? std::max(1, int32_t(health)) : 0 }); // SET_CHAR_HEALTH
	});
}

void clearPlayer(uint16_t playerId)
{
	if (const auto it = attachedSlots.find(playerId); it != attachedSlots.end())
	{
		for (AttachedSlot& s : it->second)
			clearSlot(s);
		attachedSlots.erase(it);
	}
	for (auto& [id, o] : objects)
		if (o.attach == Attach::Player && o.attachTarget == playerId)
			detachObject(o);
}

void init(const InitGame& init)
{
	hour = init.worldTime, minute = 0;
	command(0x00C0, { int32_t(hour), 0 });
	command(0x01B6, { int32_t(init.weather) });
	gravity = init.gravity;
	disableEnterExits = init.disableEnterExits;
	clockRuns = false;
	game::setClock(false);
}

void reset()
{
	while (!objects.empty())
		destroyObject(objects.begin()->first, map_cache::DestroyReason::ClientReset);
	lastSpawned = false;
	for (auto& [id, slots] : attachedSlots)
		for (AttachedSlot& s : slots)
			clearSlot(s);
	attachedSlots.clear();
	while (!pickups.empty())
		destroyPickup(pickups.begin()->first);
	while (!weaponPickups.empty())
		destroyWeaponPickup(weaponPickups.begin()->first);
	while (!actors.empty())
		destroyActor(actors.begin()->first);
	for (int32_t& icon : icons)
		removeBlip(icon);
	clearCheckpoint(checkpoint);
	clearCheckpoint(race);
	bounds = {};
	lastBoundsWarn = 0;
	clockRuns = false;
	pendingMissionAudio = {};
	game::setClock(false);
	gravity = DefaultGravity;
	disableEnterExits = false;
	restoreOccluders();
	removeRulesByModel.clear();
	removeAllRules.clear();
	removeAllBounds.reset();
	removeDirty = false;
	removeDirtySince = 0;
	hasRemoveRules = false;
	serverObjectActors.clear();
	ptrToObjectId.clear();
	scratchLoadedCache.clear();
	scratchPendingSnapshot.clear();
	noCamColEntities.clear();
	pendingModelRefs.clear();
	pinnedObjectModels.clear([](int32_t model) { game::releaseModel(model); });
	objectChildren.clear();
	pendingSpawnIds.clear();
	movingIds.clear();
	pendingMaterialIds.clear();
	materialObjectIds.clear();
	attachedObjectIds.clear();
	nullActorWatchIds.clear();
	collisionSuppressedIds.clear();
	planarTextObjectIds.clear();
	transparentTextObjectIds.clear();
	pendingClearanceIds.clear();
	pendingHandoffIds.clear();
	lastModelPollAt = 0;
	lastActorWatchAt = 0;
	lastTimeSyncAt = 0;
	lastPickupPollAt = 0;
	lastSyncedHour = 255;
	lastSyncedMinute = 255;
	loggedUnbackedModels.clear();
	loggedNullActorModels.clear();
	currentInterior = 0;
	materials::reset();
	minimap_overlay::reset();
	world_map::reset();
	std::lock_guard lock(gangZoneMutex);
	for (GangZone& gz : gangZones)
		gz = {};
}

void setInterior(uint8_t interior)
{
	currentInterior = interior;
	for (auto& [id, o] : objects)
		if (uint8_t* objPtr = game::objectPtr(o.handle))
			objPtr[0x57] = interior; // CEntity::m_nAreaCode
	for (auto& [id, a] : actors)
		if (a.ped != -1)
			command(0x0860, { a.ped, int32_t(interior) }); // SET_CHAR_AREA_VISIBLE
	minimap_overlay::markObjectsDirty();
}

void tick(bool spawned)
{
	lastSpawned = spawned;
	materials::beginFrame();
	const ULONGLONG now = GetTickCount64();
	if (pendingMissionAudio.active)
	{
		if (command(0x03D0, { 1 })) // HAS_MISSION_AUDIO_LOADED
		{
			if (pendingMissionAudio.hasPos)
				command(0x03D7, { 1, pendingMissionAudio.pos.x, pendingMissionAudio.pos.y, pendingMissionAudio.pos.z }); // SET_MISSION_AUDIO_POSITION
			command(0x03D1, { 1 }); // PLAY_MISSION_AUDIO
			pendingMissionAudio = {};
		}
		else if (now >= pendingMissionAudio.requestedAt && now - pendingMissionAudio.requestedAt >= 5000)
		{
			pendingMissionAudio = {};
		}
	}
	if (removeDirty && now - removeDirtySince >= RemoveDebounceMs)
		applyRemoveBuildings();
	if (!clockRuns && (hour != lastSyncedHour || minute != lastSyncedMinute || now - lastTimeSyncAt >= TimeSyncIntervalMs))
	{
		command(0x00C0, { int32_t(hour), int32_t(minute) }); // SA-MP's clock stands still unless toggled on
		lastSyncedHour = hour;
		lastSyncedMinute = minute;
		lastTimeSyncAt = now;
	}
	if (spawned)
		enforceBounds(now);
	tickObjects(now);
	tickAttachedObjects(now);
	const Vec3 me = localPos();
	{
		float playerZ = me.z;
		if (uint8_t* ped = game::pedPtr(game::localPed()))
			if (const game::Matrix* m = game::matrixOf(ped))
				playerZ = m->pos.z;
		minimap_overlay::updatePlayerState(playerZ, currentInterior);
	}
	map_cache::tick(spawned, me, currentInterior, now);
	far_objects::tick(spawned, me, currentInterior, now);
	world_map::tick(spawned, me.x, me.y, me.z, currentInterior, now);
	if (!pickups.empty() || !weaponPickups.empty() || checkpoint.active)
	{
		tickPickups(me, now);
		if (checkpoint.active) // drawn by the locate check, each frame
			command(0x00FE, { game::localPed(), checkpoint.pos.x, checkpoint.pos.y, checkpoint.pos.z, checkpoint.size, checkpoint.size, checkpoint.size, 1 });
	}
}

int32_t objectHandle(uint16_t id)
{
	const auto it = objects.find(id);
	return it != objects.end() ? it->second.handle : -1;
}

uint16_t objectIdOf(const uint8_t* ptr)
{
	if (!ptr)
		return 0xFFFF;
	const auto it = ptrToObjectId.find(ptr);
	return it != ptrToObjectId.end() ? it->second : 0xFFFF;
}

uint32_t objectCount()
{
	return uint32_t(objects.size());
}

float segmentHit(const Vec3& from, const Vec3& to, const Vec3& c, float r)
{
	const Vec3 d { to.x - from.x, to.y - from.y, to.z - from.z };
	const float len = std::hypot(d.x, d.y, d.z);
	if (len < 1e-4f)
		return -1.0f;
	const Vec3 m { c.x - from.x, c.y - from.y, c.z - from.z };
	const float along = (m.x * d.x + m.y * d.y + m.z * d.z) / len, off2 = m.x * m.x + m.y * m.y + m.z * m.z - along * along;
	if (off2 > r * r)
		return -1.0f;
	const float half = std::sqrt(r * r - off2), t = std::max(0.0f, along - half);
	return along + half >= 0.0f && t <= len ? t : -1.0f;
}

uint16_t actorHit(const Vec3& from, const Vec3& to, float& nearest)
{
	uint16_t best = 0xFFFF;
	for (const auto& [id, a] : actors)
	{
		if (a.ped == -1)
			continue;
		Vec3 p;
		command(0x00A0, { a.ped, &p.x, &p.y, &p.z }); // GET_CHAR_COORDINATES
		const float t = segmentHit(from, to, p, 0.6f);
		if (t >= 0.0f && t < nearest)
			nearest = t, best = id;
	}
	return best;
}

bool actorOfPed(const uint8_t* ped, uint16_t& id, bool& invulnerable)
{
	if (!ped)
		return false;
	for (const auto& [aid, a] : actors)
	{
		if (a.ped != -1 && game::pedPtr(a.ped) == ped)
		{
			id = aid, invulnerable = a.invulnerable;
			return true;
		}
	}
	return false;
}

bool objectTransform(uint16_t id, Vec3& pos, Vec3& rot, float& radius)
{
	const auto it = objects.find(id);
	if (it == objects.end() || it->second.handle == -1)
		return false;
	pos = it->second.pos, rot = it->second.rot;
	uint8_t* e = game::objectPtr(it->second.handle);
	const uint8_t* col = e ? game::colModelOf(e) : nullptr;
	radius = col ? reinterpret_cast<const float*>(col + 0x18)[3] : 1.0f;
	return true;
}

void setObjectTransform(uint16_t id, const Vec3& pos, const Vec3& rot)
{
	const auto it = objects.find(id);
	if (it == objects.end() || it->second.handle == -1)
		return;
	Object& o = it->second;
	o.pos = pos, o.rot = rot, o.moveStart = 0;
	if (o.posRotMutations < 255)
		++o.posRotMutations;
	if (o.posRotMutations >= 2 && o.cacheHandle != map_cache::kInvalidHandle)
	{
		map_cache::onLiveMarkDynamic(o.cacheHandle);
		o.cacheHandle = map_cache::kInvalidHandle;
	}
	movingIds.erase(id);
	placeObject(o);
	minimap_overlay::markObjectsDirty();
}

namespace
{
	AttachedSlot* localSlot(uint32_t index)
	{
		const int32_t me = game::localPed();
		for (auto& [id, slots] : attachedSlots)
			if (index < MaxAttachedSlots && pedOf && pedOf(id) == me && slots[index].active)
				return &slots[index];
		return nullptr;
	}
}

bool localAttachment(uint32_t index, Attachment& out)
{
	const AttachedSlot* s = localSlot(index);
	if (!s)
		return false;
	out = { s->model, s->bone, s->color1, s->color2, s->offset, s->rot, s->scale };
	uint8_t* e = game::objectPtr(s->handle);
	if (const game::Matrix* m = e ? game::matrixOf(e) : nullptr)
	{
		const uint8_t* col = game::colModelOf(e);
		out.at = { m->pos.x, m->pos.y, m->pos.z }, out.axes = s->boneMatrix, out.placed = true;
		out.radius = col ? reinterpret_cast<const float*>(col + 0x18)[3] : 1.0f;
	}
	return true;
}

void setLocalAttachment(uint32_t index, const Vec3& offset, const Vec3& rot, const Vec3& scale)
{
	if (AttachedSlot* s = localSlot(index))
		s->offset = offset, s->rot = rot, s->scale = scale;
}

ObjectHit pickObject(const Vec3& from, const Vec3& to, float maxDist)
{
	// samp.dll: segment against each object's bounding sphere, small spheres inflated, nearest origin wins.
	ObjectHit hit;
	const Vec3 seg { to.x - from.x, to.y - from.y, to.z - from.z };
	const float segLenSq = seg.x * seg.x + seg.y * seg.y + seg.z * seg.z;
	float best = maxDist;
	for (const auto& [id, o] : objects)
	{
		uint8_t* e = game::objectPtr(o.handle);
		const game::Matrix* m = e ? game::matrixOf(e) : nullptr;
		const uint8_t* col = e ? game::colModelOf(e) : nullptr;
		if (!m || !col || o.model == 19300) // 19300 is SA-MP's invisible placeholder
			continue;
		const float dist = std::hypot(m->pos.x - from.x, m->pos.y - from.y, m->pos.z - from.z);
		if (!(dist < best))
			continue;
		const auto* sphere = reinterpret_cast<const float*>(col + 0x18); // CColModel bounding sphere: centre, radius
		const float r = sphere[3] < 0.5f ? 0.75f : sphere[3] < 1.0f ? sphere[3] * 1.5f : sphere[3];
		const Vec3 c { m->pos.x + m->right.x * sphere[0] + m->forward.x * sphere[1] + m->up.x * sphere[2],
			m->pos.y + m->right.y * sphere[0] + m->forward.y * sphere[1] + m->up.y * sphere[2],
			m->pos.z + m->right.z * sphere[0] + m->forward.z * sphere[1] + m->up.z * sphere[2] };
		const float t = segLenSq > 0
			? std::clamp(((c.x - from.x) * seg.x + (c.y - from.y) * seg.y + (c.z - from.z) * seg.z) / segLenSq, 0.0f, 1.0f)
			: 0.0f;
		const float dx = from.x + seg.x * t - c.x, dy = from.y + seg.y * t - c.y, dz = from.z + seg.z * t - c.z;
		if (dx * dx + dy * dy + dz * dz > r * r)
			continue;
		best = dist;
		hit = { id, o.model, *m };
	}
	return hit;
}

void forEachOverlayCandidate(void (*fn)(const OverlayCandidate&, void*), void* ctx)
{
	if (!fn || currentInterior != 0)
		return;

	constexpr uint8_t kGtaAreaEverywhere = 13;
	for (const auto& [id, o] : objects)
	{
		(void)id;
		if (o.attach != Attach::None || o.attached || o.moveStart != 0 || o.pendingSpawn)
			continue;

		// Skip objects where every overridden SetObjectMaterial slot is invisible/transparent.
		if (isObjectMinimapInvisible(o))
			continue;

		OverlayCandidate c {};
		c.model = o.model;
		c.materialOverride = o.minimapMaterialOverride;
		c.isLiveStreamed = true;
		uint8_t* ent = o.handle != -1 ? game::objectPtr(o.handle) : nullptr;
		if (ent)
		{
			if (ent[0x57] != currentInterior && ent[0x57] != kGtaAreaEverywhere)
				continue;
			c.colModel = game::colModelOf(ent);
			if (const game::Matrix* m = game::matrixOf(ent))
			{
				c.posX = m->pos.x;
				c.posY = m->pos.y;
				c.posZ = m->pos.z;
				c.rightX = m->right.x;
				c.rightY = m->right.y;
				c.rightZ = m->right.z;
				c.fwdX = m->forward.x;
				c.fwdY = m->forward.y;
				c.fwdZ = m->forward.z;
				c.upX = m->up.x;
				c.upY = m->up.y;
				c.upZ = m->up.z;
				c.stableHash = minimap_overlay::computeCandidateHash(
					c.model, c.posX, c.posY, c.posZ,
					c.rightX, c.rightY, c.rightZ,
					c.fwdX, c.fwdY, c.fwdZ, c.materialOverride);
				fn(c, ctx);
				continue;
			}
		}

		c.posX = o.pos.x;
		c.posY = o.pos.y;
		c.posZ = o.pos.z;
		minimap_overlay::eulerToBasis3D(o.rot.x, o.rot.y, o.rot.z,
			c.rightX, c.rightY, c.rightZ,
			c.fwdX, c.fwdY, c.fwdZ,
			c.upX, c.upY, c.upZ);
		c.stableHash = minimap_overlay::computeCandidateHash(
			c.model, c.posX, c.posY, c.posZ,
			c.rightX, c.rightY, c.rightZ,
			c.fwdX, c.fwdY, c.fwdZ, c.materialOverride);
		fn(c, ctx);
	}
}
}
