#pragma once

#include <client.hpp>

#include <cstdint>

namespace sampde::gametext
{
// Game thread.
void registerHandlers(net::Client& client);
void clear(uint32_t style);
void reset();

// Render thread, inside the UI frame.
void loadFonts(float screenHeight);
void draw();
}
