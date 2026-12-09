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
bool objectLightingEnabled();
void setObjectLightingEnabled(bool enabled);
bool clickableTextDrawDebugEnabled();
void setClickableTextDrawDebugEnabled(bool enabled);
void setServerNetStats(const net::Client::NetStats& stats);
void clearServerNetStats();
}
