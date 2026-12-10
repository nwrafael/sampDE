#pragma once

#include <cstdint>

namespace sampde::netstats
{
struct Snapshot
{
	bool connected = false;
	bool inVehicle = false;
	uint32_t sendRate = 40;
	uint32_t vehicles = 0;
	uint32_t vehicleModels = 0;
	uint32_t players = 0;
	uint32_t objects = 0;
	uint32_t packetsSent = 0;
	uint32_t packetsReceived = 0;
	uint32_t messagesSent = 0;
	uint32_t messagesReceived = 0;
	uint32_t messageResends = 0;
	uint32_t messagesOnResendQueue = 0;
	uint64_t bytesSent = 0;
	uint64_t bytesReceived = 0;
	double bitsPerSecond = 0.0;
};

// Game thread: publishes live RakNet & pool stats (zero allocations).
void update(const Snapshot& snapshot);
void reset();

// Render / window thread (UI mutex held or atomic).
bool connected();
void draw();
}
