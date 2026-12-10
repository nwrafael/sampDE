// SA-MP 0.3.7 dialogs: message box, input, list, password and tab lists.
#include "dialog.hpp"

#include "encoding.hpp"
#include "render.hpp"

#include <imgui.h>
#include <imgui_impl_win32.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <sstream>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace sampde::dialog
{
namespace
{
	enum Style : uint8_t { MsgBox, Input, List, Password, TabList, TabListHeaders };

	struct Dialog
	{
		int16_t id = -1;
		uint8_t style = MsgBox;
		bool local = false;
		std::string title, button1, button2, body;
		std::string windowTitle, button1Text, button1Id, button2Text, button2Id;
		std::vector<std::vector<std::string>> rows; // list styles: one row per line, columns split by tabs
		std::vector<std::string> header;
	};

	std::atomic<bool> visible;
	Dialog current;
	char input[129];
	int selected;
	bool focusInput;
	WPARAM swallowKey;
	std::array<bool, 256> mutedKeys {}; // keys pressed inside a dialog: swallow their WM_KEYUP too so e.g. 'C'/'V' never leak
	std::vector<Response> responses;

	// SA-MP strips colour tags from list items it sends back.
	std::string stripColors(const std::string& s)
	{
		std::string out;
		for (size_t i = 0; i < s.size(); ++i)
		{
			if (s[i] == '{' && i + 7 < s.size() && s[i + 7] == '}')
			{
				i += 7;
				continue;
			}
			out += s[i];
		}
		return out;
	}

	// Text with {RRGGBB} colour changes and \t tab stops, ImGui cursor flow.
	void coloredText(const std::string& s, ImU32 color = IM_COL32(0xA9, 0xC4, 0xE4, 0xFF))
	{
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
		const float lineStartX = ImGui::GetCursorPosX();
		const float tabStop = std::max(ImGui::GetFontSize() * 4.5f, 70.0f);
		size_t start = 0;
		bool first = true;
		auto flush = [&](size_t end) {
			if (end <= start)
				return;
			if (!first)
				ImGui::SameLine(0, 0);
			ImGui::PushStyleColor(ImGuiCol_Text, color);
			ImGui::TextUnformatted(s.data() + start, s.data() + end);
			ImGui::PopStyleColor();
			first = false;
		};
		for (size_t i = 0; i < s.size(); ++i)
		{
			if (s[i] == '{' && i + 7 < s.size() && s[i + 7] == '}')
			{
				char hex[7] {};
				std::memcpy(hex, s.data() + i + 1, 6);
				char* end;
				const unsigned long rgb = std::strtoul(hex, &end, 16);
				if (end != hex + 6)
					continue;
				flush(i);
				color = IM_COL32(rgb >> 16, (rgb >> 8) & 0xFF, rgb & 0xFF, 0xFF);
				start = i + 8;
				i += 7;
			}
			else if (s[i] == '\t')
			{
				flush(i);
				if (!first)
					ImGui::SameLine(0, 0);
				const float curX = ImGui::GetCursorPosX();
				const float nextX = lineStartX + (std::floor((curX - lineStartX) / tabStop) + 1.0f) * tabStop;
				ImGui::SetCursorPosX(nextX);
				first = false;
				start = i + 1;
			}
			else if (s[i] == '\n')
			{
				flush(i);
				if (first)
					ImGui::NewLine();
				first = true;
				start = i + 1;
			}
		}
		flush(s.size());
		ImGui::PopStyleVar();
	}

	std::vector<std::string> splitTabs(const std::string& line)
	{
		std::vector<std::string> cols;
		std::stringstream ss(line);
		for (std::string col; std::getline(ss, col, '\t');)
			cols.push_back(col);
		return cols;
	}

	void respond(bool button1)
	{
		if (!current.local)
		{
			Response r { current.id, button1, -1, {} };
			if (current.style == Input || current.style == Password)
				r.text = encoding::utf8ToCp1252(input);
			else if (current.style != MsgBox && selected >= 0 && selected < int(current.rows.size()))
			{
				r.listItem = int16_t(selected);
				r.text = encoding::utf8ToCp1252(stripColors(current.rows[selected].empty() ? std::string() : current.rows[selected][0]));
			}
			responses.push_back(std::move(r));
		}
		visible = false;
		current.local = false;
		const WPARAM key = button1 ? VK_RETURN : VK_ESCAPE;
		swallowKey = GetAsyncKeyState(int(key)) & 0x8000 ? key : 0;
		render::wakeWindow();
	}

	bool isList()
	{
		return current.style == List || current.style == TabList || current.style == TabListHeaders;
	}
}

void show(int16_t id, uint8_t style, std::string title, std::string button1, std::string button2, std::string body)
{
	std::lock_guard lock(render::uiMutex);
	render::wakeWindow(); // the cursor follows on the window thread
	if (id < 0)
	{
		visible = false;
		swallowKey = 0;
		return;
	}
	current = { id, style, false, encoding::cp1252ToUtf8(title), encoding::cp1252ToUtf8(button1), encoding::cp1252ToUtf8(button2),
		encoding::cp1252ToUtf8(body) };
	current.windowTitle = stripColors(current.title) + "###sampdialog";
	current.button1Text = stripColors(current.button1);
	current.button1Id = current.button1Text + "###b1";
	current.button2Text = stripColors(current.button2);
	current.button2Id = current.button2Text + "###b2";
	if (isList())
	{
		std::stringstream ss(current.body);
		for (std::string line; std::getline(ss, line, '\n');)
			current.rows.push_back(current.style == List ? std::vector { line } : splitTabs(line));
		if (current.style == TabListHeaders && !current.rows.empty())
			current.header = current.rows.front(), current.rows.erase(current.rows.begin());
	}
	input[0] = 0;
	selected = 0;
	focusInput = true;
	swallowKey = 0;
	if (ImGui::GetCurrentContext())
		ImGui::GetIO().ClearInputKeys();
	visible = true;
}

std::vector<Response> takeResponses()
{
	std::lock_guard lock(render::uiMutex);
	return std::exchange(responses, {});
}

bool active()
{
	return visible;
}

bool isLocal()
{
	return visible && current.local;
}

bool toggleHelp()
{
	if (visible)
	{
		if (!current.local)
			return false;
		visible = false;
		current.local = false;
		swallowKey = 0;
		render::wakeWindow();
		return false;
	}
	// Exact SA-MP 0.3.7-R5 CHelpDialog::Show text (samp.dll 0x1006BB30 / STR 0x100EA460, 0x100EA470).
	current = {
		1,
		MsgBox,
		true,
		"SA-MP Keys:",
		"OK",
		"",
		"{BB9999}F1\t{BBBBBB}Display this help dialog\n"
		"{BB9999}Tab\t{BBBBBB}Display the scoreboard\n"
		"{BB9999}F4\t{BBBBBB}Allows you to change class next time you respawn\n"
		"{BB9999}F5\t{BBBBBB}Show bandwidth statistics\n"
		"{BB9999}F7\t{BBBBBB}Toggle the chat box\n"
		"{BB9999}F8\t{BBBBBB}Take a screenshot\n"
		"{BB9999}F9\t{BBBBBB}Toggle the deathwindow\n"
		"{BB9999}T/F6\t{BBBBBB}Allows you to enter a chat message\n"
		"{BB9999}G\t{BBBBBB}Enter vehicle as passenger",
	};
	current.windowTitle = "SA-MP Keys:###sampdialog";
	current.button1Text = "OK";
	current.button1Id = "OK###b1";
	current.button2Text.clear();
	current.button2Id = "###b2";
	input[0] = 0;
	selected = 0;
	focusInput = false;
	swallowKey = 0;
	if (ImGui::GetCurrentContext())
		ImGui::GetIO().ClearInputKeys();
	visible = true;
	render::wakeWindow();
	return true;
}

void draw()
{
	if (!visible)
		return;
	const ImVec2 screen = ImGui::GetIO().DisplaySize;
	ImGui::SetNextWindowPos(ImVec2(screen.x / 2, screen.y / 2), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
	ImGui::SetNextWindowSizeConstraints(ImVec2(std::max(220.0f, screen.x * 0.15f), 0), ImVec2(screen.x * 0.75f, screen.y * 0.75f));
	ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(0x08, 0x08, 0x0C, 0xD8));
	ImGui::PushStyleColor(ImGuiCol_TitleBg, IM_COL32(0, 0, 0, 0xF0));
	ImGui::PushStyleColor(ImGuiCol_TitleBgActive, IM_COL32(0, 0, 0, 0xF0));
	ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(0xD8, 0xD8, 0xD8, 0xD8));
	ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(0x12, 0x12, 0x16, 0xC8));
	ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(0x38, 0x38, 0x42, 0xE0));
	ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(0x52, 0x52, 0x60, 0xF0));
	ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0x0A, 0x0A, 0x0E, 0xCC));
	ImGui::PushStyleColor(ImGuiCol_Header, IM_COL32(0x45, 0x5A, 0x7C, 0xFF));
	ImGui::PushStyleColor(ImGuiCol_HeaderHovered, IM_COL32(0x35, 0x45, 0x60, 0xFF));
	ImGui::PushStyleColor(ImGuiCol_HeaderActive, IM_COL32(0x45, 0x5A, 0x7C, 0xFF));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 8));
	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8, 3));
	ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8, 5));
	ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(10, 2));

	ImGui::Begin(current.windowTitle.c_str(), nullptr,
		ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
	bool submit = false;
	if (isList())
	{
		const int columns = current.style == List ? 1 : int(std::max(current.header.size(), current.rows.empty() ? size_t(1) : current.rows[0].size()));
		const float height = std::min(float(current.rows.size() + !current.header.empty()) * ImGui::GetTextLineHeightWithSpacing() + 6, screen.y * 0.55f);
		if (ImGui::BeginTable("##list", columns, ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit, ImVec2(0, height)))
		{
			if (!current.header.empty())
			{
				ImGui::TableNextRow();
				for (int c = 0; c < columns && c < int(current.header.size()); ++c)
					ImGui::TableSetColumnIndex(c), coloredText(current.header[c], IM_COL32(0xFF, 0xFF, 0xFF, 0xFF));
			}
			for (int i = 0; i < int(current.rows.size()); ++i)
			{
				ImGui::TableNextRow();
				ImGui::TableSetColumnIndex(0);
				ImGui::PushID(i);
				if (ImGui::Selectable("##row", selected == i, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick))
				{
					selected = i;
					submit |= ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
				}
				ImGui::PopID();
				for (int c = 0; c < columns && c < int(current.rows[i].size()); ++c)
				{
					ImGui::TableSetColumnIndex(c);
					if (c == 0)
						ImGui::SameLine(0, 0);
					coloredText(current.rows[i][c], IM_COL32(0xFF, 0xFF, 0xFF, 0xFF));
				}
			}
			ImGui::EndTable();
		}
		if (ImGui::IsKeyPressed(ImGuiKey_DownArrow))
			selected = std::min(selected + 1, int(current.rows.size()) - 1);
		if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))
			selected = std::max(selected - 1, 0);
	}
	else
		coloredText(current.body);

	if (current.style == Input || current.style == Password)
	{
		ImGui::Spacing();
		if (focusInput)
			ImGui::SetKeyboardFocusHere(), focusInput = false;
		ImGui::SetNextItemWidth(-1);
		submit |= ImGui::InputText("##input", input, sizeof(input),
			ImGuiInputTextFlags_EnterReturnsTrue | (current.style == Password ? ImGuiInputTextFlags_Password : 0));
	}
	else if (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter))
		submit = true;

	ImGui::Spacing();
	const int buttons = current.button2.empty() ? 1 : 2;
	const float b1w = ImGui::CalcTextSize(current.button1Text.c_str()).x;
	const float b2w = buttons == 2 ? ImGui::CalcTextSize(current.button2Text.c_str()).x : 0.0f;
	const float buttonWidth = std::max(ImGui::CalcTextSize("XXXXXXXX").x, std::max(b1w, b2w) + 20.0f);
	const float total = buttonWidth * buttons + ImGui::GetStyle().ItemSpacing.x * (buttons - 1);
	ImGui::SetCursorPosX((ImGui::GetWindowContentRegionMax().x + ImGui::GetStyle().WindowPadding.x - total) / 2);
	ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, std::round(ImGui::GetTextLineHeight() * 0.45f));
	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10, 3));
	submit |= ImGui::Button(current.button1Id.c_str(), ImVec2(buttonWidth, 0));
	bool cancel = ImGui::IsKeyPressed(ImGuiKey_Escape);
	if (buttons == 2)
	{
		ImGui::SameLine();
		cancel |= ImGui::Button(current.button2Id.c_str(), ImVec2(buttonWidth, 0));
	}
	ImGui::PopStyleVar(2);
	ImGui::End();
	ImGui::PopStyleVar(8);
	ImGui::PopStyleColor(11);
	if (submit)
		respond(true);
	else if (cancel)
		respond(false);
}

bool handleMessage(HWND window, UINT msg, WPARAM wParam, LPARAM lParam)
{
	if ((msg == WM_ACTIVATEAPP && !wParam) || (msg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE) || msg == WM_KILLFOCUS)
	{
		swallowKey = 0;
		mutedKeys.fill(false);
		return false;
	}
	if ((msg == WM_KEYUP || msg == WM_SYSKEYUP) && wParam < mutedKeys.size() && mutedKeys[wParam])
	{
		mutedKeys[wParam] = false;
		if (visible)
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
	if (!visible)
		return false;
	if (msg == WM_INPUT)
		return true;
	if ((msg >= WM_KEYFIRST && msg <= WM_KEYLAST) || (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST))
	{
		ImGui_ImplWin32_WndProcHandler(window, msg, wParam, lParam);
		if (msg == WM_KEYUP || msg == WM_SYSKEYUP)
			return false; // key releases for pre-held keys still reach the game so they don't get stuck
		if (msg == WM_SYSKEYDOWN && wParam == VK_F4)
			return false;
		if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && wParam < mutedKeys.size())
			mutedKeys[wParam] = true;
		return true;
	}
	return false;
}
}
