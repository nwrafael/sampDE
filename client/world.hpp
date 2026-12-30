#pragma once

#include "game.hpp"

#include <client.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <list>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

// Server-driven world state: objects, pickups, map icons, checkpoints, time, weather, money, weapons.
namespace sampde::world
{
// Pure-logic helpers (shared with unit tests).
struct RemoveBounds2D
{
	bool valid = false;
	float minX = 0.0f, maxX = 0.0f;
	float minY = 0.0f, maxY = 0.0f;

	void expand(float x, float y, float radius)
	{
		const float r = radius > 0.0f ? radius : 0.0f;
		if (!valid)
		{
			minX = x - r;
			maxX = x + r;
			minY = y - r;
			maxY = y + r;
			valid = true;
			return;
		}
		minX = std::min(minX, x - r);
		maxX = std::max(maxX, x + r);
		minY = std::min(minY, y - r);
		maxY = std::max(maxY, y + r);
	}

	bool contains(float x, float y) const noexcept
	{
		return valid && x >= minX && x <= maxX && y >= minY && y <= maxY;
	}

	void reset() noexcept { *this = {}; }
};

class PendingModelRefCounter
{
public:
	void add(int32_t model) { ++counts_[model]; }

	// Decrements refcount and returns true iff this model now has 0 pending references.
	bool release(int32_t model)
	{
		const auto it = counts_.find(model);
		if (it == counts_.end())
			return true;
		if (it->second <= 1)
		{
			counts_.erase(it);
			return true;
		}
		--it->second;
		return false;
	}

	uint32_t count(int32_t model) const
	{
		const auto it = counts_.find(model);
		return it != counts_.end() ? it->second : 0;
	}

	void clear() { counts_.clear(); }

private:
	std::unordered_map<int32_t, uint32_t> counts_;
};

// Classic GTA SA / DE COccluder layout (verified 18-byte stride in SanAndreas.exe COcclusion::AddOne).
#pragma pack(push, 1)
struct COccluder
{
	int16_t midX;
	int16_t midY;
	int16_t midZ;
	int16_t widthY;
	int16_t widthX;
	int16_t height;
	uint8_t rotZ;
	uint8_t rotY;
	uint8_t rotX;
	uint8_t pad;
	uint16_t flagsAndNext;
};
#pragma pack(pop)
static_assert(sizeof(COccluder) == 18);

constexpr float OccluderClearRadius = 500.0f;
constexpr float OccluderCoordScale = 0.25f;

// Matches samp.dll sub_1009D0C0: occluder center is (midX, midY, midZ) * 0.25, strictly < radius (500.0).
inline bool isOccluderInRange(const COccluder& occ, const net::Vec3& center, float radius = OccluderClearRadius) noexcept
{
	const float dx = float(occ.midX) * OccluderCoordScale - center.x;
	const float dy = float(occ.midY) * OccluderCoordScale - center.y;
	const float dz = float(occ.midZ) * OccluderCoordScale - center.z;
	return (dx * dx + dy * dy + dz * dz) < (radius * radius);
}

inline void zeroOccluderGeometry(COccluder& occ) noexcept
{
	occ.midX = 0;
	occ.midY = 0;
	occ.midZ = 0;
	occ.widthY = 0;
	occ.widthX = 0;
	occ.height = 0;
}

// Pure-logic LOS cache staleness helper (shared by labels::tick and unit tests).
constexpr uint64_t LosRefreshIntervalMs = 80;
constexpr size_t MaxLosChecksPerTick = 24;

inline bool shouldRefreshLos(uint64_t now, uint64_t lastCheckedAt, uint64_t intervalMs = LosRefreshIntervalMs) noexcept
{
	return lastCheckedAt == 0 || now < lastCheckedAt || (now - lastCheckedAt) >= intervalMs;
}

// Grace period before suppressing collision on a server object whose UE4 actor is still null.
// UE4 creates *(uint8_t**)(objPtr + 0x20) asynchronously on a tick after CREATE_OBJECT, so
// frame-0 checks must NOT disable collision.
constexpr uint64_t NullActorCollisionGraceMs = 1500;

inline bool shouldSuppressNullActorCollision(
	uint64_t nowMs, uint64_t spawnedAtMs, bool hasActor, bool alreadySuppressed,
	uint64_t graceMs = NullActorCollisionGraceMs) noexcept
{
	if (hasActor || alreadySuppressed || spawnedAtMs == 0 || nowMs < spawnedAtMs)
		return false;
	return (nowMs - spawnedAtMs) >= graceMs;
}

// SA-MP allows entities up to +-20000.0; cap CPhysical::Add at +-25000.0 to prevent
// corrupted/NaN coordinates from overflowing CWorld sector iteration loops.
inline bool isValidPhysicalWorldCoord(float x, float y) noexcept
{
	return std::isfinite(x) && std::isfinite(y) && std::fabs(x) <= 25000.0f && std::fabs(y) <= 25000.0f;
}

// Computes UE4 UPrimitiveComponent::SetCullDistance (in cm) for a server object.
// Maps SA-MP default (<= 0 or non-finite) to 300 m, clamps to [10, 350] m, and scales by
// 100 / 0.4 = 250 cm/m so even Low r.ViewDistanceScale (0.4) never culls prematurely while
// capping at 87500 cm instead of 0.0 (unlimited).
inline float effectiveObjectCullDistanceCm(float drawDistance) noexcept
{
	const float effMeters = (!std::isfinite(drawDistance) || drawDistance <= 0.0f) ? 300.0f : drawDistance;
	return std::clamp(effMeters, 10.0f, 350.0f) * 250.0f;
}

// Bounded LRU cache of pinned server-object model IDs to prevent GTA streaming GC reloads.
class ModelPinLru
{
public:
	struct TouchResult
	{
		bool inserted = false;
		std::optional<int32_t> evicted;
	};

	explicit ModelPinLru(size_t capacity = 64) noexcept : capacity_(capacity) {}

	TouchResult touch(int32_t model)
	{
		TouchResult res;
		if (capacity_ == 0)
			return res;
		const auto it = map_.find(model);
		if (it != map_.end())
		{
			list_.splice(list_.begin(), list_, it->second);
			return res;
		}
		list_.push_front(model);
		map_.emplace(model, list_.begin());
		res.inserted = true;
		if (list_.size() > capacity_)
		{
			const int32_t tail = list_.back();
			list_.pop_back();
			map_.erase(tail);
			res.evicted = tail;
		}
		return res;
	}

	bool contains(int32_t model) const noexcept { return map_.find(model) != map_.end(); }
	size_t size() const noexcept { return list_.size(); }
	size_t capacity() const noexcept { return capacity_; }
	bool empty() const noexcept { return list_.empty(); }

	template <typename Fn>
	void clear(Fn&& onRelease)
	{
		for (int32_t model : list_)
			onRelease(model);
		list_.clear();
		map_.clear();
	}

	void clear() noexcept
	{
		list_.clear();
		map_.clear();
	}

private:
	size_t capacity_;
	std::list<int32_t> list_;
	std::unordered_map<int32_t, std::list<int32_t>::iterator> map_;
};

// Tracks weapon pickup slots (DestroyWeaponPickup RPC 151 / PickedUpWeapon RPC 97) independently from regular pickups.
template <typename Entry>
class WeaponPickupSlots
{
public:
	WeaponPickupSlots() noexcept { index_.fill(-1); }

	Entry& emplace(uint8_t slot, Entry entry)
	{
		const int16_t idx = index_[slot];
		if (idx >= 0)
			return dense_[size_t(idx)].second = std::move(entry);
		index_[slot] = static_cast<int16_t>(dense_.size());
		dense_.emplace_back(slot, std::move(entry));
		return dense_.back().second;
	}

	Entry* find(uint8_t slot) noexcept
	{
		const int16_t idx = index_[slot];
		return idx >= 0 ? &dense_[size_t(idx)].second : nullptr;
	}

	const Entry* find(uint8_t slot) const noexcept
	{
		const int16_t idx = index_[slot];
		return idx >= 0 ? &dense_[size_t(idx)].second : nullptr;
	}

	bool erase(uint8_t slot, Entry* removed = nullptr)
	{
		const int16_t idx = index_[slot];
		if (idx < 0)
			return false;
		const size_t pos = static_cast<size_t>(idx);
		if (removed)
			*removed = std::move(dense_[pos].second);
		const size_t last = dense_.size() - 1;
		if (pos != last)
		{
			dense_[pos] = std::move(dense_[last]);
			index_[dense_[pos].first] = idx;
		}
		dense_.pop_back();
		index_[slot] = -1;
		return true;
	}

	bool empty() const noexcept { return dense_.empty(); }
	size_t size() const noexcept { return dense_.size(); }
	void clear() noexcept
	{
		for (const auto& [slot, _] : dense_)
			index_[slot] = -1;
		dense_.clear();
	}

	auto begin() noexcept { return dense_.begin(); }
	auto end() noexcept { return dense_.end(); }
	auto begin() const noexcept { return dense_.begin(); }
	auto end() const noexcept { return dense_.end(); }

private:
	std::array<int16_t, 256> index_;
	std::vector<std::pair<uint8_t, Entry>> dense_;
};

void registerHandlers(net::Client& client, int32_t (*pedOfPlayer)(uint16_t));
void clearPlayer(uint16_t playerId);
void init(const net::InitGame& init);
void reset();
void setInterior(uint8_t interior);
void tick(bool spawned); // game thread, every frame
int32_t objectHandle(uint16_t id); // -1 when not created
uint16_t objectIdOf(const uint8_t* ptr); // 0xFFFF when not a server object
uint32_t objectCount();

struct ObjectHit
{
	uint16_t id = 0xFFFF;
	int32_t model = 0;
	game::Matrix matrix {};
};
// EditObject: the object's pos/rot as last placed and its collision sphere radius; setting places it client-side.
bool objectTransform(uint16_t id, net::Vec3& pos, net::Vec3& rot, float& radius);
void setObjectTransform(uint16_t id, const net::Vec3& pos, const net::Vec3& rot);
// EditAttachedObject: the local player's attachment slot, with its object's world position and the bone's axes.
struct Attachment
{
	uint32_t model = 0, bone = 0, color1 = 0, color2 = 0;
	net::Vec3 offset, rot, scale, at;
	game::Matrix axes {};
	float radius = 1.0f;
	bool placed = false; // its object exists (at/axes/radius valid)
};
bool localAttachment(uint32_t index, Attachment& out);
void setLocalAttachment(uint32_t index, const net::Vec3& offset, const net::Vec3& rot, const net::Vec3& scale);
// Distance from `from` to where the segment enters the sphere (0 when it starts inside), or -1 when it misses.
float segmentHit(const net::Vec3& from, const net::Vec3& to, const net::Vec3& centre, float radius);
// Actor whose body the segment enters before `nearest` metres (then lowered to the hit), or 0xFFFF.
uint16_t actorHit(const net::Vec3& from, const net::Vec3& to, float& nearest);
bool actorOfPed(const uint8_t* ped, uint16_t& id, bool& invulnerable);
// Nearest object (by origin distance from `from`, under maxDist) whose collision sphere the segment crosses.
ObjectHit pickObject(const net::Vec3& from, const net::Vec3& to, float maxDist);

struct OverlayCandidate
{
	int32_t model = 0;
	const uint8_t* colModel = nullptr;
	float posX = 0.0f, posY = 0.0f, posZ = 0.0f;
	float rightX = 1.0f, rightY = 0.0f, rightZ = 0.0f;
	float fwdX = 0.0f, fwdY = 1.0f, fwdZ = 0.0f;
	float upX = 0.0f, upY = 0.0f, upZ = 1.0f;
	uint8_t materialOverride = 0; // minimap::SurfaceClass cast to uint8_t
	uint64_t stableHash = 0;
	bool isLiveStreamed = true;
};
// Iterates static, visible server objects in the current interior for minimap_overlay (game thread only).
void forEachOverlayCandidate(void (*fn)(const OverlayCandidate&, void*), void* ctx);
}
