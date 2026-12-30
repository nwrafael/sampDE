// SA-MP 0.3.7 GameText (styles 0..6): positions, CFont styles, HUD colours, ~x~ tokens and per-style durations.
#include "gametext.hpp"

#include "game.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sampde::gametext
{
namespace
{
	using namespace net;

	// CFont::SetFontStyle IDs in SanAndreas.exe.
	constexpr uint8_t FontGothic = 0;
	constexpr uint8_t FontMenu = 2;
	constexpr uint8_t FontPricedown = 3;

	constexpr uint8_t OrientCenter = 0;
	constexpr uint8_t OrientLeft = 1;
	constexpr uint8_t OrientRight = 2;

	struct StyleDef
	{
		float vx, vy; // 640x448 HUD coordinates
		float letterH;
		uint8_t edge;
		uint8_t font;
		uint8_t orient;
		uint32_t rgb; // 0x00BBGGRR
		uint32_t fixedMs; // 0 = use RPC time, UINT32_MAX = until cleared
		uint16_t fadeInMs, fadeOutMs;
	};

	constexpr uint32_t Gold = 0x106290;
	constexpr uint32_t Silver = 0xE1E1E1;
	constexpr uint32_t LightBlue = 0xF1CBAC;

	constexpr StyleDef defs[] = {
		{ 320.0f, 204.0f, 3.60f, 2, FontPricedown, OrientCenter, Gold, 9000, 600, 1000 },
		{ 620.0f, 310.0f, 2.60f, 2, FontPricedown, OrientRight, Gold, 8000, 600, 1000 },
		{ 320.0f, 156.0f, 4.20f, 3, FontGothic, OrientCenter, Silver, UINT32_MAX, 600, 0 },
		{ 320.0f, 154.5f, 2.75f, 2, FontMenu, OrientCenter, Gold, 0, 0, 0 },
		{ 320.0f, 115.5f, 2.75f, 2, FontMenu, OrientCenter, Gold, 0, 0, 0 },
		{ 320.0f, 217.0f, 2.75f, 2, FontMenu, OrientCenter, Silver, 3000, 0, 0 },
		{ 320.0f, 60.0f, 3.60f, 2, FontPricedown, OrientCenter, LightBlue, 0, 0, 0 },
	};

	struct Slot
	{
		bool active = false;
		std::vector<Line> rawLines;
		std::vector<Line> wrappedLines;
		int cachedW = 0;
		int cachedH = 0;
		ULONGLONG start = 0;
		ULONGLONG until = 0;
	};

	std::array<Slot, std::size(defs)> slots;

	// Per-font DE TTF calibration matching textdraw.cpp.
	constexpr float FontScaleX[4] = { 1.05f, 1.06f, 1.17f, 1.05f };
	constexpr float FontScaleY[4] = { 0.50f, 0.43f, 0.58f, 0.50f };
	constexpr float FontOffsetY[4] = { 0.0f, 1.2f, -1.5f, 0.0f };

	void appendSpan(Line& line, std::wstring_view text, uint32_t rgb)
	{
		if (text.empty())
			return;
		if (!line.empty() && line.back().rgb == rgb)
			line.back().text.append(text);
		else
			line.push_back({ std::wstring(text), rgb });
	}

	void rebuildWrapped(Slot& s, const StyleDef& d, float scaleX, int screenW, int screenH)
	{
		s.wrappedLines.clear();
		s.cachedW = screenW;
		s.cachedH = screenH;
		const float maxW = float(screenW) * 0.9f;
		if (scaleX <= 0.0f || maxW <= 0.0f)
		{
			s.wrappedLines = s.rawLines;
			return;
		}
		static std::wstring wordBuf;
		for (const Line& raw : s.rawLines)
		{
			if (raw.empty())
			{
				s.wrappedLines.emplace_back();
				continue;
			}
			Line curLine;
			float curW = 0.0f;
			bool didWrap = false;
			std::wstring pendingSpace;
			uint32_t pendingSpaceRgb = 0;
			for (const Span& sp : raw)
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
							curW += game::measureFontText(d.font, scaleX, wordBuf.c_str());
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
					const float ww = game::measureFontText(d.font, scaleX, wordBuf.c_str());
					const float sw = pendingSpace.empty() ? 0.0f : game::measureFontText(d.font, scaleX, pendingSpace.c_str());
					if (!curLine.empty() && !pendingSpace.empty() && curW + sw + ww > maxW)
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

	uint32_t brighten(uint32_t rgb)
	{
		if (rgb == 0xFFFFFF)
			return 0xDCFFDC;
		const uint32_t r = std::min(255u, uint32_t(float(rgb & 0xFF) * 1.5f));
		const uint32_t g = std::min(255u, uint32_t(float((rgb >> 8) & 0xFF) * 1.5f));
		const uint32_t b = std::min(255u, uint32_t(float((rgb >> 16) & 0xFF) * 1.5f));
		return r | (g << 8) | (b << 16);
	}

	std::string keyLabel(std::string_view key)
	{
		static constexpr std::pair<std::string_view, std::string_view> KeyTable[] = {
			{ "GO_FORWARD", "[W]" },
			{ "GO_BACK", "[S]" },
			{ "GO_LEFT", "[A]" },
			{ "GO_RIGHT", "[D]" },
			{ "PED_FIREWEAPON", "[LMB]" },
			{ "PED_FIREWEAPON_ALT", "[LCTRL]" },
			{ "PED_CYCLE_WEAPON_RIGHT", "[E]" },
			{ "PED_CYCLE_WEAPON_LEFT", "[Q]" },
			{ "PED_SNIPER_ZOOM_IN", "[MWHEELUP]" },
			{ "PED_SNIPER_ZOOM_OUT", "[MWHEELDOWN]" },
			{ "PED_LOCK_TARGET", "[RMB]" },
			{ "PED_JUMPING", "[LSHIFT]" },
			{ "PED_SPRINT", "[SPACE]" },
			{ "PED_LOOKBEHIND", "[MMB]" },
			{ "PED_DUCK", "[C]" },
			{ "PED_ANSWER_PHONE", "[TAB]" },
			{ "SNEAK_ABOUT", "[LALT]" },
			{ "PED_CYCLE_TARGET_LEFT", "[DEL]" },
			{ "PED_CYCLE_TARGET_RIGHT", "[END]" },
			{ "PED_CENTER_CAMERA_BEHIND_PLAYER", "[#]" },
			{ "CONVERSATION_YES", "[Y]" },
			{ "CONVERSATION_NO", "[N]" },
			{ "GROUP_CONTROL_FWD", "[G]" },
			{ "GROUP_CONTROL_BWD", "[H]" },
			{ "VEHICLE_ENTER_EXIT", "[F]" },
			{ "VEHICLE_FIREWEAPON", "[LALT]" },
			{ "VEHICLE_FIREWEAPON_ALT", "[LCTRL]" },
			{ "VEHICLE_STEERLEFT", "[A]" },
			{ "VEHICLE_STEERRIGHT", "[D]" },
			{ "VEHICLE_STEERUP", "[UP]" },
			{ "VEHICLE_STEERDOWN", "[DOWN]" },
			{ "VEHICLE_ACCELERATE", "[W]" },
			{ "VEHICLE_BRAKE", "[S]" },
			{ "VEHICLE_RADIO_STATION_UP", "[MWHEELUP]" },
			{ "VEHICLE_RADIO_STATION_DOWN", "[MWHEELDOWN]" },
			{ "VEHICLE_RADIO_TRACK_SKIP", "[F5]" },
			{ "VEHICLE_HORN", "[H]" },
			{ "TOGGLE_SUBMISSIONS", "[2]" },
			{ "VEHICLE_HANDBRAKE", "[SPACE]" },
			{ "VEHICLE_LOOKLEFT", "[Q]" },
			{ "VEHICLE_LOOKRIGHT", "[E]" },
			{ "VEHICLE_LOOKBEHIND", "[MMB]" },
			{ "VEHICLE_MOUSELOOK", "[MOUSE]" },
			{ "VEHICLE_TURRETLEFT", "[NUM4]" },
			{ "VEHICLE_TURRETRIGHT", "[NUM6]" },
			{ "VEHICLE_TURRETUP", "[NUM8]" },
			{ "VEHICLE_TURRETDOWN", "[NUM2]" },
			{ "CAMERA_CHANGE_VIEW_ALL_SITUATIONS", "[V]" },
			{ "NETWORK_TALK", "[T]" },
			{ "TOGGLE_DPAD", "[TAB]" },
			{ "SWITCH_DEBUG_CAM_ON", "[F1]" },
			{ "TAKE_SCREEN_SHOT", "[F8]" },
			{ "SHOW_MOUSE_POINTER_TOGGLE", "[M]" },
		};
		for (const auto& [k, label] : KeyTable)
			if (key == k)
				return std::string(label);
		return "[" + std::string(key) + "]";
	}

	// GTA SA fonts.txd GXT charset (0x80..0xB1) -> Unicode, used by SA-MP TextDraws and GameText.
	constexpr wchar_t GxtToUnicode[50] = {
		0x00C0, 0x00C1, 0x00C2, 0x00C4, 0x00C6, 0x00C7, 0x00C8, 0x00C9,
		0x00CA, 0x00CB, 0x00CC, 0x00CD, 0x00CE, 0x00CF, 0x00D2, 0x00D3,
		0x00D4, 0x00D6, 0x00D9, 0x00DA, 0x00DB, 0x00DC, 0x00DF, 0x00E0,
		0x00E1, 0x00E2, 0x00E4, 0x00E6, 0x00E7, 0x00E8, 0x00E9, 0x00EA,
		0x00EB, 0x00EC, 0x00ED, 0x00EE, 0x00EF, 0x00F2, 0x00F3, 0x00F4,
		0x00F6, 0x00F9, 0x00FA, 0x00FB, 0x00FC, 0x00D1, 0x00F1, 0x00BF,
		0x00A1, 0x00B4,
	};

	void appendWchar(std::wstring& out, std::string_view s, size_t& i)
	{
		const uint8_t c = uint8_t(s[i]);
		if (c < 0x80)
		{
			if (c == '_')
				out += L'\u00A0'; // GTA SA CFont treats '_' as a non-breaking blank glyph (never splits word-wrap).
			else if (c == ']')
				out += L'\u2605';
			else
				out += wchar_t(c);
			++i;
			return;
		}
		if (c >= 0xC2 && c <= 0xF4)
		{
			const size_t seq = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : 4;
			bool valid = i + seq <= s.size();
			for (size_t k = 1; valid && k < seq; ++k)
				valid = (uint8_t(s[i + k]) & 0xC0) == 0x80;
			if (valid)
			{
				wchar_t w[4];
				const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data() + i, int(seq), w, 4);
				if (n > 0)
				{
					out.append(w, size_t(n)), i += seq;
					return;
				}
			}
		}
		if (c <= 0xB1)
			out += GxtToUnicode[c - 0x80];
		else
			out += wchar_t(c);
		++i;
	}
}

// Splits lines and ~x~ colour tokens into spans because DE's CFont::RenderFontBuffer applies the last token colour to the whole line
// and misaligns multi-line right-justified text across ~n~.
std::vector<Line> parse(std::string_view text, uint32_t cur)
	{
		std::vector<Line> lines(1);
		std::wstring run;
		auto flush = [&] {
			if (!run.empty())
				lines.back().push_back({ std::move(run), cur }), run.clear();
		};
		for (size_t i = 0; i < text.size();)
		{
			if (text[i] == '\r')
			{
				++i;
				continue;
			}
			if (text[i] == '\n')
			{
				flush(), lines.emplace_back(), ++i;
				continue;
			}
			if (text[i] != '~')
			{
				appendWchar(run, text, i);
				continue;
			}
			const size_t close = text.find('~', i + 1);
			if (close == std::string_view::npos)
			{
				run += L'~';
				++i;
				continue;
			}
			const std::string_view tok = text.substr(i + 1, close - i - 1);
			bool consumed = false;
			if (tok.size() == 1)
			{
				consumed = true;
				switch (std::tolower(uint8_t(tok[0])))
				{
				case 'n': flush(), lines.emplace_back(); break;
				case 'r': flush(), cur = 0x1D19B4; break;
				case 'g': flush(), cur = 0x2C6836; break;
				case 'b': flush(), cur = 0x7F3C32; break;
				case 'w':
				case 's': flush(), cur = 0xE1E1E1; break;
				case 'y': flush(), cur = 0x63C0E2; break;
				case 'p': flush(), cur = 0xFC6EA8; break;
				case 'l': flush(), cur = 0x000000; break;
				case 'f': flush(), cur = 0xCC9C64; break;
				case 'h': flush(), cur = brighten(cur); break;
				case ']': run += L'\u2605'; break;
				case 'u': run += L'^'; break;
				case 'd': run += L'v'; break;
				case '<': run += L'<'; break;
				case '>': run += L'>'; break;
				case 'k':
					if (close + 1 < text.size() && text[close + 1] == '~')
						if (const size_t kClose = text.find('~', close + 2); kClose != std::string_view::npos)
						{
							for (char ch : keyLabel(text.substr(close + 2, kClose - close - 2)))
								run += wchar_t(uint8_t(ch));
							i = kClose + 1;
							continue;
						}
					consumed = false;
					break;
				default:
					consumed = false;
					break;
				}
			}
			if (consumed)
				i = close + 1;
			else
				run += L'~', ++i;
		}
		flush();
		return lines;
	}

	const wchar_t* trimRightSpaces(std::wstring_view sv, std::wstring& scratch)
	{
		while (!sv.empty() && sv.back() == L' ')
			sv.remove_suffix(1);
		if (sv.empty())
			return nullptr;
		scratch.assign(sv);
		return scratch.c_str();
	}

	void drawLine(const Line& line, float anchorX, float y, float scaleX, float scaleY, uint8_t font, uint8_t orient, uint32_t alphaMask,
		uint32_t dropColor, uint8_t outline, float noWrap, std::wstring& scratch, uint8_t shadow, bool proportional, bool forceRgb,
		uint32_t overrideRgb)
	{
		if (line.size() == 1)
		{
			// DE's CFont::RenderString drops strings ending in ' ' without flushing to the render buffer.
			if (const wchar_t* trimmed = trimRightSpaces(line[0].text, scratch))
				game::drawFontText(anchorX, y, scaleX, scaleY, font, orient, (forceRgb ? overrideRgb : line[0].rgb) | alphaMask,
					dropColor, outline, noWrap, trimmed, shadow, proportional);
			return;
		}
		if (line.empty())
			return;
		float spanW[32];
		float totalW = 0.0f;
		for (size_t k = 0; k < line.size(); ++k)
		{
			const float w = game::measureFontText(font, scaleX, line[k].text.c_str(), proportional);
			if (k < std::size(spanW))
				spanW[k] = w;
			totalW += w;
		}
		float x = orient == OrientCenter ? anchorX - totalW * 0.5f : orient == OrientRight ? anchorX - totalW : anchorX;
		for (size_t k = 0; k < line.size(); ++k)
		{
			const Span& sp = line[k];
			const float w = k < std::size(spanW) ? spanW[k] : game::measureFontText(font, scaleX, sp.text.c_str(), proportional);
			if (const wchar_t* trimmed = trimRightSpaces(sp.text, scratch))
				game::drawFontText(x, y, scaleX, scaleY, font, OrientLeft, (forceRgb ? overrideRgb : sp.rgb) | alphaMask, dropColor,
					outline, noWrap, trimmed, shadow, proportional);
			x += w;
		}
	}

void show(uint32_t style, uint32_t time, std::string_view text)
{
	if (style >= slots.size())
		return;
	const bool blank = std::ranges::all_of(text, [](uint8_t c) { return c <= ' '; });
	if (blank || time == 0)
	{
		slots[style] = {};
		return;
	}
	const StyleDef& d = defs[style];
	std::vector<Line> lines = parse(text, d.rgb);
	const bool visible = std::ranges::any_of(lines, [](const Line& l) {
		return std::ranges::any_of(l, [](const Span& sp) {
			return std::ranges::any_of(sp.text, [](wchar_t c) { return c > L' '; });
		});
	});
	if (!visible)
	{
		slots[style] = {};
		return;
	}
	const ULONGLONG now = GetTickCount64();
	const ULONGLONG until = d.fixedMs == UINT32_MAX ? UINT64_MAX
		: style == 5                                ? now + d.fixedMs
		: d.fixedMs                                 ? now + std::max(time, d.fixedMs)
													: now + time;
	slots[style] = { true, std::move(lines), {}, 0, 0, now, until };
}

void registerHandlers(Client& client)
{
	client.on(Rpc::DisplayGameText, [](BitStream& bs) {
		uint32_t style, time;
		std::string text;
		if (bs.Read(style) && bs.Read(time) && readStr<uint32_t>(bs, text))
			show(style, time, text);
	});
}

void clear(uint32_t style)
{
	if (style < slots.size())
		slots[style] = {};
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
	const ULONGLONG now = GetTickCount64();
	static std::wstring scratch;
	for (size_t i = 0; i < slots.size(); ++i)
	{
		Slot& s = slots[i];
		if (!s.active)
			continue;
		if (now >= s.until)
		{
			s.active = false;
			continue;
		}
		const StyleDef& d = defs[i];
		float alpha = 1.0f;
		if (d.fadeInMs && now - s.start < d.fadeInMs)
			alpha = float(now - s.start) / float(d.fadeInMs);
		if (d.fadeOutMs && s.until != UINT64_MAX && s.until - now < d.fadeOutMs)
			alpha = std::min(alpha, float(s.until - now) / float(d.fadeOutMs));
		const uint32_t a = uint32_t(std::clamp(alpha, 0.0f, 1.0f) * 255.0f);
		if (!a)
			continue;

		const float sy = float(screenH) / 448.0f;
		const float rawSx = float(screenW) / 640.0f;
		const float sx = std::min(rawSx, sy * (16.0f / 9.0f) * (448.0f / 640.0f));
		const float fMulX = d.font < 4 ? FontScaleX[d.font] : 1.05f;
		const float fMulY = d.font < 4 ? FontScaleY[d.font] : 0.50f;
		const float fOffY = d.font < 4 ? FontOffsetY[d.font] : 0.0f;
		const float scaleY = d.letterH * fMulY * sy;
		const float scaleX = (d.letterH * 0.22f) * fMulX * sx;
		const float offsetY = d.letterH * fOffY * sy;
		const float lineAdvance = (d.letterH * 0.5f) * sy * 20.0f;
		if (s.cachedW != screenW || s.cachedH != screenH)
			rebuildWrapped(s, d, scaleX, screenW, screenH);
		const float anchorX = d.vx / 640.0f * float(screenW);
		float y = d.vy / 448.0f * float(screenH);
		const float noWrap = float(screenW) * 2.0f;
		for (const Line& line : s.wrappedLines)
		{
			drawLine(line, anchorX, y + offsetY, scaleX, scaleY, d.font, d.orient, a << 24, a << 24, d.edge, noWrap, scratch);
			y += lineAdvance;
		}
	}
}
}
