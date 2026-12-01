// SA-MP 0.3.7 chat: look and keys follow the original client.
#include "chat.hpp"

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
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <utility>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace sampde::chat
{
namespace
{
	constexpr size_t MaxLines = 100;
	constexpr size_t MaxInput = 128;

	struct Line
	{
		std::string text;
		ImU32 color;
		char timestamp[12];
	};

	std::deque<Line> lines;
	std::vector<std::string> outgoing;
	std::vector<std::string> history;
	size_t scroll;
	size_t pageSize = 10;
	int fontSize = 0;
	bool showTimestamp = false;
	float baseFontSize = 20.0f;
	FILE* chatlogFile = nullptr;
	bool chatlogOpened = false;
	std::atomic<bool> open;
	bool focusInput, swallowChar;
	WPARAM swallowKey; // key whose WM_CHAR/WM_KEYUP still belong to the chat after it closed
	std::atomic<ULONGLONG> lastGameTick;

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

	UINT mutedButtons; // pressed while typing: their releases must not reach the game either

	UINT buttonBit(UINT msg, WPARAM wParam)
	{
		switch (msg)
		{
		case WM_LBUTTONDOWN:
		case WM_LBUTTONUP:
		case WM_LBUTTONDBLCLK:
			return 1;
		case WM_RBUTTONDOWN:
		case WM_RBUTTONUP:
		case WM_RBUTTONDBLCLK:
			return 2;
		case WM_MBUTTONDOWN:
		case WM_MBUTTONUP:
		case WM_MBUTTONDBLCLK:
			return 4;
		case WM_XBUTTONDOWN:
		case WM_XBUTTONUP:
		case WM_XBUTTONDBLCLK:
			return HIWORD(wParam) == XBUTTON1 ? 8 : 16;
		}
		return 0;
	}

	bool buttonUp(UINT msg)
	{
		return msg == WM_LBUTTONUP || msg == WM_RBUTTONUP || msg == WM_MBUTTONUP || msg == WM_XBUTTONUP;
	}

	void close(WPARAM key)
	{
		open = false;
		// Only while the key is still held: its WM_KEYUP may already have gone by (fast typists, injected input).
		swallowKey = GetAsyncKeyState(int(key)) & 0x8000 ? key : 0;
	}
	int historyIndex = -1;
	char input[MaxInput + 1];
	ImFont* font;

	// T pressed while the game was still resuming from the pause menu.
	ULONGLONG openRequestedAt;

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

	bool parseColor(const std::string& s, size_t at, ImU32& out)
	{
		if (at + 8 > s.size() || s[at] != '{' || s[at + 7] != '}')
			return false;
		const std::string hex = s.substr(at + 1, 6);
		char* end;
		const unsigned long rgb = std::strtoul(hex.c_str(), &end, 16);
		if (end != hex.c_str() + hex.size())
			return false;
		out = IM_COL32(rgb >> 16, (rgb >> 8) & 0xFF, rgb & 0xFF, 0xFF);
		return true;
	}

	void openChatlog()
	{
		if (chatlogOpened)
			return;
		chatlogOpened = true;
		const auto dir = userDir();
		if (!dir.empty())
			_wfopen_s(&chatlogFile, (dir / L"chatlog.txt").c_str(), L"wt");
	}

	float drawFontSize()
	{
		return std::max(10.0f, std::round(baseFontSize + fontSize * 2.0f * (baseFontSize / 20.0f)));
	}

	void outlined(ImDrawList* dl, float size, ImVec2 pos, ImU32 color, const char* begin, const char* end)
	{
		for (const ImVec2 d : { ImVec2(-1, 0), ImVec2(1, 0), ImVec2(0, -1), ImVec2(0, 1) })
			dl->AddText(font, size, ImVec2(pos.x + d.x, pos.y + d.y), IM_COL32(0, 0, 0, 0xFF), begin, end);
		dl->AddText(font, size, pos, color, begin, end);
	}

	void drawLine(ImDrawList* dl, float size, ImVec2 pos, const Line& line)
	{
		if (showTimestamp)
		{
			outlined(dl, size, pos, line.color, line.timestamp, nullptr);
			pos.x += font->CalcTextSizeA(size, FLT_MAX, 0, line.timestamp).x;
		}
		ImU32 color = line.color;
		const std::string& s = line.text;
		size_t start = 0;
		for (size_t i = 0; i <= s.size(); ++i)
		{
			ImU32 next;
			if (i < s.size() && !parseColor(s, i, next))
				continue;
			if (i > start)
			{
				outlined(dl, size, pos, color, s.data() + start, s.data() + i);
				pos.x += font->CalcTextSizeA(size, FLT_MAX, 0, s.data() + start, s.data() + i).x;
			}
			if (i < s.size())
				color = next, i += 7, start = i + 1;
		}
	}

	void send()
	{
		if (input[0])
		{
			outgoing.emplace_back(input);
			history.emplace_back(input);
		}
		input[0] = 0;
		close(VK_RETURN);
		historyIndex = -1;
	}

	int onInputEvent(ImGuiInputTextCallbackData* data)
	{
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
	pageSize = size_t(std::clamp(size, 10, 20));
	const size_t maxScroll = lines.size() > pageSize ? lines.size() - pageSize : 0;
	scroll = std::min(scroll, maxScroll);
}

void setFontSize(int size)
{
	std::lock_guard lock(render::uiMutex);
	fontSize = std::clamp(size, -3, 5);
}

bool toggleTimestamp()
{
	std::lock_guard lock(render::uiMutex);
	return showTimestamp = !showTimestamp;
}

void add(std::string text, uint32_t rgba)
{
	std::lock_guard lock(render::uiMutex);
	openChatlog();
	SYSTEMTIME t;
	GetLocalTime(&t);
	Line line { std::move(text), fromRgba(rgba), {} };
	std::snprintf(line.timestamp, sizeof(line.timestamp), "[%02u:%02u:%02u] ", t.wHour, t.wMinute, t.wSecond);
	if (chatlogFile)
	{
		std::fprintf(chatlogFile, "%s%s\n", line.timestamp, line.text.c_str());
		std::fflush(chatlogFile);
	}
	lines.push_back(std::move(line));
	if (lines.size() > MaxLines)
		lines.pop_front();
}

std::vector<std::string> takeOutgoing()
{
	std::lock_guard lock(render::uiMutex);
	return std::exchange(outgoing, {});
}

void loadFont(float screenHeight)
{
	char winDir[MAX_PATH];
	const UINT winLen = GetWindowsDirectoryA(winDir, MAX_PATH);
	baseFontSize = std::max(14.0f, std::round(screenHeight / 1080.0f * 20.0f));
	auto& io = ImGui::GetIO();
	ImFontConfig cfg;
	cfg.Flags |= ImFontFlags_NoLoadError;
	if (winLen > 0 && winLen < MAX_PATH)
	{
		for (const char* name : { "arialbd.ttf", "arial.ttf", "tahomabd.ttf", "tahoma.ttf" })
		{
			char path[MAX_PATH];
			std::snprintf(path, sizeof(path), "%s\\Fonts\\%s", winDir, name);
			const DWORD attr = GetFileAttributesA(path);
			if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY))
				if ((font = io.Fonts->AddFontFromFileTTF(path, baseFontSize, &cfg)))
					return;
		}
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
		open = false;
	if (!gameActive() || hidden)
		return;
	if (openRequestedAt && !open && GetTickCount64() - openRequestedAt < 5000)
		openInput();
	openRequestedAt = 0;
	const ImVec2 screen = ImGui::GetIO().DisplaySize;
	const ImVec2 origin(screen.x * 0.0234f, screen.y * 0.0093f);
	const float size = drawFontSize();
	const float lineHeight = size + 2;
	auto* dl = ImGui::GetForegroundDrawList();

	const size_t count = std::min(pageSize, lines.size());
	const size_t first = lines.size() - count - std::min(scroll, lines.size() - count);
	for (size_t i = 0; i < count; ++i)
		drawLine(dl, size, ImVec2(origin.x, origin.y + i * lineHeight), lines[first + i]);

	if (!open)
		return;
	ImGui::SetNextWindowPos(ImVec2(origin.x, origin.y + pageSize * lineHeight + 4));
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
	if (ImGui::InputText("##text", input, sizeof(input), ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackHistory, onInputEvent))
		send();
	ImGui::End();
	ImGui::PopStyleColor(2);
	ImGui::PopStyleVar(3);
	ImGui::PopFont();
}

bool handleMessage(HWND window, UINT msg, WPARAM wParam, LPARAM lParam)
{
	if (swallowKey)
	{
		const bool related = (msg == WM_CHAR && (wParam == '\r' || wParam == 0x1B)) || ((msg == WM_KEYUP || msg == WM_KEYDOWN) && wParam == swallowKey);
		if (msg == WM_KEYUP && wParam == swallowKey)
			swallowKey = 0;
		if (related)
			return true;
	}
	if (const UINT bit = buttonBit(msg, wParam); bit && buttonUp(msg) && (mutedButtons & bit))
	{
		mutedButtons &= ~bit;
		ImGui_ImplWin32_WndProcHandler(window, msg, wParam, lParam);
		return true;
	}
	if (msg == WM_KEYDOWN && !open && (wParam == 'T' || wParam == VK_F6))
	{
		if (!gameActive())
		{
			openRequestedAt = GetTickCount64();
			return false;
		}
		openInput();
		swallowChar = wParam == 'T';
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
		return true;
	}
	if (msg == WM_KEYDOWN && wParam == VK_ESCAPE)
	{
		close(VK_ESCAPE);
		return true;
	}
	if (msg == WM_KEYDOWN && (wParam == VK_PRIOR || wParam == VK_NEXT))
	{
		const size_t maxScroll = lines.size() > pageSize ? lines.size() - pageSize : 0;
		scroll = wParam == VK_PRIOR ? std::min(scroll + pageSize, maxScroll) : scroll - std::min(scroll, pageSize);
		return true;
	}
	ImGui_ImplWin32_WndProcHandler(window, msg, wParam, lParam);
	if (const UINT bit = buttonBit(msg, wParam))
	{
		if (buttonUp(msg))
			return false; // held since before the chat opened
		mutedButtons |= bit;
		return true;
	}
	// Key releases still reach the game so keys held when the chat opened don't get stuck.
	switch (msg)
	{
	case WM_INPUT:
	case WM_KEYDOWN:
	case WM_SYSKEYDOWN:
	case WM_CHAR:
	case WM_SYSCHAR:
	case WM_MOUSEMOVE:
	case WM_MOUSEWHEEL:
	case WM_MOUSEHWHEEL:
		return true;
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
}
