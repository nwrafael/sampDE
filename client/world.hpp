#pragma once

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
}
