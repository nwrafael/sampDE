#pragma once

#include "game.hpp"

#include <client.hpp>

#include <algorithm>
#include <cstdint>
#include <unordered_map>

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
void registerHandlers(net::Client& client, int32_t (*pedOfPlayer)(uint16_t));
void clearPlayer(uint16_t playerId);
void init(const net::InitGame& init);
void reset();
void setInterior(uint8_t interior);
void tick(bool spawned); // game thread, every frame
int32_t objectHandle(uint16_t id); // -1 when not created
uint16_t objectIdOf(const uint8_t* ptr); // 0xFFFF when not a server object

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
}
