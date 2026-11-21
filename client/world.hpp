#pragma once

#include <client.hpp>

// Server-driven world state: objects, pickups, map icons, checkpoints, time, weather, money, weapons.
namespace sampde::world
{
void registerHandlers(net::Client& client);
void init(const net::InitGame& init);
void reset();
void tick(bool spawned); // game thread, every frame
}
