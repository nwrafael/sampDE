#pragma once

#include "game.hpp"

#include <client.hpp>

// Server-driven world state: objects, pickups, map icons, checkpoints, time, weather, money, weapons.
namespace sampde::world
{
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
