#pragma once

#include <client.hpp>

namespace sampde::textdraw
{
// Game thread.
void registerHandlers(net::Client& client);
void reset();
void draw();
}
