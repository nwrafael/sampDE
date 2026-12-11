#include "map_cache.hpp"

#include "chat.hpp"
#include "custom_models.hpp"
#include "far_objects.hpp"
#include "log.hpp"
#include "minimap_overlay.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sampde::map_cache
{
namespace
{
	constexpr uint64_t kReconcileIntervalMs = 1000;
	constexpr uint64_t kPeriodicFlushIntervalMs = 60000;
	constexpr uint32_t kPeriodicFlushMinDirty = 10;
	constexpr uint64_t kShutdownFlushTimeoutMs = 1500;

	struct Entry
	{
		bool alive = false;
		int32_t modelId = 0;
		float x = 0.0f, y = 0.0f, z = 0.0f;
		float rx = 0.0f, ry = 0.0f, rz = 0.0f;
		float drawDist = 0.0f;
		uint32_t spatialKey = 0;
		uint32_t lastConfirmedSec = 0;
		uint64_t lastMissCheckMs = 0;
		uint64_t matSigHash = 0;
		uint64_t stableHash = 0;
		uint64_t cellKey = 0;
		uint32_t liveRefCount = 0;
		uint8_t interior = 0;
		uint8_t flags = 0;
		uint8_t confirmCount = 1;
		uint8_t missCount = 0;
		uint8_t materialOverride = 0;
		std::vector<PersistedMatOverride> mats;
	};

	uint64_t nowUnixSeconds() noexcept
	{
		const auto now = std::chrono::system_clock::now();
		const auto secs = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
		return secs > 0 ? static_cast<uint64_t>(secs) : 0ull;
	}

	int32_t cellCoord(float v) noexcept
	{
		return static_cast<int32_t>(std::floor(v / kCellSize));
	}

	uint64_t makeCellKey(int32_t cx, int32_t cy) noexcept
	{
		return (uint64_t(static_cast<uint32_t>(cx)) << 32) | uint64_t(static_cast<uint32_t>(cy));
	}

	std::string pathToUtf8(const std::filesystem::path& p)
	{
		const std::wstring ws = p.wstring();
		if (ws.empty())
			return {};
		const int len = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), int(ws.size()), nullptr, 0, nullptr, nullptr);
		if (len <= 0)
			return {};
		std::string out(size_t(len), '\0');
		WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), int(ws.size()), out.data(), len, nullptr, nullptr);
		return out;
	}

	std::wstring utf8ToWide(std::string_view s)
	{
		if (s.empty())
			return {};
		const int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
		if (len <= 0)
			return {};
		std::wstring out(size_t(len), L'\0');
		MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), len);
		return out;
	}

	// Single persistent background writer thread for atomic .sdmc persistence.
	struct BackgroundWriter
	{
		struct Job
		{
			std::filesystem::path dir;
			std::filesystem::path dstPath;
			std::vector<uint8_t> bytes;
			uint64_t generation = 0;
		};

		std::mutex mtx;
		std::condition_variable cv;
		std::condition_variable doneCv;
		std::thread worker;
		bool started = false;
		bool stopRequested = false;
		bool hasPending = false;
		Job pending;
		uint64_t nextGen = 0;
		uint64_t completedGen = 0;
		std::atomic<size_t> lastWrittenBytes { 0 };

		void ensureStarted()
		{
			std::lock_guard lock(mtx);
			if (started)
				return;
			stopRequested = false;
			started = true;
			worker = std::thread([this]() { run(); });
		}

		uint64_t enqueue(std::filesystem::path dir, std::filesystem::path dstPath, std::vector<uint8_t> bytes)
		{
			ensureStarted();
			std::lock_guard lock(mtx);
			const uint64_t gen = ++nextGen;
			pending = Job { std::move(dir), std::move(dstPath), std::move(bytes), gen };
			hasPending = true;
			cv.notify_one();
			return gen;
		}

		void waitForGeneration(uint64_t gen, uint64_t timeoutMs)
		{
			if (gen == 0)
				return;
			std::unique_lock lock(mtx);
			if (!started)
				return;
			doneCv.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&]() {
				return completedGen >= gen;
			});
		}

		static void enforceGlobalDiskCap(const std::filesystem::path& dir, const std::filesystem::path& activePath)
		{
			struct FileInfo
			{
				std::filesystem::path path;
				uint64_t size = 0;
				std::filesystem::file_time_type mtime {};
			};
			std::error_code ec;
			std::vector<FileInfo> files;
			uint64_t totalBytes = 0;
			for (const auto& entry : std::filesystem::directory_iterator(dir, ec))
			{
				if (ec)
					break;
				if (!entry.is_regular_file(ec) || entry.path().extension() != L".sdmc")
					continue;
				const uint64_t sz = entry.file_size(ec);
				if (ec)
					continue;
				totalBytes += sz;
				if (entry.path() == activePath)
					continue;
				const auto mt = entry.last_write_time(ec);
				files.push_back(FileInfo { entry.path(), sz, mt });
			}
			if (totalBytes <= kMaxTotalCacheBytes || files.empty())
				return;
			std::sort(files.begin(), files.end(), [](const FileInfo& a, const FileInfo& b) {
				return a.mtime < b.mtime;
			});
			for (const FileInfo& f : files)
			{
				if (totalBytes <= kMaxTotalCacheBytes)
					break;
				std::filesystem::remove(f.path, ec);
				if (!ec)
					totalBytes = (totalBytes > f.size) ? (totalBytes - f.size) : 0;
			}
		}

		static bool writeAtomicFile(const std::filesystem::path& dir, const std::filesystem::path& dstPath,
			const std::vector<uint8_t>& bytes)
		{
			std::error_code ec;
			std::filesystem::create_directories(dir, ec);
			std::filesystem::path tmpPath = dstPath;
			tmpPath += L".tmp";

			HANDLE h = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
				FILE_ATTRIBUTE_NORMAL, nullptr);
			if (h == INVALID_HANDLE_VALUE)
				return false;

			bool ok = true;
			size_t writtenTotal = 0;
			while (writtenTotal < bytes.size())
			{
				const DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes.size() - writtenTotal, 1u << 20));
				DWORD written = 0;
				if (!WriteFile(h, bytes.data() + writtenTotal, chunk, &written, nullptr) || written == 0)
				{
					ok = false;
					break;
				}
				writtenTotal += written;
			}
			if (ok)
				FlushFileBuffers(h);
			CloseHandle(h);

			if (!ok)
			{
				DeleteFileW(tmpPath.c_str());
				return false;
			}
			if (!MoveFileExW(tmpPath.c_str(), dstPath.c_str(),
					MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
			{
				DeleteFileW(tmpPath.c_str());
				return false;
			}
			enforceGlobalDiskCap(dir, dstPath);
			return true;
		}

		void run()
		{
			while (true)
			{
				Job job;
				{
					std::unique_lock lock(mtx);
					cv.wait(lock, [&]() { return stopRequested || hasPending; });
					if (!hasPending && stopRequested)
						break;
					job = std::move(pending);
					hasPending = false;
				}
				if (writeAtomicFile(job.dir, job.dstPath, job.bytes))
					lastWrittenBytes.store(job.bytes.size(), std::memory_order_relaxed);
				{
					std::lock_guard lock(mtx);
					if (job.generation > completedGen)
						completedGen = job.generation;
					doneCv.notify_all();
				}
			}
		}
	};

	BackgroundWriter writer;

	std::atomic<bool> cacheEnabled { true };
	std::atomic<int> cacheTtlDays { kDefaultTtlDays };

	// Game-thread state.
	bool serverActive = false;
	bool loadedFromDisk = false;
	std::string activeServerKey;
	std::filesystem::path activeCacheDir;
	std::filesystem::path activeFilePath;
	uint64_t createdUnixSec = 0;

	std::vector<Entry> entries;
	std::vector<uint32_t> freeHandles;
	std::unordered_map<uint64_t, std::vector<uint32_t>> grid;
	uint32_t aliveCount = 0;
	uint32_t liveMatchedCount = 0;
	uint32_t evictedThisSession = 0;
	uint32_t dirtyMutations = 0;
	uint64_t lastFlushMs = 0;
	uint64_t lastReconcileMs = 0;

	AdaptiveRadiusEstimator radiusEstimator;
	VwReconciler reconciler;

	// Reusable scratch vector to keep tick() allocation-free.
	std::vector<uint32_t> scratchConfirmHandles;

	void gridInsert(uint32_t handle, uint64_t key)
	{
		grid[key].push_back(handle);
	}

	void gridRemove(uint32_t handle, uint64_t key)
	{
		const auto it = grid.find(key);
		if (it == grid.end())
			return;
		auto& vec = it->second;
		for (size_t i = 0; i < vec.size(); ++i)
		{
			if (vec[i] == handle)
			{
				vec[i] = vec.back();
				vec.pop_back();
				break;
			}
		}
		if (vec.empty())
			grid.erase(it);
	}

	void extractPersistedMats(
		const std::array<materials::Slot, materials::MaxSlots>& mats, uint16_t matMask,
		std::vector<PersistedMatOverride>& outMats, bool& outHasTextMat)
	{
		outMats.clear();
		outHasTextMat = false;
		if (matMask == 0)
			return;
		for (uint8_t i = 0; i < materials::MaxSlots; ++i)
		{
			if ((matMask & uint16_t(1u << i)) == 0)
				continue;
			const materials::Slot& s = mats[i];
			if (s.type == materials::Slot::Type::Text)
			{
				outHasTextMat = true;
				continue;
			}
			if (s.type == materials::Slot::Type::Texture)
			{
				PersistedMatOverride pm {};
				pm.slotIndex = i;
				pm.type = 1;
				pm.donorModel = s.model;
				pm.txd = s.txd;
				pm.tex = s.tex;
				pm.abgr = s.abgr;
				outMats.push_back(std::move(pm));
			}
		}
	}

	void evictHandleInternal(uint32_t handle, bool notifySubsystems, bool countEviction)
	{
		if (handle >= entries.size() || !entries[handle].alive)
			return;
		Entry& e = entries[handle];
		const float ex = e.x;
		const float ey = e.y;
		if (e.liveRefCount > 0 && liveMatchedCount > 0)
			--liveMatchedCount;
		gridRemove(handle, e.cellKey);
		e = {};
		freeHandles.push_back(handle);
		if (aliveCount > 0)
			--aliveCount;
		++dirtyMutations;
		if (countEviction)
			++evictedThisSession;
		if (notifySubsystems)
		{
			far_objects::onCachedObjectEvicted(handle);
			minimap_overlay::invalidateTileAt(ex, ey);
			minimap_overlay::markObjectsDirty();
		}
	}

	uint32_t allocateHandle()
	{
		if (aliveCount >= kMaxCachedObjects)
		{
			uint32_t victim = kInvalidHandle;
			uint8_t bestConfirm = 255;
			uint32_t oldestSec = UINT32_MAX;
			for (uint32_t i = 0; i < entries.size(); ++i)
			{
				const Entry& e = entries[i];
				if (!e.alive || e.liveRefCount > 0)
					continue;
				if (victim == kInvalidHandle || e.confirmCount < bestConfirm
					|| (e.confirmCount == bestConfirm && e.lastConfirmedSec < oldestSec))
				{
					victim = i;
					bestConfirm = e.confirmCount;
					oldestSec = e.lastConfirmedSec;
				}
			}
			if (victim == kInvalidHandle)
				return kInvalidHandle;
			evictHandleInternal(victim, true, false);
		}
		if (!freeHandles.empty())
		{
			const uint32_t h = freeHandles.back();
			freeHandles.pop_back();
			return h;
		}
		const uint32_t h = static_cast<uint32_t>(entries.size());
		entries.emplace_back();
		return h;
	}

	uint64_t flushDirtyAsync(bool force)
	{
		if (!serverActive || activeFilePath.empty() || !cacheEnabled.load(std::memory_order_acquire))
			return 0;
		if (!force && dirtyMutations < kPeriodicFlushMinDirty)
			return 0;
		if (force && dirtyMutations == 0)
			return 0;

		std::vector<SdmcRecordData> snapshot;
		snapshot.reserve(aliveCount);
		for (const Entry& e : entries)
		{
			if (!e.alive)
				continue;
			SdmcRecordData r {};
			r.modelId = e.modelId;
			r.x = e.x;
			r.y = e.y;
			r.z = e.z;
			r.rx = e.rx;
			r.ry = e.ry;
			r.rz = e.rz;
			r.drawDist = e.drawDist;
			r.lastConfirmedSec = e.lastConfirmedSec;
			r.interior = e.interior;
			r.flags = e.flags;
			r.confirmCount = e.confirmCount;
			r.missCount = e.missCount;
			r.mats = e.mats;
			snapshot.push_back(std::move(r));
		}

		const uint64_t nowSec = nowUnixSeconds();
		if (createdUnixSec == 0)
			createdUnixSec = nowSec;
		std::vector<uint8_t> buf = serializeSdmc(
			activeServerKey, createdUnixSec, nowSec, radiusEstimator.observedRadius(), snapshot);
		dirtyMutations = 0;
		lastFlushMs = GetTickCount64();
		return writer.enqueue(activeCacheDir, activeFilePath, std::move(buf));
	}

	void clearRamOnly()
	{
		entries.clear();
		freeHandles.clear();
		grid.clear();
		scratchConfirmHandles.clear();
		aliveCount = 0;
		liveMatchedCount = 0;
		evictedThisSession = 0;
		dirtyMutations = 0;
		loadedFromDisk = false;
		lastFlushMs = 0;
		lastReconcileMs = 0;
		radiusEstimator.reset();
		reconciler.reset();
	}
}

void initForServer(std::string_view host, uint16_t port)
{
	if (serverActive)
		shutdownServer();

	clearRamOnly();
	activeServerKey = canonicalServerKey(host, port);
	const auto userDir = chat::userDir();
	activeCacheDir = userDir.empty() ? std::filesystem::path {} : (userDir / L"mapcache");
	if (!activeCacheDir.empty())
		activeFilePath = activeCacheDir / utf8ToWide(sanitizeServerFilename(host, port));
	else
		activeFilePath.clear();
	createdUnixSec = nowUnixSeconds();
	serverActive = true;
	writer.lastWrittenBytes.store(0, std::memory_order_relaxed);

	minimap_overlay::initForServer(activeServerKey, pathToUtf8(activeCacheDir));

	if (!cacheEnabled.load(std::memory_order_acquire) || activeFilePath.empty())
		return;

	std::ifstream in(activeFilePath, std::ios::binary | std::ios::ate);
	if (!in)
		return;
	const std::streamoff sz = in.tellg();
	if (sz < static_cast<std::streamoff>(sizeof(SdmcHeader)) || sz > static_cast<std::streamoff>(kMaxTotalCacheBytes))
	{
		log("map_cache: ignoring invalid .sdmc size=%lld for %s", static_cast<long long>(sz), activeServerKey.c_str());
		return;
	}
	std::vector<uint8_t> raw(static_cast<size_t>(sz));
	in.seekg(0, std::ios::beg);
	if (!in.read(reinterpret_cast<char*>(raw.data()), sz))
		return;

	SdmcFileData parsed;
	if (!deserializeSdmc(raw.data(), raw.size(), nowUnixSeconds(), ttlDays(), parsed))
	{
		log("map_cache: rejected corrupted or incompatible .sdmc for %s", activeServerKey.c_str());
		return;
	}

	createdUnixSec = parsed.createdUnixSec != 0 ? parsed.createdUnixSec : createdUnixSec;
	radiusEstimator.reset(parsed.observedStreamRadius);
	writer.lastWrittenBytes.store(raw.size(), std::memory_order_relaxed);

	entries.reserve(parsed.records.size());
	for (SdmcRecordData& r : parsed.records)
	{
		if (aliveCount >= kMaxCachedObjects)
			break;
		const uint32_t h = static_cast<uint32_t>(entries.size());
		Entry e {};
		e.alive = true;
		e.modelId = r.modelId;
		e.x = r.x;
		e.y = r.y;
		e.z = r.z;
		e.rx = r.rx;
		e.ry = r.ry;
		e.rz = r.rz;
		e.drawDist = r.drawDist;
		e.spatialKey = computeSpatialKey(r.interior, r.modelId, r.x, r.y, r.z, r.rx, r.ry, r.rz);
		e.lastConfirmedSec = r.lastConfirmedSec;
		e.interior = r.interior;
		e.flags = r.flags;
		e.confirmCount = r.confirmCount;
		e.missCount = r.missCount;
		e.mats = std::move(r.mats);
		e.matSigHash = computeMatSigHash(e.mats);
		e.materialOverride = classifyPersistedMaterialOverride(e.mats);
		e.stableHash = computeStableOverlayHash(e.modelId, e.x, e.y, e.z, e.rx, e.ry, e.rz, e.materialOverride);
		e.cellKey = makeCellKey(cellCoord(e.x), cellCoord(e.y));
		entries.push_back(std::move(e));
		gridInsert(h, entries[h].cellKey);
		++aliveCount;
	}

	loadedFromDisk = true;
	log("map_cache: loaded %u objects (%.1f KB, R=%.0fm) for %s",
		aliveCount, raw.size() / 1024.0, radiusEstimator.observedRadius(), activeServerKey.c_str());
	far_objects::markCacheDirty();
	minimap_overlay::markObjectsDirty();
}

void shutdownServer()
{
	if (!serverActive)
		return;
	const uint64_t gen = flushDirtyAsync(true);
	if (gen != 0)
		writer.waitForGeneration(gen, kShutdownFlushTimeoutMs);
	minimap_overlay::shutdownServer();
	clearRamOnly();
	activeServerKey.clear();
	activeFilePath.clear();
	serverActive = false;
}

void flushAndShutdown()
{
	shutdownServer();
}

void notifyTeleport(uint64_t nowMs)
{
	if (!serverActive)
		return;
	if (reconciler.notifyTeleport(nowMs))
	{
		far_objects::setVwSuspended(false);
		minimap_overlay::markObjectsDirty();
	}
}

void notifyInteriorChange(uint8_t newInterior, uint64_t nowMs)
{
	(void)newInterior;
	if (!serverActive)
		return;
	if (reconciler.notifyInteriorChange(nowMs))
	{
		far_objects::setVwSuspended(false);
		minimap_overlay::markObjectsDirty();
	}
}

uint32_t onLiveCreateObject(int32_t modelId, const net::Vec3& pos, const net::Vec3& rot,
	float drawDist, uint8_t interior, bool isStaticEligible,
	const std::array<materials::Slot, materials::MaxSlots>& mats, uint16_t matMask,
	bool minimapInvisible, bool hasLiveActor)
{
	if (!serverActive || !cacheEnabled.load(std::memory_order_acquire) || !isStaticEligible)
		return kInvalidHandle;
	if (modelId == 19300 || !world::isValidPhysicalWorldCoord(pos.x, pos.y) || !std::isfinite(pos.z))
		return kInvalidHandle;

	const uint64_t nowMs = GetTickCount64();
	const uint32_t nowSec = static_cast<uint32_t>(std::min<uint64_t>(nowUnixSeconds(), UINT32_MAX));

	const int32_t cx = cellCoord(pos.x);
	const int32_t cy = cellCoord(pos.y);
	const float localX = pos.x - static_cast<float>(cx) * kCellSize;
	const float localY = pos.y - static_cast<float>(cy) * kCellSize;

	int32_t dxList[2] = { 0, 0 };
	int dxCount = 1;
	if (localX <= 0.25f)
		dxList[dxCount++] = -1;
	else if (localX >= kCellSize - 0.25f)
		dxList[dxCount++] = 1;

	int32_t dyList[2] = { 0, 0 };
	int dyCount = 1;
	if (localY <= 0.25f)
		dyList[dyCount++] = -1;
	else if (localY >= kCellSize - 0.25f)
		dyList[dyCount++] = 1;

	// 1. Exact spatial+model match across cell (+ up to 3 boundary neighbors).
	for (int ix = 0; ix < dxCount; ++ix)
	{
		for (int iy = 0; iy < dyCount; ++iy)
		{
			const auto git = grid.find(makeCellKey(cx + dxList[ix], cy + dyList[iy]));
			if (git == grid.end())
				continue;
			for (uint32_t h : git->second)
			{
				Entry& e = entries[h];
				if (!e.alive || e.interior != interior || e.modelId != modelId)
					continue;
				if (std::fabs(e.x - pos.x) <= 0.08f && std::fabs(e.y - pos.y) <= 0.08f
					&& std::fabs(e.z - pos.z) <= 0.08f
					&& angleDiffDeg(e.rx, rot.x) <= 1.0f && angleDiffDeg(e.ry, rot.y) <= 1.0f
					&& angleDiffDeg(e.rz, rot.z) <= 1.0f)
				{
					if (e.liveRefCount == 0)
						++liveMatchedCount;
					++e.liveRefCount;
					e.missCount = 0;
					e.lastConfirmedSec = nowSec;
					if (e.confirmCount < 255)
						++e.confirmCount;
					e.drawDist = drawDist;

					bool hasTextMat = false;
					extractPersistedMats(mats, matMask, e.mats, hasTextMat);
					e.flags = static_cast<uint8_t>((hasTextMat ? kObjFlagHasTextMat : 0u)
						| (minimapInvisible ? kObjFlagMinimapInvis : 0u));
					e.matSigHash = computeMatSigHash(e.mats);
					e.materialOverride = classifyPersistedMaterialOverride(e.mats);
					e.stableHash = computeStableOverlayHash(
						e.modelId, e.x, e.y, e.z, e.rx, e.ry, e.rz, e.materialOverride);
					++dirtyMutations;

					if (reconciler.onLiveMatch(nowMs))
					{
						far_objects::setVwSuspended(reconciler.state() == VwState::SuspendedOtherVw);
						minimap_overlay::markObjectsDirty();
					}
					far_objects::onLiveObjectBound(h, hasLiveActor, nowMs);
					return h;
				}
			}
		}
	}

	// 2. In-place replacement detection (server edited/swapped model or rotation at same position).
	if (const auto git = grid.find(makeCellKey(cx, cy)); git != grid.end())
	{
		uint32_t replacedHandle = kInvalidHandle;
		for (uint32_t h : git->second)
		{
			const Entry& e = entries[h];
			if (!e.alive || e.liveRefCount > 0 || e.interior != interior)
				continue;
			const float dx = e.x - pos.x;
			const float dy = e.y - pos.y;
			const float dz = e.z - pos.z;
			if (dx * dx + dy * dy + dz * dz <= 0.25f * 0.25f)
			{
				const bool diffModel = (e.modelId != modelId);
				const bool diffRot = angleDiffDeg(e.rx, rot.x) > 2.0f
					|| angleDiffDeg(e.ry, rot.y) > 2.0f || angleDiffDeg(e.rz, rot.z) > 2.0f;
				if (diffModel || diffRot)
				{
					replacedHandle = h;
					break;
				}
			}
		}
		if (replacedHandle != kInvalidHandle)
			evictHandleInternal(replacedHandle, true, true);
	}

	// 3. Insert new static object.
	const uint32_t h = allocateHandle();
	if (h == kInvalidHandle)
		return kInvalidHandle;

	Entry& e = entries[h];
	e = {};
	e.alive = true;
	e.modelId = modelId;
	e.x = pos.x;
	e.y = pos.y;
	e.z = pos.z;
	e.rx = rot.x;
	e.ry = rot.y;
	e.rz = rot.z;
	e.drawDist = drawDist;
	e.spatialKey = computeSpatialKey(interior, modelId, pos.x, pos.y, pos.z, rot.x, rot.y, rot.z);
	e.lastConfirmedSec = nowSec;
	e.interior = interior;
	e.confirmCount = 1;
	e.missCount = 0;
	e.liveRefCount = 1;
	bool hasTextMat = false;
	extractPersistedMats(mats, matMask, e.mats, hasTextMat);
	e.flags = static_cast<uint8_t>((hasTextMat ? kObjFlagHasTextMat : 0u)
		| (minimapInvisible ? kObjFlagMinimapInvis : 0u));
	e.matSigHash = computeMatSigHash(e.mats);
	e.materialOverride = classifyPersistedMaterialOverride(e.mats);
	e.stableHash = computeStableOverlayHash(e.modelId, e.x, e.y, e.z, e.rx, e.ry, e.rz, e.materialOverride);
	e.cellKey = makeCellKey(cx, cy);
	gridInsert(h, e.cellKey);
	++aliveCount;
	++liveMatchedCount;
	++dirtyMutations;

	far_objects::onLiveObjectBound(h, hasLiveActor, nowMs);
	far_objects::markCacheDirty();
	minimap_overlay::markObjectsDirty();
	return h;
}

void onLiveActorReady(uint32_t handle)
{
	if (!serverActive || handle == kInvalidHandle || handle >= entries.size() || !entries[handle].alive)
		return;
	far_objects::suppressForLive(handle);
}

void onLiveUpdateMaterials(uint32_t handle,
	const std::array<materials::Slot, materials::MaxSlots>& mats, uint16_t matMask,
	bool minimapInvisible)
{
	if (!serverActive || handle == kInvalidHandle || handle >= entries.size() || !entries[handle].alive)
		return;
	Entry& e = entries[handle];
	bool hasTextMat = false;
	extractPersistedMats(mats, matMask, e.mats, hasTextMat);
	e.flags = static_cast<uint8_t>((hasTextMat ? kObjFlagHasTextMat : 0u)
		| (minimapInvisible ? kObjFlagMinimapInvis : 0u));
	e.matSigHash = computeMatSigHash(e.mats);
	e.materialOverride = classifyPersistedMaterialOverride(e.mats);
	e.stableHash = computeStableOverlayHash(e.modelId, e.x, e.y, e.z, e.rx, e.ry, e.rz, e.materialOverride);
	++dirtyMutations;
	far_objects::markCacheDirty();
	minimap_overlay::markObjectsDirty();
}

void onLiveMarkDynamic(uint32_t handle)
{
	if (!serverActive || handle == kInvalidHandle || handle >= entries.size() || !entries[handle].alive)
		return;
	evictHandleInternal(handle, true, true);
}

void onLiveDestroyObject(uint32_t handle, DestroyReason reason,
	bool spawned, const net::Vec3& playerPos, uint8_t currentInterior, uint64_t nowMs)
{
	if (!serverActive || handle == kInvalidHandle || handle >= entries.size() || !entries[handle].alive)
		return;
	Entry& e = entries[handle];

	if (reason == DestroyReason::ClientReset)
	{
		if (e.liveRefCount > 0)
		{
			--e.liveRefCount;
			if (e.liveRefCount == 0 && liveMatchedCount > 0)
				--liveMatchedCount;
		}
		return;
	}

	if (reason == DestroyReason::ServerRpc)
	{
		const float distXY = std::hypot(e.x - playerPos.x, e.y - playerPos.y);
		const float dz = std::fabs(e.z - playerPos.z);
		const bool inTpGrace = reconciler.inTeleportGrace(nowMs);
		const bool inIntGrace = reconciler.inInteriorGrace(nowMs);

		if (spawned && e.interior == currentInterior && !inTpGrace && !inIntGrace)
			radiusEstimator.addDestroySample(distXY);

		if (isScriptedDeletion(spawned, inTpGrace, inIntGrace, e.interior, currentInterior,
				distXY, dz, radiusEstimator.observedRadius()))
		{
			evictHandleInternal(handle, true, true);
			return;
		}
	}

	if (e.liveRefCount > 0)
	{
		--e.liveRefCount;
		if (e.liveRefCount == 0)
		{
			if (liveMatchedCount > 0)
				--liveMatchedCount;
			far_objects::releaseLiveSuppression(handle);
		}
	}
}

void tick(bool spawned, const net::Vec3& playerPos, uint8_t interior, uint64_t nowMs)
{
	if (!serverActive || !cacheEnabled.load(std::memory_order_acquire))
		return;

	float speedMps = 0.0f;
	if (reconciler.updatePosition(playerPos.x, playerPos.y, playerPos.z, nowMs, speedMps))
	{
		far_objects::setVwSuspended(false);
		minimap_overlay::markObjectsDirty();
	}

	if (lastReconcileMs == 0 || (nowMs >= lastReconcileMs && nowMs - lastReconcileMs >= kReconcileIntervalMs))
	{
		lastReconcileMs = nowMs;
		const float confirmR = radiusEstimator.confirmRadius();
		const float confirmRSq = confirmR * confirmR;
		const int32_t minCx = cellCoord(playerPos.x - confirmR);
		const int32_t maxCx = cellCoord(playerPos.x + confirmR);
		const int32_t minCy = cellCoord(playerPos.y - confirmR);
		const int32_t maxCy = cellCoord(playerPos.y + confirmR);

		scratchConfirmHandles.clear();
		uint32_t cachedInConfirm = 0;
		uint32_t matchedInConfirm = 0;

		for (int32_t cx = minCx; cx <= maxCx; ++cx)
		{
			for (int32_t cy = minCy; cy <= maxCy; ++cy)
			{
				const auto git = grid.find(makeCellKey(cx, cy));
				if (git == grid.end())
					continue;
				for (uint32_t h : git->second)
				{
					const Entry& e = entries[h];
					if (!e.alive || e.interior != interior)
						continue;
					const float dx = e.x - playerPos.x;
					const float dy = e.y - playerPos.y;
					const float dz = std::fabs(e.z - playerPos.z);
					if (dx * dx + dy * dy <= confirmRSq && dz < 50.0f)
					{
						++cachedInConfirm;
						if (e.liveRefCount > 0)
							++matchedInConfirm;
						else
							scratchConfirmHandles.push_back(h);
					}
				}
			}
		}

		const auto action = reconciler.evaluateDwell(spawned, nowMs, speedMps, cachedInConfirm, matchedInConfirm);
		if (action == VwReconciler::ReconcileAction::SuspendOtherVw)
		{
			log("map_cache: entered non-main VW (cached=%u matched=0 in %.0fm), suspending far/cached map",
				cachedInConfirm, confirmR);
			far_objects::setVwSuspended(true);
			minimap_overlay::markObjectsDirty();
		}
		else if (action == VwReconciler::ReconcileAction::ReconcileMissing)
		{
			for (uint32_t h : scratchConfirmHandles)
			{
				if (h >= entries.size() || !entries[h].alive || entries[h].liveRefCount > 0)
					continue;
				Entry& e = entries[h];
				if (e.lastMissCheckMs != 0 && nowMs >= e.lastMissCheckMs
					&& (nowMs - e.lastMissCheckMs) < VwReconciler::kEntryMissCooldownMs)
					continue;
				e.lastMissCheckMs = nowMs;
				if (e.missCount < 255)
					++e.missCount;
				++dirtyMutations;
				if (VwReconciler::shouldEvictOnMiss(e.missCount, e.confirmCount))
					evictHandleInternal(h, true, true);
			}
		}
	}

	if (dirtyMutations >= kPeriodicFlushMinDirty
		&& (lastFlushMs == 0 || (nowMs >= lastFlushMs && nowMs - lastFlushMs >= kPeriodicFlushIntervalMs)))
	{
		flushDirtyAsync(false);
	}
}

void forEachInactiveOverlayCandidate(uint8_t interior,
	void (*fn)(const world::OverlayCandidate&, void*), void* ctx)
{
	if (!fn || !serverActive || !cacheEnabled.load(std::memory_order_acquire))
		return;
	if (reconciler.state() == VwState::SuspendedOtherVw)
		return;

	for (const Entry& e : entries)
	{
		if (!e.alive || e.interior != interior || e.liveRefCount > 0)
			continue;
		if ((e.flags & kObjFlagMinimapInvis) != 0)
			continue;

		world::OverlayCandidate c {};
		c.model = e.modelId;
		c.colModel = e.modelId >= 0 ? custom_models::colModel(static_cast<uint32_t>(e.modelId)) : nullptr;
		c.posX = e.x;
		c.posY = e.y;
		c.posZ = e.z;
		eulerToBasis3D(e.rx, e.ry, e.rz,
			c.rightX, c.rightY, c.rightZ,
			c.fwdX, c.fwdY, c.fwdZ,
			c.upX, c.upY, c.upZ);
		c.materialOverride = e.materialOverride;
		c.stableHash = e.stableHash;
		c.isLiveStreamed = false;
		fn(c, ctx);
	}
}

void forEachFarCandidate(uint8_t interior, float centerX, float centerY, float maxDistMeters,
	void (*fn)(const FarCandidate&, void*), void* ctx)
{
	if (!fn || !serverActive || !cacheEnabled.load(std::memory_order_acquire))
		return;
	if (reconciler.state() == VwState::SuspendedOtherVw)
		return;
	if (!std::isfinite(maxDistMeters) || maxDistMeters <= 0.0f)
		return;

	const float maxDistSq = maxDistMeters * maxDistMeters;
	const int32_t minCx = cellCoord(centerX - maxDistMeters);
	const int32_t maxCx = cellCoord(centerX + maxDistMeters);
	const int32_t minCy = cellCoord(centerY - maxDistMeters);
	const int32_t maxCy = cellCoord(centerY + maxDistMeters);

	for (int32_t cx = minCx; cx <= maxCx; ++cx)
	{
		for (int32_t cy = minCy; cy <= maxCy; ++cy)
		{
			const auto git = grid.find(makeCellKey(cx, cy));
			if (git == grid.end())
				continue;
			for (uint32_t h : git->second)
			{
				const Entry& e = entries[h];
				if (!e.alive || e.interior != interior || e.liveRefCount > 0)
					continue;
				if ((e.flags & kObjFlagMinimapInvis) != 0)
					continue;
				const float dx = e.x - centerX;
				const float dy = e.y - centerY;
				if (dx * dx + dy * dy > maxDistSq)
					continue;

				FarCandidate fc {};
				fc.handle = h;
				fc.modelId = e.modelId;
				fc.x = e.x;
				fc.y = e.y;
				fc.z = e.z;
				fc.rx = e.rx;
				fc.ry = e.ry;
				fc.rz = e.rz;
				fc.drawDist = e.drawDist;
				fc.matSigHash = e.matSigHash;
				fc.hasTextMat = (e.flags & kObjFlagHasTextMat) != 0;
				fc.minimapInvisible = (e.flags & kObjFlagMinimapInvis) != 0;
				fn(fc, ctx);
			}
		}
	}
}

bool copyMaterialOverrides(uint32_t handle, std::vector<std::pair<uint8_t, materials::Slot>>& out)
{
	out.clear();
	if (!serverActive || handle == kInvalidHandle || handle >= entries.size() || !entries[handle].alive)
		return false;
	const Entry& e = entries[handle];
	out.reserve(e.mats.size());
	for (const PersistedMatOverride& pm : e.mats)
	{
		materials::Slot slot {};
		slot.type = materials::Slot::Type::Texture;
		slot.model = pm.donorModel;
		slot.txd = pm.txd;
		slot.tex = pm.tex;
		slot.abgr = pm.abgr;
		out.emplace_back(pm.slotIndex, std::move(slot));
	}
	return true;
}

bool enabled()
{
	return cacheEnabled.load(std::memory_order_acquire);
}

void setEnabled(bool on)
{
	const bool prev = cacheEnabled.exchange(on, std::memory_order_acq_rel);
	if (prev != on)
	{
		if (!on)
			far_objects::reset();
		else
			far_objects::markCacheDirty();
		minimap_overlay::markObjectsDirty();
	}
}

int ttlDays()
{
	return cacheTtlDays.load(std::memory_order_acquire);
}

void setTtlDays(int days)
{
	cacheTtlDays.store(std::clamp(days, kMinTtlDays, kMaxTtlDays), std::memory_order_release);
}

VwState vwState()
{
	return reconciler.state();
}

void clearActiveServerCache()
{
	clearRamOnly();
	if (!activeFilePath.empty())
	{
		std::error_code ec;
		std::filesystem::remove(activeFilePath, ec);
	}
	writer.lastWrittenBytes.store(0, std::memory_order_relaxed);
	far_objects::reset();
	minimap_overlay::clearServerTileCache();
	minimap_overlay::markObjectsDirty();
}

Status status()
{
	Status st {};
	st.enabled = cacheEnabled.load(std::memory_order_acquire);
	st.loadedFromDisk = loadedFromDisk;
	st.vwState = reconciler.state();
	st.totalCached = aliveCount;
	st.activeLiveMatched = liveMatchedCount;
	st.evictedThisSession = evictedThisSession;
	st.observedStreamRadius = radiusEstimator.observedRadius();
	st.diskBytes = writer.lastWrittenBytes.load(std::memory_order_relaxed);
	return st;
}
}
