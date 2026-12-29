// SA-MP 0.3.7 menus (CreateMenu / ShowMenuForPlayer): native CFont / box rendering and keyboard navigation.
#include "menu.hpp"

#include "game.hpp"
#include "gametext.hpp"
#include "log.hpp"
#include "render.hpp"
#include "scoreboard.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>

namespace sampde::menu
{
namespace
{
	using namespace net;

	constexpr size_t MaxMenus = 128;
	constexpr size_t MaxCols = 2;
	constexpr size_t MaxRows = 12;
	constexpr size_t MaxTextLen = 32;

	constexpr uint8_t FontGothic = 0;
	constexpr uint8_t FontSubtitles = 1;
	constexpr uint8_t FontMenu = 2;
	constexpr uint8_t OrientLeft = 1;

	constexpr uint32_t TitleRgb = 0xE1E1E1;
	constexpr uint32_t HeaderRgb = 0xF1CBAC; // GTA SA HUD light blue (ABGR)
	constexpr uint32_t ItemRgb = 0xE1E1E1;
	constexpr uint32_t BoxColor = 0xCC000000;
	constexpr uint32_t HighlightBarColor = 0x4CFFFFFF;
	constexpr uint32_t DisabledColor = 0xFF686868;
	constexpr uint32_t SelectedColor = 0xFFFFFFFF;
	constexpr uint32_t DropColor = 0xFF000000;

	struct Slot
	{
		bool initialized = false;
		bool hasTwoColumns = false;
		bool menuEnabled = true;
		float x = 0.0f, y = 0.0f;
		float colWidth[MaxCols] {};
		bool rowEnabled[MaxRows] {};
		uint8_t colCount[MaxCols] {};
		gametext::Line title;
		gametext::Line colHeaders[MaxCols];
		gametext::Line items[MaxCols][MaxRows];
	};

	std::mutex menuMutex;
	std::array<Slot, MaxMenus> menus;
	int activeId = -1;
	int selectedRow = -1;
	std::atomic<bool> isOpen;
	WPARAM swallowKey;
	std::deque<Event> pendingEvents;

	size_t rowCountOf(const Slot& m)
	{
		const size_t c0 = std::min<size_t>(m.colCount[0], MaxRows);
		const size_t c1 = m.hasTwoColumns ? std::min<size_t>(m.colCount[1], MaxRows) : 0;
		return std::max(c0, c1);
	}

	int firstEnabledRow(const Slot& m)
	{
		if (!m.menuEnabled)
			return -1;
		const size_t count = rowCountOf(m);
		for (size_t i = 0; i < count; ++i)
			if (m.rowEnabled[i])
				return int(i);
		return -1;
	}

	void moveSelection(const Slot& m, int dir)
	{
		if (!m.menuEnabled)
			return;
		const int count = int(rowCountOf(m));
		if (count <= 0)
			return;
		int idx = selectedRow < 0 || selectedRow >= count ? (dir > 0 ? -1 : 0) : selectedRow;
		for (int step = 0; step < count; ++step)
		{
			idx = (idx + dir + count) % count;
			if (m.rowEnabled[idx])
			{
				selectedRow = idx;
				return;
			}
		}
	}

	void closeLocked()
	{
		activeId = -1;
		selectedRow = -1;
		isOpen = false;
	}

	bool readFixedStr(BitStream& bs, std::string& out)
	{
		char buf[MaxTextLen];
		if (!bs.Read(buf, sizeof(buf)))
			return false;
		out.assign(buf, strnlen(buf, sizeof(buf)));
		return true;
	}

	gametext::Line parseLine(std::string_view s, uint32_t defaultRgb)
	{
		std::vector<gametext::Line> lines = gametext::parse(s, defaultRgb);
		return lines.empty() ? gametext::Line {} : std::move(lines[0]);
	}

	size_t fitPrefixLen(uint8_t font, float scaleX, std::wstring_view text, float availW, std::wstring& scratch)
	{
		if (availW <= 0.0f || text.empty())
			return 0;
		size_t lo = 0, hi = text.size();
		while (lo < hi)
		{
			const size_t mid = lo + (hi - lo + 1) / 2;
			scratch.assign(text.substr(0, mid));
			if (game::measureFontText(font, scaleX, scratch.c_str()) <= availW)
				lo = mid;
			else
				hi = mid - 1;
		}
		return lo;
	}

	void drawLine(float x, float y, float scaleX, float scaleY, uint8_t font, const gametext::Line& line, uint32_t forceColor,
		uint8_t edge, uint8_t shadow, float noWrap, float maxWidthPx, std::wstring& scratch)
	{
		if (line.empty())
			return;
		float lx = x;
		const float limitX = maxWidthPx > 0.0f ? x + maxWidthPx : 0.0f;
		for (const gametext::Span& sp : line)
		{
			std::wstring_view sv = sp.text;
			float w = game::measureFontText(font, scaleX, sp.text.c_str());
			bool clipped = false;
			if (maxWidthPx > 0.0f && lx + w > limitX)
			{
				const float avail = limitX - lx;
				const size_t len = fitPrefixLen(font, scaleX, sv, avail, scratch);
				sv = sv.substr(0, len);
				clipped = true;
			}
			if (const wchar_t* trimmed = gametext::trimRightSpaces(sv, scratch))
			{
				const uint32_t col = forceColor ? forceColor : (sp.rgb | 0xFF000000);
				game::drawFontText(lx, y, scaleX, scaleY, font, OrientLeft, col, DropColor, edge, noWrap, trimmed, shadow);
			}
			if (clipped)
				break;
			lx += w;
		}
	}
}

void registerHandlers(Client& client)
{
	client.on(Rpc::InitMenu, [](BitStream& bs) {
		uint8_t menuId = 0;
		uint32_t hasTwoCols = 0, menuEnabled = 0;
		std::string title, headers[MaxCols], itemStrs[MaxCols][MaxRows];
		float x = 0.0f, y = 0.0f, col1W = 0.0f, col2W = 0.0f;
		uint32_t rowEn[MaxRows] {};
		uint8_t colCount[MaxCols] {};

		if (!bs.Read(menuId) || menuId >= MaxMenus || !bs.Read(hasTwoCols) || !readFixedStr(bs, title) || !bs.Read(x)
			|| !bs.Read(y) || !bs.Read(col1W))
			return;
		if (hasTwoCols && !bs.Read(col2W))
			return;
		if (!bs.Read(menuEnabled))
			return;
		for (size_t i = 0; i < MaxRows; ++i)
			if (!bs.Read(rowEn[i]))
				return;
		if (!readFixedStr(bs, headers[0]) || !bs.Read(colCount[0]) || colCount[0] > MaxRows)
			return;
		for (uint8_t i = 0; i < colCount[0]; ++i)
			if (!readFixedStr(bs, itemStrs[0][i]))
				return;
		if (hasTwoCols)
		{
			if (!readFixedStr(bs, headers[1]) || !bs.Read(colCount[1]) || colCount[1] > MaxRows)
				return;
			for (uint8_t i = 0; i < colCount[1]; ++i)
				if (!readFixedStr(bs, itemStrs[1][i]))
					return;
		}

		Slot slot;
		slot.initialized = true;
		slot.hasTwoColumns = hasTwoCols != 0;
		slot.menuEnabled = menuEnabled != 0;
		slot.x = x;
		slot.y = y;
		slot.colWidth[0] = std::max(0.0f, col1W);
		slot.colWidth[1] = slot.hasTwoColumns ? std::max(0.0f, col2W) : 0.0f;
		for (size_t i = 0; i < MaxRows; ++i)
			slot.rowEnabled[i] = rowEn[i] != 0;
		slot.title = parseLine(title, TitleRgb);
		for (size_t c = 0; c < MaxCols; ++c)
		{
			slot.colCount[c] = colCount[c];
			slot.colHeaders[c] = parseLine(headers[c], HeaderRgb);
			for (uint8_t r = 0; r < colCount[c]; ++r)
				slot.items[c][r] = parseLine(itemStrs[c][r], ItemRgb);
		}

		std::lock_guard lock(menuMutex);
		menus[menuId] = std::move(slot);
		if (activeId == int(menuId))
		{
			const Slot& m = menus[menuId];
			if (!m.menuEnabled || selectedRow < 0 || size_t(selectedRow) >= rowCountOf(m) || !m.rowEnabled[selectedRow])
				selectedRow = firstEnabledRow(m);
		}
	});

	client.on(Rpc::ShowMenu, [](BitStream& bs) {
		uint8_t menuId = 0;
		if (!bs.Read(menuId) || menuId >= MaxMenus)
			return;
		std::lock_guard lock(menuMutex);
		if (!menus[menuId].initialized)
			return;
		activeId = int(menuId);
		selectedRow = firstEnabledRow(menus[menuId]);
		isOpen = true;
		render::wakeWindow();
	});

	client.on(Rpc::HideMenu, [](BitStream& bs) {
		uint8_t menuId = 0;
		if (!bs.Read(menuId) || menuId >= MaxMenus)
			return;
		std::lock_guard lock(menuMutex);
		if (activeId == int(menuId))
			closeLocked();
	});
}

void reset()
{
	std::lock_guard lock(menuMutex);
	for (Slot& s : menus)
		s = {};
	closeLocked();
	swallowKey = 0;
	pendingEvents.clear();
}

std::optional<Event> takeEvent()
{
	std::lock_guard lock(menuMutex);
	if (pendingEvents.empty())
		return std::nullopt;
	const Event ev = pendingEvents.front();
	pendingEvents.pop_front();
	return ev;
}

bool active()
{
	return isOpen;
}

bool handleMessage(HWND, UINT msg, WPARAM wParam, LPARAM lParam)
{
	if ((msg == WM_ACTIVATEAPP && !wParam) || (msg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE) || msg == WM_KILLFOCUS)
	{
		swallowKey = 0;
		return false;
	}
	if (swallowKey)
	{
		if (msg == WM_KEYDOWN && !(lParam & (1 << 30)))
			swallowKey = 0;
		else
		{
			const bool isChar = msg == WM_CHAR
				&& ((swallowKey == VK_RETURN && wParam == '\r') || (swallowKey == VK_ESCAPE && wParam == 0x1B)
					|| (swallowKey == VK_BACK && wParam == '\b') || (swallowKey == VK_SPACE && wParam == ' ')
					|| (swallowKey == 'F' && (wParam == 'f' || wParam == 'F')));
			const bool isKey = (msg == WM_KEYUP || msg == WM_KEYDOWN) && wParam == swallowKey;
			if ((msg == WM_KEYUP && wParam == swallowKey) || (!isOpen && msg == WM_KEYDOWN && wParam != swallowKey))
				swallowKey = 0;
			if (isChar || isKey)
				return true;
		}
	}
	if (!isOpen || scoreboard::active())
		return false;

	if (msg == WM_KEYDOWN)
	{
		const bool repeat = (lParam & (1 << 30)) != 0;
		std::lock_guard lock(menuMutex);
		if (activeId < 0)
			return false;
		const Slot& m = menus[activeId];
		if (wParam == VK_UP)
			moveSelection(m, -1);
		else if (wParam == VK_DOWN)
			moveSelection(m, 1);
		else if ((wParam == VK_RETURN || wParam == VK_SPACE) && !repeat)
		{
			if (selectedRow >= 0 && m.menuEnabled && m.rowEnabled[selectedRow])
			{
				pendingEvents.push_back({ true, uint8_t(selectedRow) });
				closeLocked();
				swallowKey = wParam;
			}
		}
		else if ((wParam == VK_ESCAPE || wParam == VK_BACK || wParam == 'F') && !repeat)
		{
			pendingEvents.push_back({ false, 0 });
			closeLocked();
			swallowKey = wParam;
		}
		return true;
	}

	if (msg == WM_INPUT || (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST))
		return true;
	switch (msg)
	{
	case WM_SYSKEYDOWN:
		return wParam != VK_F4;
	case WM_CHAR:
	case WM_SYSCHAR:
	case WM_DEADCHAR:
	case WM_SYSDEADCHAR:
		return true;
	}
	return false;
}

void draw()
{
	if (!isOpen || scoreboard::active())
		return;
	int screenW = 0, screenH = 0;
	game::screenSize(screenW, screenH);
	if (screenW <= 0 || screenH <= 0)
		return;

	std::lock_guard lock(menuMutex);
	if (activeId < 0 || !menus[activeId].initialized)
		return;
	const Slot& m = menus[activeId];
	const float totalW = m.colWidth[0] + (m.hasTwoColumns ? m.colWidth[1] : 0.0f);
	if (totalW <= 0.0f)
		return;

	const float sx = float(screenW) / 640.0f;
	const float sy = float(screenH) / 448.0f;
	const float noWrap = float(screenW) * 2.0f;

	constexpr float PadX = 8.0f;
	constexpr float PadTop = 10.0f;
	constexpr float HeaderHeight = 18.0f;
	constexpr float RowHeight = 16.0f;
	constexpr float PadBottom = 8.0f;

	const float col0MaxW = std::max(0.0f, (m.colWidth[0] - PadX * 1.5f) * sx);
	const float col1MaxW = m.hasTwoColumns ? std::max(0.0f, (m.colWidth[1] - PadX * 1.5f) * sx) : 0.0f;

	const size_t rows = rowCountOf(m);
	const bool hasHeader = !m.colHeaders[0].empty() || (m.hasTwoColumns && !m.colHeaders[1].empty());
	const float rowsStartY = m.y + PadTop + (hasHeader ? HeaderHeight : 0.0f);
	const float boxBottom = rowsStartY + float(std::max<size_t>(1, rows)) * RowHeight + PadBottom;

	game::drawRect(m.x * sx, m.y * sy, (m.x + totalW) * sx, boxBottom * sy, BoxColor);

	static std::wstring scratch;
	const float titleY = std::max(2.0f, m.y - 11.0f) * sy;
	drawLine((m.x + PadX) * sx, titleY, 0.52f * sx, 1.10f * sy, FontGothic, m.title, 0, 2, 0, noWrap, 0.0f, scratch);

	if (hasHeader)
	{
		const float hdrY = (m.y + PadTop) * sy;
		drawLine((m.x + PadX) * sx, hdrY, 0.40f * sx, 0.62f * sy, FontMenu, m.colHeaders[0], 0, 1, 0, noWrap, col0MaxW, scratch);
		if (m.hasTwoColumns)
			drawLine((m.x + m.colWidth[0] + PadX) * sx, hdrY, 0.40f * sx, 0.62f * sy, FontMenu, m.colHeaders[1], 0, 1, 0, noWrap, col1MaxW,
				scratch);
	}

	for (size_t r = 0; r < rows; ++r)
	{
		const float rowTop = rowsStartY + float(r) * RowHeight;
		const bool isSel = int(r) == selectedRow;
		if (isSel)
			game::drawRect((m.x + 2.0f) * sx, rowTop * sy, (m.x + totalW - 2.0f) * sx, (rowTop + RowHeight) * sy, HighlightBarColor);
		const bool enabled = m.menuEnabled && m.rowEnabled[r];
		const uint32_t forceColor = !enabled ? DisabledColor : isSel ? SelectedColor : 0u;
		const float textY = (rowTop + 2.0f) * sy;
		drawLine((m.x + PadX) * sx, textY, 0.40f * sx, 0.60f * sy, FontSubtitles, m.items[0][r], forceColor, 1, 0, noWrap, col0MaxW, scratch);
		if (m.hasTwoColumns)
			drawLine((m.x + m.colWidth[0] + PadX) * sx, textY, 0.40f * sx, 0.60f * sy, FontSubtitles, m.items[1][r], forceColor, 1, 0, noWrap,
				col1MaxW, scratch);
	}
}
}
