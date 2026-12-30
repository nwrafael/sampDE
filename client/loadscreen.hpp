#pragma once

#include <algorithm>
#include <cmath>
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

struct LogoRect
{
	float x = 0.0f;
	float y = 0.0f;
	float w = 0.0f;
	float h = 0.0f;
};

// Computes the pixel-snapped Modern logo rectangle in logical DisplaySize coordinates,
// preserving exact visual aspect ratio and horizontal centering on the physical backbuffer
// across any resolution, DPI scale, or anisotropic framebuffer scale.
inline LogoRect computeModernLogoRect(
	float displayW, float displayH, float fbScaleX, float fbScaleY,
	int texW, int texH, float exitProgress = 0.0f) noexcept
{
	if (displayW <= 0.0f || displayH <= 0.0f)
		return {};
	const float fbX = fbScaleX > 0.0f ? fbScaleX : 1.0f;
	const float fbY = fbScaleY > 0.0f ? fbScaleY : 1.0f;
	const float h = std::round(132.0f * displayH / 1080.0f);
	const float top = std::round(displayH * 0.42f - h * 0.5f);
	const float k = 1.0f - 0.04f * std::clamp(exitProgress, 0.0f, 1.0f);
	const float lh = h * k;
	const float aspect = (texW > 0 && texH > 0) ? (float(texW) / float(texH)) : (1600.0f / 473.0f);
	const float w = lh * aspect * (fbY / fbX);
	const float cx = displayW * 0.5f;
	const float physW = std::round(w * fbX);
	const float physH = std::round(lh * fbY);
	const float physX = std::round(cx * fbX - physW * 0.5f);
	const float physY = std::round((top + (h - lh) * 0.5f) * fbY);
	return { physX / fbX, physY / fbY, physW / fbX, physH / fbY };
}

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
