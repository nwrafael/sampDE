#pragma once

#include <client.hpp>

#include <string>

namespace sampde::commands
{
// True when handled locally (must not be forwarded to the server).
bool handle(const std::string& text, net::Client& client);
bool audioMessagesEnabled();
void setAudioMessagesEnabled(bool enabled);
bool headMoveEnabled();
void setHeadMoveEnabled(bool enabled);
}
