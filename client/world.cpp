#include "world.hpp"

#include "custom_models.hpp"
#include "game.hpp"
#include "gametext.hpp"
#include "log.hpp"
#include "materials.hpp"
#include "memory.hpp"
#include "vehicles.hpp"
#include "world_rules.hpp"

#include <safetyhook.hpp>

#include <windows.h>
#undef PlaySound // mmsystem macro

#include <algorithm>
#include <array>
#include <cmath>
#include <cwchar>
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

	constexpr float NoRotation = -1000.0f; // MoveObject's "keep the rotation"
	constexpr float DegToRad = std::numbers::pi_v<float> / 180.0f;
	constexpr uint32_t MaxAttachedSlots = 10;
	constexpr int MaxMaterialAppliesPerFrame = 6;
	constexpr uint8_t MaxMaterialRetries = 120;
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
		Vec3 pos, rot;
		Vec3 from, to, rotFrom, rotTo;
		ULONGLONG moveStart = 0;
		float moveMs = 0;
		Attach attach = Attach::None;
		uint16_t attachTarget = 0xFFFF;
		Vec3 attachOffset, attachRot;
		bool attachSyncRot = true;
		bool attached = false;
		std::array<materials::Slot, materials::MaxSlots> materials {};
		uint16_t materialMask = 0;
		uint16_t appliedMask = 0;
		void* appliedActor = nullptr;
		uint8_t materialRetries = 0;
		ULONGLONG createdAt = 0;
		bool missingActorLogged = false;
		uint8_t actorRetries = 0;
		ULONGLONG lastActorRetryAt = 0;
		bool pendingSpawn = false;
		bool modelPinned = false;
		ULONGLONG requestAt = 0;
		ULONGLONG lastRetryAt = 0;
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
	uint8_t currentInterior = 0;
	std::unordered_map<uint16_t, std::array<AttachedSlot, MaxAttachedSlots>> attachedSlots;
	std::unordered_map<int32_t, Pickup> pickups;
	std::unordered_map<uint16_t, Actor> actors;
	int32_t emptyDecisionMaker = -1;
	std::array<int32_t, 100> icons;
	std::array<GangZone, MaxGangZones> gangZones;
	std::mutex gangZoneMutex;
	Checkpoint checkpoint, race;
	WorldBounds bounds;
	ULONGLONG lastBoundsWarn = 0;
	uint8_t hour = 12, minute = 0;
	bool clockRuns;
	bool gameTimeSynced = false;
	float gravity = DefaultGravity;
	bool disableEnterExits = false;
	Client* netClient;
	int32_t (*pedOf)(uint16_t);

	const float* timeStep;
	SafetyHookInline applyFrictionHook;
	SafetyHookInline entryExitUpdateHook;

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

	Pool** buildingPool;
	Pool** dummyPool;
	Pool** objectPool;
	void (*worldRemove)(uint8_t* entity);
	SafetyHookInline entityAddHook;
	SafetyHookInline physicalAddHook;
	uint8_t** saInterface;
	uint8_t*** guobjObjects;
	int32_t* guobjNumElements;
	uint8_t* (*gtaMeshStaticClass)();
	uint8_t* (*ismStaticClass)();
	uint8_t* (*foliageActorStaticClass)();
	uint8_t* (*clutterActorStaticClass)();
	uint8_t* (*grassProxyStaticClass)();
	uint32_t actorHiddenVtblOffset;
	void (*setActorEnableCollision)(void* actor, bool enable);
	bool (*ismGetInstanceTransform)(const void* comp, int32_t index, void* outTransform, bool bWorldSpace);
	uint32_t ismRemoveInstanceVtblOffset;
	uint8_t* hismRemoveInstance;
	void (*hismRemoveInstancesInternal)(void* comp, const int32_t* sortedDescIndices, int32_t count);
	void (*hismBuildTreeIfOutdated)(void* comp, bool bAsync, bool bForceRebuild);
	void (*markRenderStateDirty)(void* comp);
	struct FoliageIsmKey
	{
		int32_t index;
		uint64_t namePrivate;
		int32_t instCount;
		bool operator==(const FoliageIsmKey&) const = default;
	};
	struct FoliageIsmKeyHash
	{
		size_t operator()(const FoliageIsmKey& k) const noexcept
		{
			uint64_t h = k.namePrivate ^ (uint64_t(uint32_t(k.index)) * 0x9E3779B97F4A7C15ULL);
			h ^= uint64_t(uint32_t(k.instCount)) * 0xBF58476D1CE4E5B9ULL;
			h ^= h >> 30;
			h *= 0x94D049BB133111EBULL;
			return size_t(h ^ (h >> 31));
		}
	};
	std::vector<int32_t> foliageRemoveIndices;
	std::unordered_set<FoliageIsmKey, FoliageIsmKeyHash> scannedFoliageIsms;
	SafetyHookInline entityLinkerRegisterHook;
	SafetyHookInline iplBeginPlayHook;
	SafetyHookInline dynIplBeginPlayHook;
	SafetyHookInline gtaMeshBeginPlayHook;
	SafetyHookInline entityCreateRwHook;
	SafetyHookInline spawnClutterHook;
	SafetyHookInline setupGrassMeshHook;
	int inClassicCreateRw = 0;
	int inServerCreateObject = 0;
	int missingActorLogCount = 0;
	RemoveRuleSet removeRules;
	bool removeDirty = false;
	bool hasLastRemoveScanPos = false;
	Vec3 lastRemoveScanPos {};
	ULONGLONG lastRemoveScanMs = 0;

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

	uint8_t* findExecThunk(const char* name)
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
			if (mem::findBytes({ fn, 64 }, rbxCode, sizeof(rbxCode)))
				return fn;
		}
		return nullptr;
	}

	void resolveFoliageStaticClasses()
	{
		const auto text = mem::section(".text");
		const auto rdata = mem::section(".rdata");
		if (text.empty() || rdata.empty())
			return;
		static constexpr uint8_t prolog[] = { 0x4C, 0x8B, 0xDC, 0x48, 0x81, 0xEC, 0x88, 0x00, 0x00, 0x00 };
		const uint8_t* cur = text.data();
		const uint8_t* end = text.data() + text.size();
		const uint8_t* rdataBegin = rdata.data();
		const uint8_t* rdataEnd = rdata.data() + rdata.size();
		while (cur + 0x50 <= end)
		{
			uint8_t* m = mem::findBytes({ const_cast<uint8_t*>(cur), size_t(end - cur) }, prolog, sizeof(prolog));
			if (!m || m + 0x50 > end)
				break;
			cur = m + 1;
			if (m[0x49] != 0x48 || m[0x4A] != 0x8D || m[0x4B] != 0x15)
				continue;
			const uint8_t* str = mem::rip(m + 0x4C);
			if (!str || str < rdataBegin || str + 2 > rdataEnd || (reinterpret_cast<uintptr_t>(str) & 1u) != 0)
				continue;
			const auto* ws = reinterpret_cast<const wchar_t*>(str);
			const auto fn = reinterpret_cast<uint8_t* (*)()>(m);
			if (!ismStaticClass && std::wcscmp(ws, L"InstancedStaticMeshComponent") == 0)
				ismStaticClass = fn;
			else if (!foliageActorStaticClass && std::wcscmp(ws, L"InstancedFoliageActor") == 0)
				foliageActorStaticClass = fn;
			else if (!clutterActorStaticClass && std::wcscmp(ws, L"GTAClutterActor") == 0)
				clutterActorStaticClass = fn;
			else if (!grassProxyStaticClass && std::wcscmp(ws, L"GTAGrassProxy") == 0)
				grassProxyStaticClass = fn;
			if (ismStaticClass && foliageActorStaticClass && clutterActorStaticClass && grassProxyStaticClass)
				break;
		}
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
		return removeRules.matchesModel(model, pos.x, pos.y, pos.z);
	}

	bool matchesRemoveRule(const uint8_t* entity, const Vec3& pos)
	{
		return matchesRemoveRuleModel(*reinterpret_cast<const uint16_t*>(entity + 0x3A), pos);
	}

	bool isLiveUObject(const uint8_t* obj)
	{
		if (!obj || uintptr_t(obj) < 0x10000 || (uintptr_t(obj) & 7u) != 0)
			return false;
		if (guobjObjects && *guobjObjects && guobjNumElements)
		{
			const int32_t idx = *reinterpret_cast<const int32_t*>(obj + 0x0C);
			if (idx < 0 || idx >= *guobjNumElements)
				return false;
			uint8_t* chunk = (*guobjObjects)[idx >> 16];
			if (!chunk)
				return false;
			const uint8_t* item = chunk + size_t(idx & 0xFFFF) * 0x18;
			if (*reinterpret_cast<uint8_t* const*>(item) != obj)
				return false;
			if ((*reinterpret_cast<const uint32_t*>(item + 8) & kInternalFlagsInvalid) != 0)
				return false;
		}
		return (*reinterpret_cast<const uint32_t*>(obj + 0x08) & kObjectFlagsSkip) == 0;
	}

	bool isLiveActor(const uint8_t* actor)
	{
		return isLiveUObject(actor) && (*reinterpret_cast<const uint8_t*>(actor + 0x5C) & 8u) == 0; // !bActorIsBeingDestroyed
	}

	void hideUEActor(void* actor)
	{
		if (!isLiveActor(static_cast<const uint8_t*>(actor)))
			return;
		if (actorHiddenVtblOffset)
		{
			auto* vtbl = *reinterpret_cast<uint8_t***>(actor);
			reinterpret_cast<void (*)(void*, bool)>(vtbl[actorHiddenVtblOffset / sizeof(void*)])(actor, true);
		}
		if (setActorEnableCollision)
			setActorEnableCollision(actor, false);
	}

	bool isServerObjectActor(const uint8_t* actor)
	{
		for (const auto& [id, o] : objects)
			if (uint8_t* p = game::objectPtr(o.handle); p && *reinterpret_cast<const uint8_t* const*>(p + 0x20) == actor)
				return true;
		return false;
	}

	uint8_t* hookedEntityCreateRw(uint8_t* entity)
	{
		++inClassicCreateRw;
		uint8_t* actor = entityCreateRwHook.call<uint8_t*>(entity);
		--inClassicCreateRw;
		// CObject::Init calls CreateRwObject while m_nObjectType (+0x1B8) is still 1 (GAME_OBJECT);
		// CREATE_OBJECT only sets it to 2 (MISSION_OBJECT) afterwards, so also check inServerCreateObject.
		if (actor && entity && (inServerCreateObject > 0 || ((entity[0x6A] & 7) == 4 && entity[0x1B8] != 1))
			&& gtaMeshStaticClass && isActorA(actor, gtaMeshStaticClass()))
			actor[0x284] |= 0x80;
		return actor;
	}

	void* hookedSpawnClutterActor(void*, void*, void*, void*)
	{
		// Suppress DE's UE4 procedural clutter shrubs/bushes that do not exist in original SA-MP.
		return nullptr;
	}

	void hookedSetupGrassMeshComponent(uint8_t* comp, void* a2, void* a3)
	{
		setupGrassMeshHook.call<void>(comp, a2, a3);
		if (!comp)
			return;
		uint8_t* owner = *reinterpret_cast<uint8_t**>(comp + 0x20); // UObjectBase::OuterPrivate
		if (!owner || (*reinterpret_cast<const uint32_t*>(owner + 0x08) & kObjectFlagsSkip) != 0)
			return;
		const bool isGrass = grassProxyStaticClass && isActorA(owner, grassProxyStaticClass());
		const bool isClutter = clutterActorStaticClass && isActorA(owner, clutterActorStaticClass());
		if ((isGrass || isClutter) && (*reinterpret_cast<const uint8_t*>(owner + 0x5C) & 8u) == 0) // bActorIsBeingDestroyed
			hideUEActor(owner);
	}

	void hideProceduralFoliage()
	{
		if (!guobjObjects || !*guobjObjects || !guobjNumElements || (!grassProxyStaticClass && !clutterActorStaticClass))
			return;
		uint8_t* grassCls = grassProxyStaticClass ? grassProxyStaticClass() : nullptr;
		uint8_t* clutterCls = clutterActorStaticClass ? clutterActorStaticClass() : nullptr;
		if (!grassCls && !clutterCls)
			return;
		const int32_t count = *guobjNumElements;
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
			if ((grassCls && isActorA(obj, grassCls)) || (clutterCls && isActorA(obj, clutterCls)))
			{
				if ((*reinterpret_cast<const uint8_t*>(obj + 0x5C) & 8u) == 0) // bActorIsBeingDestroyed
					hideUEActor(obj);
			}
		}
	}

	bool checkHideUEActor(uint8_t* actor)
	{
		if (!actor || removeRules.empty() || inClassicCreateRw > 0 || inServerCreateObject > 0)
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
		if (entity && !removeRules.empty() && inServerCreateObject == 0)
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

	void hookedPhysicalAdd(uint8_t* entity)
	{
		if (entity && !removeRules.empty() && inServerCreateObject == 0)
		{
			const uint8_t type = entity[0x6A] & 7;
			if (type == 4 && entity[0x1B8] == 1 && matchesRemoveRule(entity, entityPos(entity)))
			{
				*reinterpret_cast<uint32_t*>(entity + 0x30) &= ~0x81u;
				hideUEActor(*reinterpret_cast<void**>(entity + 0x20));
				return;
			}
		}
		physicalAddHook.call<void>(entity);
	}

	uint8_t* hookedEntityLinkerRegister(uint8_t* linker, uint8_t* actor)
	{
		uint8_t* ent = entityLinkerRegisterHook.call<uint8_t*>(linker, actor);
		if (checkHideUEActor(actor) && ent && ((ent[0x6A] & 7) != 4 || ent[0x1B8] == 1))
			hideClassicEntity(ent);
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

	void applyRemoveBuildings()
	{
		removeDirty = false;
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

		// Most IPL/static mesh actors never register in EntityLinker, and DE renders base-map shrubs/bushes via
		// UE4 InstancedFoliageActor / GTAClutterActor / GTAGrassProxy ISMs; scan both in one GUObjectArray pass.
		if (guobjObjects && *guobjObjects && guobjNumElements)
		{
			uint8_t* meshCls = gtaMeshStaticClass ? gtaMeshStaticClass() : nullptr;
			uint8_t* ismCls = (ismStaticClass && ismGetInstanceTransform && ismRemoveInstanceVtblOffset)
				? ismStaticClass() : nullptr;
			uint8_t* foliageCls = foliageActorStaticClass ? foliageActorStaticClass() : nullptr;
			uint8_t* clutterCls = clutterActorStaticClass ? clutterActorStaticClass() : nullptr;
			uint8_t* grassCls = grassProxyStaticClass ? grassProxyStaticClass() : nullptr;
			const bool scanIsm = ismCls && foliageCls;

			if (meshCls || scanIsm)
			{
				const int32_t count = *guobjNumElements;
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
					if ((clutterCls && isActorA(obj, clutterCls)) || (grassCls && isActorA(obj, grassCls)))
					{
						if ((*reinterpret_cast<const uint8_t*>(obj + 0x5C) & 8u) == 0) // bActorIsBeingDestroyed
							hideUEActor(obj);
						continue;
					}
					if (meshCls && isActorA(obj, meshCls))
					{
						if ((*reinterpret_cast<const uint8_t*>(obj + 0x5C) & 8u) == 0) // bActorIsBeingDestroyed
							checkHideUEActor(obj);
						continue;
					}
					if (!scanIsm || !isActorA(obj, ismCls))
						continue;
					const uint8_t* outer = *reinterpret_cast<const uint8_t* const*>(obj + 0x20); // UObject::OuterPrivate
					if (!isLiveUObject(outer) || !isActorA(outer, foliageCls) || (*reinterpret_cast<const uint8_t*>(outer + 0x5C) & 8u) != 0)
						continue;
					const int32_t instCount = *reinterpret_cast<const int32_t*>(obj + 0x4E0); // PerInstanceSMData.Num()
					if (instCount <= 0)
						continue;
					const uint64_t namePrivate = *reinterpret_cast<const uint64_t*>(obj + 0x18); // UObjectBase::NamePrivate
					const FoliageIsmKey ismKey { i, namePrivate, instCount };
					if (scannedFoliageIsms.contains(ismKey))
						continue;
					foliageRemoveIndices.clear();
					for (int32_t idx = instCount - 1; idx >= 0; --idx)
					{
						alignas(16) float xform[12] {}; // FTransform: Rotation(0..3), Translation(4..7), Scale3D(8..11)
						if (!ismGetInstanceTransform(obj, idx, xform, true))
							continue;
						if (removeRules.matchesFoliage(xform[4] * 0.01f, xform[5] * -0.01f, xform[6] * 0.01f))
							foliageRemoveIndices.push_back(idx);
					}
					if (foliageRemoveIndices.empty())
					{
						scannedFoliageIsms.insert(ismKey);
						continue;
					}
					auto* vtbl = *reinterpret_cast<uint8_t***>(obj);
					uint8_t* rmFn = vtbl[ismRemoveInstanceVtblOffset / sizeof(void*)];
					if (rmFn == hismRemoveInstance && hismRemoveInstancesInternal && hismBuildTreeIfOutdated && markRenderStateDirty)
					{
						// Batch-remove descending indices once, then rebuild the HISM cluster tree synchronously
						// on GameThread so no async FClusterBuilder task races with streaming or later scans.
						hismRemoveInstancesInternal(obj, foliageRemoveIndices.data(), int32_t(foliageRemoveIndices.size()));
						if ((obj[0x620] & 0x08u) != 0) // bAutoRebuildTreeOnInstanceChanges
							hismBuildTreeIfOutdated(obj, false, false);
						markRenderStateDirty(obj);
					}
					else
					{
						const auto removeInst = reinterpret_cast<bool (*)(void*, int32_t)>(rmFn);
						for (int32_t idx : foliageRemoveIndices)
							removeInst(obj, idx);
					}
				}
			}
		}
	}

	uint32_t abgrToFColor(uint32_t abgr)
	{
		return (abgr & 0xFF00FF00u) | ((abgr & 0xFFu) << 16) | ((abgr >> 16) & 0xFFu);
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
			if (uint8_t* physAdd = mem::find(
					"41 56 48 81 EC 90 08 00 00 48 8B 05 ? ? ? ? 48 33 C4 48 89 84 24 60 08 00 00 F7 41 30 00 01 00 00"))
				physicalAddHook = safetyhook::create_inline(physAdd, hookedPhysicalAdd);
			saInterface = reinterpret_cast<uint8_t**>(mem::global("48 8B 05 ? ? ? ? 45 33 F6 48 8B 88 70 01 00 00", 3));
			if (uint8_t* hiddenExec = findExecThunk("SetActorHiddenInGame"))
			{
				static constexpr uint8_t pat[] = { 0x0F, 0x95, 0xC2, 0xFF, 0x90 };
				if (uint8_t* m = mem::findBytes({ hiddenExec, 240 }, pat, sizeof(pat)))
					actorHiddenVtblOffset = *reinterpret_cast<uint32_t*>(m + sizeof(pat));
			}
			if (uint8_t* colExec = findExecThunk("SetActorEnableCollision"))
			{
				static constexpr uint8_t pat[] = { 0x0F, 0x95, 0xC2, 0xE8 };
				if (uint8_t* m = mem::findBytes({ colExec, 240 }, pat, sizeof(pat)))
					setActorEnableCollision = reinterpret_cast<decltype(setActorEnableCollision)>(mem::rip(m + sizeof(pat)));
			}
			resolveFoliageStaticClasses();
			if (uint8_t* xformExec = findExecThunk("GetInstanceTransform"))
			{
				static constexpr uint8_t pat[] = { 0x48, 0x89, 0x73, 0x20, 0xE8 };
				if (uint8_t* m = mem::findBytes({ xformExec, 640 }, pat, sizeof(pat)))
					if (m[9] == 0x41 && m[10] == 0x88 && m[11] == 0x06)
						ismGetInstanceTransform = reinterpret_cast<decltype(ismGetInstanceTransform)>(mem::rip(m + sizeof(pat)));
			}
			if (uint8_t* rmInstExec = findExecThunk("RemoveInstance"))
			{
				static constexpr uint8_t pat[] = { 0x48, 0x8B, 0x06, 0xFF, 0x90 };
				if (uint8_t* m = mem::findBytes({ rmInstExec, 320 }, pat, sizeof(pat)))
					ismRemoveInstanceVtblOffset = *reinterpret_cast<uint32_t*>(m + sizeof(pat));
			}
			if (uint8_t* fn = mem::find(
					"89 54 24 10 53 48 83 EC 20 48 8B D9 85 D2 78 3E 3B 91 E0 04 00 00 7D 36 41 B8 01 00 00 00 48 8D 54 24 38 E8"))
			{
				if (fn[0x23] == 0xE8 && fn[0x39] == 0xE8 && fn[0x41] == 0xE8)
				{
					hismRemoveInstance = fn;
					hismRemoveInstancesInternal = reinterpret_cast<decltype(hismRemoveInstancesInternal)>(mem::rip(fn + 0x24));
					hismBuildTreeIfOutdated = reinterpret_cast<decltype(hismBuildTreeIfOutdated)>(mem::rip(fn + 0x3A));
					markRenderStateDirty = reinterpret_cast<decltype(markRenderStateDirty)>(mem::rip(fn + 0x42));
				}
			}
			if (uint8_t* reg = mem::find(
					"48 8B C4 48 89 58 10 48 89 70 18 55 57 41 56 48 8D 68 A1 48 81 EC C0 00 00 00 69 BA AC 02 00 00 39 30 00 00"))
				entityLinkerRegisterHook = safetyhook::create_inline(reg, hookedEntityLinkerRegister);
			if (uint8_t* gu = mem::find(
					"F6 41 5C 08 48 8B D9 75 62 8B 41 0C 3B 05 ? ? ? ? 7D 2A 99 0F B7 D2 03 C2 8B C8 0F B7 C0 2B C2 48 98 C1 F9 10 48 63 C9 48 8D 14 40 48 8B 05 ? ? ? ?"))
			{
				guobjNumElements = reinterpret_cast<int32_t*>(mem::rip(gu + 14));
				guobjObjects = reinterpret_cast<uint8_t***>(mem::rip(gu + 48));
			}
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
			if (uint8_t* fn = mem::find("48 8B C4 48 89 58 10 48 89 68 18 48 89 70 20 57 41 56 41 57 48 83 EC 50 33 FF C7 40 E4 08 00 00 00"))
				spawnClutterHook = safetyhook::create_inline(fn, hookedSpawnClutterActor);
			if (uint8_t* fn = mem::find("48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 40 65 48 8B 04 25 58 00 00 00 48 8B D9 B9 68 02 00 00 49 8B F0 48 8B EA"))
				setupGrassMeshHook = safetyhook::create_inline(fn, hookedSetupGrassMeshComponent);
			hideProceduralFoliage();
			log("removebuilding: pools %p %p %p remove=%p add=%p/%p ue=%p/%X/%p reg=%p gu=%p/%p cls=%p bp=%p/%p/%p rw=%p",
				buildingPool, dummyPool, objectPool, worldRemove, entityAddHook.target_address(),
				physicalAddHook.target_address(), saInterface, actorHiddenVtblOffset, setActorEnableCollision,
				entityLinkerRegisterHook.target_address(), guobjObjects, guobjNumElements, gtaMeshStaticClass,
				iplBeginPlayHook.target_address(), dynIplBeginPlayHook.target_address(), gtaMeshBeginPlayHook.target_address(),
				entityCreateRwHook.target_address());
			log("removebuilding: foliage ism=%p/%p/%X batch=%p actors=%p/%p/%p hooks=%p/%p",
				ismStaticClass, ismGetInstanceTransform, ismRemoveInstanceVtblOffset, hismRemoveInstancesInternal,
				foliageActorStaticClass, clutterActorStaticClass, grassProxyStaticClass,
				spawnClutterHook.target_address(), setupGrassMeshHook.target_address());
		}
		materials::init();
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
		command(0x01BC, { o.handle, o.pos.x, o.pos.y, o.pos.z }); // SET_OBJECT_COORDINATES
		command(0x0453, { o.handle, o.rot.x, o.rot.y, o.rot.z }); // SET_OBJECT_ROTATION
	}

	bool hasOtherPendingModel(int32_t model)
	{
		for (const auto& [oid, other] : objects)
			if (other.pendingSpawn && other.modelPinned && other.model == model)
				return true;
		for (const auto& [pid, p] : pickups)
			if (p.pendingSpawn && p.modelPinned && p.model == model)
				return true;
		for (const auto& [playerId, slots] : attachedSlots)
			for (const AttachedSlot& s : slots)
				if (s.active && s.handle == -1 && s.modelRequested && int32_t(s.model) == model)
					return true;
		return false;
	}

	void releaseModelIfUnpinned(int32_t model)
	{
		if (!hasOtherPendingModel(model))
			game::releaseModel(model);
	}

	void syncObjectAttachment(Object& o);

	bool ensureObjectActor(uint8_t* objPtr, int32_t model)
	{
		if (!objPtr)
			return false;
		auto tagActor = [](uint8_t* actor) {
			if (actor && gtaMeshStaticClass && isActorA(actor, gtaMeshStaticClass()))
				actor[0x284] |= 0x80;
		};
		if (uint8_t* existing = *reinterpret_cast<uint8_t**>(objPtr + 0x20))
		{
			tagActor(existing);
			return true;
		}
		if (model < 0 || model > 0xFFFF)
			return false;
		materials::ensureModelAssetResident(uint16_t(model));
		auto* vtbl = *reinterpret_cast<void***>(objPtr);
		++inServerCreateObject;
		reinterpret_cast<void* (*)(uint8_t*)>(vtbl[0x08 / sizeof(void*)])(objPtr); // CObject::CreateRwObject
		--inServerCreateObject;
		if (uint8_t* actor = *reinterpret_cast<uint8_t**>(objPtr + 0x20))
		{
			tagActor(actor);
			return true;
		}
		return false;
	}

	bool finalizeObjectSpawn(uint16_t id, Object& o, ULONGLONG now)
	{
		if (o.model >= 0 && o.model <= 0xFFFF)
			materials::ensureModelAssetResident(uint16_t(o.model));
		++inServerCreateObject;
		command(0x0107, { o.model, o.pos.x, o.pos.y, o.pos.z, &o.handle }); // CREATE_OBJECT
		if (o.handle == -1)
		{
			--inServerCreateObject;
			const bool release = o.modelPinned;
			o.modelPinned = false;
			o.pendingSpawn = false;
			if (release)
				releaseModelIfUnpinned(o.model);
			log("object %u: CREATE_OBJECT failed (model %d)", id, o.model);
			return false;
		}
		o.pendingSpawn = false;
		o.createdAt = now;
		o.actorRetries = 0;
		o.lastActorRetryAt = 0;
		if (uint8_t* objPtr = game::objectPtr(o.handle))
		{
			if (currentInterior != 0)
				objPtr[0x57] = currentInterior; // CEntity::m_nAreaCode
			ensureObjectActor(objPtr, o.model);
		}
		placeObject(o);
		--inServerCreateObject;
		if (o.modelPinned)
		{
			o.modelPinned = false;
			releaseModelIfUnpinned(o.model);
		}
		syncObjectAttachment(o);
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

	void destroyObject(uint16_t id)
	{
		const auto it = objects.find(id);
		if (it == objects.end())
			return;
		for (auto& [cid, c] : objects)
			if (c.attach == Attach::Object && c.attachTarget == id)
				detachObject(c);
		detachObject(it->second);
		if (it->second.handle != -1)
			command(0x0108, { it->second.handle }); // DELETE_OBJECT
		const bool release = it->second.pendingSpawn && it->second.modelPinned;
		const int32_t model = it->second.model;
		objects.erase(it);
		if (release)
			releaseModelIfUnpinned(model);
	}

	void clearSlot(AttachedSlot& s)
	{
		if (s.handle != -1)
			command(0x0108, { s.handle }); // DELETE_OBJECT
		const bool release = s.modelRequested;
		const int32_t model = int32_t(s.model);
		s = {};
		if (release)
			releaseModelIfUnpinned(model);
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
			releaseModelIfUnpinned(p.model);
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
			releaseModelIfUnpinned(model);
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

	void applyObjectMaterials(Object& o, int& budget)
	{
		if (budget <= 0 || !o.materialMask)
			return;
		uint8_t* objPtr = game::objectPtr(o.handle);
		void* actor = objPtr ? *reinterpret_cast<void**>(objPtr + 0x20) : nullptr;
		if (!actor)
			return;
		if (actor != o.appliedActor)
		{
			o.appliedActor = actor;
			o.appliedMask = 0;
			o.materialRetries = 0;
		}
		for (uint8_t i = 0; i < materials::MaxSlots && budget > 0; ++i)
		{
			const uint16_t bit = uint16_t(1u << i);
			if (!(o.materialMask & bit) || (o.appliedMask & bit))
				continue;
			--budget;
			if (materials::apply(objPtr, i, o.materials[i]))
			{
				o.appliedMask |= bit;
				o.materialRetries = 0;
			}
			else
			{
				if (++o.materialRetries >= MaxMaterialRetries)
					o.appliedMask = o.materialMask;
				break;
			}
		}
	}

	void tickObjects(ULONGLONG now)
	{
		int matBudget = MaxMaterialAppliesPerFrame;
		for (auto it = objects.begin(); it != objects.end(); )
		{
			const uint16_t id = it->first;
			Object& o = it->second;
			if (o.pendingSpawn && o.handle == -1)
			{
				if (game::isModelLoaded(o.model))
				{
					if (!finalizeObjectSpawn(id, o, now))
					{
						it = objects.erase(it);
						continue;
					}
				}
				else if (now >= o.requestAt && now - o.requestAt >= MaxModelStreamMs)
				{
					const bool release = o.modelPinned;
					const int32_t model = o.model;
					o.pendingSpawn = false;
					o.modelPinned = false;
					if (release)
						releaseModelIfUnpinned(model);
					log("object %u: model %d stream timed out after %llums", id, model, static_cast<unsigned long long>(now - o.requestAt));
					it = objects.erase(it);
					continue;
				}
				else if (now >= o.lastRetryAt && now - o.lastRetryAt >= ModelStreamRetryMs)
				{
					game::requestModel(o.model);
					o.lastRetryAt = now;
				}
				++it;
				continue;
			}
			if (o.attach != Attach::None)
				syncObjectAttachment(o);
			if (uint8_t* objPtr = game::objectPtr(o.handle); objPtr && !*reinterpret_cast<void**>(objPtr + 0x20)
				&& shouldRetryMissingActor(o.actorRetries, DefaultMaxMissingActorRetries, now, o.lastActorRetryAt))
			{
				++o.actorRetries;
				o.lastActorRetryAt = now;
				if (ensureObjectActor(objPtr, o.model))
					placeObject(o);
			}
			if (!o.missingActorLogged && o.createdAt && now >= o.createdAt && now - o.createdAt >= 2000)
			{
				o.missingActorLogged = true;
				uint8_t* objPtr = game::objectPtr(o.handle);
				void* actor = objPtr ? *reinterpret_cast<void**>(objPtr + 0x20) : nullptr;
				if (!actor && missingActorLogCount < 24)
				{
					++missingActorLogCount;
					const uint32_t flags30 = objPtr ? *reinterpret_cast<const uint32_t*>(objPtr + 0x30) : 0;
					const uint8_t area = objPtr ? objPtr[0x57] : 0;
					log("object %u: no UE actor after 2s (model=%d pos=%.1f,%.1f,%.1f loaded=%d flags=%X area=%u)",
						id, o.model, o.pos.x, o.pos.y, o.pos.z, int(game::isModelLoaded(o.model)), flags30, unsigned(area));
				}
			}
			if (matBudget > 0 && o.materialMask)
			{
				uint8_t* objPtr = game::objectPtr(o.handle);
				void* actor = objPtr ? *reinterpret_cast<void**>(objPtr + 0x20) : nullptr;
				if (actor && (actor != o.appliedActor || o.appliedMask != o.materialMask))
					applyObjectMaterials(o, matBudget);
			}
			if (o.moveStart)
			{
				const float t = now <= o.moveStart ? 0.0f : std::min(float(now - o.moveStart) / o.moveMs, 1.0f);
				o.pos = { lerp(o.from.x, o.to.x, t), lerp(o.from.y, o.to.y, t), lerp(o.from.z, o.to.z, t) };
				if (o.rotTo.x != NoRotation)
					o.rot = { lerp(o.rotFrom.x, o.rotTo.x, t), lerp(o.rotFrom.y, o.rotTo.y, t), lerp(o.rotFrom.z, o.rotTo.z, t) };
				placeObject(o);
				if (t >= 1.0f)
					o.moveStart = 0;
			}
			++it;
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
				if (!pedPtr || !clump || !skel)
				{
					if (s.handle != -1)
						command(0x0108, { s.handle }), s.handle = -1;
					if (s.modelRequested)
					{
						s.modelRequested = false;
						releaseModelIfUnpinned(int32_t(s.model));
					}
					continue;
				}
				if (s.handle == -1)
				{
					if (s.spawnRetries >= MaxAttachedSpawnRetries)
						continue;
					if (!game::isModelLoaded(int32_t(s.model)))
					{
						if (!s.modelRequested)
						{
							game::requestModel(int32_t(s.model));
							s.modelRequested = true;
							s.requestAt = now;
							s.lastRetryAt = now;
						}
						else if (now >= s.requestAt && now - s.requestAt >= MaxModelStreamMs)
						{
							s.modelRequested = false;
							s.spawnRetries = MaxAttachedSpawnRetries;
							releaseModelIfUnpinned(int32_t(s.model));
							log("attached object (player %u): model %u stream timed out after %llums",
								playerId, s.model, static_cast<unsigned long long>(now - s.requestAt));
						}
						else if (now >= s.lastRetryAt && now - s.lastRetryAt >= ModelStreamRetryMs)
						{
							game::requestModel(int32_t(s.model));
							s.lastRetryAt = now;
						}
						continue;
					}
					Vec3 p;
					command(0x00A0, { ped, &p.x, &p.y, &p.z });
					if (s.model <= 0xFFFF)
						materials::ensureModelAssetResident(uint16_t(s.model));
					++inServerCreateObject;
					command(0x0107, { int32_t(s.model), p.x, p.y, p.z, &s.handle }); // CREATE_OBJECT
					--inServerCreateObject;
					if (s.modelRequested)
					{
						s.modelRequested = false;
						releaseModelIfUnpinned(int32_t(s.model));
					}
					if (s.handle == -1)
					{
						++s.spawnRetries;
						continue;
					}
					if (uint8_t* objPtr = game::objectPtr(s.handle))
						ensureObjectActor(objPtr, int32_t(s.model));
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
		const bool inVehicle = command(0x00DF, { game::localPed() }); // IS_CHAR_IN_ANY_CAR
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
						releaseModelIfUnpinned(p.model);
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
			if (p.type == 1 || p.type == 23)
			{
				const float dist = std::hypot(me.x - p.pos.x, me.y - p.pos.y, me.z - p.pos.z);
				if (p.waitLeave)
				{
					if (dist > 3.0f)
						p.waitLeave = false;
					continue;
				}
				if (!inVehicle && dist <= 1.5f)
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
				if (inVehicle && std::hypot(me.x - p.pos.x, me.y - p.pos.y, me.z - p.pos.z) <= 3.0f)
				{
					BitStream bs;
					bs.Write(id);
					netClient->rpc(Rpc::PickedUpPickup, &bs);
					command(0x0215, { p.handle }); // REMOVE_PICKUP
					p.handle = -1;
				}
				continue;
			}
			if (!command(0x0214, { p.handle })) // HAS_PICKUP_BEEN_COLLECTED
				continue;
			BitStream bs;
			bs.Write(id);
			netClient->rpc(Rpc::PickedUpPickup, &bs);
		}
	}
}

void registerHandlers(Client& client, int32_t (*pedOfPlayer)(uint16_t))
{
	netClient = &client;
	pedOf = pedOfPlayer;
	icons.fill(-1);
	initGangOverlayHook();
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
			command(0x017B, { game::localPed(), int32_t(weapon), int32_t(ammo) }); // SET_CHAR_AMMO
	});
	client.on(Rpc::SetPlayerTime, [](BitStream& bs) {
		if (bs.Read(hour) && bs.Read(minute))
			hour %= 24, minute %= 60, command(0x00C0, { int32_t(hour), int32_t(minute) }); // SET_TIME_OF_DAY
	});
	client.on(Rpc::SetWorldTime, [](BitStream& bs) {
		if (bs.Read(hour))
			hour %= 24, minute = 0, command(0x00C0, { int32_t(hour), 0 });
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
		if (bs.Read(ms) && !gameTimeSynced)
			gameTimeSynced = true, game::setGameTime(ms);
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
			command(0x020C, { pos.x, pos.y, pos.z, int32_t(type) }); // ADD_EXPLOSION
	});
	client.on(Rpc::PlaySound, [](BitStream& bs) {
		uint32_t sound;
		Vec3 pos;
		if (bs.Read(sound) && read(bs, pos))
			command(0x018C, { pos.x, pos.y, pos.z, int32_t(sound) }); // ADD_ONE_OFF_SOUND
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
			}
		}
		destroyObject(id);
		if (!custom_models::isValidModel(model))
			return log("object %u: model %d not supported yet", id, model);
		custom_models::ensureDrawDistance(model, drawDist);
		o.model = model;
		const ULONGLONG now = GetTickCount64();
		if (!game::isModelLoaded(model))
		{
			game::requestModel(model);
			o.pendingSpawn = true;
			o.modelPinned = true;
			o.requestAt = now;
			o.lastRetryAt = now;
			objects[id] = std::move(o);
			return;
		}
		Object& stored = objects[id] = std::move(o);
		if (!finalizeObjectSpawn(id, stored, now))
			objects.erase(id);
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
		it->second.materials[index] = std::move(slot);
		const uint16_t bit = uint16_t(1u << index);
		it->second.materialMask |= bit;
		it->second.appliedMask &= ~bit;
		it->second.materialRetries = 0;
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
		o.moveStart = 0;
		detachObject(o);
		if (playerId == 0xFFFF)
		{
			o.attach = Attach::None;
			o.attachTarget = 0xFFFF;
			return;
		}
		o.attach = Attach::Player;
		o.attachTarget = playerId;
		o.attachOffset = offset;
		o.attachRot = rot;
		o.attachSyncRot = true;
		syncObjectAttachment(o);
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
		s.active = true;
		slots[index] = s;
	});
	client.on(Rpc::RemoveBuilding, [](BitStream& bs) {
		int32_t model;
		Vec3 pos;
		float radius;
		if (!bs.Read(model) || !read(bs, pos) || !bs.Read(radius))
			return;
		if (removeRules.add(model, pos.x, pos.y, pos.z, radius))
		{
			removeDirty = true;
			scannedFoliageIsms.clear();
		}
	});
	client.on(Rpc::DestroyObject, [](BitStream& bs) {
		uint16_t id;
		if (bs.Read(id))
			destroyObject(id);
	});
	client.on(Rpc::SetObjectPos, [](BitStream& bs) {
		uint16_t id;
		Vec3 pos;
		if (bs.Read(id) && read(bs, pos) && objects.contains(id))
			objects[id].pos = pos, objects[id].moveStart = 0, placeObject(objects[id]);
	});
	client.on(Rpc::SetObjectRot, [](BitStream& bs) {
		uint16_t id;
		Vec3 rot;
		if (bs.Read(id) && read(bs, rot) && objects.contains(id))
			objects[id].rot = rot, placeObject(objects[id]);
	});
	client.on(Rpc::MoveObject, [](BitStream& bs) {
		uint16_t id;
		Vec3 cur, to, rot;
		float speed;
		if (!bs.Read(id) || !read(bs, cur) || !read(bs, to) || !bs.Read(speed) || !read(bs, rot) || !objects.contains(id) || speed <= 0)
			return;
		Object& o = objects[id];
		o.pos = o.from = cur;
		o.to = to;
		o.rotFrom = o.rot;
		o.rotTo = rot;
		o.moveMs = std::max(std::hypot(to.x - cur.x, to.y - cur.y, to.z - cur.z) / speed * 1000.0f, 1.0f);
		o.moveStart = GetTickCount64();
	});
	client.on(Rpc::StopObject, [](BitStream& bs) {
		uint16_t id;
		if (bs.Read(id) && objects.contains(id))
			objects[id].moveStart = 0;
	});

	client.on(Rpc::CreatePickup, [](BitStream& bs) {
		int32_t id;
		Pickup p;
		if (!bs.Read(id) || !bs.Read(p.model) || !bs.Read(p.type) || !read(bs, p.pos))
			return;
		destroyPickup(id);
		if (!custom_models::isValidModel(p.model))
			return;
		spawnPickup(p);
		pickups[id] = p;
	});
	client.on(Rpc::DestroyPickup, [](BitStream& bs) {
		int32_t id;
		if (bs.Read(id))
			destroyPickup(id);
	});

	client.on(Rpc::SetMapIcon, [](BitStream& bs) {
		uint8_t id, type, style;
		Vec3 pos;
		uint32_t color;
		if (!bs.Read(id) || !read(bs, pos) || !bs.Read(type) || !bs.Read(color) || !bs.Read(style) || id >= icons.size() || type > 63)
			return;
		removeBlip(icons[id]);
		if (type == 0)
		{
			command(0x018A, { pos.x, pos.y, pos.z, &icons[id] }); // ADD_BLIP_FOR_COORD
			command(0x0165, { icons[id], int32_t(color) });      // CHANGE_BLIP_COLOUR (RGBA)
		}
		else
			// Styles 0/2 are local, 1/3 global.
			command(style & 1 ? 0x02A8 : 0x04CE, { pos.x, pos.y, pos.z, int32_t(type), &icons[id] }); // ADD_(SHORT_RANGE_)SPRITE_BLIP_FOR_COORD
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
				game::releaseModel(int32_t(skin));
			return log("actor %u: skin %u failed to load", id, skin);
		}
		int32_t ped = -1;
		command(0x009A, { 4, int32_t(skin), pos.x, pos.y, pos.z - 1.0f, &ped }); // CREATE_CHAR
		if (needLoad)
			game::releaseModel(int32_t(skin));
		if (ped == -1)
			return;
		if (emptyDecisionMaker == -1)
			command(0x060A, { 0, &emptyDecisionMaker }); // LOAD_CHAR_DECISION_MAKER
		command(0x060B, { ped, emptyDecisionMaker });         // SET_CHAR_DECISION_MAKER
		command(0x00A1, { ped, pos.x, pos.y, pos.z - 1.0f }); // SET_CHAR_COORDINATES
		command(0x0173, { ped, angle });                      // SET_CHAR_HEADING
		command(0x07A0, { ped, 0 });                          // SET_CHAR_SUFFERS_CRITICAL_HITS
		command(0x0350, { ped, 1 });                          // SET_CHAR_STAY_IN_SAME_PLACE
		const int32_t proof = invulnerable ? 1 : 0;
		command(0x02AB, { ped, proof, proof, proof, proof, proof }); // SET_CHAR_PROOFS
		command(0x0223, { ped, health > 0.0f ? std::max(1, int32_t(health)) : 0 }); // SET_CHAR_HEALTH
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
	hideProceduralFoliage();
}

void reset()
{
	while (!objects.empty())
		destroyObject(objects.begin()->first);
	for (auto& [id, slots] : attachedSlots)
		for (AttachedSlot& s : slots)
			clearSlot(s);
	attachedSlots.clear();
	while (!pickups.empty())
		destroyPickup(pickups.begin()->first);
	while (!actors.empty())
		destroyActor(actors.begin()->first);
	for (int32_t& icon : icons)
		removeBlip(icon);
	clearCheckpoint(checkpoint);
	clearCheckpoint(race);
	bounds = {};
	lastBoundsWarn = 0;
	clockRuns = false;
	gameTimeSynced = false;
	game::setClock(false);
	gravity = DefaultGravity;
	disableEnterExits = false;
	removeRules.clear();
	foliageRemoveIndices.clear();
	scannedFoliageIsms.clear();
	removeDirty = false;
	hasLastRemoveScanPos = false;
	lastRemoveScanPos = {};
	lastRemoveScanMs = 0;
	missingActorLogCount = 0;
	currentInterior = 0;
	custom_models::restoreDrawDistances();
	materials::reset();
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
}

void tick(bool spawned)
{
	const ULONGLONG now = GetTickCount64();
	const bool needPos = !pickups.empty() || checkpoint.active || (spawned && !removeRules.empty());
	const Vec3 me = needPos ? localPos() : Vec3 {};
	if (removeDirty
		|| (spawned
			&& shouldRescanRemoveBuildings(!removeRules.empty(), hasLastRemoveScanPos, me.x, me.y, me.z,
				lastRemoveScanPos.x, lastRemoveScanPos.y, lastRemoveScanPos.z, now, lastRemoveScanMs)))
	{
		applyRemoveBuildings();
		if (spawned)
		{
			lastRemoveScanPos = me;
			hasLastRemoveScanPos = true;
			lastRemoveScanMs = now;
		}
	}
	if (!clockRuns)
		command(0x00C0, { int32_t(hour), int32_t(minute) }); // SA-MP's clock stands still unless toggled on
	if (spawned)
		enforceBounds(now);
	tickObjects(now);
	tickAttachedObjects(now);
	if (!pickups.empty() || checkpoint.active)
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
	for (const auto& [id, o] : objects)
		if (o.handle != -1 && game::objectPtr(o.handle) == ptr)
			return id;
	return 0xFFFF;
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
	placeObject(o);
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
}
