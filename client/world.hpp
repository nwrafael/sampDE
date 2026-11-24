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
void tick(bool spawned); // game thread, every frame
int32_t objectHandle(uint16_t id); // -1 when not created

struct ObjectHit
{
	uint16_t id = 0xFFFF;
	int32_t model = 0;
	game::Matrix matrix {};
};
// EditObject: the object's pos/rot as last placed and its collision sphere radius; setting places it client-side.
bool objectTransform(uint16_t id, net::Vec3& pos, net::Vec3& rot, float& radius);
void setObjectTransform(uint16_t id, const net::Vec3& pos, const net::Vec3& rot);
// Nearest object (by origin distance from `from`, under maxDist) whose collision sphere the segment crosses.
ObjectHit pickObject(const net::Vec3& from, const net::Vec3& to, float maxDist);
}
