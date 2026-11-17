// SA-MP 0.3.7 chat: look and keys follow the original client.
#include "chat.hpp"

#include "render.hpp"

#include <imgui.h>
#include <imgui_impl_win32.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <iterator>
#include <mutex>
#include <utility>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace sampde::chat
{
namespace
{
	constexpr size_t MaxLines = 100;
	constexpr size_t PageSize = 10;
	constexpr size_t MaxInput = 128;

	struct Line
	{
		std::string text;
		ImU32 color;
	};

	std::deque<Line> lines;
	std::vector<std::string> outgoing;
	std::vector<std::string> history;
	size_t scroll;
	bool open, focusInput, swallowChar;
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

	void close(WPARAM key)
	{
		open = false;
		swallowKey = key;
	}
	int historyIndex = -1;
	char input[MaxInput + 1];
	ImFont* font;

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

	void outlined(ImDrawList* dl, ImVec2 pos, ImU32 color, const char* begin, const char* end)
	{
		const float size = font->LegacySize;
		for (const ImVec2 d : { ImVec2(-1, 0), ImVec2(1, 0), ImVec2(0, -1), ImVec2(0, 1) })
			dl->AddText(font, size, ImVec2(pos.x + d.x, pos.y + d.y), IM_COL32(0, 0, 0, 0xFF), begin, end);
		dl->AddText(font, size, pos, color, begin, end);
	}

	void drawLine(ImDrawList* dl, ImVec2 pos, const Line& line)
	{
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
				outlined(dl, pos, color, s.data() + start, s.data() + i);
				pos.x += font->CalcTextSizeA(font->LegacySize, FLT_MAX, 0, s.data() + start, s.data() + i).x;
			}
			if (i < s.size())
				color = next, i += 7, start = i + 1;
		}
	}

	// SA-MP's big black arrow cursor, shown while typing.
	void drawCursor(ImDrawList* dl, ImVec2 at, float height)
	{
		static constexpr ImVec2 shape[] = { { 0, 0 }, { 0, 17 }, { 4, 13 }, { 7, 20 }, { 9, 19 }, { 6, 12 }, { 12, 12 } };
		const float scale = height / 20.0f;
		ImVec2 points[std::size(shape)];
		for (size_t i = 0; i < std::size(shape); ++i)
			points[i] = ImVec2(at.x + shape[i].x * scale, at.y + shape[i].y * scale);
		dl->AddConcavePolyFilled(points, int(std::size(points)), IM_COL32(0, 0, 0, 0xFF));
		dl->AddPolyline(points, int(std::size(points)), IM_COL32(0xFF, 0xFF, 0xFF, 0xFF), ImDrawFlags_Closed, std::max(1.0f, scale * 0.6f));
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

void add(std::string text, uint32_t rgba)
{
	std::lock_guard lock(render::uiMutex);
	lines.push_back({ std::move(text), fromRgba(rgba) });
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
	char path[MAX_PATH];
	GetWindowsDirectoryA(path, MAX_PATH);
	strcat_s(path, "\\Fonts\\arialbd.ttf");
	const float size = std::max(14.0f, std::round(screenHeight / 1080.0f * 20.0f));
	auto& io = ImGui::GetIO();
	font = io.Fonts->AddFontFromFileTTF(path, size);
	if (!font)
	{
		ImFontConfig config;
		config.SizePixels = size;
		font = io.Fonts->AddFontDefault(&config);
	}
}

void draw()
{
	if (!gameActive() || hiddenByEsc())
	{
		open = false;
		return;
	}
	const ImVec2 screen = ImGui::GetIO().DisplaySize;
	const ImVec2 origin(screen.x * 0.0234f, screen.y * 0.0093f);
	const float lineHeight = font->LegacySize + 2;
	auto* dl = ImGui::GetForegroundDrawList();

	const size_t count = std::min(PageSize, lines.size());
	const size_t first = lines.size() - count - std::min(scroll, lines.size() - count);
	for (size_t i = 0; i < count; ++i)
		drawLine(dl, ImVec2(origin.x, origin.y + i * lineHeight), lines[first + i]);

	if (!open)
		return;
	ImGui::SetNextWindowPos(ImVec2(origin.x, origin.y + PageSize * lineHeight + 4));
	ImGui::SetNextWindowSize(ImVec2(screen.x * 0.32f, 0));
	ImGui::PushFont(font, font->LegacySize);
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
	drawCursor(dl, ImGui::GetIO().MousePos, screen.y * 0.035f);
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
	if (msg == WM_KEYDOWN && !open && gameActive() && (wParam == 'T' || wParam == VK_F6))
	{
		open = focusInput = swallowChar = true;
		input[0] = 0;
		ImGui::GetIO().ClearInputKeys();
		return true;
	}
	if (!open)
	{
		if (msg == WM_KEYDOWN && wParam == VK_ESCAPE && !(lParam & (1 << 30)))
			hiddenByEscAt = hiddenByEscAt ? 0 : GetTickCount64(), pauseSeen = false; // a second Esc closes the menu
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
		const size_t maxScroll = lines.size() > PageSize ? lines.size() - PageSize : 0;
		scroll = wParam == VK_PRIOR ? std::min(scroll + PageSize, maxScroll) : scroll - std::min(scroll, PageSize);
		return true;
	}
	ImGui_ImplWin32_WndProcHandler(window, msg, wParam, lParam);
	// Raw mouse input drives the camera, which stays still while typing. Key releases still reach the game
	// so keys held when the chat opened don't get stuck.
	return msg == WM_INPUT || msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN || msg == WM_CHAR || msg == WM_SYSCHAR;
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
