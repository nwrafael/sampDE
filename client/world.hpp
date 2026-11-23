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
// Nearest object (by origin distance from `from`, under maxDist) whose collision sphere the segment crosses.
ObjectHit pickObject(const net::Vec3& from, const net::Vec3& to, float maxDist);
}
