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
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <mutex>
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
	constexpr uint8_t kMaxEmptyColRetries = 6;
	constexpr uint64_t kColRefreshIntervalMs = 500;
	constexpr int kMaxTileSpanPerObject = 16;

	struct EmptyColRetry
	{
		uint8_t count = 0;
		uint64_t lastPass = 0;
	};

	struct CpuTile
	{
		TileBuffer buf;
		uint64_t lastLiveHash = 0;
		uint64_t pendingLiveHash = 0;
		bool hasBakedOnce = false;
		bool loadedFromDisk = false;
		bool dirty = false;
		bool forceClearRebake = false;
		bool hasNonEmptyPixels = false;
	};

	struct CollectedObject
	{
		world::OverlayCandidate cand;
		const ModelColFootprint* fp = nullptr;
		int16_t tx0 = 0, tx1 = 0;
		int16_t ty0 = 0, ty1 = 0;
	};

	SafetyHookInline rebuildZonesHook;
	SafetyHookInline updateVisibilityHook;
	CreateMeshSectionFn createMeshSection = nullptr;

	// Cross-thread atomic state.
	std::atomic<uint64_t> objectRevision { 1 };
	std::atomic<uint64_t> cacheResetGeneration { 0 };
	std::atomic<bool> overlayEnabled { true };
	std::atomic<int16_t> currentZBand { 0 };
	std::atomic<uint8_t> currentInterior { 0 };

	// Cross-thread server/invalidation command queue (drained on game thread).
	std::mutex cmdMutex;
	std::wstring activeCacheFilePath;
	bool pendingLoadServerCache = false;
	bool pendingClearServerCache = false;
	std::vector<std::pair<int16_t, int16_t>> pendingTileInvalidations;

	// Game-thread-only persistent state & pre-reserved reusable buffers (zero idle allocations).
	struct GameThreadState
	{
		std::unordered_map<int32_t, ModelColFootprint> modelCache;
		std::unordered_map<int32_t, EmptyColRetry> emptyColRetries;
		std::unordered_map<TileKey, CpuTile, TileKeyHash> tiles;
		std::unordered_map<TileKey, CpuTile, TileKeyHash> suspendedTiles;
		TileAtlasAllocator atlasAlloc;

		std::vector<uint32_t> atlasShadow; // 1024x1024 PF_B8G8R8A8 CPU shadow buffer
		uint8_t* atlasTex = nullptr;
		uint8_t* atlasMid = nullptr;
		bool atlasNeedsFullUpload = false;

		std::vector<CollectedObject> collectedObjects;
		std::unordered_map<TileKey, std::vector<size_t>, TileKeyHash> tileCandidateIndices;
		std::unordered_map<TileKey, uint64_t, TileKeyHash> tileLiveHashes;
		std::vector<TileKey> dirtyQueue;
		std::vector<TileKey> activeCandidates;
		std::vector<AtlasQuadInput> activeQuads;

		std::vector<UeVec3> verts;
		std::vector<int32_t> tris;
		std::vector<UeVec2> uv0;
		std::vector<uint32_t> colors;

		uint64_t lastRevision = 0;
		uint64_t lastResetGeneration = 0;
		uint64_t lastColRefreshMs = 0;
		uint64_t lastObjectRebuildMs = 0;
		uint64_t lastDiskFlushMs = 0;
		uint64_t rebuildPass = 0;
		int16_t lastZBand = INT16_MIN;
		int32_t lastSection = -1;
		uint8_t lastInterior = 255;
		bool lastEnabled = false;
		bool lastPauseMap = false;
		bool lastSuspendedVw = false;
		const uint8_t* lastRadar = nullptr;
		bool hadUploadedGeometry = false;
		bool pendingColRefresh = false;
		bool hasMoreDirtyTiles = false;
		bool diskDirty = false;
		bool loggedOverlayMaterial = false;
		bool reserved = false;

		void ensureReserved()
		{
			if (reserved)
				return;
			atlasShadow.assign(static_cast<size_t>(kAtlasTexSize) * static_cast<size_t>(kAtlasTexSize), 0u);
			collectedObjects.reserve(1024);
			dirtyQueue.reserve(128);
			activeCandidates.reserve(128);
			activeQuads.reserve(kAtlasMaxSlots);
			verts.reserve(kAtlasMaxSlots * 4);
			tris.reserve(kAtlasMaxSlots * 6);
			uv0.reserve(kAtlasMaxSlots * 4);
			colors.reserve(kAtlasMaxSlots * 4);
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

	uint32_t fnv1a32(std::string_view s) noexcept
	{
		uint32_t h = 2166136261u;
		for (char c : s)
		{
			h ^= static_cast<uint8_t>(c);
			h *= 16777619u;
		}
		return h;
	}

	std::string buildServerFolderName(std::string_view serverKey)
	{
		std::string sanitized;
		sanitized.reserve(std::min<size_t>(serverKey.size(), 48) + 10);
		for (char c : serverKey)
		{
			if (sanitized.size() >= 48)
				break;
			const unsigned char uc = static_cast<unsigned char>(c);
			if (std::isalnum(uc) || c == '.' || c == '-')
				sanitized.push_back(static_cast<char>(std::tolower(uc)));
			else
				sanitized.push_back('_');
		}
		if (sanitized.empty())
			sanitized = "server";
		char hexBuf[16];
		std::snprintf(hexBuf, sizeof(hexBuf), "_%08x", fnv1a32(serverKey));
		sanitized.append(hexBuf);
		return sanitized;
	}

	std::wstring utf8ToWide(std::string_view s)
	{
		if (s.empty())
			return {};
		const int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
		if (len <= 0)
			return {};
		std::wstring out(static_cast<size_t>(len), L'\0');
		MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
		return out;
	}

	bool saveTileCacheToDisk(const std::wstring& path)
	{
		if (path.empty())
			return false;

		std::error_code ec;
		const std::filesystem::path dstPath(path);
		if (dstPath.has_parent_path())
			std::filesystem::create_directories(dstPath.parent_path(), ec);

		std::vector<uint8_t> blob;
		blob.reserve(65536);

		TileCacheFileHeader hdr {};
		hdr.magic = kTileCacheMagic;
		hdr.version = kTileCacheVersion;
		hdr.tileCount = 0;
		hdr.reserved = 0;
		blob.resize(sizeof(TileCacheFileHeader));

		std::vector<uint8_t> rleBuf;
		uint32_t writtenTiles = 0;
		for (const auto& [key, tile] : state.tiles)
		{
			if (!tile.hasNonEmptyPixels || writtenTiles >= kMaxPersistedTiles)
				continue;
			encodeTileRle(tile.buf.surface, rleBuf);
			if (rleBuf.empty())
				continue;

			TileCacheRecordHeader rec {};
			rec.tx = key.tx;
			rec.ty = key.ty;
			rec.zBand = key.zBand;
			rec.pad = 0;
			rec.objectSetHash = tile.lastLiveHash;
			rec.rleSize = static_cast<uint32_t>(rleBuf.size());

			const size_t off = blob.size();
			blob.resize(off + sizeof(TileCacheRecordHeader) + rleBuf.size());
			std::memcpy(blob.data() + off, &rec, sizeof(TileCacheRecordHeader));
			std::memcpy(blob.data() + off + sizeof(TileCacheRecordHeader), rleBuf.data(), rleBuf.size());
			++writtenTiles;
		}

		hdr.tileCount = writtenTiles;
		std::memcpy(blob.data(), &hdr, sizeof(TileCacheFileHeader));

		const std::wstring tmpPath = path + L".tmp";
		HANDLE hFile = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (hFile == INVALID_HANDLE_VALUE)
			return false;

		DWORD written = 0;
		const BOOL okWrite = WriteFile(hFile, blob.data(), static_cast<DWORD>(blob.size()), &written, nullptr)
			&& written == static_cast<DWORD>(blob.size());
		if (okWrite)
			FlushFileBuffers(hFile);
		CloseHandle(hFile);

		if (!okWrite)
		{
			DeleteFileW(tmpPath.c_str());
			return false;
		}

		if (!MoveFileExW(tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
		{
			DeleteFileW(tmpPath.c_str());
			return false;
		}
		return true;
	}

	uint32_t loadTileCacheFromDisk(const std::wstring& path)
	{
		if (path.empty())
			return 0;

		HANDLE hFile = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (hFile == INVALID_HANDLE_VALUE)
			return 0;

		LARGE_INTEGER fileSize {};
		if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart < static_cast<LONGLONG>(sizeof(TileCacheFileHeader))
			|| fileSize.QuadPart > 32LL * 1024LL * 1024LL)
		{
			CloseHandle(hFile);
			return 0;
		}

		std::vector<uint8_t> blob(static_cast<size_t>(fileSize.QuadPart));
		DWORD bytesRead = 0;
		const BOOL okRead = ReadFile(hFile, blob.data(), static_cast<DWORD>(blob.size()), &bytesRead, nullptr)
			&& bytesRead == static_cast<DWORD>(blob.size());
		CloseHandle(hFile);
		if (!okRead)
			return 0;

		TileCacheFileHeader hdr {};
		std::memcpy(&hdr, blob.data(), sizeof(TileCacheFileHeader));
		if (hdr.magic != kTileCacheMagic || hdr.version != kTileCacheVersion || hdr.tileCount > kMaxPersistedTiles)
			return 0;

		size_t pos = sizeof(TileCacheFileHeader);
		uint32_t loaded = 0;
		for (uint32_t i = 0; i < hdr.tileCount; ++i)
		{
			if (pos + sizeof(TileCacheRecordHeader) > blob.size())
				break;
			TileCacheRecordHeader rec {};
			std::memcpy(&rec, blob.data() + pos, sizeof(TileCacheRecordHeader));
			pos += sizeof(TileCacheRecordHeader);
			if (rec.rleSize == 0 || pos + rec.rleSize > blob.size())
				break;

			CpuTile tile;
			if (decodeTileRle(blob.data() + pos, rec.rleSize, tile.buf.surface))
			{
				tile.buf.maxZ.fill(INT16_MIN);
				tile.lastLiveHash = rec.objectSetHash;
				tile.pendingLiveHash = rec.objectSetHash;
				tile.hasBakedOnce = true;
				tile.loadedFromDisk = true;
				tile.dirty = false;
				tile.hasNonEmptyPixels = tile.buf.hasAnyNonEmpty();
				if (tile.hasNonEmptyPixels)
				{
					const TileKey key { rec.tx, rec.ty, rec.zBand };
					state.tiles[key] = std::move(tile);
					++loaded;
				}
			}
			pos += rec.rleSize;
		}
		return loaded;
	}

	const ModelColFootprint& lookupFootprint(int32_t model, const uint8_t* entityColModel, bool& sawPendingCol)
	{
		static const ModelColFootprint kIgnored = [] {
			ModelColFootprint f;
			f.ignored = true;
			return f;
		}();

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
				sawPendingCol = true;
				return kIgnored;
			}

			state.emptyColRetries.erase(model);
			ModelColFootprint fallbackFp;
			if (validColPtr)
			{
				const std::string nameLower = custom_models::modelName(model);
				fallbackFp = classifyEmptyColFallback(col, nameLower);
			}
			else
			{
				fallbackFp.ignored = true;
			}
			auto [it, _] = state.modelCache.emplace(model, std::move(fallbackFp));
			return it->second;
		}

		state.emptyColRetries.erase(model);
		const std::string nameLower = custom_models::modelName(model);
		ModelColFootprint fp = extractModelColFootprint(col, nameLower);
		auto [it, _] = state.modelCache.emplace(model, std::move(fp));
		return it->second;
	}

	struct CollectCtx
	{
		int16_t zBand = 0;
		bool sawPendingCol = false;
	};

	void onOverlayCandidate(const world::OverlayCandidate& c, void* rawCtx)
	{
		auto* ctx = static_cast<CollectCtx*>(rawCtx);
		const ModelColFootprint& fp = lookupFootprint(c.model, c.colModel, ctx->sawPendingCol);
		if (!fp.valid || fp.ignored)
			return;

		const RasterTransform xf {
			c.posX, c.posY, c.posZ,
			c.rightX, c.rightY, c.rightZ,
			c.fwdX, c.fwdY, c.fwdZ,
			c.upX, c.upY, c.upZ,
		};
		float wMinX = 0.0f, wMaxX = 0.0f, wMinY = 0.0f, wMaxY = 0.0f, wMinZ = 0.0f, wMaxZ = 0.0f;
		computeWorldBounds(fp, xf, wMinX, wMaxX, wMinY, wMaxY, wMinZ, wMaxZ);
		if (!isZIntervalInTileBand(wMinZ, wMaxZ, ctx->zBand))
			return;

		int16_t tx0 = worldToTileCoord(wMinX);
		int16_t tx1 = worldToTileCoord(wMaxX);
		int16_t ty0 = worldToTileCoord(wMinY);
		int16_t ty1 = worldToTileCoord(wMaxY);
		if (tx1 - tx0 >= kMaxTileSpanPerObject || ty1 - ty0 >= kMaxTileSpanPerObject)
			return;

		const size_t idx = state.collectedObjects.size();
		state.collectedObjects.push_back(CollectedObject { c, &fp, tx0, tx1, ty0, ty1 });

		for (int16_t ty = ty0; ty <= ty1; ++ty)
		{
			for (int16_t tx = tx0; tx <= tx1; ++tx)
			{
				const TileKey key { tx, ty, ctx->zBand };
				state.tileCandidateIndices[key].push_back(idx);
				if (c.isLiveStreamed)
					state.tileLiveHashes[key] ^= (c.stableHash ? c.stableHash : 0x9E3779B97F4A7C15ull);
			}
		}
	}

	// Clean integration seam for map_cache: collects live world::objects + optional inactive map_cache entries.
	void collectAllOverlayCandidates(uint8_t interior, CollectCtx& ctx)
	{
		world::forEachOverlayCandidate(&onOverlayCandidate, &ctx);
		if (map_cache::enabled() && map_cache::vwState() != map_cache::VwState::SuspendedOtherVw)
			map_cache::forEachInactiveOverlayCandidate(interior, &onOverlayCandidate, &ctx);
	}

	bool ensureAtlasGpuReady()
	{
		if (!materials::isReady())
			return false;
		if (materials::isLiveObject(state.atlasTex) && materials::isLiveObject(state.atlasMid))
			return true;

		state.atlasTex = materials::createBgTexture(kAtlasTexSize, kAtlasTexSize);
		if (!state.atlasTex)
		{
			static bool loggedTexFail = false;
			if (!loggedTexFail)
			{
				loggedTexFail = true;
				log("minimap_overlay: createBgTexture(%d) failed", kAtlasTexSize);
			}
			return false;
		}
		state.atlasMid = materials::createRadarAtlasMid(state.atlasTex);
		if (!state.atlasMid)
		{
			static bool loggedMidFail = false;
			if (!loggedMidFail)
			{
				loggedMidFail = true;
				log("minimap_overlay: createRadarAtlasMid failed (tex=%p)", state.atlasTex);
			}
			state.atlasTex = nullptr;
			return false;
		}
		state.atlasNeedsFullUpload = true;
		state.loggedOverlayMaterial = false;
		return true;
	}

	float tileCenterDistSq(const TileKey& k, float px, float py) noexcept
	{
		const float cx = (static_cast<float>(k.tx) + 0.5f) * kTileWorldSize;
		const float cy = (static_cast<float>(k.ty) + 0.5f) * kTileWorldSize;
		const float dx = cx - px;
		const float dy = cy - py;
		return dx * dx + dy * dy;
	}

	void hookedUpdateRadarVisibility(uint8_t* radar, float dt)
	{
		updateVisibilityHook.call<void>(radar, dt);
		if (!radar)
			return;
		// On servers with 0 gangzones and 0 blips, UGTARadar clears +0x5E1 and skips
		// RebuildZonesMesh + SceneCapture2D. Keep +0x5E1 enabled when the custom minimap
		// overlay is active so tile updates always run (idle frames still freeze after 2 ticks).
		if (overlayEnabled.load(std::memory_order_acquire)
			&& currentInterior.load(std::memory_order_acquire) == 0)
		{
			uint8_t& bHasDynamic = *reinterpret_cast<uint8_t*>(radar + 0x5E1);
			if (bHasDynamic == 0)
				bHasDynamic = 1;
		}
	}

	uint8_t hookedRebuildZonesMesh(uint8_t* radar)
	{
		const uint8_t gangRebuilt = rebuildZonesHook.call<uint8_t>(radar);
		if (!radar || !createMeshSection)
			return gangRebuilt;

		void* pmc = *reinterpret_cast<void**>(radar + 0x310);
		if (!pmc)
			return gangRebuilt;

		state.ensureReserved();

		const uint64_t nowMs = GetTickCount64();

		// Drain server/invalidation commands under lock.
		bool forceRebuildFromCmd = false;
		std::wstring cachePathCopy;
		{
			std::lock_guard lock(cmdMutex);
			cachePathCopy = activeCacheFilePath;
			if (pendingClearServerCache)
			{
				pendingClearServerCache = false;
				pendingLoadServerCache = false;
				pendingTileInvalidations.clear();
				state.tiles.clear();
				state.suspendedTiles.clear();
				state.atlasAlloc.clear();
				std::fill(state.atlasShadow.begin(), state.atlasShadow.end(), 0u);
				state.atlasNeedsFullUpload = true;
				state.diskDirty = false;
				state.hasMoreDirtyTiles = false;
				if (!cachePathCopy.empty())
					DeleteFileW(cachePathCopy.c_str());
				forceRebuildFromCmd = true;
			}
			if (pendingLoadServerCache)
			{
				pendingLoadServerCache = false;
				state.tiles.clear();
				state.suspendedTiles.clear();
				state.atlasAlloc.clear();
				std::fill(state.atlasShadow.begin(), state.atlasShadow.end(), 0u);
				const uint32_t loaded = loadTileCacheFromDisk(cachePathCopy);
				state.atlasNeedsFullUpload = true;
				state.diskDirty = false;
				state.lastDiskFlushMs = nowMs;
				log("minimap_overlay: loaded %u persisted tiles from disk", loaded);
				forceRebuildFromCmd = true;
			}
			if (!pendingTileInvalidations.empty())
			{
				const int16_t curBand = currentZBand.load(std::memory_order_acquire);
				for (const auto& [tx, ty] : pendingTileInvalidations)
				{
					const TileKey key { tx, ty, curBand };
					CpuTile& tile = state.tiles[key];
					tile.dirty = true;
					tile.forceClearRebake = true;
					state.diskDirty = true;
				}
				pendingTileInvalidations.clear();
				forceRebuildFromCmd = true;
			}
		}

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

		// Periodic disk flush every 30 s if dirty.
		if (state.diskDirty && !cachePathCopy.empty()
			&& (state.lastDiskFlushMs == 0 || nowMs - state.lastDiskFlushMs >= kTileDiskFlushIntervalMs))
		{
			if (saveTileCacheToDisk(cachePathCopy))
			{
				state.diskDirty = false;
				state.lastDiskFlushMs = nowMs;
			}
		}

		const bool en = overlayEnabled.load(std::memory_order_acquire);
		const uint64_t rev = objectRevision.load(std::memory_order_acquire);
		const int16_t zBand = currentZBand.load(std::memory_order_acquire);
		const uint8_t interior = currentInterior.load(std::memory_order_acquire);
		const bool suspendedVw = map_cache::vwState() == map_cache::VwState::SuspendedOtherVw;
		const bool pauseMap = (*reinterpret_cast<const uint8_t*>(radar + 0x5E0)) != 0;
		const bool colorBlind = (*reinterpret_cast<const uint8_t*>(radar + 0x5E2)) != 0;
		const int32_t cbCount = *reinterpret_cast<const int32_t*>(radar + 0x378);
		const int32_t customSection = colorBlind ? std::max<int32_t>(1, cbCount) : 1;

		const bool colRefreshDue = state.pendingColRefresh
			&& (nowMs - state.lastColRefreshMs >= kColRefreshIntervalMs);
		const bool revDirty = shouldRebuildForObjectRevision(rev, state.lastRevision, nowMs, state.lastObjectRebuildMs);
		const bool moreTilesDue = state.hasMoreDirtyTiles
			&& (state.lastObjectRebuildMs == 0 || nowMs - state.lastObjectRebuildMs >= kObjectRebuildCooldownMs);
		const bool gpuRecreated = en && interior == 0
			&& (!materials::isLiveObject(state.atlasTex) || !materials::isLiveObject(state.atlasMid));

		const bool dirty = forceRebuildFromCmd
			|| revDirty
			|| moreTilesDue
			|| gpuRecreated
			|| (zBand != state.lastZBand)
			|| (interior != state.lastInterior)
			|| (en != state.lastEnabled)
			|| (pauseMap != state.lastPauseMap)
			|| (suspendedVw != state.lastSuspendedVw)
			|| (radar != state.lastRadar)
			|| (customSection != state.lastSection)
			|| colRefreshDue;

		if (!dirty && gangRebuilt == 0)
			return 0;

		if (state.lastRadar == radar && state.lastSection >= 0 && state.lastSection != customSection
			&& state.hadUploadedGeometry && gangRebuilt == 0)
		{
			clearSection(pmc, state.lastSection);
		}

		if (dirty)
		{
			if (suspendedVw != state.lastSuspendedVw)
			{
				state.atlasAlloc.clear();
				std::fill(state.atlasShadow.begin(), state.atlasShadow.end(), 0u);
				state.atlasNeedsFullUpload = true;
				if (suspendedVw)
					state.suspendedTiles.clear();
			}
			state.lastRevision = rev;
			state.lastObjectRebuildMs = nowMs;
			state.lastZBand = zBand;
			state.lastInterior = interior;
			state.lastEnabled = en;
			state.lastPauseMap = pauseMap;
			state.lastSuspendedVw = suspendedVw;
			state.lastRadar = radar;
			state.lastSection = customSection;
			++state.rebuildPass;
			state.pendingColRefresh = false;
			state.hasMoreDirtyTiles = false;

			if (en && interior == 0 && ensureAtlasGpuReady())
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
					float playerX = 0.0f, playerY = 0.0f;
					if (uint8_t* ped = game::pedPtr(game::localPed()))
					{
						if (const game::Matrix* m = game::matrixOf(ped))
						{
							playerX = m->pos.x;
							playerY = m->pos.y;
						}
					}

					state.collectedObjects.clear();
					state.tileCandidateIndices.clear();
					state.tileLiveHashes.clear();

					CollectCtx ctx { zBand, false };
					collectAllOverlayCandidates(interior, ctx);
					state.pendingColRefresh = ctx.sawPendingCol;
					if (state.pendingColRefresh)
						state.lastColRefreshMs = nowMs;

					auto& activeTiles = suspendedVw ? state.suspendedTiles : state.tiles;

					// Detect tiles whose live object set changed.
					for (const auto& [key, liveHash] : state.tileLiveHashes)
					{
						CpuTile& tile = activeTiles[key];
						if (!tile.hasBakedOnce || tile.lastLiveHash != liveHash)
						{
							tile.pendingLiveHash = liveHash;
							tile.dirty = true;
						}
					}
					if (suspendedVw)
					{
						// In suspended-VW mode, remove live-only tiles that no longer have live objects.
						for (auto it = activeTiles.begin(); it != activeTiles.end(); )
						{
							if (it->first.zBand == zBand && state.tileLiveHashes.find(it->first) == state.tileLiveHashes.end())
							{
								const int oldSlot = state.atlasAlloc.findSlot(it->first);
								if (oldSlot >= 0)
								{
									clearAtlasSlot(state.atlasShadow.data(), kAtlasTexSize,
										oldSlot % kAtlasGridDim, oldSlot / kAtlasGridDim);
									state.atlasAlloc.release(it->first);
									state.atlasNeedsFullUpload = true;
								}
								it = activeTiles.erase(it);
							}
							else
							{
								++it;
							}
						}
					}

					// Gather dirty tiles in current zBand, sorted closest-first.
					state.dirtyQueue.clear();
					for (const auto& [key, tile] : activeTiles)
					{
						if (key.zBand == zBand && tile.dirty)
							state.dirtyQueue.push_back(key);
					}
					std::sort(state.dirtyQueue.begin(), state.dirtyQueue.end(),
						[&](const TileKey& a, const TileKey& b) {
							return tileCenterDistSq(a, playerX, playerY) < tileCenterDistSq(b, playerX, playerY);
						});

					bool atlasShadowModified = false;
					const int bakeCount = std::min<int>(static_cast<int>(state.dirtyQueue.size()), kMaxDirtyTilesPerTick);
					if (static_cast<int>(state.dirtyQueue.size()) > bakeCount)
						state.hasMoreDirtyTiles = true;

					constexpr float kFullRebakeDistSq = kFullRebakeRadiusMeters * kFullRebakeRadiusMeters;
					for (int i = 0; i < bakeCount; ++i)
					{
						const TileKey key = state.dirtyQueue[static_cast<size_t>(i)];
						auto tileIt = activeTiles.find(key);
						if (tileIt == activeTiles.end())
							continue;
						CpuTile& tile = tileIt->second;

						const float dSq = tileCenterDistSq(key, playerX, playerY);
						const bool doFullClear = suspendedVw
							|| tile.forceClearRebake
							|| !tile.loadedFromDisk
							|| dSq <= kFullRebakeDistSq;
						if (doFullClear)
						{
							tile.buf.clear();
							tile.loadedFromDisk = false;
							tile.forceClearRebake = false;
						}

						if (const auto cit = state.tileCandidateIndices.find(key); cit != state.tileCandidateIndices.end())
						{
							for (size_t objIdx : cit->second)
							{
								const CollectedObject& co = state.collectedObjects[objIdx];
								const RasterTransform xf {
									co.cand.posX, co.cand.posY, co.cand.posZ,
									co.cand.rightX, co.cand.rightY, co.cand.rightZ,
									co.cand.fwdX, co.cand.fwdY, co.cand.fwdZ,
									co.cand.upX, co.cand.upY, co.cand.upZ,
								};
								const SurfaceClass matOverride = co.cand.materialOverride < static_cast<uint8_t>(SurfaceClass::Count)
									? static_cast<SurfaceClass>(co.cand.materialOverride)
									: SurfaceClass::Empty;
								tile.buf.rasterizeFootprint(*co.fp, xf, matOverride, key.tx, key.ty, key.zBand);
							}
						}

						tile.lastLiveHash = tile.pendingLiveHash;
						tile.hasBakedOnce = true;
						tile.dirty = false;
						tile.hasNonEmptyPixels = tile.buf.hasAnyNonEmpty();
						if (!suspendedVw)
							state.diskDirty = true;

						if (tile.hasNonEmptyPixels)
						{
							bool evicted = false;
							TileKey evictedKey {};
							const int slot = state.atlasAlloc.allocateOrGet(
								key, state.rebuildPass, playerX, playerY, evicted, evictedKey);
							tile.buf.bakeToAtlasSlot(
								state.atlasShadow.data(), kAtlasTexSize, slot % kAtlasGridDim, slot / kAtlasGridDim);
							atlasShadowModified = true;
						}
						else
						{
							const int oldSlot = state.atlasAlloc.findSlot(key);
							if (oldSlot >= 0)
							{
								clearAtlasSlot(state.atlasShadow.data(), kAtlasTexSize,
									oldSlot % kAtlasGridDim, oldSlot / kAtlasGridDim);
								state.atlasAlloc.release(key);
								atlasShadowModified = true;
							}
							activeTiles.erase(tileIt);
						}
					}

					// Ensure up to 64 closest non-empty tiles in current zBand are resident in GPU atlas slots.
					state.activeCandidates.clear();
					for (const auto& [key, tile] : activeTiles)
					{
						if (key.zBand == zBand && tile.hasNonEmptyPixels)
							state.activeCandidates.push_back(key);
					}
					if (state.activeCandidates.size() > static_cast<size_t>(kAtlasMaxSlots))
					{
						std::nth_element(state.activeCandidates.begin(),
							state.activeCandidates.begin() + kAtlasMaxSlots,
							state.activeCandidates.end(),
							[&](const TileKey& a, const TileKey& b) {
								return tileCenterDistSq(a, playerX, playerY) < tileCenterDistSq(b, playerX, playerY);
							});
						state.activeCandidates.resize(kAtlasMaxSlots);
					}

					for (const TileKey& key : state.activeCandidates)
					{
						const int existingSlot = state.atlasAlloc.findSlot(key);
						if (existingSlot < 0)
						{
							bool evicted = false;
							TileKey evictedKey {};
							const int slot = state.atlasAlloc.allocateOrGet(
								key, state.rebuildPass, playerX, playerY, evicted, evictedKey);
							activeTiles[key].buf.bakeToAtlasSlot(
								state.atlasShadow.data(), kAtlasTexSize, slot % kAtlasGridDim, slot / kAtlasGridDim);
							atlasShadowModified = true;
						}
						else if (state.atlasNeedsFullUpload)
						{
							activeTiles[key].buf.bakeToAtlasSlot(
								state.atlasShadow.data(), kAtlasTexSize, existingSlot % kAtlasGridDim, existingSlot / kAtlasGridDim);
							atlasShadowModified = true;
						}
					}

					if (atlasShadowModified || state.atlasNeedsFullUpload)
					{
						materials::updateBgTexture(state.atlasTex, kAtlasTexSize, kAtlasTexSize, state.atlasShadow.data());
						state.atlasNeedsFullUpload = false;
					}

					// Build 1 quad per active atlas slot matching current zBand.
					state.activeQuads.clear();
					for (int i = 0; i < kAtlasMaxSlots; ++i)
					{
						const auto& slot = state.atlasAlloc.slots()[static_cast<size_t>(i)];
						if (slot.occupied && slot.key.zBand == zBand)
							state.activeQuads.push_back(AtlasQuadInput { slot.key.tx, slot.key.ty, i });
					}

					const float zonesBaseZ = *reinterpret_cast<const float*>(radar + 0x2C0)
						+ *reinterpret_cast<const float*>(radar + 0x2E0);
					buildAtlasQuadsMesh(state.activeQuads, xform, zonesBaseZ,
						state.verts, state.tris, state.uv0, state.colors);
				}
				else
				{
					state.verts.clear();
					state.tris.clear();
					state.uv0.clear();
					state.colors.clear();
				}
			}
			else
			{
				state.verts.clear();
				state.tris.clear();
				state.uv0.clear();
				state.colors.clear();
			}
		}

		bool uploadedThisFrame = false;
		if (state.verts.empty() || !materials::isLiveObject(state.atlasMid))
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
			const UeTArrayView<uint32_t> colorsView = makeView(state.colors);
			const UeTArrayView<UeVec3> emptyNormals {};
			const UeTArrayView<UeVec2> emptyUv {};
			const UeTArrayView<UeTangent> emptyTangents {};

			createMeshSection(pmc, customSection, &vertsView, &trisView, &emptyNormals,
				&uv0View, &emptyUv, &emptyUv, &emptyUv, &colorsView, &emptyTangents, 0);

			if (!state.loggedOverlayMaterial)
			{
				state.loggedOverlayMaterial = true;
				log("minimap_overlay: v2 tile atlas active (section=%d tiles=%zu atlasTex=%p atlasMid=%p)",
					customSection, state.activeQuads.size(), state.atlasTex, state.atlasMid);
			}

			auto* const* vtable = *reinterpret_cast<SetMaterialFn* const*>(pmc);
			if (vtable)
			{
				const SetMaterialFn setMat = vtable[kSetMaterialVtableOffset / sizeof(void*)];
				if (setMat)
					setMat(pmc, customSection, state.atlasMid);
			}
			state.hadUploadedGeometry = true;
			uploadedThisFrame = true;
		}

		return (gangRebuilt != 0 || uploadedThisFrame) ? 1 : 0;
	}
} // namespace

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
	uint8_t* updateVis = mem::find(
		"40 55 53 57 41 55 41 56 48 8D AC 24 50 FE FF FF 48 81 EC B0 02 00 00");
	if (updateVis)
		updateVisibilityHook = safetyhook::create_inline(updateVis, hookedUpdateRadarVisibility);
	log("minimap_overlay: hooked RebuildZonesMesh=%p CreateMeshSection=%p UpdateVis=%p",
		rebuildZones, createSection, updateVis);
}

void shutdown()
{
	shutdownServer();
	updateVisibilityHook = {};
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
	currentZBand.store(computeTileZBand(playerZ), std::memory_order_release);
	currentInterior.store(interior, std::memory_order_release);
}

void initForServer(std::string_view serverKey, std::string_view cacheDir)
{
	std::wstring fullPath;
	if (!serverKey.empty() && !cacheDir.empty())
	{
		std::filesystem::path p = std::filesystem::path(utf8ToWide(cacheDir))
			/ utf8ToWide(buildServerFolderName(serverKey))
			/ L"minimap_tiles_v1.bin";
		fullPath = p.wstring();
	}

	{
		std::lock_guard lock(cmdMutex);
		activeCacheFilePath = std::move(fullPath);
		pendingLoadServerCache = !activeCacheFilePath.empty();
		pendingClearServerCache = false;
		pendingTileInvalidations.clear();
	}
	objectRevision.fetch_add(1, std::memory_order_release);
}

void shutdownServer()
{
	std::wstring pathToSave;
	{
		std::lock_guard lock(cmdMutex);
		pathToSave = activeCacheFilePath;
		activeCacheFilePath.clear();
		pendingLoadServerCache = false;
		pendingClearServerCache = false;
		pendingTileInvalidations.clear();
	}

	if (state.diskDirty && !pathToSave.empty())
	{
		saveTileCacheToDisk(pathToSave);
		state.diskDirty = false;
	}
	state.tiles.clear();
	state.suspendedTiles.clear();
	state.atlasAlloc.clear();
	if (!state.atlasShadow.empty())
		std::fill(state.atlasShadow.begin(), state.atlasShadow.end(), 0u);
	state.atlasNeedsFullUpload = true;
	state.hasMoreDirtyTiles = false;
	objectRevision.fetch_add(1, std::memory_order_release);
}

void invalidateTileAt(float worldX, float worldY)
{
	const int16_t tx = worldToTileCoord(worldX);
	const int16_t ty = worldToTileCoord(worldY);
	{
		std::lock_guard lock(cmdMutex);
		pendingTileInvalidations.emplace_back(tx, ty);
	}
	objectRevision.fetch_add(1, std::memory_order_release);
}

void clearServerTileCache()
{
	{
		std::lock_guard lock(cmdMutex);
		pendingClearServerCache = true;
		pendingLoadServerCache = false;
		pendingTileInvalidations.clear();
	}
	objectRevision.fetch_add(1, std::memory_order_release);
}
} // namespace sampde::minimap_overlay
