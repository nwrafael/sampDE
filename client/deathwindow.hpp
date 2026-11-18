#pragma once

#include <client.hpp>

#include <cstdint>
#include <string_view>

namespace sampde::deathwindow
{
using PlayerLookup = bool (*)(uint16_t id, std::string_view& name, uint32_t& color);

// Game thread.
void registerHandlers(net::Client& client, PlayerLookup lookup);
void reset();

// Render thread, inside the UI frame.
void draw();
}
