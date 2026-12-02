#pragma once

#include "world.hpp"

#include <client.hpp>
#include <imgui.h>

#include <string>

// Name tags, chat bubbles and 3D text labels.
namespace sampde::labels
{
// Game thread.
void registerHandlers(net::Client& client, int32_t (*pedOfPlayer)(uint16_t));
void init(const net::InitGame& init);
void reset();
void setPlayer(uint16_t id, bool streamed, const net::Vec3& pos = {}, const std::string& name = {}, uint32_t color = 0, float health = 0,
	float armour = 0, bool paused = false);
void tick(); // camera and attached label positions, every frame
bool toggleVehicleDebug();
bool toggleNameTagStatus();
void setNameTagStatus(bool enabled);
bool nameTagStatusEnabled();
// Object under the SelectObject cursor (id 0xFFFF: none).
void setHighlight(const world::ObjectHit& hit);
// Segment from the camera through a window pixel, `length` metres long.
void cursorRay(float x, float y, float length, net::Vec3& from, net::Vec3& to);

// Render thread, inside the UI frame.
void draw();
// World point to window pixels with the last camera snapshot; false when behind the camera or far off screen.
bool project(const net::Vec3& p, ImVec2& out);
}
