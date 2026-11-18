#pragma once

#include "game.hpp"

#include <client.hpp>

// Server vehicles: SA-MP vehicle id <-> game handle, vehicle RPCs, rotation conversions.
namespace sampde::vehicles
{
void registerHandlers(net::Client& client);
void init(const net::InitGame& init);
void reset();
void tick(uint16_t localVehicle, bool isDriver);
int32_t handleOf(uint16_t id); // -1 when not streamed in
uint16_t idOf(int32_t handle); // 0xFFFF when not a server vehicle
int32_t nearest(const net::Vec3& pos, float range); // handle, -1 if none in range
void putIn(int32_t ped, int32_t car, uint8_t seat); // SA-MP seat: 0 driver
uint8_t seatOf(int32_t car, int32_t ped); // 0 driver, 1+ passenger, 0xFF when not in car
bool sirenOn(int32_t car);
net::Quat quatOf(const game::Matrix& m);
void setRotation(game::Matrix& m, const net::Quat& q);
}
