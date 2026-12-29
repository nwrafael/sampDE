#include "far_objects.hpp"

#include "custom_models.hpp"
#include "game.hpp"
#include "log.hpp"
#include "map_cache.hpp"
#include "materials.hpp"
#include "memory.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sampde::far_objects
{
namespace
{
	constexpr uint32_t kInternalFlagsInvalid = (1u << 28) | (1u << 29); // Unreachable | PendingKill
	constexpr uint32_t kObjectFlagsDestroyed = 0x00008000u | 0x00010000u; // RF_BeginDestroyed | RF_FinishDestroyed
	constexpr uint64_t kReconcileIntervalMs = 250;
	constexpr float kReconcileMoveDistMeters = 8.0f;
	constexpr uint64_t kModelLoadTimeoutMs = 10000;
	constexpr size_t kSetMaterialVtableOffset = 0x568;

	struct CachedObj
	{
		uint8_t* ptr = nullptr;
		int32_t index = -1;
		uint64_t name = 0;
	};

	uint8_t* (*findFunctionByName)(uint8_t* cls, uint64_t name, int32_t includeSuper) = nullptr;
	uint8_t*** guobjObjects = nullptr;
	int32_t* guobjNumElements = nullptr;

	uint8_t* clsGameplay = nullptr;
	uint8_t* clsActor = nullptr;
	uint8_t* clsActorComp = nullptr;
	uint8_t* clsSceneComp = nullptr;
	uint8_t* clsPrimComp = nullptr;
	uint8_t* clsStaticMesh = nullptr;
	uint8_t* clsHism = nullptr;
	uint8_t* cdoGameplay = nullptr;

	uint8_t* fnBeginSpawn = nullptr;
	uint8_t* fnFinishSpawn = nullptr;
	uint8_t* fnDestroyActor = nullptr;
	uint8_t* fnSetActorCollision = nullptr;
	uint8_t* fnAddComponentByClass = nullptr;
	uint8_t* fnDestroyComponent = nullptr;
	uint8_t* fnSetStaticMesh = nullptr;
	uint8_t* fnSetMobility = nullptr;
	uint8_t* fnSetCollisionEnabled = nullptr;
	uint8_t* fnSetCullDistance = nullptr;
	uint8_t* fnSetCullDistances = nullptr;
	uint8_t* fnSetMaterial = nullptr;
	uint8_t* fnAddInstanceWorldSpace = nullptr;
	uint8_t* fnRemoveInstance = nullptr;
	uint8_t* fnClearInstances = nullptr;
	uint8_t* fnGetBoundingBox = nullptr;
	uint8_t* fnGetNumSections = nullptr;

	bool initTried = false;
	bool ready = false;

	std::atomic<bool> farEnabled { true };
	std::atomic<int> farDistMeters { kDefaultFarDistMeters };

	bool vwSuspended = false;
	bool cacheDirty = false;
	bool cullDistDirty = false;
	uint64_t frameCounter = 0;
	uint64_t lastReconcileMs = 0;
	bool hasLastReconcilePos = false;
	float lastReconcileX = 0.0f, lastReconcileY = 0.0f;
	int lastInterior = -1;

	uint8_t* containerWorld = nullptr;
	CachedObj containerActor {};

	struct BucketKey
	{
		int32_t meshObjIndex = -1;
		uint64_t matSigHash = 0;
		bool operator==(const BucketKey&) const = default;
	};

	struct BucketKeyHash
	{
		size_t operator()(const BucketKey& k) const noexcept
		{
			uint64_t h = 14695981039346656037ull;
			h ^= static_cast<uint32_t>(k.meshObjIndex);
			h *= 1099511628211ull;
			h ^= k.matSigHash;
			h *= 1099511628211ull;
			return static_cast<size_t>(h);
		}
	};

	struct HismBucket
	{
		uint32_t id = 0;
		BucketKey key {};
		int32_t modelId = 0;
		CachedObj comp {};
		CachedObj mesh {};
		uint32_t sampleCacheHandle = map_cache::kInvalidHandle;
		bool materialsApplied = false;
		uint64_t lastUsedFrame = 0;
	};

	uint32_t nextBucketId = 1;
	std::unordered_map<BucketKey, HismBucket, BucketKeyHash> buckets;
	std::unordered_map<uint32_t, BucketKey> bucketIdToKey;
	HismSwapPopTracker tracker;

	std::unordered_map<int32_t, CachedObj> modelMeshCache;
	std::unordered_set<int32_t> failedModels;

	struct InFlightLoad
	{
		int32_t modelId = 0;
		uint64_t requestedAtMs = 0;
		bool weRequested = false;
	};
	std::vector<InFlightLoad> inFlightLoads;

	std::unordered_set<uint32_t> suppressedHandles;
	std::unordered_map<uint32_t, uint64_t> pendingHandoffs;

	// Reusable scratch buffers (zero per-frame heap allocations once warmed up).
	struct RankedCandidate
	{
		map_cache::FarCandidate cand;
		float priority = 0.0f;
	};
	std::vector<RankedCandidate> scratchCandidates;
	std::unordered_map<uint32_t, map_cache::FarCandidate> desiredSet;
	std::vector<uint32_t> scratchToRemove;
	std::vector<uint32_t> scratchToAdd;
	std::vector<std::pair<uint8_t, materials::Slot>> scratchMatOverrides;

	void callFn(uint8_t* obj, uint8_t* fn, void* params)
	{
		if (!obj || !fn)
			return;
		auto* vtbl = *reinterpret_cast<uint8_t***>(obj);
		reinterpret_cast<void (*)(uint8_t*, uint8_t*, void*)>(vtbl[0x218 / sizeof(void*)])(obj, fn, params);
	}

	bool isReadableMemory(const void* ptr, size_t size)
	{
		if (!ptr || uintptr_t(ptr) < 0x10000)
			return false;
		MEMORY_BASIC_INFORMATION mbi {};
		if (VirtualQuery(ptr, &mbi, sizeof(mbi)) != sizeof(mbi))
			return false;
		if (mbi.State != MEM_COMMIT)
			return false;
		const DWORD prot = mbi.Protect & 0xFFu;
		if (prot == PAGE_NOACCESS || (mbi.Protect & PAGE_GUARD) != 0)
			return false;
		const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
		const uintptr_t reqEnd = reinterpret_cast<uintptr_t>(ptr) + size;
		return reqEnd >= reinterpret_cast<uintptr_t>(ptr) && reqEnd <= regionEnd;
	}

	bool isLiveUObject(const uint8_t* ptr)
	{
		if (!ptr || uintptr_t(ptr) < 0x10000 || (uintptr_t(ptr) & 7u) != 0
			|| !guobjObjects || !*guobjObjects || !guobjNumElements)
			return false;
		if (!isReadableMemory(ptr, 0x20))
			return false;
		const int32_t idx = *reinterpret_cast<const int32_t*>(ptr + 0x0C);
		if (idx < 0 || idx >= *guobjNumElements)
			return false;
		uint8_t* chunk = (*guobjObjects)[idx >> 16];
		if (!chunk)
			return false;
		const uint8_t* item = chunk + size_t(idx & 0xFFFF) * 0x18;
		if (*reinterpret_cast<uint8_t* const*>(item) != ptr)
			return false;
		if ((*reinterpret_cast<const uint32_t*>(item + 8) & kInternalFlagsInvalid) != 0)
			return false;
		return (*reinterpret_cast<const uint32_t*>(ptr + 0x08) & kObjectFlagsDestroyed) == 0;
	}

	bool isValidActor(uint8_t* actor)
	{
		if (!isLiveUObject(actor))
			return false;
		return (*reinterpret_cast<const uint8_t*>(actor + 0x5C) & 8u) == 0;
	}

	CachedObj makeCachedObj(uint8_t* obj)
	{
		if (!obj || !isLiveUObject(obj))
			return {};
		return { obj, *reinterpret_cast<const int32_t*>(obj + 0x0C), *reinterpret_cast<const uint64_t*>(obj + 0x18) };
	}

	uint8_t* resolveCachedObj(const CachedObj& c)
	{
		if (!c.ptr || uintptr_t(c.ptr) < 0x10000 || (uintptr_t(c.ptr) & 7u) != 0 || c.index < 0
			|| !guobjObjects || !*guobjObjects || !guobjNumElements)
			return nullptr;
		if (c.index >= *guobjNumElements)
			return nullptr;
		uint8_t* chunk = (*guobjObjects)[c.index >> 16];
		if (!chunk)
			return nullptr;
		const uint8_t* item = chunk + size_t(c.index & 0xFFFF) * 0x18;
		if (*reinterpret_cast<uint8_t* const*>(item) != c.ptr)
			return nullptr;
		if ((*reinterpret_cast<const uint32_t*>(item + 8) & kInternalFlagsInvalid) != 0)
			return nullptr;
		if ((*reinterpret_cast<const uint32_t*>(c.ptr + 0x08) & kObjectFlagsDestroyed) != 0)
			return nullptr;
		if (*reinterpret_cast<const int32_t*>(c.ptr + 0x0C) != c.index)
			return nullptr;
		if (*reinterpret_cast<const uint64_t*>(c.ptr + 0x18) != c.name)
			return nullptr;
		return c.ptr;
	}

	uint8_t* resolveValidActor(const CachedObj& c)
	{
		uint8_t* actor = resolveCachedObj(c);
		if (!actor)
			return nullptr;
		return (*reinterpret_cast<const uint8_t*>(actor + 0x5C) & 8u) == 0 ? actor : nullptr;
	}

	uint8_t* findCdo(uint8_t* cls)
	{
		if (!cls || !guobjObjects || !*guobjObjects || !guobjNumElements)
			return nullptr;
		const int32_t count = *guobjNumElements;
		uint8_t** chunks = *guobjObjects;
		for (int32_t i = 0; i < count; ++i)
		{
			uint8_t* chunk = chunks[i >> 16];
			if (!chunk)
				continue;
			uint8_t* item = chunk + size_t(i & 0xFFFF) * 0x18;
			if ((*reinterpret_cast<const uint32_t*>(item + 8) & kInternalFlagsInvalid) != 0)
				continue;
			uint8_t* obj = *reinterpret_cast<uint8_t**>(item);
			if (!obj)
				continue;
			const uint32_t objFlags = *reinterpret_cast<const uint32_t*>(obj + 0x08);
			if ((objFlags & 0x10u) && (objFlags & kObjectFlagsDestroyed) == 0
				&& *reinterpret_cast<uint8_t* const*>(obj + 0x10) == cls)
				return obj;
		}
		return nullptr;
	}

	uint8_t* findFn(uint8_t* cls, const wchar_t* name)
	{
		if (!cls || !findFunctionByName)
			return nullptr;
		return findFunctionByName(cls, materials::makeName(name), 1);
	}

	bool ensureInit()
	{
		if (ready)
			return true;
		if (initTried || !materials::isReady())
			return false;
		initTried = true;

		findFunctionByName = reinterpret_cast<decltype(findFunctionByName)>(
			mem::find("44 89 44 24 18 53 55 57 41 55 48 83 EC 48 8B 81 38 01 00 00"));
		if (uint8_t* gu = mem::find(
				"F6 41 5C 08 48 8B D9 75 62 8B 41 0C 3B 05 ? ? ? ? 7D 2A 99 0F B7 D2 03 C2 8B C8 0F B7 C0 2B C2 48 98 C1 F9 10 48 63 C9 48 8D 14 40 48 8B 05 ? ? ? ?"))
		{
			guobjNumElements = reinterpret_cast<int32_t*>(mem::rip(gu + 14));
			guobjObjects = reinterpret_cast<uint8_t***>(mem::rip(gu + 48));
		}

		clsGameplay = materials::loadObject(L"/Script/Engine.GameplayStatics");
		clsActor = materials::loadObject(L"/Script/Engine.Actor");
		clsActorComp = materials::loadObject(L"/Script/Engine.ActorComponent");
		clsSceneComp = materials::loadObject(L"/Script/Engine.SceneComponent");
		clsPrimComp = materials::loadObject(L"/Script/Engine.PrimitiveComponent");
		clsStaticMesh = materials::loadObject(L"/Script/Engine.StaticMesh");
		// Use UInstancedStaticMeshComponent (ISM) rather than HISM: avoids UE4 HISM's async
		// BuildTreeAsync/FClusterBuilder TaskGraph waits (which hang GameThread on custom pak
		// meshes like 18646) and guarantees exact PerInstanceSMData.RemoveAtSwap parity.
		clsHism = materials::loadObject(L"/Script/Engine.InstancedStaticMeshComponent");
		if (!clsHism)
			clsHism = materials::loadObject(L"/Script/Engine.HierarchicalInstancedStaticMeshComponent");

		cdoGameplay = findCdo(clsGameplay);

		fnBeginSpawn = findFn(clsGameplay, L"BeginDeferredActorSpawnFromClass");
		fnFinishSpawn = findFn(clsGameplay, L"FinishSpawningActor");
		fnDestroyActor = findFn(clsActor, L"K2_DestroyActor");
		fnSetActorCollision = findFn(clsActor, L"SetActorEnableCollision");
		fnAddComponentByClass = findFn(clsActor, L"AddComponentByClass");
		fnDestroyComponent = findFn(clsActorComp ? clsActorComp : clsHism, L"K2_DestroyComponent");
		fnSetStaticMesh = findFn(materials::staticMeshCompClass(), L"SetStaticMesh");
		fnSetMobility = findFn(clsSceneComp, L"SetMobility");
		fnSetCollisionEnabled = findFn(clsPrimComp, L"SetCollisionEnabled");
		fnSetCullDistance = findFn(clsPrimComp, L"SetCullDistance");
		fnSetCullDistances = findFn(clsHism, L"SetCullDistances");
		fnSetMaterial = findFn(clsPrimComp, L"SetMaterial");
		fnAddInstanceWorldSpace = findFn(clsHism, L"AddInstanceWorldSpace");
		fnRemoveInstance = findFn(clsHism, L"RemoveInstance");
		fnClearInstances = findFn(clsHism, L"ClearInstances");
		fnGetBoundingBox = findFn(clsStaticMesh, L"GetBoundingBox");
		fnGetNumSections = findFn(clsStaticMesh, L"GetNumSections");

		ready = findFunctionByName && guobjObjects && guobjNumElements && cdoGameplay && clsActor && clsHism
			&& fnBeginSpawn && fnFinishSpawn && fnDestroyActor && fnAddComponentByClass && fnSetStaticMesh
			&& fnAddInstanceWorldSpace && fnRemoveInstance && fnClearInstances;

		log("far_objects: ready=%d clsHism=%p addComp=%p delComp=%p addInst=%p remInst=%p clrInst=%p setCol=%p setCull=%p",
			ready ? 1 : 0, clsHism, fnAddComponentByClass, fnDestroyComponent, fnAddInstanceWorldSpace, fnRemoveInstance,
			fnClearInstances, fnSetCollisionEnabled, fnSetCullDistance);
		if (!ready)
			log("far_objects: disabled due to missing UE4 UFunction(s)");
		return ready;
	}

	uint8_t* spawnContainerActor(uint8_t* world)
	{
		if (!world || !clsActor || !cdoGameplay)
			return nullptr;
		const UeTransform xf {};
		alignas(16) struct
		{
			uint8_t* worldContext;
			uint8_t* actorClass;
			UeTransform spawnTransform;
			uint8_t collisionHandling;
			uint8_t pad0[7];
			uint8_t* owner;
			uint8_t* ret;
			uint8_t pad1[64];
		} bp { world, clsActor, xf, 1 /*AlwaysSpawn*/, {}, nullptr, nullptr, {} };
		callFn(cdoGameplay, fnBeginSpawn, &bp);
		if (!bp.ret)
			return nullptr;

		alignas(16) struct
		{
			uint8_t* actor;
			uint8_t pad0[8];
			UeTransform spawnTransform;
			uint8_t* ret;
			uint8_t pad1[64];
		} fp { bp.ret, {}, xf, nullptr, {} };
		callFn(cdoGameplay, fnFinishSpawn, &fp);
		uint8_t* actor = fp.ret ? fp.ret : bp.ret;
		if (actor && fnSetActorCollision)
		{
			alignas(16) struct
			{
				uint8_t enable;
				uint8_t pad[31];
			} cp { 0, {} };
			callFn(actor, fnSetActorCollision, &cp);
		}
		return actor;
	}

	bool isRenderableStaticMesh(uint8_t* mesh, float* outRadiusMeters = nullptr)
	{
		if (!mesh || !isLiveUObject(mesh) || !materials::isStaticMesh(mesh))
			return false;
		if (fnGetNumSections)
		{
			alignas(16) struct
			{
				int32_t inLod;
				int32_t ret;
				uint8_t pad[24];
			} sp { 0, 0, {} };
			callFn(mesh, fnGetNumSections, &sp);
			if (sp.ret <= 0)
				return false;
		}
		if (fnGetBoundingBox)
		{
			struct FBox
			{
				float minX, minY, minZ;
				float maxX, maxY, maxZ;
				uint8_t isValid;
			};
			alignas(16) struct
			{
				FBox ret;
				uint8_t pad[32];
			} bp {};
			callFn(mesh, fnGetBoundingBox, &bp);
			const FBox& box = bp.ret;
			if (!box.isValid
				|| !std::isfinite(box.minX) || !std::isfinite(box.minY) || !std::isfinite(box.minZ)
				|| !std::isfinite(box.maxX) || !std::isfinite(box.maxY) || !std::isfinite(box.maxZ))
				return false;
			const float ex = (box.maxX - box.minX) * 0.5f;
			const float ey = (box.maxY - box.minY) * 0.5f;
			const float ez = (box.maxZ - box.minZ) * 0.5f;
			if (ex < 0.0f || ey < 0.0f || ez < 0.0f)
				return false;
			const float maxAxis = std::max({ ex, ey, ez });
			if (!(maxAxis > 0.01f && maxAxis < 1e7f))
				return false;
			if (outRadiusMeters)
			{
				const float rMeters = std::sqrt(ex * ex + ey * ey + ez * ez) * 0.01f;
				if (std::isfinite(rMeters) && rMeters > 0.1f && rMeters < 2000.0f)
					*outRadiusMeters = rMeters;
			}
		}
		return true;
	}

	void setComponentCullDistance(uint8_t* comp, float cullCm)
	{
		if (!comp || !isLiveUObject(comp))
			return;
		if (fnSetCullDistance)
		{
			alignas(16) struct
			{
				float newCullDistance;
				uint8_t pad[28];
			} p { cullCm, {} };
			callFn(comp, fnSetCullDistance, &p);
		}
		if (fnSetCullDistances)
		{
			const int32_t endCm = static_cast<int32_t>(std::clamp(cullCm, 0.0f, 1e7f));
			alignas(16) struct
			{
				int32_t startCullDistance;
				int32_t endCullDistance;
				uint8_t pad[24];
			} p { 0, endCm, {} };
			callFn(comp, fnSetCullDistances, &p);
		}
	}

	void clearComponentInstances(uint8_t* comp)
	{
		if (!comp || !fnClearInstances || !isLiveUObject(comp))
			return;
		uint8_t pad[32] {};
		callFn(comp, fnClearInstances, pad);
	}

	void destroyHismComponent(uint8_t* comp)
	{
		if (!comp)
			return;
		clearComponentInstances(comp);
		if (fnDestroyComponent && isLiveUObject(comp))
		{
			alignas(16) struct
			{
				uint8_t* object;
				uint8_t pad[32];
			} dp { comp, {} };
			callFn(comp, fnDestroyComponent, &dp);
		}
	}

	uint8_t* createHismComponent(uint8_t* actor, uint8_t* mesh)
	{
		if (!actor || !mesh || !isValidActor(actor) || !isRenderableStaticMesh(mesh))
			return nullptr;
		const UeTransform identityXf {};
		alignas(16) struct
		{
			uint8_t* compClass;
			uint8_t bManualAttachment;
			uint8_t pad0[7];
			UeTransform relativeTransform;
			uint8_t bDeferredFinish;
			uint8_t pad1[7];
			uint8_t* returnValue;
			uint8_t pad2[32];
		} p { clsHism, 0, {}, identityXf, 0, {}, nullptr, {} };
		callFn(actor, fnAddComponentByClass, &p);
		uint8_t* comp = p.returnValue;
		if (!comp || !isLiveUObject(comp))
			return nullptr;

		if (fnSetMobility)
		{
			alignas(16) struct
			{
				uint8_t mobility;
				uint8_t pad[31];
			} mp { 2 /*Movable*/, {} };
			callFn(comp, fnSetMobility, &mp);
		}
		if (fnSetCollisionEnabled)
		{
			alignas(16) struct
			{
				uint8_t newType;
				uint8_t pad[31];
			} cp { 0 /*NoCollision*/, {} };
			callFn(comp, fnSetCollisionEnabled, &cp);
		}
		materials::setPrimitiveCastShadow(comp, false);

		alignas(16) struct
		{
			uint8_t* newMesh;
			uint8_t returnValue;
			uint8_t pad[31];
		} smp { mesh, 0, {} };
		callFn(comp, fnSetStaticMesh, &smp);
		if (smp.returnValue == 0)
		{
			destroyHismComponent(comp);
			return nullptr;
		}

		const float cullCm = static_cast<float>(farDistMeters.load(std::memory_order_acquire)) * 250.0f;
		setComponentCullDistance(comp, cullCm);
		return comp;
	}

	void releaseAllInFlightLoads()
	{
		for (const InFlightLoad& l : inFlightLoads)
		{
			if (l.weRequested)
				game::releaseModel(l.modelId);
		}
		inFlightLoads.clear();
	}

	void clearAllBucketInstances()
	{
		for (auto& [key, b] : buckets)
		{
			if (uint8_t* comp = resolveCachedObj(b.comp))
				clearComponentInstances(comp);
		}
		tracker.clearAll();
	}

	void teardownContainer()
	{
		if (uint8_t* actor = resolveValidActor(containerActor))
		{
			uint8_t buf[64] {};
			callFn(actor, fnDestroyActor, buf);
		}
		containerActor = {};
		containerWorld = nullptr;
		buckets.clear();
		bucketIdToKey.clear();
		tracker.clearAll();
		desiredSet.clear();
		hasLastReconcilePos = false;
	}

	bool ensureContainerActor()
	{
		uint8_t* curWorld = static_cast<uint8_t*>(game::uiWorld());
		if (!curWorld)
		{
			if (containerActor.ptr)
				teardownContainer();
			return false;
		}
		if (containerActor.ptr && (curWorld != containerWorld || !resolveValidActor(containerActor)))
			teardownContainer();
		if (!containerActor.ptr)
		{
			uint8_t* actor = spawnContainerActor(curWorld);
			if (!actor)
				return false;
			containerActor = makeCachedObj(actor);
			if (!containerActor.ptr)
				return false;
			containerWorld = curWorld;
		}
		return true;
	}

	void removeActiveInstance(uint32_t cacheHandle)
	{
		const auto* slot = tracker.find(cacheHandle);
		if (!slot)
			return;
		const uint32_t bucketId = slot->bucketId;
		const int32_t instanceIndex = slot->instanceIndex;
		const auto kit = bucketIdToKey.find(bucketId);
		if (kit == bucketIdToKey.end())
		{
			tracker.remove(cacheHandle);
			return;
		}
		const auto bit = buckets.find(kit->second);
		if (bit == buckets.end())
		{
			tracker.clearBucket(bucketId);
			bucketIdToKey.erase(kit);
			return;
		}
		uint8_t* comp = resolveCachedObj(bit->second.comp);
		if (!comp)
		{
			tracker.clearBucket(bucketId);
			return;
		}

		alignas(16) struct
		{
			int32_t instanceIndex;
			uint8_t returnValue;
			uint8_t pad[32];
		} rp { instanceIndex, 0, {} };
		callFn(comp, fnRemoveInstance, &rp);
		if (rp.returnValue != 0)
		{
			tracker.remove(cacheHandle);
		}
		else
		{
			log("far_objects: RemoveInstance failed (bucket=%u idx=%d handle=%u), resetting bucket",
				bucketId, instanceIndex, cacheHandle);
			clearComponentInstances(comp);
			tracker.clearBucket(bucketId);
			cacheDirty = true;
		}
	}

	HismBucket* getOrCreateBucket(uint8_t* mesh, const map_cache::FarCandidate& fc)
	{
		if (!mesh || !isLiveUObject(mesh))
			return nullptr;
		const int32_t meshIdx = *reinterpret_cast<const int32_t*>(mesh + 0x0C);
		const BucketKey key { meshIdx, fc.matSigHash };
		if (const auto it = buckets.find(key); it != buckets.end())
		{
			if (resolveCachedObj(it->second.comp))
			{
				it->second.lastUsedFrame = frameCounter;
				return &it->second;
			}
			tracker.clearBucket(it->second.id);
			bucketIdToKey.erase(it->second.id);
			buckets.erase(it);
		}

		// Evict empty buckets first when at capacity.
		if (buckets.size() >= kMaxHismBuckets)
		{
			for (auto it = buckets.begin(); it != buckets.end();)
			{
				if (tracker.bucketSize(it->second.id) == 0)
				{
					if (uint8_t* comp = resolveCachedObj(it->second.comp))
						destroyHismComponent(comp);
					bucketIdToKey.erase(it->second.id);
					it = buckets.erase(it);
				}
				else
				{
					++it;
				}
			}
		}

		// If still full, evict LRU bucket.
		if (buckets.size() >= kMaxHismBuckets)
		{
			auto oldest = buckets.begin();
			for (auto it = buckets.begin(); it != buckets.end(); ++it)
			{
				if (it->second.lastUsedFrame < oldest->second.lastUsedFrame)
					oldest = it;
			}
			if (oldest != buckets.end())
			{
				if (uint8_t* comp = resolveCachedObj(oldest->second.comp))
					destroyHismComponent(comp);
				tracker.clearBucket(oldest->second.id);
				bucketIdToKey.erase(oldest->second.id);
				buckets.erase(oldest);
			}
		}

		uint8_t* actor = resolveValidActor(containerActor);
		if (!actor)
			return nullptr;
		uint8_t* comp = createHismComponent(actor, mesh);
		if (!comp)
			return nullptr;

		HismBucket b {};
		b.id = nextBucketId++;
		b.key = key;
		b.modelId = fc.modelId;
		b.comp = makeCachedObj(comp);
		b.mesh = makeCachedObj(mesh);
		b.sampleCacheHandle = fc.handle;
		b.materialsApplied = (fc.matSigHash == 0);
		b.lastUsedFrame = frameCounter;

		auto [it, _] = buckets.emplace(key, std::move(b));
		bucketIdToKey.emplace(it->second.id, key);
		log("far_objects: created HISM bucket id=%u model=%d matSig=%016llx comp=%p",
			it->second.id, fc.modelId, static_cast<unsigned long long>(fc.matSigHash), comp);
		return &it->second;
	}

	bool addActiveInstance(const map_cache::FarCandidate& fc)
	{
		if (tracker.activeCount() >= kMaxActiveFarInstances)
			return false;
		if (tracker.find(fc.handle))
			return false;
		if (!std::isfinite(fc.x) || !std::isfinite(fc.y) || !std::isfinite(fc.z)
			|| !std::isfinite(fc.rx) || !std::isfinite(fc.ry) || !std::isfinite(fc.rz))
			return false;
		const auto mit = modelMeshCache.find(fc.modelId);
		if (mit == modelMeshCache.end())
			return false;
		uint8_t* mesh = resolveCachedObj(mit->second);
		if (!mesh || !isRenderableStaticMesh(mesh))
		{
			modelMeshCache.erase(mit);
			failedModels.insert(fc.modelId);
			return false;
		}
		HismBucket* b = getOrCreateBucket(mesh, fc);
		if (!b)
			return false;
		uint8_t* comp = resolveCachedObj(b->comp);
		if (!comp)
			return false;

		const int32_t expectedIndex = static_cast<int32_t>(tracker.bucketSize(b->id));
		alignas(16) struct
		{
			UeTransform worldTransform;
			int32_t returnValue;
			uint8_t pad[32];
		} ap { gtaToUeTransform(fc.x, fc.y, fc.z, fc.rx, fc.ry, fc.rz), -1, {} };
		callFn(comp, fnAddInstanceWorldSpace, &ap);
		if (ap.returnValue < 0)
			return false;

		if (ap.returnValue != expectedIndex)
		{
			log("far_objects: AddInstance index mismatch (bucket=%u got=%d expected=%d handle=%u), resetting bucket",
				b->id, ap.returnValue, expectedIndex, fc.handle);
			clearComponentInstances(comp);
			tracker.clearBucket(b->id);
			cacheDirty = true;
			return false;
		}

		int32_t trackedIdx = -1;
		if (!tracker.add(fc.handle, b->id, trackedIdx) || trackedIdx != ap.returnValue)
		{
			clearComponentInstances(comp);
			tracker.clearBucket(b->id);
			cacheDirty = true;
			return false;
		}
		b->lastUsedFrame = frameCounter;
		if (tracker.activeCount() == 1)
			log("far_objects: added first HISM instance handle=%u model=%d bucket=%u idx=%d",
				fc.handle, fc.modelId, b->id, ap.returnValue);
		return true;
	}

	void queueAsyncModelLoad(int32_t modelId, uint64_t nowMs)
	{
		if (inFlightLoads.size() >= kMaxInFlightModelRequests)
			return;
		if (modelId < 0 || modelId == 19300 || failedModels.contains(modelId) || modelMeshCache.contains(modelId))
			return;
		if (!custom_models::hasModelAsset(modelId))
		{
			failedModels.insert(modelId);
			return;
		}
		for (const InFlightLoad& l : inFlightLoads)
		{
			if (l.modelId == modelId)
				return;
		}
		const bool alreadyLoaded = game::isModelLoaded(modelId);
		if (!alreadyLoaded)
			game::requestModel(modelId);
		inFlightLoads.push_back(InFlightLoad { modelId, nowMs, !alreadyLoaded });
	}

	void pollAsyncModelLoads(uint64_t nowMs)
	{
		size_t resolvedThisFrame = 0;
		for (size_t i = 0; i < inFlightLoads.size();)
		{
			const InFlightLoad l = inFlightLoads[i];
			if (game::isModelLoaded(l.modelId))
			{
				if (resolvedThisFrame >= kMaxModelAssetResolvesPerFrame)
				{
					++i;
					continue;
				}
				++resolvedThisFrame;
				uint8_t* obj = materials::resolveModelAsset(l.modelId);
				if (l.weRequested)
					game::releaseModel(l.modelId);
				inFlightLoads.erase(inFlightLoads.begin() + ptrdiff_t(i));
				if (obj && isRenderableStaticMesh(obj))
				{
					modelMeshCache[l.modelId] = makeCachedObj(obj);
				}
				else
				{
					failedModels.insert(l.modelId);
				}
				cacheDirty = true;
				continue;
			}
			if (nowMs >= l.requestedAtMs && (nowMs - l.requestedAtMs) >= kModelLoadTimeoutMs)
			{
				if (l.weRequested)
					game::releaseModel(l.modelId);
				inFlightLoads.erase(inFlightLoads.begin() + ptrdiff_t(i));
				cacheDirty = true;
				continue;
			}
			++i;
		}
	}

	void applyPendingBucketMaterials()
	{
		size_t budget = kMaxMaterialResolvesPerFrame;
		for (auto& [key, b] : buckets)
		{
			if (budget == 0)
				break;
			if (b.materialsApplied || b.key.matSigHash == 0)
				continue;
			uint8_t* comp = resolveCachedObj(b.comp);
			if (!comp)
				continue;
			if (!map_cache::copyMaterialOverrides(b.sampleCacheHandle, scratchMatOverrides))
			{
				b.materialsApplied = true;
				continue;
			}
			bool anyPending = false;
			using SetMaterialFn = void (*)(void*, int32_t, void*);
			auto* const* vtable = *reinterpret_cast<SetMaterialFn* const*>(comp);
			const SetMaterialFn setMat = vtable ? vtable[kSetMaterialVtableOffset / sizeof(void*)] : nullptr;

			for (const auto& [slotIdx, slot] : scratchMatOverrides)
			{
				if (budget == 0)
				{
					anyPending = true;
					break;
				}
				bool pending = false;
				uint8_t* mat = materials::resolveSlotMaterial(slot, b.modelId, pending);
				--budget;
				if (pending)
				{
					anyPending = true;
					continue;
				}
				if (mat && isLiveUObject(mat))
				{
					if (fnSetMaterial)
					{
						alignas(16) struct
						{
							int32_t elementIndex;
							uint8_t pad0[4];
							uint8_t* material;
							uint8_t pad1[32];
						} mp { int32_t(slotIdx), {}, mat, {} };
						callFn(comp, fnSetMaterial, &mp);
					}
					else if (setMat)
					{
						setMat(comp, int32_t(slotIdx), mat);
					}
				}
			}
			if (!anyPending)
				b.materialsApplied = true;
		}
	}

	float modelBoundRadius(int32_t modelId) noexcept
	{
		if (modelId >= 0)
		{
			if (const uint8_t* col = custom_models::colModel(static_cast<uint32_t>(modelId)))
			{
				if (!game::isFallbackColModel(col))
				{
					const float r = reinterpret_cast<const float*>(col + 0x18)[3];
					if (std::isfinite(r) && r > 0.1f && r < 2000.0f)
						return r;
				}
			}
			if (const auto it = modelMeshCache.find(modelId); it != modelMeshCache.end())
			{
				if (uint8_t* mesh = resolveCachedObj(it->second))
				{
					float meshRadius = 0.0f;
					if (isRenderableStaticMesh(mesh, &meshRadius) && meshRadius > 0.1f)
						return meshRadius;
				}
			}
		}
		return 2.0f;
	}
}

void init()
{
	ensureInit();
}

void reset()
{
	teardownContainer();
	releaseAllInFlightLoads();
	suppressedHandles.clear();
	pendingHandoffs.clear();
	modelMeshCache.clear();
	failedModels.clear();
	vwSuspended = false;
	cacheDirty = false;
	cullDistDirty = true;
	lastInterior = -1;
	lastReconcileMs = 0;
}

void registerModelMesh(int32_t modelId, uint8_t* staticMesh)
{
	if (modelId < 0 || !staticMesh || !materials::isStaticMesh(staticMesh))
		return;
	if (!ensureInit())
		return;
	if (!isRenderableStaticMesh(staticMesh))
		return;
	const auto it = modelMeshCache.find(modelId);
	if (it != modelMeshCache.end() && resolveCachedObj(it->second) == staticMesh)
		return;
	modelMeshCache[modelId] = makeCachedObj(staticMesh);
	failedModels.erase(modelId);
	cacheDirty = true;
}

void onLiveObjectBound(uint32_t cacheHandle, bool hasLiveActor, uint64_t nowMs)
{
	if (cacheHandle == map_cache::kInvalidHandle)
		return;
	if (hasLiveActor)
	{
		suppressForLive(cacheHandle);
	}
	else
	{
		pendingHandoffs[cacheHandle] = nowMs;
	}
}

void suppressForLive(uint32_t cacheHandle)
{
	if (cacheHandle == map_cache::kInvalidHandle)
		return;
	pendingHandoffs.erase(cacheHandle);
	suppressedHandles.insert(cacheHandle);
	desiredSet.erase(cacheHandle);
	removeActiveInstance(cacheHandle);
}

void releaseLiveSuppression(uint32_t cacheHandle)
{
	if (cacheHandle == map_cache::kInvalidHandle)
		return;
	pendingHandoffs.erase(cacheHandle);
	if (suppressedHandles.erase(cacheHandle) > 0)
		cacheDirty = true;
}

void onCachedObjectEvicted(uint32_t cacheHandle)
{
	if (cacheHandle == map_cache::kInvalidHandle)
		return;
	pendingHandoffs.erase(cacheHandle);
	suppressedHandles.erase(cacheHandle);
	desiredSet.erase(cacheHandle);
	removeActiveInstance(cacheHandle);
}

void setVwSuspended(bool suspended)
{
	if (vwSuspended == suspended)
		return;
	vwSuspended = suspended;
	if (vwSuspended)
	{
		desiredSet.clear();
		clearAllBucketInstances();
	}
	else
	{
		cacheDirty = true;
	}
}

void markCacheDirty()
{
	cacheDirty = true;
}

void tick(bool spawned, const net::Vec3& playerPos, uint8_t interior, uint64_t nowMs)
{
	++frameCounter;

	const bool en = farEnabled.load(std::memory_order_acquire) && map_cache::enabled();
	if (!en || !spawned)
	{
		if (tracker.activeCount() > 0)
		{
			desiredSet.clear();
			clearAllBucketInstances();
		}
		return;
	}

	if (!ensureInit())
		return;

	if (vwSuspended || map_cache::vwState() == map_cache::VwState::SuspendedOtherVw)
	{
		if (tracker.activeCount() > 0)
		{
			desiredSet.clear();
			clearAllBucketInstances();
		}
		return;
	}

	if (!ensureContainerActor())
		return;

	// Timeout any pending live handoffs that took >= 1500 ms.
	if (!pendingHandoffs.empty())
	{
		for (auto it = pendingHandoffs.begin(); it != pendingHandoffs.end();)
		{
			if (nowMs >= it->second && (nowMs - it->second) >= kHandoffTimeoutMs)
			{
				const uint32_t h = it->first;
				it = pendingHandoffs.erase(it);
				suppressedHandles.insert(h);
				desiredSet.erase(h);
				removeActiveInstance(h);
			}
			else
			{
				++it;
			}
		}
	}

	if (cullDistDirty)
	{
		cullDistDirty = false;
		const float cullCm = static_cast<float>(farDistMeters.load(std::memory_order_acquire)) * 250.0f;
		for (auto& [key, b] : buckets)
		{
			if (uint8_t* comp = resolveCachedObj(b.comp))
				setComponentCullDistance(comp, cullCm);
		}
		cacheDirty = true;
	}

	pollAsyncModelLoads(nowMs);
	applyPendingBucketMaterials();

	const bool interiorChanged = (int(interior) != lastInterior);
	const bool movedEnough = !hasLastReconcilePos
		|| std::hypot(playerPos.x - lastReconcileX, playerPos.y - lastReconcileY) >= kReconcileMoveDistMeters;
	const bool timeElapsed = (lastReconcileMs == 0)
		|| (nowMs >= lastReconcileMs && (nowMs - lastReconcileMs) >= kReconcileIntervalMs);

	if (interiorChanged && tracker.activeCount() > 0)
	{
		desiredSet.clear();
		clearAllBucketInstances();
	}

	if (cacheDirty || interiorChanged || (movedEnough && timeElapsed))
	{
		cacheDirty = false;
		lastInterior = int(interior);
		lastReconcileX = playerPos.x;
		lastReconcileY = playerPos.y;
		hasLastReconcilePos = true;
		lastReconcileMs = nowMs;

		const float maxFarDist = static_cast<float>(farDistMeters.load(std::memory_order_acquire));
		scratchCandidates.clear();

		struct CollectCtx
		{
			float px, py, maxDist;
			uint64_t nowMs;
		} ctx { playerPos.x, playerPos.y, maxFarDist, nowMs };

		map_cache::forEachFarCandidate(interior, playerPos.x, playerPos.y, maxFarDist,
			[](const map_cache::FarCandidate& fc, void* rawCtx) {
				auto* c = static_cast<CollectCtx*>(rawCtx);
				if (suppressedHandles.contains(fc.handle))
					return;
				const float dist = std::hypot(fc.x - c->px, fc.y - c->py);
				if (!std::isfinite(dist) || dist < 0.0f || dist > c->maxDist)
					return;
				const float radius = modelBoundRadius(fc.modelId);
				if (!std::isfinite(radius) || radius <= 0.0f)
					return;
				if (!modelMeshCache.contains(fc.modelId))
				{
					queueAsyncModelLoad(fc.modelId, c->nowMs);
					return;
				}
				// Rank distance-significant structures strictly ahead of smaller props while still
				// allowing in-range props to fill remaining kMaxActiveFarInstances budget.
				const bool significant = passesDistanceSignificanceFilter(dist, radius, c->maxDist);
				const float prio = farObjectPriority(dist, radius) + (significant ? 1000.0f : 0.0f);
				scratchCandidates.push_back(RankedCandidate { fc, prio });
			},
			&ctx);

		if (scratchCandidates.size() > kMaxActiveFarInstances)
		{
			std::nth_element(scratchCandidates.begin(),
				scratchCandidates.begin() + ptrdiff_t(kMaxActiveFarInstances),
				scratchCandidates.end(),
				[](const RankedCandidate& a, const RankedCandidate& b) {
					return a.priority > b.priority;
				});
			scratchCandidates.resize(kMaxActiveFarInstances);
		}

		desiredSet.clear();
		for (const RankedCandidate& rc : scratchCandidates)
			desiredSet.emplace(rc.cand.handle, rc.cand);
		if (desiredSet.empty() && tracker.activeCount() > 0)
			clearAllBucketInstances();
	}

	// Budgeted HISM diffing: max kMaxInstanceOpsPerFrame ops/frame.
	size_t ops = 0;

	// 1. Remove active instances no longer in desiredSet (or suppressed).
	scratchToRemove.clear();
	for (const auto& [handle, slot] : tracker.activeMap())
	{
		(void)slot;
		if (suppressedHandles.contains(handle) || !desiredSet.contains(handle))
		{
			scratchToRemove.push_back(handle);
			if (scratchToRemove.size() >= kMaxInstanceOpsPerFrame)
				break;
		}
	}
	for (uint32_t h : scratchToRemove)
	{
		removeActiveInstance(h);
		if (++ops >= kMaxInstanceOpsPerFrame)
			return;
	}

	// 2. Add desired instances not yet active in HISM buckets.
	scratchToAdd.clear();
	for (const auto& [handle, fc] : desiredSet)
	{
		if (ops + scratchToAdd.size() >= kMaxInstanceOpsPerFrame)
			break;
		if (tracker.activeCount() + scratchToAdd.size() >= kMaxActiveFarInstances)
			break;
		if (!tracker.find(handle) && !suppressedHandles.contains(handle))
			scratchToAdd.push_back(handle);
	}
	for (uint32_t h : scratchToAdd)
	{
		if (ops >= kMaxInstanceOpsPerFrame)
			break;
		if (const auto it = desiredSet.find(h); it != desiredSet.end())
		{
			if (addActiveInstance(it->second))
				++ops;
		}
	}
}

bool enabled()
{
	return farEnabled.load(std::memory_order_acquire);
}

void setEnabled(bool on)
{
	const bool prev = farEnabled.exchange(on, std::memory_order_acq_rel);
	if (prev != on)
	{
		if (!on)
		{
			desiredSet.clear();
			clearAllBucketInstances();
		}
		else
		{
			cacheDirty = true;
		}
	}
}

int farDistanceMeters()
{
	return farDistMeters.load(std::memory_order_acquire);
}

void setFarDistanceMeters(int meters)
{
	const int clamped = std::clamp(meters, kMinFarDistMeters, kMaxFarDistMeters);
	const int prev = farDistMeters.exchange(clamped, std::memory_order_acq_rel);
	if (prev != clamped)
		cullDistDirty = true;
}

Status status()
{
	Status st {};
	st.enabled = farEnabled.load(std::memory_order_acquire);
	st.ready = ready;
	st.vwSuspended = vwSuspended || map_cache::vwState() == map_cache::VwState::SuspendedOtherVw;
	st.farDistMeters = farDistMeters.load(std::memory_order_acquire);
	st.activeInstances = static_cast<uint32_t>(tracker.activeCount());
	st.bucketCount = static_cast<uint32_t>(buckets.size());
	st.pendingModelLoads = static_cast<uint32_t>(inFlightLoads.size());
	st.cachedMeshes = static_cast<uint32_t>(modelMeshCache.size());
	return st;
}
}
