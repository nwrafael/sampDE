#pragma once

#include <client.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sampde::gametext
{
struct Span
{
	std::wstring text;
	uint32_t rgb; // 0x00BBGGRR
};

using Line = std::vector<Span>;

std::vector<Line> parse(std::string_view text, uint32_t defaultRgb);
const wchar_t* trimRightSpaces(std::wstring_view sv, std::wstring& scratch);
void drawLine(const Line& line, float anchorX, float y, float scaleX, float scaleY, uint8_t font, uint8_t orient, uint32_t alphaMask,
	uint32_t dropColor, uint8_t outline, float noWrap, std::wstring& scratch, uint8_t shadow = 0, bool proportional = true,
	bool forceRgb = false, uint32_t overrideRgb = 0);

// Game thread.
void registerHandlers(net::Client& client);
void show(uint32_t style, uint32_t time, std::string_view text);
void clear(uint32_t style);
void reset();
void draw();
}
