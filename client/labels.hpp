#pragma once

#include <client.hpp>

#include <string>

// Name tags, chat bubbles and 3D text labels.
namespace sampde::labels
{
// Game thread.
void registerHandlers(net::Client& client, int32_t (*pedOfPlayer)(uint16_t));
void init(const net::InitGame& init);
void reset();
void setPlayer(uint16_t id, bool streamed, const net::Vec3& pos = {}, const std::string& name = {}, uint32_t color = 0, float health = 0,
	float armour = 0);
void tick(); // camera and attached label positions, every frame
bool toggleVehicleDebug();

// Render thread, inside the UI frame.
void draw();
}
