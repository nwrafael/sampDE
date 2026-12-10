#pragma once

#include <client.hpp>

#include <cstdint>
#include <string_view>

namespace sampde::deathwindow
{
using PlayerLookup = bool (*)(uint16_t id, std::string_view& name, uint32_t& color);

// Game thread.
void registerHandlers(net::Client& client, PlayerLookup lookup);
void add(std::string_view killer, uint32_t killerColor, std::string_view killee, uint32_t killeeColor, uint8_t reason);
void reset();

// Render / window thread, UI mutex held.
void draw();
bool enabled();
void setEnabled(bool on);
bool toggleEnabled();
}
