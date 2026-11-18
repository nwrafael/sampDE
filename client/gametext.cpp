// SA-MP 0.3.7 GameText (styles 0..6): positions, fonts, HUD colours, ~x~ tokens and per-style durations.
#include "gametext.hpp"

#include "render.hpp"

#include <imgui.h>

#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace sampde::gametext
{
namespace
{
	using namespace net;

	enum FontKind : uint8_t { Pricedown, Gothic, Menu };
	enum class Align : uint8_t { Center, Right };

	struct Rgb
	{
		uint8_t r, g, b;
	};

	struct StyleDef
	{
		float vx, vy; // 640x448 HUD coordinates
		float letterH;
		uint8_t outline;
		FontKind font;
		Align align;
		Rgb color;
		uint32_t fixedMs; // 0 = use RPC time, UINT32_MAX = until cleared
		uint16_t fadeInMs, fadeOutMs;
	};

	// Exact CHudColours entries from SanAndreas.exe.
	constexpr Rgb Gold { 0x90, 0x62, 0x10 };
	constexpr Rgb Silver { 0xE1, 0xE1, 0xE1 };
	constexpr Rgb LightBlue { 0xAC, 0xCB, 0xF1 };

	constexpr StyleDef defs[] = {
		{ 320.0f, 204.0f, 3.60f, 2, Pricedown, Align::Center, Gold, 9000, 600, 1000 },
		{ 620.0f, 310.0f, 2.60f, 2, Pricedown, Align::Right, Gold, 8000, 600, 1000 },
		{ 320.0f, 156.0f, 4.20f, 3, Gothic, Align::Center, Silver, UINT32_MAX, 600, 0 },
		{ 320.0f, 154.5f, 2.75f, 2, Menu, Align::Center, Gold, 0, 0, 0 },
		{ 320.0f, 115.5f, 2.75f, 2, Menu, Align::Center, Gold, 0, 0, 0 },
		{ 320.0f, 217.0f, 2.75f, 2, Menu, Align::Center, Silver, 3000, 0, 0 },
		{ 320.0f, 60.0f, 3.60f, 2, Pricedown, Align::Center, LightBlue, 0, 0, 0 },
	};

	struct Span
	{
		std::string text;
		Rgb color;
	};

	using Line = std::vector<Span>;

	struct Slot
	{
		bool active = false;
		std::vector<Line> lines;
		ULONGLONG start = 0;
		ULONGLONG until = 0;
	};

	std::array<Slot, std::size(defs)> slots;
	ImFont* fonts[3];

	ImFont* loadTtf(const char* name, float size)
	{
		char path[MAX_PATH];
		GetWindowsDirectoryA(path, MAX_PATH);
		strcat_s(path, "\\Fonts\\");
		strcat_s(path, name);
		return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES ? ImGui::GetIO().Fonts->AddFontFromFileTTF(path, size) : nullptr;
	}

	std::string keyLabel(std::string_view key)
	{
		if (key == "PED_SPRINT")
			return "[SPACE]";
		if (key == "PED_JUMPING")
			return "[LSHIFT]";
		if (key == "VEHICLE_ENTER_EXIT")
			return "[F]";
		if (key == "PED_FIREWEAPON")
			return "[LMB]";
		if (key == "PED_LOCK_TARGET")
			return "[RMB]";
		return "[" + std::string(key) + "]";
	}

	// Widens lone CP1252/Latin-1 high bytes to UTF-8 while keeping valid UTF-8 intact.
	void appendChar(std::string& out, std::string_view s, size_t& i)
	{
		const uint8_t c = uint8_t(s[i]);
		if (c < 0x80)
		{
			out += char(c), ++i;
			return;
		}
		const size_t seq = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
		bool valid = seq > 0 && i + seq <= s.size();
		for (size_t k = 1; valid && k < seq; ++k)
			valid = (uint8_t(s[i + k]) & 0xC0) == 0x80;
		if (valid)
		{
			out.append(s.data() + i, seq), i += seq;
			return;
		}
		out += char(0xC0 | (c >> 6));
		out += char(0x80 | (c & 0x3F));
		++i;
	}

	std::vector<Line> parse(std::string_view text, Rgb cur)
	{
		std::vector<Line> lines(1);
		std::string run;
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
				appendChar(run, text, i);
				continue;
			}
			const size_t close = text.find('~', i + 1);
			if (close == std::string_view::npos)
			{
				++i;
				continue;
			}
			const std::string_view tok = text.substr(i + 1, close - i - 1);
			if (tok.size() == 1)
			{
				switch (std::tolower(uint8_t(tok[0])))
				{
				case 'n': flush(), lines.emplace_back(); break;
				case 'r': flush(), cur = { 0xB4, 0x19, 0x1D }; break;
				case 'g': flush(), cur = { 0x36, 0x68, 0x2C }; break;
				case 'b': flush(), cur = { 0x32, 0x3C, 0x7F }; break;
				case 'w':
				case 's': flush(), cur = { 0xE1, 0xE1, 0xE1 }; break;
				case 'y': flush(), cur = { 0xE2, 0xC0, 0x63 }; break;
				case 'p': flush(), cur = { 0xA8, 0x6E, 0xFC }; break;
				case 'l': flush(), cur = { 0x00, 0x00, 0x00 }; break;
				case 'f': flush(), cur = { 0x64, 0x9C, 0xCC }; break;
				case 'h':
					flush();
					if (cur.r == 0xFF && cur.g == 0xFF && cur.b == 0xFF)
						cur = { 0xDC, 0xFF, 0xDC };
					else
						cur = { uint8_t(std::min(255, int(cur.r * 1.5f))), uint8_t(std::min(255, int(cur.g * 1.5f))),
							uint8_t(std::min(255, int(cur.b * 1.5f))) };
					break;
				case ']': run += '*'; break;
				case 'u': run += '^'; break;
				case 'd': run += 'v'; break;
				case '<': run += '<'; break;
				case '>': run += '>'; break;
				case 'k':
					if (close + 1 < text.size() && text[close + 1] == '~')
						if (const size_t kClose = text.find('~', close + 2); kClose != std::string_view::npos)
						{
							run += keyLabel(text.substr(close + 2, kClose - close - 2));
							i = kClose + 1;
							continue;
						}
					break;
				}
			}
			i = close + 1;
		}
		flush();
		return lines;
	}

	void show(uint32_t style, uint32_t time, std::string_view text)
	{
		if (style >= slots.size())
			return;
		const bool blank = std::ranges::all_of(text, [](uint8_t c) { return c <= ' '; });
		std::lock_guard lock(render::uiMutex);
		if (blank || time == 0)
		{
			slots[style] = {};
			return;
		}
		const StyleDef& d = defs[style];
		std::vector<Line> lines = parse(text, d.color);
		const bool visible = std::ranges::any_of(lines, [](const Line& l) {
			return std::ranges::any_of(l, [](const Span& sp) {
				return std::ranges::any_of(sp.text, [](uint8_t c) { return c > ' '; });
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
		slots[style] = { true, std::move(lines), now, until };
	}

	void outlined(ImDrawList* dl, ImFont* font, float size, ImVec2 pos, int radius, ImU32 color, const std::string& s)
	{
		const ImU32 black = IM_COL32(0, 0, 0, (color >> IM_COL32_A_SHIFT) & 0xFF);
		const char* b = s.data();
		const char* e = b + s.size();
		for (int dy = -radius; dy <= radius; ++dy)
			for (int dx = -radius; dx <= radius; ++dx)
				if ((dx || dy) && dx * dx + dy * dy <= radius * radius + 1)
					dl->AddText(font, size, ImVec2(pos.x + float(dx), pos.y + float(dy)), black, b, e);
		dl->AddText(font, size, pos, color, b, e);
	}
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
	if (style >= slots.size())
		return;
	std::lock_guard lock(render::uiMutex);
	slots[style] = {};
}

void reset()
{
	std::lock_guard lock(render::uiMutex);
	for (Slot& s : slots)
		s = {};
}

void loadFonts(float screenHeight)
{
	const float size = std::clamp(std::round(screenHeight / 448.0f * 42.0f), 32.0f, 110.0f);
	ImFont* fallback = loadTtf("arialbd.ttf", size);
	if (!fallback)
		fallback = ImGui::GetFont();
	fonts[Pricedown] = loadTtf("impact.ttf", size);
	if (!fonts[Pricedown])
		fonts[Pricedown] = fallback;
	fonts[Gothic] = loadTtf("georgia.ttf", size);
	if (!fonts[Gothic])
		fonts[Gothic] = loadTtf("times.ttf", size);
	if (!fonts[Gothic])
		fonts[Gothic] = fallback;
	fonts[Menu] = loadTtf("tahomabd.ttf", size);
	if (!fonts[Menu])
		fonts[Menu] = fallback;
}

void draw()
{
	const ImVec2 screen = ImGui::GetIO().DisplaySize;
	if (screen.y <= 0)
		return;
	ImDrawList* dl = ImGui::GetBackgroundDrawList();
	const ULONGLONG now = GetTickCount64();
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
		const uint8_t a = uint8_t(std::clamp(alpha, 0.0f, 1.0f) * 255.0f);
		if (!a)
			continue;

		ImFont* font = fonts[d.font] ? fonts[d.font] : ImGui::GetFont();
		const float size = std::round(screen.y / 448.0f * 10.0f * d.letterH);
		const int edge = std::clamp(int(std::round(d.outline * screen.y / 448.0f * 0.75f)), 2, 4);
		const float anchorX = d.vx / 640.0f * screen.x;
		float y = d.vy / 448.0f * screen.y;
		for (const Line& line : s.lines)
		{
			float width = 0;
			for (const Span& sp : line)
				width += font->CalcTextSizeA(size, FLT_MAX, 0, sp.text.data(), sp.text.data() + sp.text.size()).x;
			float x = d.align == Align::Center ? anchorX - width * 0.5f : anchorX - width;
			for (const Span& sp : line)
			{
				outlined(dl, font, size, ImVec2(x, y), edge, IM_COL32(sp.color.r, sp.color.g, sp.color.b, a), sp.text);
				x += font->CalcTextSizeA(size, FLT_MAX, 0, sp.text.data(), sp.text.data() + sp.text.size()).x;
			}
			y += size * 1.05f;
		}
	}
}
}
