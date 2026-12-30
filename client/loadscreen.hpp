#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Loading screen drawn under the render cover until the connecting screen: SA-MP 0.3.7's (Classic, -t classic) or sampDE's (Modern).
namespace sampde::loadscreen
{
struct Art
{
	std::vector<uint8_t> rgba;
	int width = 0;
	int height = 0;
};

void init(float screenHeight = 0.0f); // per ImGui context, after its backend (render thread: after the chat font)
void ensureConfig(); // safe from any thread: parses theme (-t classic) and server address once
bool isClassic();
std::string serverAddress();
Art decodeArt(int targetW, int targetH); // decodes & scales embedded classic splash or modern logo to RGBA
const unsigned char* fontData(size_t& bytes); // embedded Barlow Medium TTF
// Any thread: a boot milestone at `reached` percent; the bar creeps toward `next`, which the following one
// usually arrives `seconds` later.
void progress(float reached, float next, float seconds);
float percent(); // any thread: current smoothed progress in [0, 100]
void draw(bool covered); // inside the ImGui frame
void forget(); // before the current ImGui context is destroyed
}
