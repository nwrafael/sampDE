#include "minimap_overlay.hpp"

#include "custom_models.hpp"
#include "game.hpp"
#include "log.hpp"
#include "map_cache.hpp"
#include "materials.hpp"
#include "memory.hpp"
#include "world.hpp"

#include <safetyhook.hpp>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace sampde::minimap_overlay
{
namespace
{
	using CreateMeshSectionFn = void (*)(
		void* pmc,
		int32_t sectionIndex,
		const UeTArrayView<UeVec3>* vertices,
		const UeTArrayView<int32_t>* triangles,
		const UeTArrayView<UeVec3>* normals,
		const UeTArrayView<UeVec2>* uv0,
		const UeTArrayView<UeVec2>* uv1,
		const UeTArrayView<UeVec2>* uv2,
		const UeTArrayView<UeVec2>* uv3,
		const UeTArrayView<uint32_t>* colors,
		const UeTArrayView<UeTangent>* tangents,
		uint8_t bCreateCollision);

	using SetMaterialFn = void (*)(void* pmc, int32_t elementIndex, void* material);

	constexpr size_t kSetMaterialVtableOffset = 0x568;
	constexpr size_t kInitialQuadReserve = 512;
	constexpr uint8_t kMaxEmptyColRetries = 6;
	constexpr uint64_t kColRefreshIntervalMs = 500;

	struct EmptyColRetry
	{
		uint8_t count = 0;
		uint64_t lastPass = 0;
	};

	SafetyHookInline rebuildZonesHook;
	CreateMeshSectionFn createMeshSection = nullptr;

	// Cross-thread atomic state (written from world/commands/config, read on UE4 game thread).
	std::atomic<uint64_t> objectRevision { 1 };
	std::atomic<uint64_t> cacheResetGeneration { 0 };
	std::atomic<bool> overlayEnabled { true };
	std::atomic<int32_t> currentZBand { 0 };
	std::atomic<uint8_t> currentInterior { 0 };

	// Game-thread-only persistent state & pre-reserved reusable buffers (zero per-frame allocations).
	struct GameThreadState
	{
		std::unordered_map<int32_t, ModelFootprint> modelCache;
		std::unordered_map<int32_t, EmptyColRetry> emptyColRetries;
		std::vector<OverlayQuadInput> sortedQuads;
		std::vector<UeVec3> verts;
		std::vector<int32_t> tris;
		std::vector<UeVec2> uv0;
		std::vector<UeVec2> uv1;
		std::vector<uint32_t> colors;

		uint64_t lastRevision = 0;
		uint64_t lastResetGeneration = 0;
		uint64_t lastColRefreshMs = 0;
		uint64_t lastObjectRebuildMs = 0;
		uint64_t rebuildPass = 0;
		int32_t lastZBand = INT32_MIN;
		int32_t lastSection = -1;
		uint8_t lastInterior = 255;
		bool lastEnabled = false;
		bool lastPauseMap = false;
		const uint8_t* lastRadar = nullptr;
		bool hadUploadedGeometry = false;
		bool pendingColRefresh = false;
		bool loggedOverlayMaterial = false;
		bool reserved = false;

		void ensureReserved()
		{
			if (reserved)
				return;
			sortedQuads.reserve(kInitialQuadReserve);
			verts.reserve(kInitialQuadReserve * 4);
			tris.reserve(kInitialQuadReserve * 6);
			uv0.reserve(kInitialQuadReserve * 4);
			uv1.reserve(kInitialQuadReserve * 4);
			colors.reserve(kInitialQuadReserve * 4);
			reserved = true;
		}
	};

	GameThreadState state;

	template <typename T>
	UeTArrayView<T> makeView(const std::vector<T>& v) noexcept
	{
		return UeTArrayView<T> {
			v.empty() ? nullptr : v.data(),
			static_cast<int32_t>(v.size()),
			static_cast<int32_t>(v.capacity()),
		};
	}

	void clearSection(void* pmc, int32_t sectionIndex)
	{
		const UeTArrayView<UeVec3> emptyVec3 {};
		const UeTArrayView<int32_t> emptyTris {};
		const UeTArrayView<UeVec2> emptyUv {};
		const UeTArrayView<uint32_t> emptyColors {};
		const UeTArrayView<UeTangent> emptyTangents {};
		createMeshSection(pmc, sectionIndex, &emptyVec3, &emptyTris, &emptyVec3,
			&emptyUv, &emptyUv, &emptyUv, &emptyUv, &emptyColors, &emptyTangents, 0);
	}

	struct CollectContext
	{
		int32_t zBand = 0;
		bool pauseMap = false;
		bool sawPendingCol = false;
	};

	const ModelFootprint& lookupFootprint(int32_t model, const uint8_t* entityColModel, CollectContext& ctx)
	{
		static const ModelFootprint kEmpty {};
		if (const auto it = state.modelCache.find(model); it != state.modelCache.end())
			return it->second;

		const uint8_t* colPtr = entityColModel;
		if (!colPtr && model >= 0)
			colPtr = custom_models::colModel(static_cast<uint32_t>(model));

		const bool validColPtr = (colPtr != nullptr && !game::isFallbackColModel(colPtr));
		const auto* col = validColPtr ? reinterpret_cast<const GtaColModel*>(colPtr) : nullptr;
		if (!validColPtr || !hasPopulatedColData(col))
		{
			EmptyColRetry& retry = state.emptyColRetries[model];
			if (retry.lastPass != state.rebuildPass)
			{
				retry.lastPass = state.rebuildPass;
				if (retry.count < kMaxEmptyColRetries)
					++retry.count;
			}
			if (retry.count < kMaxEmptyColRetries)
			{
				ctx.sawPendingCol = true;
				return kEmpty;
			}

			state.emptyColRetries.erase(model);
			ModelFootprint fallbackFp {};
			if (validColPtr)
			{
				const std::string nameLower = custom_models::modelName(model);
				fallbackFp = classifyEmptyColFallback(col, nameLower);
			}
			auto [it, _] = state.modelCache.emplace(model, fallbackFp);
			return it->second;
		}

		state.emptyColRetries.erase(model);
		const std::string nameLower = custom_models::modelName(model);
		const ModelFootprint fp = extractModelFootprint(col, nameLower);
		auto [it, _] = state.modelCache.emplace(model, fp);
		return it->second;
	}

	void collectCandidate(const world::OverlayCandidate& c, void* rawCtx)
	{
		auto* ctx = static_cast<CollectContext*>(rawCtx);
		const ModelFootprint& fp = lookupFootprint(c.model, c.colModel, *ctx);
		if (fp.category == Category::Ignore)
			return;

		const float worldMinZ = c.posZ + fp.minZ;
		const float worldMaxZ = c.posZ + fp.maxZ;
		if (!isZIntervalInBand(worldMinZ, worldMaxZ, ctx->zBand, ctx->pauseMap))
			return;

		state.sortedQuads.push_back(OverlayQuadInput {
			.minX = fp.minX,
			.maxX = fp.maxX,
			.minY = fp.minY,
			.maxY = fp.maxY,
			.worldMaxZ = c.posZ + fp.maxZ,
			.posX = c.posX,
			.posY = c.posY,
			.rightX = c.rightX,
			.rightY = c.rightY,
			.fwdX = c.fwdX,
			.fwdY = c.fwdY,
			.category = fp.category,
			.fcolor = fp.fcolor,
		});
	}

	uint8_t hookedRebuildZonesMesh(uint8_t* radar)
	{
		const uint8_t gangRebuilt = rebuildZonesHook.call<uint8_t>(radar);
		if (!radar || !createMeshSection)
			return gangRebuilt;

		void* pmc = *reinterpret_cast<void**>(radar + 0x310);
		void* mat = *reinterpret_cast<void**>(radar + 0x368);
		if (!pmc || !mat)
			return gangRebuilt;

		state.ensureReserved();

		const uint64_t resetGen = cacheResetGeneration.load(std::memory_order_acquire);
		if (resetGen != state.lastResetGeneration)
		{
			state.modelCache.clear();
			state.emptyColRetries.clear();
			state.pendingColRefresh = false;
			state.loggedOverlayMaterial = false;
			state.lastObjectRebuildMs = 0;
			state.lastResetGeneration = resetGen;
		}

		const bool en = overlayEnabled.load(std::memory_order_acquire);
		const uint64_t rev = objectRevision.load(std::memory_order_acquire);
		const int32_t zBand = currentZBand.load(std::memory_order_acquire);
		const uint8_t interior = currentInterior.load(std::memory_order_acquire);
		const bool pauseMap = (*reinterpret_cast<const uint8_t*>(radar + 0x5E0)) != 0;
		const bool colorBlind = (*reinterpret_cast<const uint8_t*>(radar + 0x5E2)) != 0;
		const int32_t cbCount = *reinterpret_cast<const int32_t*>(radar + 0x378);
		const int32_t customSection = colorBlind ? std::max<int32_t>(1, cbCount) : 1;

		const uint64_t nowMs = GetTickCount64();
		const bool colRefreshDue = state.pendingColRefresh
			&& (nowMs - state.lastColRefreshMs >= kColRefreshIntervalMs);
		const bool revDirty = shouldRebuildForObjectRevision(rev, state.lastRevision, nowMs, state.lastObjectRebuildMs);

		const bool dirty = revDirty
			|| (zBand != state.lastZBand)
			|| (interior != state.lastInterior)
			|| (en != state.lastEnabled)
			|| (pauseMap != state.lastPauseMap)
			|| (radar != state.lastRadar)
			|| (customSection != state.lastSection)
			|| colRefreshDue;

		if (!dirty && gangRebuilt == 0)
			return 0;

		// If the section slot changed without ClearAllMeshSections wiping it, clear the previous slot.
		if (state.lastRadar == radar && state.lastSection >= 0 && state.lastSection != customSection
			&& state.hadUploadedGeometry && gangRebuilt == 0)
		{
			clearSection(pmc, state.lastSection);
		}

		if (dirty)
		{
			state.lastRevision = rev;
			state.lastObjectRebuildMs = nowMs;
			state.lastZBand = zBand;
			state.lastInterior = interior;
			state.lastEnabled = en;
			state.lastPauseMap = pauseMap;
			state.lastRadar = radar;
			state.lastSection = customSection;
			++state.rebuildPass;

			state.sortedQuads.clear();
			state.pendingColRefresh = false;
			if (en && interior == 0)
			{
				const float wMinX = *reinterpret_cast<const float*>(radar + 0x348);
				const float wMinY = *reinterpret_cast<const float*>(radar + 0x34C);
				const float wExtX = *reinterpret_cast<const float*>(radar + 0x3F8);
				const float wExtY = *reinterpret_cast<const float*>(radar + 0x3FC);
				const float pMinX = *reinterpret_cast<const float*>(radar + 0x404);
				const float pMinY = *reinterpret_cast<const float*>(radar + 0x408);
				const float pMaxX = *reinterpret_cast<const float*>(radar + 0x410);
				const float pMaxY = *reinterpret_cast<const float*>(radar + 0x414);

				RadarTransform xform;
				if (RadarTransform::fromRadarFields(wMinX, wMinY, wExtX, wExtY, pMinX, pMinY, pMaxX, pMaxY, xform))
				{
					CollectContext ctx { zBand, pauseMap, false };
					world::forEachOverlayCandidate(&collectCandidate, &ctx);
					map_cache::forEachInactiveOverlayCandidate(interior, &collectCandidate, &ctx);
					state.pendingColRefresh = ctx.sawPendingCol;
					if (state.pendingColRefresh)
						state.lastColRefreshMs = nowMs;

					constexpr size_t kMaxOverlayQuads = 8192;
					if (state.sortedQuads.size() > kMaxOverlayQuads)
					{
						std::nth_element(state.sortedQuads.begin(),
							state.sortedQuads.begin() + ptrdiff_t(kMaxOverlayQuads),
							state.sortedQuads.end(),
							[](const OverlayQuadInput& a, const OverlayQuadInput& b) {
								if (a.category != b.category)
									return static_cast<uint8_t>(a.category) > static_cast<uint8_t>(b.category);
								const float areaA = (a.maxX - a.minX) * (a.maxY - a.minY);
								const float areaB = (b.maxX - b.minX) * (b.maxY - b.minY);
								return areaA > areaB;
							});
						state.sortedQuads.resize(kMaxOverlayQuads);
					}
					sortOverlayQuads(state.sortedQuads);

					const float zonesBaseZ = *reinterpret_cast<const float*>(radar + 0x2C0)
						+ *reinterpret_cast<const float*>(radar + 0x2E0);
					const float engineStep = *reinterpret_cast<const float*>(radar + 0x2BC);
					buildOrientedOverlayMesh(state.sortedQuads, xform, zonesBaseZ, engineStep,
						state.verts, state.tris, state.uv0, state.uv1, state.colors);
				}
				else
				{
					state.verts.clear();
					state.tris.clear();
					state.uv0.clear();
					state.uv1.clear();
					state.colors.clear();
				}
			}
			else
			{
				state.verts.clear();
				state.tris.clear();
				state.uv0.clear();
				state.uv1.clear();
				state.colors.clear();
			}
		}

		bool uploadedThisFrame = false;
		if (state.verts.empty())
		{
			if (state.hadUploadedGeometry || gangRebuilt != 0)
			{
				clearSection(pmc, customSection);
				state.hadUploadedGeometry = false;
				uploadedThisFrame = true;
			}
		}
		else
		{
			const UeTArrayView<UeVec3> vertsView = makeView(state.verts);
			const UeTArrayView<int32_t> trisView = makeView(state.tris);
			const UeTArrayView<UeVec2> uv0View = makeView(state.uv0);
			const UeTArrayView<UeVec2> uv1View = makeView(state.uv1);
			const UeTArrayView<uint32_t> colorsView = makeView(state.colors);
			const UeTArrayView<UeVec3> emptyNormals {};
			const UeTArrayView<UeVec2> emptyUv {};
			const UeTArrayView<UeTangent> emptyTangents {};

			createMeshSection(pmc, customSection, &vertsView, &trisView, &emptyNormals,
				&uv0View, &uv1View, &emptyUv, &emptyUv, &colorsView, &emptyTangents, 0);

			void* overlayMat = materials::radarBlipMaterial();
			if (!state.loggedOverlayMaterial)
			{
				state.loggedOverlayMaterial = true;
				log("minimap_overlay: customSection=%d quads=%zu mat=%p (opaque=%d)",
					customSection, state.sortedQuads.size(), overlayMat ? overlayMat : mat, overlayMat != nullptr ? 1 : 0);
			}

			auto* const* vtable = *reinterpret_cast<SetMaterialFn* const*>(pmc);
			if (vtable)
			{
				const SetMaterialFn setMat = vtable[kSetMaterialVtableOffset / sizeof(void*)];
				if (setMat)
					setMat(pmc, customSection, overlayMat ? overlayMat : mat);
			}
			state.hadUploadedGeometry = true;
			uploadedThisFrame = true;
		}

		return (gangRebuilt != 0 || uploadedThisFrame) ? 1 : 0;
	}
}

void init()
{
	if (rebuildZonesHook)
		return;

	uint8_t* rebuildZones = mem::find(
		"40 55 56 41 54 48 8D AC 24 60 FF FF FF 48 81 EC A0 01 00 00 8B 81 08 05 00 00 45 33 E4");
	uint8_t* createSection = mem::find(
		"4C 89 4C 24 20 4C 89 44 24 18 48 89 4C 24 08 55 53 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 F9 48 81 EC 88 00 00 00");

	if (!rebuildZones || !createSection)
	{
		log("minimap_overlay: signatures not found (RebuildZonesMesh=%p CreateMeshSection=%p)",
			rebuildZones, createSection);
		return;
	}

	createMeshSection = reinterpret_cast<CreateMeshSectionFn>(createSection);
	rebuildZonesHook = safetyhook::create_inline(rebuildZones, hookedRebuildZonesMesh);
	log("minimap_overlay: hooked RebuildZonesMesh=%p CreateMeshSection=%p", rebuildZones, createSection);
}

void shutdown()
{
	rebuildZonesHook = {};
	createMeshSection = nullptr;
}

void reset()
{
	cacheResetGeneration.fetch_add(1, std::memory_order_release);
	objectRevision.fetch_add(1, std::memory_order_release);
}

void markObjectsDirty()
{
	objectRevision.fetch_add(1, std::memory_order_release);
}

void initForServer(std::string_view serverKey, std::string_view cacheDir)
{
	(void)serverKey;
	(void)cacheDir;
	markObjectsDirty();
}

void shutdownServer()
{
	markObjectsDirty();
}

void invalidateTileAt(float worldX, float worldY)
{
	(void)worldX;
	(void)worldY;
	markObjectsDirty();
}

void clearServerTileCache()
{
	markObjectsDirty();
}

bool enabled()
{
	return overlayEnabled.load(std::memory_order_acquire);
}

void setEnabled(bool on)
{
	const bool prev = overlayEnabled.exchange(on, std::memory_order_acq_rel);
	if (prev != on)
		objectRevision.fetch_add(1, std::memory_order_release);
}

bool toggleEnabled()
{
	const bool next = !overlayEnabled.load(std::memory_order_acquire);
	setEnabled(next);
	return next;
}

void updatePlayerState(float playerZ, uint8_t interior)
{
	currentZBand.store(computeZBandBucket(playerZ), std::memory_order_release);
	currentInterior.store(interior, std::memory_order_release);
}
}
