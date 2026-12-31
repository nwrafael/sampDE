#include "world_map.hpp"

#include "game.hpp"
#include "log.hpp"
#include "map_cache.hpp"
#include "memory.hpp"
#include "minimap_overlay.hpp"
#include "world.hpp"

#include <safetyhook.hpp>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace sampde::world_map
{
namespace
{
	// Verified AGTARadar member offsets in SanAndreas.exe (UE4 x64).
	constexpr size_t kRadarPlayerPosUeOffset = 0x428; // FVector (ue cm: gtaX*100, -gtaY*100, gtaZ*100)
	constexpr size_t kRadarFogZonesCountOffset = 0x518; // TArray<RadarZone>::ArrayNum at +0x510
	constexpr size_t kRadarMenuModeOffset = 0x5E0; // uint8_t pause map active flag
	constexpr size_t kRadarPathPointsNumOffset = 0x5F0; // TArray<FVector>::ArrayNum at +0x5E8
	constexpr size_t kRadarZoomedInBoundsOffset = 0x650; // FVector4
	constexpr size_t kRadarZoomedOutBoundsOffset = 0x660; // FVector4

	constexpr uint64_t kRebuildCooldownMs = 250;
	constexpr uint64_t kGpsTickIntervalMs = 250;

	using UeVec3 = minimap_overlay::UeVec3;
	using UeVec3ArrayView = minimap_overlay::UeTArrayView<UeVec3>;

	// Verified 1/1 signatures in SanAndreas.exe.
	constexpr const char* kSigUpdateFogOfWar =
		"48 8B C4 48 89 48 08 55 56 48 8D 68 A1 48 81 EC C8 00 00 00 "
		"48 89 58 10 48 8D 99 10 05 00 00 FF 43 08 48 89";
	constexpr const char* kSigSetGPSPath =
		"40 55 56 48 81 EC E8 00 00 00 80 B9 22 06 00 00 00 48 8B F1 "
		"74 39 83 B9 F0 05 00 00 00 0F 8E FC 07 00";
	constexpr const char* kSigLoadZones =
		"BA 64 00 00 00 48 8D 0D ? ? ? ? E8 ? ? ? ? "
		"BA 04 00 00 00 48 8D 0D ? ? ? ?";
	constexpr const char* kSigSetWaypoint =
		"48 89 5C 24 18 57 48 81 EC 80 00 00 00 48 8B 01 48 8B DA 48 8B F9 "
		"FF 90 B8 04 00 00 84 C0";
	constexpr const char* kSigGpsPathfinderCallsite =
		"48 8B 01 F2 0F 11 44 24 30 C6 44 24 20 00 FF 90 50 06 00 00 "
		"48 8B 0D ? ? ? ? 4C 8D 44 24 40";

	constexpr size_t kUiRadarPtrOffset = 0x128; // UGTAMenuMap -> AGTARadar*
	constexpr size_t kCanPlaceWaypointVtableOffset = 0x4B8;
	constexpr size_t kComputeStockGpsVtableOffset = 0x650;
	constexpr size_t kSetWaypointFindGroundZCallOffset = 0x1A6;
	constexpr size_t kSetWaypointSetTargetBlipCallOffset = 0x1CA;
	constexpr size_t kSetWaypointClearGpsCallOffset = 0x1D6;
	constexpr size_t kGpsCallsiteUiInterfaceRipOffset = 23;
	constexpr size_t kGpsCallsiteUeFreeCallOffset = 0x57;

	using CanPlaceWaypointFn = uint8_t (*)(void* self);
	using FindGroundZFn = float (*)(float x, float y);
	using SetTargetBlipFn = void (*)(void* self, const Vec3* gtaPos);
	using ClearGpsPathFn = void (*)(void* radar);
	using ComputeStockGpsPathFn = uint8_t (*)(
		void* uiInterface, UeVec3ArrayView* outPointsUe, const Vec3* startGta, const Vec3* endGta, uint8_t flag);
	using UeFreeFn = void (*)(void* ptr);

	SafetyHookInline gFogHook {};
	SafetyHookInline gSetGpsHook {};
	SafetyHookInline gSetWaypointHook {};

	FindGroundZFn gFindGroundZ = nullptr;
	SetTargetBlipFn gSetTargetBlip = nullptr;
	ClearGpsPathFn gClearGpsPath = nullptr;
	void** gUiInterfacePtr = nullptr;
	UeFreeFn gUeFree = nullptr;

	uint8_t* gZonesVisited = nullptr;
	int32_t* gZonesRevealed = nullptr;
	uint8_t* gRadar = nullptr;

	bool gStockBoundsCaptured = false;
	Vec4 gStockZoomedIn {};
	Vec4 gStockZoomedOut {};
	bool gPanBoundsDirty = false;
	bool gLoggedFogReveal = false;

	bool gObjectsDirty = true;
	uint64_t gLastRebuildMs = 0;
	uint8_t gCurrentInterior = 0;
	uint32_t gLastLiveObjectCount = UINT32_MAX;
	uint32_t gLastCachedObjectCount = UINT32_MAX;

	WorldBounds2D gCustomBounds {};
	RoadGraph gRoadGraph {};
	GpsRouter gRouter {};

	// Pre-allocated scratch buffers (zero per-frame heap allocations on hot paths).
	std::vector<RoadSample> gSampleScratch;
	std::vector<Vec3> gStockGtaScratch;
	std::vector<Vec3> gOutGtaScratch;
	std::vector<UeVec3> gOutUeScratch;

	uint64_t gLastGpsTickMs = 0;
	uint32_t gRoadGraphVersion = 0;
	uint32_t gLastInjectedGraphVersion = 0;
	bool gInjectedCustomGps = false;
	Vec3 gLastInjectedPlayer {};
	Vec3 gLastInjectedTarget {};
	bool gInSetGpsHook = false;

	void revealAllGtaZones()
	{
		if (!gZonesVisited || !gZonesRevealed)
			return;
		if (*gZonesRevealed == 100 && gZonesVisited[0] == 1 && gZonesVisited[99] == 1)
			return;
		std::memset(gZonesVisited, 1, 100);
		*gZonesRevealed = 100;
		if (!gLoggedFogReveal)
		{
			gLoggedFogReveal = true;
			log("world_map: revealed 100/100 GTA zones (ZonesVisited=%p ZonesRevealed=%p)",
				gZonesVisited, gZonesRevealed);
		}
	}

	void captureStockBounds(uint8_t* radar)
	{
		if (!radar || gStockBoundsCaptured)
			return;
		std::memcpy(&gStockZoomedIn, radar + kRadarZoomedInBoundsOffset, sizeof(Vec4));
		std::memcpy(&gStockZoomedOut, radar + kRadarZoomedOutBoundsOffset, sizeof(Vec4));
		gStockBoundsCaptured = true;
		gPanBoundsDirty = true;
		log("world_map: captured stock radar pan bounds (radar=%p zoomedIn=[%.1f, %.1f, %.1f, %.1f] zoomedOut=[%.1f, %.1f, %.1f, %.1f])",
			radar,
			gStockZoomedIn.x, gStockZoomedIn.y, gStockZoomedIn.z, gStockZoomedIn.w,
			gStockZoomedOut.x, gStockZoomedOut.y, gStockZoomedOut.z, gStockZoomedOut.w);
	}

	void applyPanBounds(uint8_t* radar)
	{
		if (!radar || !gStockBoundsCaptured)
			return;
		const Vec4 expIn = computeExpandedPanBounds(gStockZoomedIn, gCustomBounds, kDefaultPanMarginMeters);
		const Vec4 expOut = computeExpandedPanBounds(gStockZoomedOut, gCustomBounds, kDefaultPanMarginMeters);
		std::memcpy(radar + kRadarZoomedInBoundsOffset, &expIn, sizeof(Vec4));
		std::memcpy(radar + kRadarZoomedOutBoundsOffset, &expOut, sizeof(Vec4));
		gPanBoundsDirty = false;
	}

	void restoreStockPanBounds()
	{
		if (!gRadar || !gStockBoundsCaptured)
			return;
		std::memcpy(gRadar + kRadarZoomedInBoundsOffset, &gStockZoomedIn, sizeof(Vec4));
		std::memcpy(gRadar + kRadarZoomedOutBoundsOffset, &gStockZoomedOut, sizeof(Vec4));
	}

	float classifyCandidateRoadCost(const world::OverlayCandidate& c, float& outHalfRight, float& outHalfFwd, Vec3& outCenter)
	{
		using minimap_overlay::GtaColData;
		using minimap_overlay::GtaColModel;
		using minimap_overlay::SurfaceClass;

		outCenter = { c.posX, c.posY, c.posZ };
		outHalfRight = 8.0f;
		outHalfFwd = 8.0f;
		float thicknessZ = 2.0f;

		const auto overrideCls = static_cast<SurfaceClass>(c.materialOverride);
		bool hasRoad = (overrideCls == SurfaceClass::Road || overrideCls == SurfaceClass::DirtRoad);
		bool hasPavement = (overrideCls == SurfaceClass::Pavement);

		if (c.colModel)
		{
			const auto* col = reinterpret_cast<const GtaColModel*>(c.colModel);
			const float dx = col->boundMax[0] - col->boundMin[0];
			const float dy = col->boundMax[1] - col->boundMin[1];
			const float dz = col->boundMax[2] - col->boundMin[2];
			if (std::isfinite(dx) && std::isfinite(dy) && std::isfinite(dz)
				&& dx >= 0.0f && dy >= 0.0f && dz >= 0.0f
				&& dx < 500.0f && dy < 500.0f && dz < 500.0f)
			{
				outHalfRight = std::max(2.0f, dx * 0.5f);
				outHalfFwd = std::max(2.0f, dy * 0.5f);
				thicknessZ = dz;
				const float lx = 0.5f * (col->boundMin[0] + col->boundMax[0]);
				const float ly = 0.5f * (col->boundMin[1] + col->boundMax[1]);
				const float lz = col->boundMax[2]; // top surface height for road Z
				outCenter.x = c.posX + c.rightX * lx + c.fwdX * ly + c.upX * lz;
				outCenter.y = c.posY + c.rightY * lx + c.fwdY * ly + c.upY * lz;
				outCenter.z = c.posZ + c.rightZ * lx + c.fwdZ * ly + c.upZ * lz;
			}

			if (!hasRoad && col->colData)
			{
				const auto* data = reinterpret_cast<const GtaColData*>(col->colData);
				if (data->tris && data->numTriangles > 0)
				{
					const uint32_t limit = std::min<uint32_t>(data->numTriangles, 128);
					for (uint32_t i = 0; i < limit; ++i)
					{
						const SurfaceClass cls = minimap_overlay::classifySurfaceType(data->tris[i].material);
						if (cls == SurfaceClass::Road || cls == SurfaceClass::DirtRoad)
						{
							hasRoad = true;
							break;
						}
						if (cls == SurfaceClass::Pavement)
							hasPavement = true;
					}
				}
				if (!hasRoad && data->boxes && data->numBoxes > 0)
				{
					const uint32_t limit = std::min<uint32_t>(data->numBoxes, 64);
					for (uint32_t i = 0; i < limit; ++i)
					{
						const SurfaceClass cls = minimap_overlay::classifySurfaceType(data->boxes[i].material);
						if (cls == SurfaceClass::Road || cls == SurfaceClass::DirtRoad)
						{
							hasRoad = true;
							break;
						}
						if (cls == SurfaceClass::Pavement)
							hasPavement = true;
					}
				}
			}
		}

		if (hasRoad)
			return 1.0f;
		if (hasPavement)
			return 1.25f;

		// Outside stock San Andreas, also accept large flat horizontal deck/bridge pieces as fallback drivable nodes.
		if (isOutsideStockMap(outCenter.x, outCenter.y, kStockGpsEdgeMargin))
		{
			if (!c.colModel)
				return 1.5f;
			if (std::max(outHalfRight, outHalfFwd) >= 4.0f && thicknessZ <= 12.0f)
				return 1.45f;
		}
		// Near the stock coastline/border, accept large flat bridge approach decks so unpainted bridge spans connect.
		if (isOutsideStockMap(outCenter.x, outCenter.y, 2700.0f)
			&& c.colModel
			&& std::max(outHalfRight, outHalfFwd) >= 10.0f
			&& thicknessZ <= 10.0f)
		{
			return 1.6f;
		}
		return 0.0f;
	}

	struct CollectCtx
	{
		WorldBounds2D* bounds;
		std::vector<RoadSample>* samples;
	};

	void collectCandidate(const world::OverlayCandidate& c, void* rawCtx)
	{
		auto* ctx = static_cast<CollectCtx*>(rawCtx);
		ctx->bounds->include(c.posX, c.posY);

		float halfR = 8.0f;
		float halfF = 8.0f;
		Vec3 center {};
		const float cost = classifyCandidateRoadCost(c, halfR, halfF, center);
		if (cost <= 0.0f)
			return;

		ctx->bounds->include(center.x, center.y);
		ctx->samples->push_back({
			center.x, center.y, center.z,
			c.rightX, c.rightY,
			c.fwdX, c.fwdY,
			halfR, halfF,
			cost,
			c.rightZ, c.fwdZ
		});
	}

	void rebuildMapData(uint8_t interior, uint64_t nowMs)
	{
		gObjectsDirty = false;
		gLastRebuildMs = nowMs;

		const WorldBounds2D prevBounds = gCustomBounds;
		gCustomBounds.reset();
		gSampleScratch.clear();

		if (interior == 0)
		{
			CollectCtx ctx { &gCustomBounds, &gSampleScratch };
			world::forEachOverlayCandidate(&collectCandidate, &ctx);
			map_cache::forEachInactiveOverlayCandidate(interior, &collectCandidate, &ctx);
		}

		gRoadGraph.build(gSampleScratch);
		++gRoadGraphVersion;

		const bool boundsChanged = (prevBounds.valid != gCustomBounds.valid)
			|| (gCustomBounds.valid
				&& (std::fabs(prevBounds.minX - gCustomBounds.minX) > 10.0f
					|| std::fabs(prevBounds.maxX - gCustomBounds.maxX) > 10.0f
					|| std::fabs(prevBounds.minY - gCustomBounds.minY) > 10.0f
					|| std::fabs(prevBounds.maxY - gCustomBounds.maxY) > 10.0f));
		if (boundsChanged)
		{
			gPanBoundsDirty = true;
			if (gRadar && gStockBoundsCaptured)
				applyPanBounds(gRadar);
			if (gCustomBounds.extendsBeyondStock())
			{
				log("world_map: expanded bounds to [%.0f..%.0f, %.0f..%.0f] (roadNodes=%zu roadEdges=%zu)",
					gCustomBounds.minX, gCustomBounds.maxX,
					gCustomBounds.minY, gCustomBounds.maxY,
					gRoadGraph.nodeCount(), gRoadGraph.edgeCount());
			}
		}
	}

	bool queryStockGpsPath(const Vec3& startGta, const Vec3& endGta, std::vector<Vec3>& outEndToStart, void*)
	{
		outEndToStart.clear();
		if (!gUiInterfacePtr || !gUeFree)
			return false;
		void* ui = *gUiInterfacePtr;
		if (!ui)
			return false;
		void** vtable = *reinterpret_cast<void***>(ui);
		if (!vtable)
			return false;
		auto computeFn = reinterpret_cast<ComputeStockGpsPathFn>(
			vtable[kComputeStockGpsVtableOffset / sizeof(void*)]);
		if (!computeFn)
			return false;

		UeVec3ArrayView uePoints {};
		computeFn(ui, &uePoints, &startGta, &endGta, 0);
		if (uePoints.data && uePoints.num > 0)
		{
			const int32_t count = std::min<int32_t>(uePoints.num, 4096);
			outEndToStart.reserve(static_cast<size_t>(count));
			for (int32_t i = 0; i < count; ++i)
				outEndToStart.push_back(ueCmToGta({ uePoints.data[i].x, uePoints.data[i].y, uePoints.data[i].z }));
		}
		if (uePoints.data)
			gUeFree(const_cast<void*>(static_cast<const void*>(uePoints.data)));
		return outEndToStart.size() >= 2;
	}

	void fillUeBufferFromGta(const std::vector<Vec3>& gtaPoints, std::vector<UeVec3>& outUe)
	{
		outUe.clear();
		outUe.reserve(gtaPoints.size());
		for (const Vec3& p : gtaPoints)
		{
			const Vec3 ue = gtaToUeCm(p);
			outUe.push_back({ ue.x, ue.y, ue.z });
		}
	}

	void maybeInjectCustomGps(uint8_t* radar, const Vec3& playerGta, uint64_t nowMs)
	{
		if (!radar || !gSetGpsHook || gCurrentInterior != 0)
			return;
		if (nowMs - gLastGpsTickMs < kGpsTickIntervalMs)
			return;
		gLastGpsTickMs = nowMs;

		int32_t wpHandle = 0;
		game::Vec wpPos {};
		const bool hasWp = game::waypoint(wpHandle, wpPos);

		if (!hasWp)
		{
			if (gInjectedCustomGps)
			{
				gInjectedCustomGps = false;
				UeVec3ArrayView empty {};
				UeVec3 zero {};
				gInSetGpsHook = true;
				gSetGpsHook.call<void>(radar, &empty, &zero, 0.0f);
				gInSetGpsHook = false;
			}
			return;
		}

		const Vec3 targetGta { wpPos.x, wpPos.y, wpPos.z };
		const bool customRelevant = isOutsideStockMap(targetGta.x, targetGta.y)
			|| isOutsideStockMap(playerGta.x, playerGta.y);
		if (!customRelevant)
			return;

		const bool inVehicle = (game::vehicleOf(game::pedPtr(game::localPed())) != nullptr);
		const bool pauseMapOpen = (*reinterpret_cast<const uint8_t*>(radar + kRadarMenuModeOffset) != 0);
		if (!inVehicle && !pauseMapOpen)
			return;

		const int32_t currentPoints = *reinterpret_cast<const int32_t*>(radar + kRadarPathPointsNumOffset);
		const bool targetChanged = dist2D(targetGta.x, targetGta.y, gLastInjectedTarget.x, gLastInjectedTarget.y) > 2.0f;
		const bool playerMoved = dist2D(playerGta.x, playerGta.y, gLastInjectedPlayer.x, gLastInjectedPlayer.y) > 8.0f;
		const bool graphChanged = (gLastInjectedGraphVersion != gRoadGraphVersion);

		if (currentPoints >= 2 && gInjectedCustomGps && !targetChanged && !playerMoved && !graphChanged)
			return;

		gRouter.buildNativeGpsPath(
			gRoadGraph, playerGta, targetGta, nullptr, 0, gOutGtaScratch, &queryStockGpsPath, nullptr);
		if (gOutGtaScratch.size() < 2)
			return;

		fillUeBufferFromGta(gOutGtaScratch, gOutUeScratch);
		UeVec3ArrayView customView {};
		customView.data = gOutUeScratch.data();
		customView.num = static_cast<int32_t>(gOutUeScratch.size());
		customView.max = static_cast<int32_t>(gOutUeScratch.capacity());
		const Vec3 tUe = gtaToUeCm(targetGta);
		const UeVec3 targetUe { tUe.x, tUe.y, tUe.z };

		gInjectedCustomGps = true;
		gLastInjectedPlayer = playerGta;
		gLastInjectedTarget = targetGta;
		gLastInjectedGraphVersion = gRoadGraphVersion;

		if (targetChanged || graphChanged || currentPoints < 2)
		{
			log("world_map: injected custom GPS path (%zu pts, player=%.1f,%.1f target=%.1f,%.1f)",
				gOutUeScratch.size(), playerGta.x, playerGta.y, targetGta.x, targetGta.y);
		}

		gInSetGpsHook = true;
		gSetGpsHook.call<void>(radar, &customView, &targetUe, 0.0f);
		gInSetGpsHook = false;
	}

	void hookSetWaypoint(uint8_t* self, const UeVec3* uePos)
	{
		if (!self || !uePos || !gSetTargetBlip)
		{
			gSetWaypointHook.call<void>(self, uePos);
			return;
		}

		Vec3 gtaPos = ueCmToGta({ uePos->x, uePos->y, uePos->z });
		if (!shouldBypassStockWaypointBounds(gtaPos.x, gtaPos.y))
		{
			gSetWaypointHook.call<void>(self, uePos);
			gLastGpsTickMs = 0;
			return;
		}

		void** vtable = *reinterpret_cast<void***>(self);
		if (!vtable)
			return;
		auto canPlace = reinterpret_cast<CanPlaceWaypointFn>(vtable[kCanPlaceWaypointVtableOffset / sizeof(void*)]);
		if (!canPlace || !canPlace(self))
			return;

		const float fallbackZ = gFindGroundZ ? gFindGroundZ(gtaPos.x, gtaPos.y) : gtaPos.z;
		gtaPos.z = resolveCustomWaypointZ(gRoadGraph, gtaPos.x, gtaPos.y, fallbackZ);

		gSetTargetBlip(self, &gtaPos);

		uint8_t* radar = *reinterpret_cast<uint8_t**>(self + kUiRadarPtrOffset);
		if (radar)
		{
			gRadar = radar;
			captureStockBounds(radar);
			if (gPanBoundsDirty)
				applyPanBounds(radar);
			if (gClearGpsPath)
				gClearGpsPath(radar);

			UeVec3 playerUe {};
			std::memcpy(&playerUe, radar + kRadarPlayerPosUeOffset, sizeof(UeVec3));
			gLastGpsTickMs = 0;
			gInjectedCustomGps = false;
			maybeInjectCustomGps(radar, ueCmToGta({ playerUe.x, playerUe.y, playerUe.z }), GetTickCount64());
		}

		log("world_map: placed out-of-bounds waypoint at (%.2f, %.2f, %.2f)", gtaPos.x, gtaPos.y, gtaPos.z);
	}

	void hookUpdateFogOfWar(uint8_t* radar)
	{
		if (radar)
		{
			gRadar = radar;
			captureStockBounds(radar);
			if (gPanBoundsDirty)
				applyPanBounds(radar);
			// Clear the fog-of-war quad array so neither stock SA nor out-of-bounds server maps are darkened.
			*reinterpret_cast<int32_t*>(radar + kRadarFogZonesCountOffset) = 0;

			UeVec3 playerUe {};
			std::memcpy(&playerUe, radar + kRadarPlayerPosUeOffset, sizeof(UeVec3));
			maybeInjectCustomGps(radar, ueCmToGta({ playerUe.x, playerUe.y, playerUe.z }), GetTickCount64());
		}
		revealAllGtaZones();
	}

	void hookSetGPSPath(uint8_t* radar, const UeVec3ArrayView* inPoints, const UeVec3* targetPosUE, float param3)
	{
		if (radar)
		{
			gRadar = radar;
			captureStockBounds(radar);
			if (gPanBoundsDirty)
				applyPanBounds(radar);
		}

		if (gInSetGpsHook || !radar || !targetPosUE || gCurrentInterior != 0)
		{
			gSetGpsHook.call<void>(radar, inPoints, targetPosUE, param3);
			return;
		}

		const bool emptyInput = (!inPoints || !inPoints->data || inPoints->num <= 0);
		if (emptyInput && std::fabs(targetPosUE->x) < 1.0f && std::fabs(targetPosUE->y) < 1.0f)
		{
			gInjectedCustomGps = false;
			gSetGpsHook.call<void>(radar, inPoints, targetPosUE, param3);
			return;
		}

		const Vec3 targetGta = ueCmToGta({ targetPosUE->x, targetPosUE->y, targetPosUE->z });
		UeVec3 playerUe {};
		std::memcpy(&playerUe, radar + kRadarPlayerPosUeOffset, sizeof(UeVec3));
		const Vec3 playerGta = ueCmToGta({ playerUe.x, playerUe.y, playerUe.z });

		gStockGtaScratch.clear();
		if (inPoints && inPoints->data && inPoints->num > 0)
		{
			const int32_t count = std::min<int32_t>(inPoints->num, 4096);
			gStockGtaScratch.reserve(static_cast<size_t>(count));
			for (int32_t i = 0; i < count; ++i)
				gStockGtaScratch.push_back(ueCmToGta({ inPoints->data[i].x, inPoints->data[i].y, inPoints->data[i].z }));
		}

		if (!GpsRouter::shouldUseCustomRoute(
				gRoadGraph, playerGta, targetGta,
				gStockGtaScratch.empty() ? nullptr : gStockGtaScratch.data(),
				gStockGtaScratch.size()))
		{
			gInjectedCustomGps = false;
			gSetGpsHook.call<void>(radar, inPoints, targetPosUE, param3);
			return;
		}

		gRouter.buildNativeGpsPath(
			gRoadGraph, playerGta, targetGta,
			gStockGtaScratch.empty() ? nullptr : gStockGtaScratch.data(),
			gStockGtaScratch.size(),
			gOutGtaScratch,
			&queryStockGpsPath,
			nullptr);

		if (gOutGtaScratch.size() < 2)
		{
			gSetGpsHook.call<void>(radar, inPoints, targetPosUE, param3);
			return;
		}

		fillUeBufferFromGta(gOutGtaScratch, gOutUeScratch);
		UeVec3ArrayView customView {};
		customView.data = gOutUeScratch.data();
		customView.num = static_cast<int32_t>(gOutUeScratch.size());
		customView.max = static_cast<int32_t>(gOutUeScratch.capacity());

		gInjectedCustomGps = true;
		gLastInjectedPlayer = playerGta;
		gLastInjectedTarget = targetGta;
		gLastInjectedGraphVersion = gRoadGraphVersion;

		gInSetGpsHook = true;
		gSetGpsHook.call<void>(radar, &customView, targetPosUE, param3);
		gInSetGpsHook = false;
	}
} // namespace

void init()
{
	if (uint8_t* loadZones = mem::find(kSigLoadZones))
	{
		gZonesVisited = mem::rip(loadZones + 8);
		gZonesRevealed = reinterpret_cast<int32_t*>(mem::rip(loadZones + 25));
		revealAllGtaZones();
	}
	else
	{
		log("world_map: Load_Zones signature not found");
	}

	if (uint8_t* updateFog = mem::find(kSigUpdateFogOfWar))
	{
		gFogHook = safetyhook::create_inline(updateFog, reinterpret_cast<void*>(&hookUpdateFogOfWar));
		log("world_map: hooked UpdateFogOfWar=%p", updateFog);
	}
	else
	{
		log("world_map: UpdateFogOfWar signature not found");
	}

	if (uint8_t* setGps = mem::find(kSigSetGPSPath))
	{
		gSetGpsHook = safetyhook::create_inline(setGps, reinterpret_cast<void*>(&hookSetGPSPath));
		log("world_map: hooked SetGPSPath=%p", setGps);
	}
	else
	{
		log("world_map: SetGPSPath signature not found");
	}

	if (uint8_t* setWp = mem::find(kSigSetWaypoint))
	{
		if (setWp[kSetWaypointFindGroundZCallOffset] == 0xE8)
			gFindGroundZ = reinterpret_cast<FindGroundZFn>(mem::rip(setWp + kSetWaypointFindGroundZCallOffset + 1));
		if (setWp[kSetWaypointSetTargetBlipCallOffset] == 0xE8)
			gSetTargetBlip = reinterpret_cast<SetTargetBlipFn>(mem::rip(setWp + kSetWaypointSetTargetBlipCallOffset + 1));
		if (setWp[kSetWaypointClearGpsCallOffset] == 0xE8)
			gClearGpsPath = reinterpret_cast<ClearGpsPathFn>(mem::rip(setWp + kSetWaypointClearGpsCallOffset + 1));

		if (gSetTargetBlip)
		{
			gSetWaypointHook = safetyhook::create_inline(setWp, reinterpret_cast<void*>(&hookSetWaypoint));
			log("world_map: hooked SetWaypoint=%p (setTargetBlip=%p clearGps=%p findGroundZ=%p)",
				setWp,
				reinterpret_cast<void*>(gSetTargetBlip),
				reinterpret_cast<void*>(gClearGpsPath),
				reinterpret_cast<void*>(gFindGroundZ));
		}
		else
		{
			log("world_map: SetWaypoint helpers unresolved at %p", setWp);
		}
	}
	else
	{
		log("world_map: SetWaypoint signature not found");
	}

	if (uint8_t* gpsSite = mem::find(kSigGpsPathfinderCallsite))
	{
		gUiInterfacePtr = reinterpret_cast<void**>(mem::rip(gpsSite + kGpsCallsiteUiInterfaceRipOffset));
		if (gpsSite[kGpsCallsiteUeFreeCallOffset] == 0xE8)
			gUeFree = reinterpret_cast<UeFreeFn>(mem::rip(gpsSite + kGpsCallsiteUeFreeCallOffset + 1));
		log("world_map: resolved native GPS pathfinder (uiPtr=%p ueFree=%p)",
			reinterpret_cast<void*>(gUiInterfacePtr),
			reinterpret_cast<void*>(gUeFree));
	}
	else
	{
		log("world_map: GpsPathfinderCallsite signature not found");
	}

	gSampleScratch.reserve(512);
	gStockGtaScratch.reserve(256);
	gOutGtaScratch.reserve(256);
	gOutUeScratch.reserve(256);
}

void shutdown()
{
	restoreStockPanBounds();
	gFogHook = {};
	gSetGpsHook = {};
	gSetWaypointHook = {};
	gFindGroundZ = nullptr;
	gSetTargetBlip = nullptr;
	gClearGpsPath = nullptr;
	gUiInterfacePtr = nullptr;
	gUeFree = nullptr;
	gRadar = nullptr;
	gStockBoundsCaptured = false;
	gInjectedCustomGps = false;
	gRoadGraphVersion = 0;
	gLastInjectedGraphVersion = 0;
	gCustomBounds.reset();
	gRoadGraph.clear();
}

void reset()
{
	restoreStockPanBounds();
	gCustomBounds.reset();
	gRoadGraph.clear();
	gObjectsDirty = true;
	gPanBoundsDirty = true;
	gInjectedCustomGps = false;
}

void markObjectsDirty()
{
	gObjectsDirty = true;
}

void tick(bool spawned, float playerX, float playerY, float playerZ, uint8_t currentInterior, uint64_t nowMs)
{
	revealAllGtaZones();

	if (gCurrentInterior != currentInterior)
	{
		gCurrentInterior = currentInterior;
		gObjectsDirty = true;
	}

	const uint32_t liveCount = world::objectCount();
	const uint32_t cachedCount = map_cache::status().totalCached;
	if (liveCount != gLastLiveObjectCount || cachedCount != gLastCachedObjectCount)
	{
		gLastLiveObjectCount = liveCount;
		gLastCachedObjectCount = cachedCount;
		gObjectsDirty = true;
	}

	if (gObjectsDirty && (gLastRebuildMs == 0 || nowMs - gLastRebuildMs >= kRebuildCooldownMs))
		rebuildMapData(currentInterior, nowMs);

	if (gPanBoundsDirty && gRadar && gStockBoundsCaptured)
		applyPanBounds(gRadar);

	if (!spawned || currentInterior != 0 || !gRadar || !gSetGpsHook)
		return;
	maybeInjectCustomGps(gRadar, { playerX, playerY, playerZ }, nowMs);
}
} // namespace sampde::world_map
