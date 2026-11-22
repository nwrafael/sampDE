// SA-MP 0.3.7 textdraws (fonts 0..3): native CFont rendering, ~x~ tokens, alignment, wrapping and boxes.
#include "textdraw.hpp"

#include "game.hpp"
#include "gametext.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sampde::textdraw
{
namespace
{
	using namespace net;

	constexpr size_t MaxGlobal = 2048;
	constexpr size_t MaxPlayer = 256;
	constexpr size_t TotalSlots = MaxGlobal + MaxPlayer;

	constexpr uint8_t FlagBox = 1 << 0;
	constexpr uint8_t FlagRight = 1 << 2;
	constexpr uint8_t FlagCenter = 1 << 3;
	constexpr uint8_t FlagProportional = 1 << 4;

	// CFont::SetOrientation IDs in SanAndreas.exe.
	constexpr uint8_t OrientCenter = 0;
	constexpr uint8_t OrientLeft = 1;
	constexpr uint8_t OrientRight = 2;

	struct Slot
	{
		bool active = false;
		uint8_t flags = 0;
		float letterW = 0.48f, letterH = 1.12f;
		uint32_t letterColor = 0xFFE1E1E1;
		float lineW = 1280.0f, lineH = 1280.0f;
		uint32_t boxColor = 0x80808080;
		uint8_t shadow = 0, outline = 0;
		uint32_t backColor = 0xFF000000;
		uint8_t font = 1, selectable = 0;
		float x = 0, y = 0;
		uint16_t previewModel = 0;
		float rotX = 0, rotY = 0, rotZ = 0, zoom = 1.0f;
		int16_t vehCol1 = -1, vehCol2 = -1;
		std::string text;
		std::vector<gametext::Line> rawLines;
		std::vector<gametext::Line> wrappedLines;
		int cachedW = 0, cachedH = 0;
	};

	std::array<Slot, TotalSlots> slots;

	uint8_t orientOf(uint8_t flags)
	{
		if (flags & FlagCenter)
			return OrientCenter;
		if (flags & FlagRight)
			return OrientRight;
		return OrientLeft;
	}

	float maxWidthPx(const Slot& s, uint8_t orient, float sx)
	{
		if (orient == OrientCenter)
			return s.lineH > 0.0f ? s.lineH * sx : 1e6f;
		if (orient == OrientRight)
			return s.lineW >= 0.0f && s.lineW < s.x ? (s.x - s.lineW) * sx : 1e6f;
		return s.lineW > s.x ? (s.lineW - s.x) * sx : 1e6f;
	}

	void appendSpan(gametext::Line& line, std::wstring_view text, uint32_t rgb)
	{
		if (text.empty())
			return;
		if (!line.empty() && line.back().rgb == rgb)
			line.back().text.append(text);
		else
			line.push_back({ std::wstring(text), rgb });
	}

	float scaleXOf(const Slot& s, float sx)
	{
		// DE's CFont glyphs are ~2x taller than classic GTA SA at scaleY=1, but width is ~1.15x wider than classic at scaleX=1.
		return std::max(0.0f, s.letterW) * 0.85f * sx;
	}

	void rebuildWrapped(Slot& s, int screenW, int screenH)
	{
		s.wrappedLines.clear();
		s.cachedW = screenW;
		s.cachedH = screenH;
		const float sx = float(screenW) / 640.0f;
		const float scaleX = scaleXOf(s, sx);
		const uint8_t orient = orientOf(s.flags);
		const float maxW = maxWidthPx(s, orient, sx);
		if (scaleX <= 0.0f || maxW >= 1e5f)
		{
			s.wrappedLines = s.rawLines;
			return;
		}
		const bool prop = (s.flags & FlagProportional) != 0;
		static std::wstring wordBuf;
		for (const gametext::Line& raw : s.rawLines)
		{
			if (raw.empty())
			{
				s.wrappedLines.emplace_back();
				continue;
			}
			gametext::Line curLine;
			float curW = 0.0f;
			bool didWrap = false;
			std::wstring pendingSpace;
			uint32_t pendingSpaceRgb = 0;
			for (const gametext::Span& sp : raw)
			{
				const std::wstring_view sv = sp.text;
				for (size_t i = 0; i < sv.size();)
				{
					if (sv[i] == L' ')
					{
						const size_t j = sv.find_first_not_of(L' ', i);
						const std::wstring_view spaces = sv.substr(i, j == std::wstring_view::npos ? sv.size() - i : j - i);
						if (curLine.empty() && !didWrap)
						{
							wordBuf.assign(spaces);
							appendSpan(curLine, spaces, sp.rgb);
							curW += game::measureFontText(s.font, scaleX, wordBuf.c_str(), prop);
						}
						else
						{
							pendingSpace.append(spaces);
							pendingSpaceRgb = sp.rgb;
						}
						i = j == std::wstring_view::npos ? sv.size() : j;
						continue;
					}
					const size_t j = sv.find(L' ', i);
					const std::wstring_view word = sv.substr(i, j == std::wstring_view::npos ? sv.size() - i : j - i);
					wordBuf.assign(word);
					const float ww = game::measureFontText(s.font, scaleX, wordBuf.c_str(), prop);
					const float sw = pendingSpace.empty() ? 0.0f : game::measureFontText(s.font, scaleX, pendingSpace.c_str(), prop);
					if (!curLine.empty() && curW + sw + ww > maxW)
					{
						s.wrappedLines.push_back(std::move(curLine));
						curLine.clear();
						curW = 0.0f;
						didWrap = true;
						pendingSpace.clear();
					}
					else if (!pendingSpace.empty())
					{
						appendSpan(curLine, pendingSpace, pendingSpaceRgb);
						curW += sw;
						pendingSpace.clear();
					}
					appendSpan(curLine, word, sp.rgb);
					curW += ww;
					i = j == std::wstring_view::npos ? sv.size() : j;
				}
			}
			if (!curLine.empty() || !didWrap)
				s.wrappedLines.push_back(std::move(curLine));
		}
	}
}

void registerHandlers(Client& client)
{
	client.on(Rpc::ShowTextDraw, [](BitStream& bs) {
		uint16_t id = 0;
		Slot s;
		if (!bs.Read(id) || id >= slots.size() || !bs.Read(s.flags) || !bs.Read(s.letterW) || !bs.Read(s.letterH)
			|| !bs.Read(s.letterColor) || !bs.Read(s.lineW) || !bs.Read(s.lineH) || !bs.Read(s.boxColor) || !bs.Read(s.shadow)
			|| !bs.Read(s.outline) || !bs.Read(s.backColor) || !bs.Read(s.font) || !bs.Read(s.selectable) || !bs.Read(s.x)
			|| !bs.Read(s.y) || !bs.Read(s.previewModel) || !bs.Read(s.rotX) || !bs.Read(s.rotY) || !bs.Read(s.rotZ)
			|| !bs.Read(s.zoom) || !bs.Read(s.vehCol1) || !bs.Read(s.vehCol2) || !readStr<uint16_t>(bs, s.text))
			return;
		s.active = true;
		if (s.font <= 3)
			s.rawLines = gametext::parse(s.text, s.letterColor & 0x00FFFFFF);
		slots[id] = std::move(s);
	});
	client.on(Rpc::HideTextDraw, [](BitStream& bs) {
		uint16_t id = 0;
		if (bs.Read(id) && id < slots.size())
			slots[id] = {};
	});
	client.on(Rpc::TextDrawSetString, [](BitStream& bs) {
		uint16_t id = 0;
		std::string text;
		if (!bs.Read(id) || id >= slots.size() || !readStr<uint16_t>(bs, text))
			return;
		Slot& s = slots[id];
		s.text = std::move(text);
		s.cachedW = s.cachedH = 0;
		if (s.font <= 3)
			s.rawLines = gametext::parse(s.text, s.letterColor & 0x00FFFFFF);
	});
}

void reset()
{
	for (Slot& s : slots)
		s = {};
}

void draw()
{
	int screenW = 0, screenH = 0;
	game::screenSize(screenW, screenH);
	if (screenW <= 0 || screenH <= 0)
		return;
	const float sx = float(screenW) / 640.0f;
	const float sy = float(screenH) / 448.0f;
	static std::wstring scratch;
	for (Slot& s : slots)
	{
		if (!s.active || s.font > 3)
			continue;
		if (s.cachedW != screenW || s.cachedH != screenH)
			rebuildWrapped(s, screenW, screenH);

		const float scaleX = scaleXOf(s, sx);
		const float scaleY = std::max(0.0f, s.letterH) * 0.5f * sy;
		const float lineHeight = scaleY * 18.0f;
		const float anchorX = s.x * sx;
		float y = s.y * sy;
		const uint8_t orient = orientOf(s.flags);
		const bool prop = (s.flags & FlagProportional) != 0;

		if ((s.flags & FlagBox) && (s.boxColor >> 24))
		{
			float left = 0.0f, right = 0.0f;
			const float padX = 4.0f * sx;
			if (orient == OrientCenter)
			{
				const float halfW = std::max(0.0f, s.lineH) * 0.5f * sx + padX;
				left = anchorX - halfW, right = anchorX + halfW;
			}
			else if (orient == OrientRight)
			{
				left = s.lineW * sx - padX, right = anchorX + padX;
			}
			else
			{
				left = anchorX - padX, right = s.lineW * sx + padX;
			}
			const float top = y - 2.0f * sy;
			const float bottom = y + float(std::max<size_t>(1, s.wrappedLines.size())) * lineHeight + 5.0f * sy;
			if (left < right && top < bottom)
				game::drawRect(left, top, right, bottom, s.boxColor);
		}

		const uint32_t alphaMask = s.letterColor & 0xFF000000;
		if (!alphaMask || scaleX <= 0.0f || scaleY <= 0.0f)
			continue;
		const float noWrap = float(screenW) * 2.0f;
		for (const gametext::Line& line : s.wrappedLines)
		{
			if (line.size() == 1)
			{
				if (const wchar_t* trimmed = gametext::trimRightSpaces(line[0].text, scratch))
					game::drawFontText(anchorX, y, scaleX, scaleY, s.font, orient, line[0].rgb | alphaMask, s.backColor, s.outline, noWrap,
						trimmed, s.shadow, prop);
			}
			else if (!line.empty())
			{
				float totalW = 0.0f;
				for (const gametext::Span& sp : line)
					totalW += game::measureFontText(s.font, scaleX, sp.text.c_str(), prop);
				float lx = orient == OrientCenter ? anchorX - totalW * 0.5f : orient == OrientRight ? anchorX - totalW : anchorX;
				for (const gametext::Span& sp : line)
				{
					const float w = game::measureFontText(s.font, scaleX, sp.text.c_str(), prop);
					if (const wchar_t* trimmed = gametext::trimRightSpaces(sp.text, scratch))
						game::drawFontText(lx, y, scaleX, scaleY, s.font, OrientLeft, sp.rgb | alphaMask, s.backColor, s.outline, noWrap,
							trimmed, s.shadow, prop);
					lx += w;
				}
			}
			y += lineHeight;
		}
	}
}
}
