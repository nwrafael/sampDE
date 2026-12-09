#pragma once

#include "game.hpp"

#include <client.hpp>

#include <string>

// Server-controlled audio streams (PlayAudioStreamForPlayer / StopAudioStreamForPlayer).
namespace sampde::audiostream
{
void registerHandlers(net::Client& client);
void play(const std::string& url, const game::Vec& pos, float distance, bool usePos);
void stop();
void tick(const game::Vec& listenerPos, float radioVolume);
void setPaused(bool paused, float radioVolume);
void setProxyDisabled(bool disabled);
bool logUrlsEnabled();
void setLogUrlsEnabled(bool enabled);
void shutdown();
}
