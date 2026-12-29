#pragma once

#include "game.hpp"

#include <client.hpp>

#include <vector>

// Server vehicles: SA-MP vehicle id <-> game handle, vehicle RPCs, trailer & unoccupied sync.
namespace sampde::vehicles
{
struct DebugEntry
{
	uint16_t id, model;
	int32_t seats;
	float health;
	net::Vec3 pos, spawnPos;
};

using CloserPred = bool (*)(const net::Vec3& pos, float distSq);

void registerHandlers(net::Client& client);
void init(const net::InitGame& init);
void reset();
void pollPendingSpawns();
void tick(uint16_t localVehicle, uint8_t localSeat, const net::Vec3& localPos, CloserPred closerRemote);
int32_t handleOf(uint16_t id); // -1 when not streamed in
uint16_t idOf(int32_t handle); // 0xFFFF when not a server vehicle
uint16_t idOfPtr(const uint8_t* ptr); // 0xFFFF when not a server vehicle
int32_t nearest(const net::Vec3& pos, float range); // handle, -1 if none in range
void putIn(int32_t ped, int32_t car, uint8_t seat); // SA-MP seat: 0 driver
uint8_t seatOf(int32_t car, int32_t ped); // 0 driver, 1+ passenger, 0xFF when not in car
bool sirenOn(int32_t car);
uint16_t trailerOf(int32_t cab); // 0 when no server trailer is attached
void setTrailer(uint16_t cabId, uint16_t trailerId); // 0 detaches
void sendTrailerSync(uint16_t trailerId);
void sendScmEvent(uint16_t vehicleId, int32_t event, int32_t arg1, int32_t arg2);
void noteSynced(uint16_t id);
net::Quat quatOf(const game::Matrix& m);
void setRotation(game::Matrix& m, const net::Quat& q);
std::vector<DebugEntry> debugInfo();
void poolCounts(uint32_t& outVehicles, uint32_t& outModels);
// Vehicle (not `skip`) whose bounding sphere the segment enters before `nearest` metres (then lowered), or 0xFFFF.
uint16_t rayHit(const net::Vec3& from, const net::Vec3& to, uint16_t skip, float& nearest);
}
