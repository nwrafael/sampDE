#pragma once

#include "chat_scroll.hpp"
#include "encoding.hpp"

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
using encoding::hexNibble;
using encoding::parseHexColor6;
using encoding::stripHexColors;

struct TextSpan
{
	uint16_t offset = 0;
	uint16_t len = 0;
	uint32_t color = 0xFFFFFFFFu;
	float width = 0.0f;
};

struct WrappedLines
{
	std::vector<TextSpan> line1;
	std::vector<TextSpan> line2;
	bool hasLine2() const noexcept { return !line2.empty(); }
};

struct WrapCacheKey
{
	float wrapWidth = -1.0f;
	float fontSize = -1.0f;
	uint64_t fontGeneration = 0;
	bool showTimestamp = false;

	bool operator==(const WrapCacheKey& o) const noexcept
	{
		return wrapWidth == o.wrapWidth
			&& fontSize == o.fontSize
			&& fontGeneration == o.fontGeneration
			&& showTimestamp == o.showTimestamp;
	}
	bool operator!=(const WrapCacheKey& o) const noexcept { return !(*this == o); }
};

inline std::string plainTextFromSpans(std::string_view text, const std::vector<TextSpan>& spans)
{
	std::string out;
	out.reserve(text.size());
	for (const TextSpan& sp : spans)
	{
		const size_t off = std::min<size_t>(sp.offset, text.size());
		const size_t len = std::min<size_t>(sp.len, text.size() - off);
		if (len > 0)
			out.append(text.data() + off, len);
	}
	return out;
}

inline size_t nextUtf8Boundary(std::string_view s, size_t pos) noexcept
{
	if (pos >= s.size())
		return s.size();
	++pos;
	while (pos < s.size() && (static_cast<unsigned char>(s[pos]) & 0xC0u) == 0x80u)
		++pos;
	return pos;
}

// Wraps colored spans into at most 2 visual lines within `maxWidth` (SA-MP chat parity).
// `measureWidth(const char* begin, const char* end)` returns pixel width of UTF-8 slice [begin, end).
template <typename MeasureFn>
WrappedLines wrapSpans(std::string_view text, const std::vector<TextSpan>& spans,
	float firstLineStartX, float maxWidth, MeasureFn&& measureWidth)
{
	WrappedLines out;
	if (spans.empty())
		return out;
	if (maxWidth <= 0.0f)
	{
		out.line1.reserve(spans.size());
		for (const TextSpan& sp : spans)
		{
			const size_t off = std::min<size_t>(sp.offset, text.size());
			const size_t len = std::min<size_t>(sp.len, text.size() - off);
			if (len == 0)
				continue;
			const char* spanBegin = text.data() + off;
			out.line1.push_back(TextSpan { uint16_t(off), uint16_t(len), sp.color, measureWidth(spanBegin, spanBegin + len) });
		}
		return out;
	}
	float x = firstLineStartX;
	bool onSecondLine = false;
	for (const TextSpan& sp : spans)
	{
		const size_t off = std::min<size_t>(sp.offset, text.size());
		const size_t len = std::min<size_t>(sp.len, text.size() - off);
		if (len == 0)
			continue;
		if (onSecondLine)
		{
			size_t skip = (out.line2.empty() && text[off] == ' ') ? 1 : 0;
			if (skip < len)
			{
				const char* segBegin = text.data() + off + skip;
				const size_t segLen = len - skip;
				out.line2.push_back(TextSpan { uint16_t(off + skip), uint16_t(segLen), sp.color, measureWidth(segBegin, segBegin + segLen) });
			}
			continue;
		}
		const char* spanBegin = text.data() + off;
		const float fullW = measureWidth(spanBegin, spanBegin + len);
		if (x + fullW <= maxWidth)
		{
			out.line1.push_back(TextSpan { uint16_t(off), uint16_t(len), sp.color, fullW });
			x += fullW;
			continue;
		}
		const std::string_view sv(spanBegin, len);
		size_t fit = 0;
		size_t cursor = 0;
		while (cursor < len)
		{
			const size_t next = nextUtf8Boundary(sv, cursor);
			if (x + measureWidth(spanBegin, spanBegin + next) <= maxWidth)
			{
				fit = next;
				cursor = next;
			}
			else
			{
				break;
			}
		}
		size_t splitPos = 0;
		size_t nextStart = 0;
		if (fit < len && sv[fit] == ' ')
		{
			splitPos = fit;
			nextStart = fit + 1;
		}
		else
		{
			const size_t lastSpace = fit > 0 ? sv.substr(0, fit).rfind(' ') : std::string_view::npos;
			const bool prevEndedWithSpace = !out.line1.empty()
				&& out.line1.back().len > 0
				&& text[out.line1.back().offset + out.line1.back().len - 1] == ' ';
			if (lastSpace != std::string_view::npos && (lastSpace > 0 || !out.line1.empty()))
			{
				splitPos = lastSpace;
				nextStart = lastSpace + 1;
			}
			else if (prevEndedWithSpace)
			{
				out.line1.back().len -= 1;
				if (out.line1.back().len == 0)
					out.line1.pop_back();
				else
				{
					const char* prevBegin = text.data() + out.line1.back().offset;
					out.line1.back().width = measureWidth(prevBegin, prevBegin + out.line1.back().len);
				}
				splitPos = 0;
				nextStart = (sv[0] == ' ') ? 1 : 0;
			}
			else if (fit > 0)
			{
				splitPos = fit;
				nextStart = fit;
			}
			else if (!out.line1.empty())
			{
				splitPos = 0;
				nextStart = (sv[0] == ' ') ? 1 : 0;
			}
			else
			{
				splitPos = nextUtf8Boundary(sv, 0);
				nextStart = splitPos;
			}
		}
		if (splitPos > 0)
			out.line1.push_back(TextSpan { uint16_t(off), uint16_t(splitPos), sp.color, measureWidth(spanBegin, spanBegin + splitPos) });
		if (nextStart < len)
		{
			const char* seg2Begin = spanBegin + nextStart;
			const size_t seg2Len = len - nextStart;
			out.line2.push_back(TextSpan { uint16_t(off + nextStart), uint16_t(seg2Len), sp.color, measureWidth(seg2Begin, seg2Begin + seg2Len) });
		}
		onSecondLine = true;
	}
	return out;
}

struct WrapCache
{
	WrapCacheKey key {};
	WrappedLines wrapped {};
	float timestampWidth = 0.0f;
	bool valid = false;

	template <typename MeasureFn>
	bool updateIfNeeded(std::string_view text, const std::vector<TextSpan>& spans,
		std::string_view timestamp, const WrapCacheKey& nextKey, MeasureFn&& measureWidth)
	{
		if (valid && key == nextKey)
			return false;
		timestampWidth = (nextKey.showTimestamp && !timestamp.empty())
			? measureWidth(timestamp.data(), timestamp.data() + timestamp.size())
			: 0.0f;
		wrapped = wrapSpans(text, spans, timestampWidth, nextKey.wrapWidth, measureWidth);
		key = nextKey;
		valid = true;
		return true;
	}
};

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
