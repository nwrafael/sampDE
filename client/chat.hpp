#pragma once

#include "chat_scroll.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace sampde::chat
{
inline constexpr int hexNibble(char c) noexcept
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return 10 + (c - 'a');
	if (c >= 'A' && c <= 'F')
		return 10 + (c - 'A');
	return -1;
}

// Strict SA-MP {RRGGBB} color tag parser: requires exact '{' + 6 ASCII hex digits + '}'.
// Rejects leading spaces, '+', '-', '0x', and non-hex tokens like "{player}".
inline constexpr bool parseHexColor6(std::string_view s, size_t at, uint32_t& outRgb) noexcept
{
	if (at + 8 > s.size() || s[at] != '{' || s[at + 7] != '}')
		return false;
	uint32_t rgb = 0;
	for (size_t i = 1; i <= 6; ++i)
	{
		const int n = hexNibble(s[at + i]);
		if (n < 0)
			return false;
		rgb = (rgb << 4) | static_cast<uint32_t>(n);
	}
	outRgb = rgb;
	return true;
}

inline std::string stripHexColors(std::string_view s)
{
	std::string out;
	out.reserve(s.size());
	uint32_t rgb = 0;
	for (size_t i = 0; i < s.size(); ++i)
	{
		if (parseHexColor6(s, i, rgb))
		{
			i += 7;
			continue;
		}
		out.push_back(s[i]);
	}
	return out;
}

// Game thread.
void gameTick();
void add(std::string text, uint32_t rgba = 0xFFFFFFFF);
void shutdown();
std::vector<std::string> takeOutgoing();
std::filesystem::path userDir();
void setPageSize(int size);
void setFontSize(int size);
void setFontStyle(std::string face, int weight);
void setTimestamp(bool enabled);
bool toggleTimestamp();

// Render thread, inside the UI frame.
void loadFont(float screenHeight);
void draw();

#ifdef _WIN32
// Window thread, UI mutex held. True when the message must not reach the game.
bool handleMessage(HWND window, UINT msg, WPARAM wParam, LPARAM lParam);
#endif
bool inputOpen();
// F7 3-state chat display mode (Normal=2 -> Light=1 -> Hidden=0 -> Normal=2).
DisplayMode mode();
DisplayMode cycleMode();
void scrollToBottom();
// UI mutex held. The pause menu is open or opening (or a long load stopped the game): SA-MP's UI hides.
bool paused();
}
