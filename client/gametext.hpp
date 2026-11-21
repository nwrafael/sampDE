#pragma once

#include <client.hpp>

#include <cstdint>
#include <string_view>

namespace sampde::gametext
{
// Game thread.
void registerHandlers(net::Client& client);
void show(uint32_t style, uint32_t time, std::string_view text);
void clear(uint32_t style);
void reset();

// Render thread, inside the UI frame.
void loadFonts(float screenHeight);
void draw();
}
