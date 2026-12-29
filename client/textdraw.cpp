// SA-MP 0.3.7 textdraws (fonts 0..5): native CFont / CSprite2d rendering, ~x~ tokens, boxes, model previews, and selection.
#include "textdraw.hpp"

#include "game.hpp"
#include "gametext.hpp"
#include "log.hpp"
#include "preview.hpp"
#include "render.hpp"

#include <windowsx.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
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
		void* spriteTex = nullptr;
		bool spriteLoaded = false;
	};

	struct HitRect
	{
		uint16_t id;
		float left, top, right, bottom;
	};

	std::array<Slot, TotalSlots> slots;
	std::vector<uint16_t> activeSlots;
	std::unordered_map<std::string, void*> spriteCache;

	void addActiveSlot(uint16_t id)
	{
		const auto it = std::lower_bound(activeSlots.begin(), activeSlots.end(), id);
		if (it == activeSlots.end() || *it != id)
			activeSlots.insert(it, id);
	}

	void removeActiveSlot(uint16_t id)
	{
		const auto it = std::lower_bound(activeSlots.begin(), activeSlots.end(), id);
		if (it != activeSlots.end() && *it == id)
			activeSlots.erase(it);
	}

	std::atomic<bool> selectActive;
	std::atomic<uint32_t> hoverColorAbgr { 0xFFFFFFFF };
	std::atomic<int> mouseX { -1 }, mouseY { -1 };
	bool swallowEsc;
	std::mutex hitMutex;
	std::vector<HitRect> hitRects;
	std::vector<int> pendingClicks;

	void clientToScreenPx(HWND window, int x, int y, int& outX, int& outY)
	{
		int screenW = 0, screenH = 0;
		game::screenSize(screenW, screenH);
		RECT rc {};
		if (screenW > 0 && screenH > 0 && window && GetClientRect(window, &rc) && rc.right > 0 && rc.bottom > 0)
		{
			outX = int(std::lround(double(x) * double(screenW) / double(rc.right)));
			outY = int(std::lround(double(y) * double(screenH) / double(rc.bottom)));
			return;
		}
		outX = x;
		outY = y;
	}

	uint32_t rgbaToAbgr(uint32_t rgba)
	{
		return ((rgba & 0xFF) << 24) | ((rgba & 0xFF00) << 8) | ((rgba >> 8) & 0xFF00) | ((rgba >> 24) & 0xFF);
	}

	uint32_t mulAbgr(uint32_t a, uint32_t b)
	{
		uint32_t out = 0;
		for (int shift = 0; shift < 32; shift += 8)
			out |= ((((a >> shift) & 0xFFu) * ((b >> shift) & 0xFFu) + 127u) / 255u) << shift;
		return out;
	}

	void* resolveSprite(const std::string& spec)
	{
		if (auto it = spriteCache.find(spec); it != spriteCache.end())
			return it->second;
		const size_t colon = spec.find(':');
		const std::string_view txd = colon == std::string::npos ? std::string_view {} : std::string_view(spec).substr(0, colon);
		const std::string tex = colon == std::string::npos ? spec : spec.substr(colon + 1);
		void* ptr = nullptr;
		if (!txd.empty() && !tex.empty())
			ptr = game::loadSpriteTexture((tex + "_" + std::string(txd)).c_str());
		if (!ptr && !tex.empty())
			ptr = game::loadSpriteTexture(tex.c_str());
		if (!ptr && !txd.empty() && !tex.empty())
		{
			const std::string candidates[] = { std::string(txd) + "_" + tex, std::string(txd) + "/" + tex, spec };
			for (const std::string& c : candidates)
				if ((ptr = game::loadSpriteTexture(c.c_str())) != nullptr)
					break;
		}
		log("textdraw: sprite '%s' -> %p", spec.c_str(), ptr);
		spriteCache.emplace(spec, ptr);
		return ptr;
	}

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
		// DE's UE4 DrawFontString scales X by 0.90 internally, and DE's TTF replacements differ in advance width from classic fonts.txd.
		static constexpr float FontScaleX[4] = { 1.05f, 1.06f, 1.17f, 1.05f };
		const float mul = s.font < 4 ? FontScaleX[s.font] : 1.05f;
		return std::max(0.0f, s.letterW) * mul * sx;
	}

	float scaleYOf(const Slot& s, float sy)
	{
		// Per-font cap-height calibration for DE's TTF fonts vs classic GTA SA fonts.txd (line/box advance stays 9 * letterH * sy).
		static constexpr float FontScaleY[4] = { 0.50f, 0.43f, 0.58f, 0.50f };
		const float mul = s.font < 4 ? FontScaleY[s.font] : 0.50f;
		return std::max(0.0f, s.letterH) * mul * sy;
	}

	float offsetYOf(const Slot& s, float sy)
	{
		// Per-font vertical bearing compensation for DE's TTF em-box padding vs classic fonts.txd.
		static constexpr float FontOffsetY[4] = { 0.0f, 1.2f, -1.5f, 0.0f };
		const float off = s.font < 4 ? FontOffsetY[s.font] : 0.0f;
		return std::max(0.0f, s.letterH) * off * sy;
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

	float measureWrappedWidth(const Slot& s, float scaleX)
	{
		const bool prop = (s.flags & FlagProportional) != 0;
		float maxW = 0.0f;
		for (const gametext::Line& line : s.wrappedLines)
		{
			float w = 0.0f;
			for (const gametext::Span& sp : line)
				w += game::measureFontText(s.font, scaleX, sp.text.c_str(), prop);
			maxW = std::max(maxW, w);
		}
		return maxW;
	}

	bool calcBoxBounds(const Slot& s, float sx, float sy, float& left, float& top, float& right, float& bottom)
	{
		const uint8_t orient = orientOf(s.flags);
		const float anchorX = s.x * sx;
		const float y = s.y * sy;
		const float scaleX = scaleXOf(s, sx);
		const float scaleY = std::max(0.0f, s.letterH) * 0.5f * sy;
		const float lineHeight = scaleY * 18.0f;
		const float padX = 4.0f * sx;
		if (orient == OrientCenter)
		{
			const float w = (s.lineH > 0.0f && s.lineH < 1279.0f) ? s.lineH * sx : measureWrappedWidth(s, scaleX);
			const float halfW = w * 0.5f + padX;
			left = anchorX - halfW, right = anchorX + halfW;
		}
		else if (orient == OrientRight)
		{
			left = (s.lineW < 1279.0f && s.lineW < s.x) ? (s.lineW * sx - padX) : (anchorX - measureWrappedWidth(s, scaleX) - padX);
			right = anchorX + padX;
		}
		else
		{
			left = anchorX - padX, right = s.lineW * sx + padX;
		}
		top = y - 2.0f * sy;
		bottom = y + float(std::max<size_t>(1, s.wrappedLines.size())) * lineHeight + 5.0f * sy;
		return left < right && top < bottom;
	}

	bool calcHitBounds(const Slot& s, float sx, float sy, float& left, float& top, float& right, float& bottom)
	{
		if (s.font == 4 || s.font == 5)
		{
			if (s.lineW == 0.0f || s.lineH == 0.0f)
				return false;
			const float x0 = s.x * sx, y0 = s.y * sy;
			const float x1 = (s.x + s.lineW) * sx, y1 = (s.y + s.lineH) * sy;
			left = std::min(x0, x1), right = std::max(x0, x1);
			top = std::min(y0, y1), bottom = std::max(y0, y1);
			return left < right && top < bottom;
		}
		if (s.font > 3)
			return false;

		// Default unset TextSize in SA-MP / open.mp is (1280, 1280); fall back to box or measured bounds in that case.
		const bool useTextSize = !(s.lineW >= 1279.0f && s.lineH >= 1279.0f);
		const bool hasBox = (s.flags & FlagBox) != 0;
		if (hasBox && !useTextSize)
			return calcBoxBounds(s, sx, sy, left, top, right, bottom);

		const float scaleX = scaleXOf(s, sx);
		const float scaleY = std::max(0.0f, s.letterH) * 0.5f * sy;
		const float lineHeight = scaleY * 18.0f;
		const float measuredH = lineHeight > 0.0f ? float(std::max<size_t>(1, s.wrappedLines.size())) * lineHeight : 0.0f;
		float boxL = 0.0f, boxT = 0.0f, boxR = 0.0f, boxB = 0.0f;
		const bool boxOk = hasBox && calcBoxBounds(s, sx, sy, boxL, boxT, boxR, boxB);

		const uint8_t orient = orientOf(s.flags);
		const float anchorX = s.x * sx;
		top = s.y * sy;
		if (orient == OrientCenter)
		{
			// SA-MP swaps TextSize X/Y for centered textdraws: lineH is width, lineW is height.
			const float w = (useTextSize && s.lineH > 0.0f) ? s.lineH * sx : (boxOk ? (boxR - boxL) : measureWrappedWidth(s, scaleX));
			const float h = (useTextSize && s.lineW > 0.0f) ? s.lineW * sy : (boxOk ? (boxB - boxT) : measuredH);
			left = anchorX - w * 0.5f;
			right = anchorX + w * 0.5f;
			if (boxOk && !(useTextSize && s.lineW > 0.0f))
				top = boxT, bottom = boxB;
			else
				bottom = top + h;
		}
		else if (orient == OrientRight)
		{
			if (useTextSize && s.lineW > 0.0f && s.lineW < s.x)
				left = s.lineW * sx, right = anchorX;
			else if (boxOk)
				left = boxL, right = boxR;
			else
				left = anchorX - measureWrappedWidth(s, scaleX), right = anchorX;
			if (useTextSize && s.lineH > 0.0f)
				bottom = top + s.lineH * sy;
			else if (boxOk)
				top = boxT, bottom = boxB;
			else
				bottom = top + measuredH;
		}
		else
		{
			if (useTextSize && s.lineW > s.x)
				left = anchorX, right = s.lineW * sx;
			else if (boxOk)
				left = boxL, right = boxR;
			else
				left = anchorX, right = anchorX + measureWrappedWidth(s, scaleX);
			if (useTextSize && s.lineH > 0.0f)
				bottom = top + s.lineH * sy;
			else if (boxOk)
				top = boxT, bottom = boxB;
			else
				bottom = top + measuredH;
		}
		return left < right && top < bottom;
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
		if (s.font != 5 || s.lineW == 0.0f || s.lineH == 0.0f)
			preview::release(id);
		slots[id] = std::move(s);
		addActiveSlot(id);
	});
	client.on(Rpc::HideTextDraw, [](BitStream& bs) {
		uint16_t id = 0;
		if (bs.Read(id) && id < slots.size())
		{
			preview::release(id);
			slots[id] = {};
			removeActiveSlot(id);
		}
	});
	client.on(Rpc::TextDrawSetString, [](BitStream& bs) {
		uint16_t id = 0;
		std::string text;
		if (!bs.Read(id) || id >= slots.size() || !readStr<uint16_t>(bs, text))
			return;
		Slot& s = slots[id];
		s.text = std::move(text);
		s.cachedW = s.cachedH = 0;
		s.spriteLoaded = false;
		s.spriteTex = nullptr;
		if (s.font <= 3)
			s.rawLines = gametext::parse(s.text, s.letterColor & 0x00FFFFFF);
	});
	client.on(Rpc::ClickTextDraw, [](BitStream& bs) {
		bool enable = false;
		if (!bs.Read(enable))
			return;
		uint32_t rgba = 0;
		if (enable && !bs.Read(rgba))
			return;
		if (enable)
		{
			hoverColorAbgr = rgbaToAbgr(rgba);
			selectActive.store(true);
		}
		else
		{
			mouseX = mouseY = -1;
			const bool wasActive = selectActive.exchange(false);
			std::lock_guard lock(hitMutex);
			hitRects.clear();
			// CancelSelectTextDraw answers with INVALID_TEXT_DRAW like the original client; the server does not fire it.
			if (wasActive)
				pendingClicks.push_back(0xFFFF);
		}
		render::wakeWindow();
	});
}

void reset()
{
	preview::reset();
	for (uint16_t id : activeSlots)
		slots[id] = {};
	activeSlots.clear();
	spriteCache.clear();
	selectActive = false;
	swallowEsc = false;
	mouseX = mouseY = -1;
	std::lock_guard lock(hitMutex);
	hitRects.clear();
	pendingClicks.clear();
}

std::vector<int> takeClicked()
{
	std::lock_guard lock(hitMutex);
	return std::exchange(pendingClicks, {});
}

bool selecting()
{
	return selectActive;
}

bool handleMessage(HWND window, UINT msg, WPARAM wParam, LPARAM lParam)
{
	if ((msg == WM_ACTIVATEAPP && !wParam) || (msg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE) || msg == WM_KILLFOCUS)
	{
		swallowEsc = false;
		return false;
	}
	if (swallowEsc)
	{
		if (msg == WM_KEYDOWN && !(lParam & (1 << 30)))
			swallowEsc = false;
		else
		{
			const bool escMsg = (msg == WM_CHAR && wParam == 0x1B) || ((msg == WM_KEYUP || msg == WM_KEYDOWN) && wParam == VK_ESCAPE);
			if ((msg == WM_KEYUP && wParam == VK_ESCAPE) || (!selectActive && msg == WM_KEYDOWN && wParam != VK_ESCAPE))
				swallowEsc = false;
			if (escMsg)
				return true;
		}
	}
	if (!selectActive)
		return false;
	if (msg == WM_KEYDOWN && wParam == VK_ESCAPE)
	{
		if (!(lParam & (1 << 30)))
		{
			selectActive = false;
			swallowEsc = true;
			mouseX = mouseY = -1;
			std::lock_guard lock(hitMutex);
			hitRects.clear();
			pendingClicks.push_back(0xFFFF);
		}
		return true;
	}
	if (msg == WM_SETCURSOR || msg == WM_NULL)
	{
		POINT pt;
		if (GetCursorPos(&pt) && ScreenToClient(window, &pt))
		{
			int mx = 0, my = 0;
			clientToScreenPx(window, pt.x, pt.y, mx, my);
			mouseX = mx, mouseY = my;
		}
		return false;
	}
	if (msg == WM_LBUTTONDOWN)
	{
		int mx = 0, my = 0;
		clientToScreenPx(window, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), mx, my);
		mouseX = mx, mouseY = my;
		std::lock_guard lock(hitMutex);
		for (auto it = hitRects.rbegin(); it != hitRects.rend(); ++it)
		{
			if (float(mx) >= it->left && float(mx) < it->right && float(my) >= it->top && float(my) < it->bottom)
			{
				pendingClicks.push_back(it->id);
				break;
			}
		}
		return true;
	}
	if (msg == WM_MOUSEMOVE)
	{
		int mx = 0, my = 0;
		clientToScreenPx(window, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), mx, my);
		mouseX = mx, mouseY = my;
		return true;
	}
	if (msg == WM_INPUT || (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST))
		return true;
	return false;
}

void draw()
{
	preview::tickFrame();
	if (activeSlots.empty())
	{
		std::lock_guard lock(hitMutex);
		hitRects.clear();
		return;
	}
	int screenW = 0, screenH = 0;
	game::screenSize(screenW, screenH);
	if (screenW <= 0 || screenH <= 0)
		return;
	const float sx = float(screenW) / 640.0f;
	const float sy = float(screenH) / 448.0f;
	for (uint16_t i : activeSlots)
	{
		Slot& s = slots[i];
		if (s.active && s.font <= 3 && (s.cachedW != screenW || s.cachedH != screenH))
			rebuildWrapped(s, screenW, screenH);
	}

	const bool isSelecting = selectActive;
	const uint32_t hoverCol = hoverColorAbgr;
	int hovered = -1;
	if (isSelecting)
	{
		const float mx = float(mouseX.load()), my = float(mouseY.load());
		static std::vector<HitRect> localHits;
		localHits.clear();
		for (uint16_t i : activeSlots)
		{
			const Slot& s = slots[i];
			if (!s.active || !s.selectable)
				continue;
			float l = 0, t = 0, r = 0, b = 0;
			if (!calcHitBounds(s, sx, sy, l, t, r, b))
				continue;
			localHits.push_back({ i, l, t, r, b });
			if (mx >= l && mx < r && my >= t && my < b)
				hovered = int(i);
		}
		std::lock_guard lock(hitMutex);
		hitRects.assign(localHits.begin(), localHits.end());
	}
	else
	{
		std::lock_guard lock(hitMutex);
		hitRects.clear();
	}

	static std::wstring scratch;
	for (uint16_t i : activeSlots)
	{
		Slot& s = slots[i];
		if (!s.active)
			continue;
		const bool hoveredSlot = isSelecting && int(i) == hovered;
		if (s.font == 4)
		{
			if (!s.spriteLoaded)
				s.spriteLoaded = true, s.spriteTex = resolveSprite(s.text);
			const uint32_t col = hoveredSlot ? hoverCol : s.letterColor;
			const float left = s.x * sx, top = s.y * sy, right = (s.x + s.lineW) * sx, bottom = (s.y + s.lineH) * sy;
			if (s.spriteTex && s.lineW != 0.0f && s.lineH != 0.0f && left != right && top != bottom && (col >> 24))
				game::drawSprite(s.spriteTex, left, top, right, bottom, col);
			continue;
		}
		if (s.font == 5)
		{
			if (s.lineW != 0.0f && s.lineH != 0.0f)
			{
				const float x0 = s.x * sx, y0 = s.y * sy, x1 = (s.x + s.lineW) * sx, y1 = (s.y + s.lineH) * sy;
				const float boxL = std::min(x0, x1), boxR = std::max(x0, x1);
				const float boxT = std::min(y0, y1), boxB = std::max(y0, y1);
				if (boxL < boxR && boxT < boxB)
				{
					const uint32_t bgCol = hoveredSlot ? mulAbgr(s.backColor, hoverCol) : s.backColor;
					if (bgCol >> 24)
						game::drawRect(boxL, boxT, boxR, boxB, bgCol);
					const uint32_t col = hoveredSlot ? hoverCol : s.letterColor;
					if (col >> 24)
					{
						if (void* tex = preview::getTexture(uint16_t(i), s.previewModel, s.rotX, s.rotY, s.rotZ, s.zoom,
								s.vehCol1, s.vehCol2))
							game::drawSprite(tex, x0, y0, x1, y1, col);
					}
				}
			}
			continue;
		}
		if (s.font > 3)
			continue;

		const float scaleX = scaleXOf(s, sx);
		const float scaleY = scaleYOf(s, sy);
		const float lineHeight = std::max(0.0f, s.letterH) * 9.0f * sy;
		const float anchorX = s.x * sx;
		float y = s.y * sy;
		const uint8_t orient = orientOf(s.flags);
		const bool prop = (s.flags & FlagProportional) != 0;

		if ((s.flags & FlagBox) && (s.boxColor >> 24))
		{
			float left = 0, top = 0, right = 0, bottom = 0;
			if (calcBoxBounds(s, sx, sy, left, top, right, bottom))
				game::drawRect(left, top, right, bottom, s.boxColor);
		}

		const uint32_t textCol = hoveredSlot ? hoverCol : s.letterColor;
		const uint32_t alphaMask = textCol & 0xFF000000;
		const uint32_t hoverRgb = hoverCol & 0x00FFFFFF;
		if (!alphaMask || scaleX <= 0.0f || scaleY <= 0.0f)
			continue;
		const float noWrap = float(screenW) * 2.0f;
		y += offsetYOf(s, sy);
		for (const gametext::Line& line : s.wrappedLines)
		{
			if (line.size() == 1)
			{
				if (const wchar_t* trimmed = gametext::trimRightSpaces(line[0].text, scratch))
					game::drawFontText(anchorX, y, scaleX, scaleY, s.font, orient, (hoveredSlot ? hoverRgb : line[0].rgb) | alphaMask,
						s.backColor, s.outline, noWrap, trimmed, s.shadow, prop);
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
						game::drawFontText(lx, y, scaleX, scaleY, s.font, OrientLeft, (hoveredSlot ? hoverRgb : sp.rgb) | alphaMask,
							s.backColor, s.outline, noWrap, trimmed, s.shadow, prop);
					lx += w;
				}
			}
			y += lineHeight;
		}
	}
}
}
