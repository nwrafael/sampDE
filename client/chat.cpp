// SA-MP 0.3.7 chat: look and keys follow the original client.
#include "chat.hpp"

#include "encoding.hpp"
#include "log.hpp"
#include "menu.hpp"
#include "objectselect.hpp"
#include "render.hpp"
#include "scoreboard.hpp"
#include "textdraw.hpp"

#include <imgui.h>
#include <imgui_impl_win32.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string_view>
#include <utility>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace sampde::chat
{
namespace
{
	constexpr size_t MaxLines = MaxHistoryLines;
	constexpr size_t MaxWireInput = 128;
	constexpr size_t MaxUtf8Input = 512;

	struct Line
	{
		std::string text;
		ImU32 color;
		char timestamp[12];
		std::vector<TextSpan> spans;
		WrapCache wrapCache {};
	};

	struct ChatlogHandle
	{
		std::mutex mutex;
		FILE* file = nullptr;
		bool opened = false;

		void writeLine(const char* timestamp, const std::string& text)
		{
			std::lock_guard lock(mutex);
			if (!opened)
			{
				opened = true;
				const auto dir = userDir();
				if (!dir.empty())
					_wfopen_s(&file, (dir / L"chatlog.txt").c_str(), L"wt");
			}
			if (file)
			{
				std::fprintf(file, "%s%s\n", timestamp, text.c_str());
				std::fflush(file);
			}
		}

		void close()
		{
			std::lock_guard lock(mutex);
			if (file)
			{
				std::fclose(file);
				file = nullptr;
			}
			opened = false;
		}

		~ChatlogHandle()
		{
			close();
		}
	};

	std::deque<Line> lines;
	std::vector<std::string> outgoing;
	std::vector<std::string> history;
	ScrollState scrollState {};
	std::atomic<DisplayMode> displayMode { DisplayMode::Normal };
	int fontSize = 0;
	std::string fontFace = "Arial";
	int fontWeight = 0; // 0 = bold, 1 = normal
	bool showTimestamp = false;
	float baseFontSize = 20.0f;
	ChatlogHandle chatlog;
	std::atomic<bool> open;
	bool focusInput, swallowChar;
	WPARAM swallowKey; // key whose WM_CHAR/WM_KEYUP still belong to the chat after it closed
	std::array<bool, 256> mutedKeys {}; // keys pressed inside chat: swallow their WM_KEYUP too so e.g. 'C' never triggers crouch
	std::atomic<ULONGLONG> lastGameTick;
	// Cached chat viewport rectangle in client coordinates for mouse-wheel hit testing.
	float chatRectLeft = 0.0f, chatRectTop = 0.0f, chatRectRight = 0.0f, chatRectBottom = 0.0f;
	bool scrollbarDragging = false;
	float scrollbarDragGrabOffset = 0.0f;

	// The game stops ticking while paused or loading.
	bool gameActive()
	{
		return GetTickCount64() - lastGameTick < 250;
	}

	// Esc opens the pause menu, but the game keeps ticking through its transition: hide right away.
	ULONGLONG hiddenByEscAt;
	bool pauseSeen;

	bool hiddenByEsc()
	{
		if (!hiddenByEscAt)
			return false;
		if (!gameActive())
			pauseSeen = true;
		else if (pauseSeen || GetTickCount64() - hiddenByEscAt > 2000)
			hiddenByEscAt = 0;
		return hiddenByEscAt != 0;
	}

	void close(WPARAM key)
	{
		open = false;
		swallowChar = false;
		scrollbarDragging = false;
		// Only while the key is still held: its WM_KEYUP may already have gone by (fast typists, injected input).
		swallowKey = GetAsyncKeyState(int(key)) & 0x8000 ? key : 0;
		render::wakeWindow();
	}
	int historyIndex = -1;
	char input[MaxUtf8Input];
	ImFont* font;
	uint64_t fontGeneration = 0;

	void openInput()
	{
		open = focusInput = true;
		input[0] = 0;
		ImGui::GetIO().ClearInputKeys();
	}

	ImU32 fromRgba(uint32_t rgba)
	{
		return IM_COL32(rgba >> 24, (rgba >> 16) & 0xFF, (rgba >> 8) & 0xFF, 0xFF);
	}

	bool parseColor(std::string_view s, size_t at, ImU32& out)
	{
		uint32_t rgb = 0;
		if (!parseHexColor6(s, at, rgb))
			return false;
		out = IM_COL32(rgb >> 16, (rgb >> 8) & 0xFF, rgb & 0xFF, 0xFF);
		return true;
	}

	std::vector<TextSpan> buildSpans(std::string_view s, ImU32 baseColor)
	{
		std::vector<TextSpan> spans;
		ImU32 color = baseColor;
		size_t start = 0;
		for (size_t i = 0; i <= s.size(); ++i)
		{
			ImU32 next = 0;
			if (i < s.size() && !parseColor(s, i, next))
				continue;
			if (i > start)
			{
				const size_t off = std::min<size_t>(start, UINT16_MAX);
				const size_t len = std::min<size_t>(i - start, UINT16_MAX);
				spans.push_back(TextSpan { static_cast<uint16_t>(off), static_cast<uint16_t>(len), color });
			}
			if (i < s.size())
			{
				color = next;
				i += 7;
				start = i + 1;
			}
		}
		return spans;
	}

	// Trims a UTF-8 buffer in-place at a codepoint boundary so its CP1252 wire length <= MaxWireInput.
	void enforceCp1252Limit(ImGuiInputTextCallbackData* data)
	{
		if (data->BufTextLen <= 0)
			return;
		const std::string_view cur(data->Buf, size_t(data->BufTextLen));
		if (encoding::utf8ToCp1252(cur).size() <= MaxWireInput)
			return;
		size_t keepBytes = cur.size();
		while (keepBytes > 0)
		{
			// Step back to previous UTF-8 codepoint boundary.
			--keepBytes;
			while (keepBytes > 0 && (static_cast<unsigned char>(cur[keepBytes]) & 0xC0u) == 0x80u)
				--keepBytes;
			if (encoding::utf8ToCp1252(cur.substr(0, keepBytes)).size() <= MaxWireInput)
				break;
		}
		data->DeleteChars(int(keepBytes), data->BufTextLen - int(keepBytes));
	}

	float drawFontSize()
	{
		return std::max(10.0f, std::round(baseFontSize + fontSize * 2.0f * (baseFontSize / 20.0f)));
	}

	void drawTextSpan(ImDrawList* dl, float size, ImVec2 pos, ImU32 color, bool outline, const char* begin, const char* end)
	{
		if (outline)
		{
			for (const ImVec2 d : { ImVec2(-1, 0), ImVec2(1, 0), ImVec2(0, -1), ImVec2(0, 1) })
				dl->AddText(font, size, ImVec2(pos.x + d.x, pos.y + d.y), IM_COL32(0, 0, 0, 0xFF), begin, end);
		}
		else
		{
			dl->AddText(font, size, ImVec2(pos.x + 1.0f, pos.y + 1.0f), IM_COL32(0, 0, 0, 0xC0), begin, end);
		}
		dl->AddText(font, size, pos, color, begin, end);
	}

	void drawVisualRow(ImDrawList* dl, float size, ImVec2 pos, const Line& line, const std::vector<TextSpan>& segs,
		float timestampWidth, bool drawTimestamp, bool outline)
	{
		if (drawTimestamp && showTimestamp)
		{
			drawTextSpan(dl, size, pos, line.color, outline, line.timestamp, nullptr);
			pos.x += timestampWidth;
		}
		const std::string& s = line.text;
		for (const TextSpan& sp : segs)
		{
			const char* begin = s.data() + sp.offset;
			const char* end = begin + sp.len;
			drawTextSpan(dl, size, pos, sp.color, outline, begin, end);
			pos.x += sp.width;
		}
	}

	void send()
	{
		if (input[0])
		{
			std::string wire = encoding::utf8ToCp1252(input);
			if (wire.size() > MaxWireInput)
				wire.resize(MaxWireInput);
			outgoing.emplace_back(std::move(wire));
			history.emplace_back(input);
		}
		input[0] = 0;
		scrollState.scrollToBottom();
		close(VK_RETURN);
		historyIndex = -1;
	}

	int onInputEvent(ImGuiInputTextCallbackData* data)
	{
		if (data->EventFlag == ImGuiInputTextFlags_CallbackEdit)
		{
			enforceCp1252Limit(data);
			return 0;
		}
		if (data->EventFlag != ImGuiInputTextFlags_CallbackHistory || history.empty())
			return 0;
		if (data->EventKey == ImGuiKey_UpArrow)
			historyIndex = historyIndex < 0 ? int(history.size()) - 1 : std::max(historyIndex - 1, 0);
		else if (historyIndex >= 0 && ++historyIndex >= int(history.size()))
			historyIndex = -1;
		data->DeleteChars(0, data->BufTextLen);
		if (historyIndex >= 0)
			data->InsertChars(0, history[historyIndex].c_str());
		return 0;
	}
}

std::filesystem::path userDir()
{
	static const std::filesystem::path dir = [] {
		wchar_t docs[MAX_PATH];
		if (FAILED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, SHGFP_TYPE_CURRENT, docs)))
			return std::filesystem::path {};
		std::filesystem::path p = std::filesystem::path(docs) / L"Rockstar Games" / L"GTA San Andreas Definitive Edition" / L"SAMP";
		std::error_code ec;
		std::filesystem::create_directories(p, ec);
		return p;
	}();
	return dir;
}

void setPageSize(int size)
{
	std::lock_guard lock(render::uiMutex);
	scrollState.setPageSize(size_t(std::clamp(size, int(MinPageSize), int(MaxPageSize))));
}

void setFontSize(int size)
{
	std::lock_guard lock(render::uiMutex);
	fontSize = std::clamp(size, -3, 5);
}

void setFontStyle(std::string face, int weight)
{
	std::lock_guard lock(render::uiMutex);
	if (!face.empty())
		fontFace = std::move(face);
	fontWeight = (weight == 1) ? 1 : 0;
}

void setTimestamp(bool enabled)
{
	std::lock_guard lock(render::uiMutex);
	showTimestamp = enabled;
}

bool toggleTimestamp()
{
	std::lock_guard lock(render::uiMutex);
	return showTimestamp = !showTimestamp;
}

void add(std::string text, uint32_t rgba)
{
	SYSTEMTIME t;
	GetLocalTime(&t);
	const ImU32 baseCol = fromRgba(rgba);
	std::string utf8Text = encoding::cp1252ToUtf8(text);
	char ts[12] {};
	std::snprintf(ts, sizeof(ts), "[%02u:%02u:%02u] ", t.wHour, t.wMinute, t.wSecond);
	std::vector<TextSpan> spans = buildSpans(utf8Text, baseCol);
	const std::string plainText = plainTextFromSpans(utf8Text, spans);

	// Perform disk I/O outside render::uiMutex so Present never stalls on chatlog writes.
	chatlog.writeLine(ts, plainText);

	Line line { std::move(utf8Text), baseCol, {}, std::move(spans) };
	std::memcpy(line.timestamp, ts, sizeof(ts));
	{
		std::lock_guard lock(render::uiMutex);
		lines.push_back(std::move(line));
		if (lines.size() > MaxLines)
			lines.pop_front();
		scrollState.onLineAdded(MaxLines);
	}
}

void shutdown()
{
	chatlog.close();
}

std::vector<std::string> takeOutgoing()
{
	std::lock_guard lock(render::uiMutex);
	return std::exchange(outgoing, {});
}

void loadFont(float screenHeight)
{
	++fontGeneration;
	char winDir[MAX_PATH];
	const UINT winLen = GetWindowsDirectoryA(winDir, MAX_PATH);
	baseFontSize = std::max(14.0f, std::round(screenHeight / 1080.0f * 20.0f));
	auto& io = ImGui::GetIO();
	ImFontConfig cfg;
	cfg.Flags |= ImFontFlags_NoLoadError;
	auto tryLoadFile = [&](const char* path) -> bool {
		const DWORD attr = GetFileAttributesA(path);
		if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY))
			if ((font = io.Fonts->AddFontFromFileTTF(path, baseFontSize, &cfg)))
				return true;
		return false;
	};
	auto tryLoadWinFont = [&](const char* filename) -> bool {
		if (winLen == 0 || winLen >= MAX_PATH || !filename || !filename[0])
			return false;
		if ((filename[0] != '\0' && filename[1] == ':') || filename[0] == '\\' || filename[0] == '/')
			return tryLoadFile(filename);
		char path[MAX_PATH];
		std::snprintf(path, sizeof(path), "%s\\Fonts\\%s", winDir, filename);
		return tryLoadFile(path);
	};

	const bool wantNormal = fontWeight == 1;
	if (!fontFace.empty())
	{
		HKEY key = nullptr;
		if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Fonts", 0, KEY_READ, &key) == ERROR_SUCCESS)
		{
			auto ieqPrefix = [](std::string_view valueName, std::string_view prefix) {
				if (valueName.size() < prefix.size())
					return false;
				for (size_t i = 0; i < prefix.size(); ++i)
					if (std::tolower(static_cast<unsigned char>(valueName[i])) != std::tolower(static_cast<unsigned char>(prefix[i])))
						return false;
				return valueName.size() == prefix.size() || valueName[prefix.size()] == ' ';
			};
			auto hasWord = [](std::string_view s, std::string_view word) {
				if (s.size() < word.size())
					return false;
				for (size_t i = 0; i + word.size() <= s.size(); ++i)
				{
					bool ok = true;
					for (size_t j = 0; j < word.size(); ++j)
						if (std::tolower(static_cast<unsigned char>(s[i + j])) != std::tolower(static_cast<unsigned char>(word[j])))
						{
							ok = false;
							break;
						}
					if (ok)
						return true;
				}
				return false;
			};

			auto iequals = [](std::string_view a, std::string_view b) {
				if (a.size() != b.size())
					return false;
				for (size_t i = 0; i < a.size(); ++i)
					if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
						return false;
				return true;
			};
			auto istartsWith = [](std::string_view s, std::string_view prefix) {
				if (s.size() < prefix.size())
					return false;
				for (size_t i = 0; i < prefix.size(); ++i)
					if (std::tolower(static_cast<unsigned char>(s[i])) != std::tolower(static_cast<unsigned char>(prefix[i])))
						return false;
				return true;
			};
			auto isExactRegular = [&](std::string_view suffix) {
				return suffix.empty()
					|| istartsWith(suffix, " (")
					|| iequals(suffix, " Regular")
					|| istartsWith(suffix, " Regular (");
			};
			auto isExactBold = [&](std::string_view suffix) {
				return iequals(suffix, " Bold") || istartsWith(suffix, " Bold (");
			};

			std::string exactBold, exactRegular, fallbackMatch;
			char nameBuf[256];
			BYTE dataBuf[MAX_PATH];
			for (DWORD idx = 0;; ++idx)
			{
				DWORD nameLen = sizeof(nameBuf);
				DWORD dataLen = sizeof(dataBuf) - 1;
				DWORD type = 0;
				const LONG rc = RegEnumValueA(key, idx, nameBuf, &nameLen, nullptr, &type, dataBuf, &dataLen);
				if (rc == ERROR_NO_MORE_ITEMS)
					break;
				if (rc != ERROR_SUCCESS)
					continue;
				if (type != REG_SZ || dataLen == 0)
					continue;
				dataBuf[dataLen] = '\0';
				const std::string_view vname(nameBuf, nameLen);
				if (!ieqPrefix(vname, fontFace))
					continue;
				const std::string_view suffix = vname.substr(fontFace.size());
				if (hasWord(suffix, "italic") || hasWord(suffix, "oblique"))
					continue;
				const char* file = reinterpret_cast<const char*>(dataBuf);
				if (isExactBold(suffix))
				{
					if (exactBold.empty())
						exactBold = file;
				}
				else if (isExactRegular(suffix))
				{
					if (exactRegular.empty())
						exactRegular = file;
				}
				else if (fallbackMatch.empty())
				{
					fallbackMatch = file;
				}
			}
			RegCloseKey(key);

			const std::string& first = wantNormal ? exactRegular : exactBold;
			const std::string& second = wantNormal ? exactBold : exactRegular;
			if (!first.empty() && tryLoadWinFont(first.c_str()))
				return;
			if (!second.empty() && tryLoadWinFont(second.c_str()))
				return;
			if (!fallbackMatch.empty() && tryLoadWinFont(fallbackMatch.c_str()))
				return;
		}
	}

	if (winLen > 0 && winLen < MAX_PATH)
	{
		const char* const boldOrder[] = { "arialbd.ttf", "arial.ttf", "tahomabd.ttf", "tahoma.ttf" };
		const char* const normalOrder[] = { "arial.ttf", "arialbd.ttf", "tahoma.ttf", "tahomabd.ttf" };
		for (const char* name : (wantNormal ? normalOrder : boldOrder))
			if (tryLoadWinFont(name))
				return;
	}
	cfg.SizePixels = baseFontSize;
	font = io.Fonts->AddFontDefault(&cfg);
}

bool paused()
{
	return hiddenByEsc() || !gameActive();
}

void draw()
{
	const bool hidden = hiddenByEsc(); // also runs while paused, to see the pause
	// A long load (LOAD_SCENE, model loads) also stops the game ticking: keep the input open through it.
	if (hidden)
		open = false, scrollbarDragging = false;
	if (!gameActive() || hidden)
		return;
	const ImVec2 screen = ImGui::GetIO().DisplaySize;
	const ImVec2 origin(screen.x * 0.0234f, screen.y * 0.0093f);
	const float size = drawFontSize();
	const float lineHeight = size + 2.0f;
	const float chatHeight = float(scrollState.pageSize) * lineHeight;
	const float chatWidth = std::max(screen.x * 0.38f, 480.0f);
	chatRectLeft = std::max(0.0f, origin.x - 24.0f);
	chatRectTop = origin.y;
	chatRectRight = origin.x + chatWidth;
	chatRectBottom = origin.y + chatHeight;

	auto* dl = ImGui::GetForegroundDrawList();
	const DisplayMode curMode = displayMode.load(std::memory_order_acquire);

	if (curMode != DisplayMode::Hidden)
	{
		const bool outline = (curMode == DisplayMode::Normal);
		const size_t count = scrollState.visibleCount();
		const size_t first = scrollState.firstVisibleIndex();
		struct VisualRow
		{
			const Line* line;
			const std::vector<TextSpan>* segs;
			float timestampWidth;
			bool drawTimestamp;
		};
		static std::vector<VisualRow> visualRows;
		visualRows.clear();
		const WrapCacheKey cacheKey { chatWidth, size, fontGeneration, showTimestamp };
		const auto measure = [size](const char* begin, const char* end) {
			return font->CalcTextSizeA(size, FLT_MAX, 0, begin, end).x;
		};
		for (size_t i = 0; i < count; ++i)
		{
			Line& line = lines[first + i];
			line.wrapCache.updateIfNeeded(line.text, line.spans, line.timestamp, cacheKey, measure);
			const WrappedLines& wrapped = line.wrapCache.wrapped;
			visualRows.push_back(VisualRow { &line, &wrapped.line1, line.wrapCache.timestampWidth, true });
			if (wrapped.hasLine2())
				visualRows.push_back(VisualRow { &line, &wrapped.line2, 0.0f, false });
		}
		const size_t rowStart = visualRows.size() > scrollState.pageSize
			? visualRows.size() - scrollState.pageSize
			: 0;
		for (size_t r = rowStart; r < visualRows.size(); ++r)
		{
			const VisualRow& row = visualRows[r];
			drawVisualRow(dl, size, ImVec2(origin.x, origin.y + float(r - rowStart) * lineHeight),
				*row.line, *row.segs, row.timestampWidth, row.drawTimestamp, outline);
		}

		// SA-MP-style vertical scrollbar beside the chat when scrollable and (input open or scrolled up).
		if (scrollState.isScrollable() && (open || !scrollState.atBottom()))
		{
			const float scale = screen.y / 1080.0f;
			const float barW = std::clamp(std::round(14.0f * scale), 12.0f, 18.0f);
			const float barX = std::max(4.0f, origin.x - barW - std::round(6.0f * scale));
			const float barY = origin.y;
			const float barH = std::max(chatHeight, barW * 3.0f + 16.0f);
			const float btnH = barW;
			const float trackTop = barY + btnH;
			const float trackBottom = barY + barH - btnH;
			const float trackH = std::max(1.0f, trackBottom - trackTop);

			const float visibleFrac = float(scrollState.pageSize) / float(std::max<size_t>(1, scrollState.totalLines));
			const float thumbH = std::clamp(std::round(trackH * visibleFrac), std::max(16.0f, barW), trackH);
			const float travel = std::max(0.0f, trackH - thumbH);
			float thumbY = trackTop + scrollState.thumbTopRatio() * travel;

			bool upHovered = false, downHovered = false, thumbHovered = false;
			if (open)
			{
				const ImVec2 mouse = ImGui::GetIO().MousePos;
				const bool mouseDown = ImGui::GetIO().MouseDown[0];
				const bool mouseClicked = ImGui::IsMouseClicked(0);
				const bool inBar = mouse.x >= barX && mouse.x <= barX + barW && mouse.y >= barY && mouse.y <= barY + barH;
				upHovered = inBar && mouse.y < trackTop;
				downHovered = inBar && mouse.y >= trackBottom;
				thumbHovered = inBar && mouse.y >= thumbY && mouse.y <= thumbY + thumbH;

				if (!mouseDown)
					scrollbarDragging = false;
				if (mouseClicked && inBar)
				{
					if (upHovered)
						scrollState.scrollByLines(1);
					else if (downHovered)
						scrollState.scrollByLines(-1);
					else if (thumbHovered)
					{
						scrollbarDragging = true;
						scrollbarDragGrabOffset = mouse.y - thumbY;
					}
					else if (mouse.y < thumbY)
						scrollState.pageUp();
					else if (mouse.y > thumbY + thumbH)
						scrollState.pageDown();
				}
				if (scrollbarDragging && mouseDown && travel > 0.0f)
				{
					const float newTop = std::clamp(mouse.y - scrollbarDragGrabOffset - trackTop, 0.0f, travel);
					scrollState.setFromThumbRatio(newTop / travel);
				}
				thumbY = trackTop + scrollState.thumbTopRatio() * travel;
			}
			else
			{
				scrollbarDragging = false;
			}

			const ImU32 trackBg = IM_COL32(0x10, 0x10, 0x14, 0xB8);
			const ImU32 borderCol = IM_COL32(0x90, 0x90, 0x98, 0xCC);
			const ImU32 btnBg = IM_COL32(0x28, 0x28, 0x30, 0xDC);
			const ImU32 btnHover = IM_COL32(0x48, 0x48, 0x54, 0xEE);
			const ImU32 arrowCol = IM_COL32(0xE8, 0xE8, 0xEC, 0xFF);
			const ImU32 thumbCol = scrollbarDragging
				? IM_COL32(0xC8, 0xC8, 0xD2, 0xF0)
				: (thumbHovered ? IM_COL32(0xA8, 0xA8, 0xB4, 0xE8) : IM_COL32(0x78, 0x78, 0x84, 0xDC));

			// Track
			dl->AddRectFilled(ImVec2(barX, barY), ImVec2(barX + barW, barY + barH), trackBg);
			dl->AddRect(ImVec2(barX, barY), ImVec2(barX + barW, barY + barH), borderCol);

			// Up button + triangle
			dl->AddRectFilled(ImVec2(barX + 1.0f, barY + 1.0f), ImVec2(barX + barW - 1.0f, trackTop), upHovered ? btnHover : btnBg);
			dl->AddTriangleFilled(
				ImVec2(barX + barW * 0.5f, barY + btnH * 0.28f),
				ImVec2(barX + barW * 0.22f, barY + btnH * 0.72f),
				ImVec2(barX + barW * 0.78f, barY + btnH * 0.72f),
				arrowCol);

			// Down button + triangle
			dl->AddRectFilled(ImVec2(barX + 1.0f, trackBottom), ImVec2(barX + barW - 1.0f, barY + barH - 1.0f), downHovered ? btnHover : btnBg);
			dl->AddTriangleFilled(
				ImVec2(barX + barW * 0.5f, trackBottom + btnH * 0.72f),
				ImVec2(barX + barW * 0.22f, trackBottom + btnH * 0.28f),
				ImVec2(barX + barW * 0.78f, trackBottom + btnH * 0.28f),
				arrowCol);

			// Thumb
			dl->AddRectFilled(ImVec2(barX + 2.0f, thumbY + 1.0f), ImVec2(barX + barW - 2.0f, thumbY + thumbH - 1.0f), thumbCol, 1.0f);
		}
	}

	if (!open)
		return;
	ImGui::SetNextWindowPos(ImVec2(origin.x, origin.y + chatHeight + 4.0f));
	ImGui::SetNextWindowSize(ImVec2(screen.x * 0.32f, 0));
	ImGui::PushFont(font, size);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
	ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0xA0));
	ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(0xFF, 0xFF, 0xFF, 0xFF));
	ImGui::Begin("##chatinput", nullptr,
		ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove);
	if (focusInput)
		ImGui::SetKeyboardFocusHere(), focusInput = false;
	ImGui::SetNextItemWidth(-1);
	if (ImGui::InputText("##text", input, sizeof(input),
			ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackHistory | ImGuiInputTextFlags_CallbackEdit, onInputEvent))
		send();
	else if (open && !ImGui::IsItemActive() && !scrollbarDragging && !ImGui::IsMouseDown(0))
		focusInput = true;
	ImGui::End();
	ImGui::PopStyleColor(2);
	ImGui::PopStyleVar(3);
	ImGui::PopFont();
}

bool handleMessage(HWND window, UINT msg, WPARAM wParam, LPARAM lParam)
{
	if ((msg == WM_ACTIVATEAPP && !wParam) || (msg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE) || msg == WM_KILLFOCUS)
	{
		swallowKey = 0;
		swallowChar = false;
		scrollbarDragging = false;
		mutedKeys.fill(false);
		return false;
	}
	if (msg == WM_SETFOCUS || (msg == WM_ACTIVATE && LOWORD(wParam) != WA_INACTIVE))
	{
		if (open)
			focusInput = true;
		return false;
	}
	if ((msg == WM_KEYUP || msg == WM_SYSKEYUP) && wParam < mutedKeys.size() && mutedKeys[wParam])
	{
		mutedKeys[wParam] = false;
		if (open)
			ImGui_ImplWin32_WndProcHandler(window, msg, wParam, lParam);
		return true;
	}
	if (swallowKey)
	{
		if (msg == WM_KEYDOWN && !(lParam & (1 << 30)))
			swallowKey = 0;
		else
		{
			const bool related = (msg == WM_CHAR && ((swallowKey == VK_RETURN && wParam == '\r') || (swallowKey == VK_ESCAPE && wParam == 0x1B)))
				|| ((msg == WM_KEYUP || msg == WM_KEYDOWN) && wParam == swallowKey);
			if (msg == WM_KEYUP && wParam == swallowKey)
				swallowKey = 0;
			if (related)
				return true;
		}
	}

	const bool canScrollChat = displayMode.load(std::memory_order_acquire) != DisplayMode::Hidden
		&& !paused() && !scoreboard::active() && !menu::active();

	// PageUp / PageDown work both when chat input is open and closed (matches samp.dll 0x10061360).
	if (msg == WM_KEYDOWN && (wParam == VK_PRIOR || wParam == VK_NEXT) && canScrollChat)
	{
		if (wParam == VK_PRIOR)
			scrollState.pageUp();
		else
			scrollState.pageDown();
		if (wParam < mutedKeys.size())
			mutedKeys[wParam] = true;
		return true;
	}

	// End jumps back to newest messages (when closed, or when open with Ctrl or empty input).
	if (msg == WM_KEYDOWN && wParam == VK_END && canScrollChat)
	{
		const bool ctrlHeld = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
		if (!open || ctrlHeld || input[0] == '\0')
		{
			scrollState.scrollToBottom();
			if (!open)
			{
				if (wParam < mutedKeys.size())
					mutedKeys[wParam] = true;
				return true;
			}
		}
	}

	// Mouse wheel scrolls chat when input is open, or when cursor hovers over the chat area.
	if (msg == WM_MOUSEWHEEL && canScrollChat)
	{
		bool overChat = false;
		if (!open && chatRectRight > chatRectLeft && chatRectBottom > chatRectTop)
		{
			POINT pt { int(static_cast<short>(LOWORD(lParam))), int(static_cast<short>(HIWORD(lParam))) };
			ScreenToClient(window, &pt);
			overChat = float(pt.x) >= chatRectLeft && float(pt.x) <= chatRectRight
				&& float(pt.y) >= chatRectTop && float(pt.y) <= chatRectBottom;
		}
		if (open || overChat)
		{
			UINT wheelLines = 3;
			SystemParametersInfoA(SPI_GETWHEELSCROLLLINES, 0, &wheelLines, 0);
			const int step = std::clamp(int(wheelLines), 1, 10);
			const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
			const int notches = delta >= 0 ? std::max(1, delta / WHEEL_DELTA) : std::min(-1, delta / WHEEL_DELTA);
			scrollState.scrollByLines(notches * step);
			return true;
		}
	}

	// Open chat input on T, F6, or ` (~ / VK_OEM_3), matching samp.dll WM_KEYUP(VK_F6) + WM_CHAR('t'/'T'/'`').
	if (msg == WM_KEYDOWN && !open && (wParam == 'T' || wParam == VK_F6 || wParam == VK_OEM_3))
	{
		const bool modifierHeld = (wParam == 'T' || wParam == VK_OEM_3)
			&& (((GetKeyState(VK_CONTROL) & 0x8000) != 0) || ((GetKeyState(VK_MENU) & 0x8000) != 0));
		if (modifierHeld)
			return false;
		const bool isPaused = paused();
		const bool sbActive = scoreboard::active();
		const bool menuActive = menu::active();
		if (isPaused || sbActive || menuActive)
		{
			if (!(lParam & (1 << 30)))
				log("chat: open key 0x%X ignored (open=%d paused=%d sb=%d menu=%d)",
					unsigned(wParam), int(open.load()), int(isPaused), int(sbActive), int(menuActive));
			return false;
		}
		openInput();
		swallowChar = (wParam == 'T' || wParam == VK_OEM_3);
		if (wParam < mutedKeys.size())
			mutedKeys[wParam] = true;
		return true;
	}
	if (!open)
	{
		// While paused the resume itself brings the chat back; a second Esc before the pause cancels the menu.
		if (msg == WM_KEYDOWN && wParam == VK_ESCAPE && !(lParam & (1 << 30)) && gameActive() && !scoreboard::active() && !textdraw::selecting() && !objectselect::active() && !menu::active())
			hiddenByEscAt = hiddenByEscAt ? 0 : GetTickCount64(), pauseSeen = false;
		return false;
	}
	if (msg == WM_CHAR && swallowChar)
	{
		swallowChar = false;
		if (wParam == 't' || wParam == 'T' || wParam == '`' || wParam == '~')
			return true;
	}
	if (msg == WM_KEYDOWN && (wParam == VK_ESCAPE || wParam == VK_F6))
	{
		close(wParam);
		if (wParam < mutedKeys.size())
			mutedKeys[wParam] = true;
		return true;
	}
	if (msg != WM_INPUT)
		ImGui_ImplWin32_WndProcHandler(window, msg, wParam, lParam);
	if (msg == WM_INPUT || (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST))
		return true;
	// Key releases for keys held BEFORE chat opened still reach the game so movement keys don't get stuck;
	// keys pressed WHILE chat is open are recorded in mutedKeys so their WM_KEYUP never leaks (e.g. 'C' crouch).
	switch (msg)
	{
	case WM_KEYDOWN:
		if (wParam < mutedKeys.size())
			mutedKeys[wParam] = true;
		return true;
	case WM_CHAR:
	case WM_SYSCHAR:
	case WM_DEADCHAR:
	case WM_SYSDEADCHAR:
		return true;
	case WM_SYSKEYDOWN:
		if (wParam != VK_F4 && wParam < mutedKeys.size())
			mutedKeys[wParam] = true;
		return wParam != VK_F4;
	}
	return false;
}

void gameTick()
{
	lastGameTick = GetTickCount64();
}

bool inputOpen()
{
	return open;
}

DisplayMode mode()
{
	return displayMode.load(std::memory_order_acquire);
}

DisplayMode cycleMode()
{
	const DisplayMode next = nextDisplayMode(displayMode.load(std::memory_order_acquire));
	displayMode.store(next, std::memory_order_release);
	return next;
}

void scrollToBottom()
{
	std::lock_guard lock(render::uiMutex);
	scrollState.scrollToBottom();
}
}
