#pragma once

#include <client.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// Pure UE4 HISM visual proxy renderer for distant cached static map objects.
namespace sampde::far_objects
{
inline constexpr int kMinFarDistMeters = 300;
inline constexpr int kMaxFarDistMeters = 2000;
inline constexpr int kDefaultFarDistMeters = 900;
inline constexpr size_t kMaxActiveFarInstances = 2048;
inline constexpr size_t kMaxHismBuckets = 512;
inline constexpr size_t kMaxInstanceOpsPerFrame = 32;
inline constexpr size_t kMaxInFlightModelRequests = 4;
inline constexpr size_t kMaxModelAssetResolvesPerFrame = 1;
inline constexpr size_t kMaxMaterialResolvesPerFrame = 8;
inline constexpr uint64_t kHandoffTimeoutMs = 1500;
inline constexpr uint64_t kLiveHandoffTimeoutMs = 1200;
inline constexpr uint64_t kExpectedMaterialGraceMs = 120;
inline constexpr uint8_t kHandoffSettleTicks = 2;
inline constexpr uint64_t kBucketMaterialTimeoutMs = 2000;

struct LiveHandoffInput
{
	bool hasValidMesh = false;
	uint16_t materialMask = 0;
	uint16_t appliedMask = 0;
	bool materialsExhausted = false;
	bool expectCachedMaterials = false;
	uint8_t readyFrames = 0;
	uint64_t elapsedMs = 0;
};

struct LiveHandoffDecision
{
	bool complete = false;
	bool timedOut = false;
	bool clearStaleCachedMaterials = false;
	uint8_t nextReadyFrames = 0;
};

// Pure-logic gate deciding when a live CObject is visually ready to atomically
// replace its far_objects ISM proxy (or unhide after custom material application).
inline LiveHandoffDecision evaluateLiveHandoff(const LiveHandoffInput& in) noexcept
{
	LiveHandoffDecision out {};
	if (in.elapsedMs >= kLiveHandoffTimeoutMs)
	{
		out.complete = true;
		out.timedOut = true;
		out.clearStaleCachedMaterials = (in.materialMask == 0 && in.expectCachedMaterials);
		out.nextReadyFrames = in.readyFrames;
		return out;
	}
	if (!in.hasValidMesh)
		return out;
	if (in.materialMask != 0)
	{
		if ((in.appliedMask & in.materialMask) != in.materialMask && !in.materialsExhausted)
			return out;
	}
	else if (in.expectCachedMaterials && in.elapsedMs < kExpectedMaterialGraceMs)
	{
		return out;
	}
	const uint8_t nextFrames = (in.readyFrames < 255) ? static_cast<uint8_t>(in.readyFrames + 1) : 255;
	out.nextReadyFrames = nextFrames;
	if (nextFrames >= kHandoffSettleTicks)
	{
		out.complete = true;
		out.clearStaleCachedMaterials = (in.materialMask == 0 && in.expectCachedMaterials);
	}
	return out;
}

inline bool shouldUnhideBucketForMaterials(
	bool hiddenForMaterials, bool materialsApplied, uint64_t ageMs) noexcept
{
	return hiddenForMaterials && (materialsApplied || ageMs >= kBucketMaterialTimeoutMs);
}

// Reconcile retention rule for active far_objects ISM instances:
// Once RPC_CreateObject arrives at ~300 m, map_cache increments liveRefCount so
// forEachFarCandidate() omits the entry from desiredSet, even though GTA SA DE may
// not spawn the live UE4 AActor until the player is much closer (or materials are
// still applying). Keep the active ISM proxy alive while pendingLiveHandoff is true
// until suppressForLive() explicitly marks it suppressed upon atomic handoff.
inline bool shouldKeepActiveDuringReconcile(
	bool inDesiredSet, bool suppressed, bool pendingLiveHandoff) noexcept
{
	if (suppressed)
		return false;
	return inDesiredSet || pendingLiveHandoff;
}

struct alignas(16) UeTransform
{
	float rot[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	float trans[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	float scale[4] = { 1.0f, 1.0f, 1.0f, 0.0f };
};
static_assert(sizeof(UeTransform) == 48);

// Converts GTA SA world position (meters) + Euler degrees (R_gta = Rz * Ry * Rx)
// into a UE4 world FTransform (centimeters, Y-flipped, R_ue = S * R_gta * S, S = diag(1, -1, 1)).
inline UeTransform gtaToUeTransform(
	float gtaX, float gtaY, float gtaZ, float rxDeg, float ryDeg, float rzDeg) noexcept
{
	UeTransform xf {};
	xf.trans[0] = gtaX * 100.0f;
	xf.trans[1] = -gtaY * 100.0f;
	xf.trans[2] = gtaZ * 100.0f;
	xf.trans[3] = 0.0f;
	xf.scale[0] = 1.0f;
	xf.scale[1] = 1.0f;
	xf.scale[2] = 1.0f;
	xf.scale[3] = 0.0f;

	constexpr float DegToRad = std::numbers::pi_v<float> / 180.0f;
	const float rx = (std::isfinite(rxDeg) ? rxDeg : 0.0f) * DegToRad;
	const float ry = (std::isfinite(ryDeg) ? ryDeg : 0.0f) * DegToRad;
	const float rz = (std::isfinite(rzDeg) ? rzDeg : 0.0f) * DegToRad;
	const float cx = std::cos(rx), sx = std::sin(rx);
	const float cy = std::cos(ry), sy = std::sin(ry);
	const float cz = std::cos(rz), sz = std::sin(rz);

	// R_gta = Rz * Ry * Rx
	const float rX = cz * cy;
	const float rY = sz * cy;
	const float rZ = -sy;
	const float fX = cz * sy * sx - sz * cx;
	const float fY = sz * sy * sx + cz * cx;
	const float fZ = cy * sx;
	const float uX = cz * sy * cx + sz * sx;
	const float uY = sz * sy * cx - cz * sx;
	const float uZ = cy * cx;

	// R_ue = S * R_gta * S with S = diag(1, -1, 1)
	const float m00 = rX, m01 = -fX, m02 = uX;
	const float m10 = -rY, m11 = fY, m12 = -uY;
	const float m20 = rZ, m21 = -fZ, m22 = uZ;

	// Shepperd's matrix-to-quaternion conversion.
	float qx = 0.0f, qy = 0.0f, qz = 0.0f, qw = 1.0f;
	const float trace = m00 + m11 + m22;
	if (trace > 0.0f)
	{
		const float s = std::sqrt(trace + 1.0f) * 2.0f;
		qw = 0.25f * s;
		qx = (m21 - m12) / s;
		qy = (m02 - m20) / s;
		qz = (m10 - m01) / s;
	}
	else if (m00 > m11 && m00 > m22)
	{
		const float s = std::sqrt(std::max(1e-12f, 1.0f + m00 - m11 - m22)) * 2.0f;
		qw = (m21 - m12) / s;
		qx = 0.25f * s;
		qy = (m01 + m10) / s;
		qz = (m02 + m20) / s;
	}
	else if (m11 > m22)
	{
		const float s = std::sqrt(std::max(1e-12f, 1.0f + m11 - m00 - m22)) * 2.0f;
		qw = (m02 - m20) / s;
		qx = (m01 + m10) / s;
		qy = 0.25f * s;
		qz = (m12 + m21) / s;
	}
	else
	{
		const float s = std::sqrt(std::max(1e-12f, 1.0f + m22 - m00 - m11)) * 2.0f;
		qw = (m10 - m01) / s;
		qx = (m02 + m20) / s;
		qy = (m12 + m21) / s;
		qz = 0.25f * s;
	}

	const float len = std::sqrt(qx * qx + qy * qy + qz * qz + qw * qw);
	if (len > 1e-6f)
	{
		const float inv = 1.0f / len;
		xf.rot[0] = qx * inv;
		xf.rot[1] = qy * inv;
		xf.rot[2] = qz * inv;
		xf.rot[3] = qw * inv;
	}
	return xf;
}

inline bool passesDistanceSignificanceFilter(
	float distMeters, float boundRadiusMeters, float maxFarDistMeters) noexcept
{
	if (!std::isfinite(distMeters) || !std::isfinite(boundRadiusMeters) || distMeters < 0.0f)
		return false;
	if (distMeters > maxFarDistMeters)
		return false;
	if (distMeters <= 300.0f)
		return true;
	if (distMeters <= 600.0f)
		return boundRadiusMeters >= 1.5f;
	return boundRadiusMeters >= 4.0f;
}

inline float farObjectPriority(float distMeters, float boundRadiusMeters) noexcept
{
	if (!std::isfinite(distMeters) || !std::isfinite(boundRadiusMeters) || boundRadiusMeters <= 0.0f)
		return 0.0f;
	return boundRadiusMeters / std::max(distMeters, 50.0f);
}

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

// Compacts candidates in place to at most maxInstances spanning at most maxBuckets distinct
// BucketKeys, ordered by descending priority (deterministic handle tie-break). Keeps the
// active desired set within the bucket cap so active ISM buckets never evict and thrash.
template <typename CandidateT>
inline void selectCandidatesWithinBudgets(
	std::vector<CandidateT>& candidates,
	std::unordered_set<BucketKey, BucketKeyHash>& scratchBuckets,
	size_t maxInstances,
	size_t maxBuckets)
{
	scratchBuckets.clear();
	if (candidates.empty() || maxInstances == 0 || maxBuckets == 0)
	{
		candidates.clear();
		return;
	}
	std::sort(candidates.begin(), candidates.end(),
		[](const CandidateT& a, const CandidateT& b) {
			if (a.priority != b.priority)
				return a.priority > b.priority;
			return a.handle < b.handle;
		});
	size_t writeIdx = 0;
	for (size_t i = 0; i < candidates.size() && writeIdx < maxInstances; ++i)
	{
		const BucketKey& key = candidates[i].bucketKey;
		if (!scratchBuckets.contains(key))
		{
			if (scratchBuckets.size() >= maxBuckets)
				continue;
			scratchBuckets.insert(key);
		}
		if (writeIdx != i)
			candidates[writeIdx] = std::move(candidates[i]);
		++writeIdx;
	}
	candidates.resize(writeIdx);
}

// Removal semantics of UE4's PerInstanceSMData inside RemoveInstance(InstanceIndex):
// - UInstancedStaticMeshComponent (ISM): TArray::RemoveAt (order-preserving memmove shift)
// - UHierarchicalInstancedStaticMeshComponent (HISM): TArray::RemoveAtSwap (swap-with-last)
enum class RemovalPolicy : uint8_t
{
	OrderPreservingShift = 0,
	SwapPop = 1,
};

// Pure-logic tracker mirroring UE4 ISM/HISM RemoveInstance index mutations.
class HismSwapPopTracker
{
public:
	struct ActiveSlot
	{
		uint32_t bucketId = 0;
		int32_t instanceIndex = -1;
	};

	struct RemoveResult
	{
		bool removed = false;
		uint32_t bucketId = 0;
		int32_t removedIndex = -1;
		bool swapped = false;
		uint32_t movedHandle = 0xFFFFFFFFu;
		uint32_t shiftedCount = 0;
	};

	explicit HismSwapPopTracker(RemovalPolicy policy = RemovalPolicy::OrderPreservingShift) noexcept
		: policy_(policy)
	{
	}

	void setRemovalPolicy(RemovalPolicy policy) noexcept { policy_ = policy; }
	RemovalPolicy removalPolicy() const noexcept { return policy_; }

	bool add(uint32_t cacheHandle, uint32_t bucketId, int32_t& outIndex)
	{
		if (active_.contains(cacheHandle))
			return false;
		auto& vec = buckets_[bucketId];
		outIndex = static_cast<int32_t>(vec.size());
		vec.push_back(cacheHandle);
		active_.emplace(cacheHandle, ActiveSlot { bucketId, outIndex });
		return true;
	}

	RemoveResult remove(uint32_t cacheHandle)
	{
		RemoveResult res {};
		const auto it = active_.find(cacheHandle);
		if (it == active_.end())
			return res;
		const uint32_t bucketId = it->second.bucketId;
		const int32_t idx = it->second.instanceIndex;
		auto bit = buckets_.find(bucketId);
		if (bit == buckets_.end() || idx < 0 || static_cast<size_t>(idx) >= bit->second.size())
		{
			active_.erase(it);
			return res;
		}
		auto& vec = bit->second;
		const size_t removePos = static_cast<size_t>(idx);
		const size_t lastIdx = vec.size() - 1;
		res.removed = true;
		res.bucketId = bucketId;
		res.removedIndex = idx;
		if (policy_ == RemovalPolicy::SwapPop)
		{
			if (removePos != lastIdx)
			{
				const uint32_t movedHandle = vec[lastIdx];
				vec[removePos] = movedHandle;
				if (const auto mit = active_.find(movedHandle); mit != active_.end())
					mit->second.instanceIndex = idx;
				res.swapped = true;
				res.movedHandle = movedHandle;
			}
			vec.pop_back();
		}
		else
		{
			vec.erase(vec.begin() + static_cast<ptrdiff_t>(removePos));
			res.shiftedCount = static_cast<uint32_t>(vec.size() - removePos);
			for (size_t i = removePos; i < vec.size(); ++i)
			{
				if (const auto mit = active_.find(vec[i]); mit != active_.end())
					mit->second.instanceIndex = static_cast<int32_t>(i);
			}
		}
		active_.erase(it);
		return res;
	}

	void clearBucket(uint32_t bucketId)
	{
		const auto bit = buckets_.find(bucketId);
		if (bit == buckets_.end())
			return;
		for (uint32_t h : bit->second)
			active_.erase(h);
		bit->second.clear();
	}

	void clearAll()
	{
		active_.clear();
		buckets_.clear();
	}

	const ActiveSlot* find(uint32_t cacheHandle) const noexcept
	{
		const auto it = active_.find(cacheHandle);
		return it != active_.end() ? &it->second : nullptr;
	}

	size_t activeCount() const noexcept { return active_.size(); }

	const std::unordered_map<uint32_t, ActiveSlot>& activeMap() const noexcept { return active_; }

	size_t bucketSize(uint32_t bucketId) const noexcept
	{
		const auto bit = buckets_.find(bucketId);
		return bit != buckets_.end() ? bit->second.size() : 0;
	}

	// Consistency audit helper for tests.
	bool verifyInvariants() const noexcept
	{
		size_t totalInBuckets = 0;
		for (const auto& [bucketId, vec] : buckets_)
		{
			totalInBuckets += vec.size();
			for (size_t i = 0; i < vec.size(); ++i)
			{
				const auto it = active_.find(vec[i]);
				if (it == active_.end())
					return false;
				if (it->second.bucketId != bucketId || it->second.instanceIndex != static_cast<int32_t>(i))
					return false;
			}
		}
		return totalInBuckets == active_.size();
	}

private:
	RemovalPolicy policy_ = RemovalPolicy::OrderPreservingShift;
	std::unordered_map<uint32_t, ActiveSlot> active_;
	std::unordered_map<uint32_t, std::vector<uint32_t>> buckets_;
};

struct Status
{
	bool enabled = true;
	bool ready = false;
	bool vwSuspended = false;
	int farDistMeters = kDefaultFarDistMeters;
	uint32_t activeInstances = 0;
	uint32_t bucketCount = 0;
	uint32_t pendingModelLoads = 0;
	uint32_t cachedMeshes = 0;
};

// Runtime API (game thread, implemented in client/far_objects.cpp).
void init();
void reset();
void tick(bool spawned, const net::Vec3& playerPos, uint8_t interior, uint64_t nowMs);
void registerModelMesh(int32_t modelId, uint8_t* staticMesh);
void onLiveObjectBound(uint32_t cacheHandle, bool hasLiveActor, uint64_t nowMs);
bool isHandleActive(uint32_t cacheHandle);
void suppressForLive(uint32_t cacheHandle);
void releaseLiveSuppression(uint32_t cacheHandle);
void onCachedObjectEvicted(uint32_t cacheHandle);
void setVwSuspended(bool suspended);
void markCacheDirty();

bool enabled();
void setEnabled(bool on);
void setFarDistanceMeters(int meters);
Status status();
}
