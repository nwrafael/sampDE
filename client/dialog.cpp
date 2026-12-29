// SA-MP 0.3.7 dialogs: message box, input, list, password and tab lists.
#include "dialog.hpp"

#include "chat.hpp"
#include "encoding.hpp"
#include "render.hpp"

#include <imgui.h>
#include <imgui_impl_win32.h>

#include <algorithm>
#include <array>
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

	constexpr size_t MaxWireInput = 128; // SA-MP dialog input response limit in CP1252 bytes
	constexpr size_t MaxUtf8Input = 512; // Room for up to 128 multi-byte UTF-8 characters
	constexpr int MaxTableColumns = 64;  // ImGui::BeginTable hard column limit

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
	char input[MaxUtf8Input];
	int selected;
	bool focusInput;
	bool scrollToSelected;
	WPARAM swallowKey;
	std::array<bool, 256> mutedKeys {}; // keys pressed inside a dialog: swallow their WM_KEYUP too so e.g. 'C'/'V' never leak
	std::vector<Response> responses;

	int enforceCp1252Limit(ImGuiInputTextCallbackData* data)
	{
		if (data->EventFlag != ImGuiInputTextFlags_CallbackEdit || data->BufTextLen <= 0)
			return 0;
		const std::string_view sv(data->Buf, static_cast<size_t>(data->BufTextLen));
		if (encoding::utf8ToCp1252(sv).size() <= MaxWireInput)
			return 0;
		size_t len = sv.size();
		while (len > 0)
		{
			--len;
			while (len > 0 && (static_cast<unsigned char>(data->Buf[len]) & 0xC0u) == 0x80u)
				--len;
			if (encoding::utf8ToCp1252(std::string_view(data->Buf, len)).size() <= MaxWireInput)
				break;
		}
		data->DeleteChars(static_cast<int>(len), data->BufTextLen - static_cast<int>(len));
		return 0;
	}

	// SA-MP strips valid {RRGGBB} colour tags from list items it sends back.
	std::string stripColors(const std::string& s)
	{
		return chat::stripHexColors(s);
	}

	// Text with {RRGGBB} colour changes, \t tab stops, and optional word-wrapping (non-tabbed lines).
	// When draw == false, only measures the resulting (width, height) without emitting ImGui widgets.
	ImVec2 renderOrMeasureColoredText(const std::string& s, ImU32 color, float maxWrapW, bool draw)
	{
		if (draw)
			ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
		const float lineStartX = draw ? ImGui::GetCursorPosX() : 0.0f;
		const float tabStop = std::max(ImGui::GetFontSize() * 4.5f, 70.0f);
		const float lineH = ImGui::GetTextLineHeight();
		float curLineW = 0.0f;
		float maxW = 0.0f;
		int lineCount = 1;
		bool first = true;
		bool lineHasTab = false;

		auto emitSeg = [&](const char* beg, const char* end) {
			if (end <= beg)
				return;
			const float segW = ImGui::CalcTextSize(beg, end).x;
			if (draw)
			{
				if (!first)
					ImGui::SameLine(0, 0);
				ImGui::PushStyleColor(ImGuiCol_Text, color);
				ImGui::TextUnformatted(beg, end);
				ImGui::PopStyleColor();
			}
			curLineW += segW;
			maxW = std::max(maxW, curLineW);
			first = false;
		};

		auto flush = [&](size_t start, size_t end) {
			if (end <= start)
				return;
			if (maxWrapW <= 0.0f || lineHasTab)
			{
				emitSeg(s.data() + start, s.data() + end);
				return;
			}
			size_t pos = start;
			while (pos < end)
			{
				// Find next word (or leading spaces + word).
				size_t spEnd = pos;
				while (spEnd < end && s[spEnd] == ' ')
					++spEnd;
				size_t wordEnd = spEnd;
				while (wordEnd < end && s[wordEnd] != ' ')
					++wordEnd;
				const float chunkW = ImGui::CalcTextSize(s.data() + pos, s.data() + wordEnd).x;
				if (!first && curLineW + chunkW > maxWrapW)
				{
					// Wrap before this word; drop leading spaces on the wrapped line.
					if (draw)
						ImGui::NewLine();
					curLineW = 0.0f;
					++lineCount;
					first = true;
					pos = spEnd;
					if (pos >= wordEnd)
						continue;
				}
				emitSeg(s.data() + pos, s.data() + wordEnd);
				pos = wordEnd;
			}
		};

		size_t start = 0;
		// Pre-scan current line for tabs so word-wrap is disabled on tab-aligned columns.
		auto scanLineTab = [&](size_t from) {
			for (size_t k = from; k < s.size() && s[k] != '\n'; ++k)
				if (s[k] == '\t')
					return true;
			return false;
		};
		lineHasTab = scanLineTab(0);

		for (size_t i = 0; i < s.size(); ++i)
		{
			uint32_t rgb = 0;
			if (chat::parseHexColor6(s, i, rgb))
			{
				flush(start, i);
				color = IM_COL32(rgb >> 16, (rgb >> 8) & 0xFF, rgb & 0xFF, 0xFF);
				start = i + 8;
				i += 7;
			}
			else if (s[i] == '\t')
			{
				flush(start, i);
				const float nextOffset = (std::floor(curLineW / tabStop) + 1.0f) * tabStop;
				if (draw)
				{
					if (!first)
						ImGui::SameLine(0, 0);
					ImGui::SetCursorPosX(lineStartX + nextOffset);
				}
				curLineW = nextOffset;
				maxW = std::max(maxW, curLineW);
				first = false;
				start = i + 1;
			}
			else if (s[i] == '\n')
			{
				flush(start, i);
				if (draw && first)
					ImGui::NewLine();
				curLineW = 0.0f;
				++lineCount;
				first = true;
				start = i + 1;
				lineHasTab = scanLineTab(start);
			}
		}
		flush(start, s.size());
		if (draw)
			ImGui::PopStyleVar();
		return ImVec2(maxW, float(lineCount) * lineH);
	}

	void coloredText(const std::string& s, ImU32 color = IM_COL32(0xA9, 0xC4, 0xE4, 0xFF), float maxWrapW = 0.0f)
	{
		renderOrMeasureColoredText(s, color, maxWrapW, true);
	}

	std::vector<std::string> splitTabs(const std::string& line)
	{
		std::vector<std::string> cols;
		size_t pos = 0;
		for (;;)
		{
			const size_t tab = line.find('\t', pos);
			if (tab == std::string::npos)
			{
				cols.push_back(line.substr(pos));
				break;
			}
			cols.push_back(line.substr(pos, tab - pos));
			pos = tab + 1;
		}
		return cols;
	}

	void respond(bool button1)
	{
		if (!current.local)
		{
			Response r { current.id, button1, -1, {} };
			if (current.style == Input || current.style == Password)
			{
				r.text = encoding::utf8ToCp1252(input);
				if (r.text.size() > MaxWireInput)
					r.text.resize(MaxWireInput);
			}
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
		{
			if (!line.empty() && line.back() == '\r')
				line.pop_back();
			current.rows.push_back(current.style == List ? std::vector { line } : splitTabs(line));
		}
		if (current.style == TabListHeaders && !current.rows.empty())
			current.header = current.rows.front(), current.rows.erase(current.rows.begin());
	}
	input[0] = 0;
	selected = 0;
	focusInput = true;
	scrollToSelected = false;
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
	scrollToSelected = false;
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
		size_t maxCols = 1;
		if (current.style != List)
		{
			maxCols = std::max(maxCols, current.header.size());
			for (const auto& row : current.rows)
				maxCols = std::max(maxCols, row.size());
		}
		const int columns = std::clamp(static_cast<int>(maxCols), 1, MaxTableColumns);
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
				if (scrollToSelected && selected == i)
				{
					ImGui::SetScrollHereY();
					scrollToSelected = false;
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
		if (!current.rows.empty())
		{
			if (ImGui::IsKeyPressed(ImGuiKey_DownArrow))
			{
				const int next = std::min(selected + 1, int(current.rows.size()) - 1);
				if (next != selected)
				{
					selected = next;
					scrollToSelected = true;
				}
			}
			if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))
			{
				const int next = std::max(selected - 1, 0);
				if (next != selected)
				{
					selected = next;
					scrollToSelected = true;
				}
			}
		}
	}
	else
	{
		const float maxBodyW = std::max(200.0f, screen.x * 0.70f);
		const float maxBodyH = std::max(120.0f, screen.y * 0.55f);
		const ImVec2 measured = renderOrMeasureColoredText(current.body, IM_COL32(0xA9, 0xC4, 0xE4, 0xFF), maxBodyW, false);
		const bool needVScroll = measured.y + 4.0f > maxBodyH;
		const bool needHScroll = measured.x > maxBodyW;
		const float scrollPadX = needVScroll ? ImGui::GetStyle().ScrollbarSize + 4.0f : 4.0f;
		const float scrollPadY = needHScroll ? ImGui::GetStyle().ScrollbarSize + 4.0f : 4.0f;
		const float childW = std::min(std::max(measured.x + scrollPadX, std::max(200.0f, screen.x * 0.15f) - 20.0f), maxBodyW + scrollPadX);
		const float childH = std::min(measured.y + scrollPadY, maxBodyH);
		if (ImGui::BeginChild("##body", ImVec2(childW, childH), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar))
			coloredText(current.body, IM_COL32(0xA9, 0xC4, 0xE4, 0xFF), maxBodyW);
		ImGui::EndChild();
	}

	if (current.style == Input || current.style == Password)
	{
		ImGui::Spacing();
		if (focusInput)
			ImGui::SetKeyboardFocusHere(), focusInput = false;
		ImGui::SetNextItemWidth(-1);
		submit |= ImGui::InputText("##input", input, sizeof(input),
			ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackEdit | (current.style == Password ? ImGuiInputTextFlags_Password : 0),
			enforceCp1252Limit);
	}
	if (!ImGui::IsAnyItemActive() && (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)))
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
