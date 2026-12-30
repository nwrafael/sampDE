// SA-MP 0.3.7 scoreboard (Tab): id, name, score and ping; double-click a player to click him.
#include "scoreboard.hpp"
#include "input.hpp"

#include "encoding.hpp"
#include "render.hpp"

#include <imgui.h>
#include <imgui_impl_win32.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <utility>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace sampde::scoreboard
{
namespace
{
	std::atomic<bool> visible;
	bool swallowTab, swallowEsc;
	std::string hostname;
	std::vector<Entry> entries;
	int clicked = -1;
	int selectedPlayerId = -1;
	bool scrollToSelected = false;
	int localPlayerId = -1;

	ImU32 nameColor(uint32_t rgba)
	{
		if (rgba == 0)
			return IM_COL32(0xFF, 0xFF, 0xFF, 0xFF);
		return IM_COL32(rgba >> 24, (rgba >> 16) & 0xFF, (rgba >> 8) & 0xFF, 0xFF);
	}
}

void update(std::string host, std::vector<Entry> list, int localId)
{
	std::lock_guard lock(render::uiMutex);
	if (!host.empty())
		hostname = encoding::cp1252ToUtf8(host);
	if (localId >= 0)
		localPlayerId = localId;
	for (Entry& e : list)
		e.name = encoding::cp1252ToUtf8(e.name);
	if (localPlayerId >= 0)
	{
		const auto it = std::ranges::find(list, uint16_t(localPlayerId), &Entry::id);
		if (it != list.end() && it != list.begin())
			std::rotate(list.begin(), it, it + 1);
	}
	entries = std::move(list);
	if (selectedPlayerId >= 0
		&& std::ranges::find(entries, uint16_t(selectedPlayerId), &Entry::id) == entries.end())
	{
		selectedPlayerId = -1;
		scrollToSelected = false;
	}
}

void reset()
{
	std::lock_guard lock(render::uiMutex);
	hostname.clear();
	entries.clear();
	localPlayerId = -1;
	selectedPlayerId = -1;
	scrollToSelected = false;
	clicked = -1;
	close();
}

int takeClicked()
{
	std::lock_guard lock(render::uiMutex);
	return std::exchange(clicked, -1);
}

bool active()
{
	return visible;
}

void close()
{
	visible = false;
	swallowTab = swallowEsc = false;
}

void draw()
{
	if (!visible)
		return;
	const ImVec2 screen = ImGui::GetIO().DisplaySize;
	ImGui::SetNextWindowPos(ImVec2(screen.x / 2, screen.y / 2), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
	ImGui::SetNextWindowSize(ImVec2(screen.x * 0.45f, screen.y * 0.6f));
	ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(0, 0, 0, 0xC8));
	ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(0, 0, 0, 0));
	ImGui::PushStyleColor(ImGuiCol_Header, IM_COL32(0x45, 0x5A, 0x7C, 0xFF));
	ImGui::PushStyleColor(ImGuiCol_HeaderHovered, IM_COL32(0x35, 0x45, 0x60, 0xFF));
	ImGui::PushStyleColor(ImGuiCol_HeaderActive, IM_COL32(0x45, 0x5A, 0x7C, 0xFF));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14, 10));
	ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(10, 1));
	ImGui::Begin("##scoreboard", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
	char players[32];
	std::snprintf(players, sizeof(players), "Players: %zu", entries.size());
	const float availW = ImGui::GetContentRegionAvail().x;
	const float playersW = ImGui::CalcTextSize(players).x;
	const float pad = ImGui::GetStyle().ItemSpacing.x;
	const float maxHostW = std::max(0.0f, availW - playersW - pad);
	const ImVec2 hostPos = ImGui::GetCursorScreenPos();
	const float lineH = ImGui::GetTextLineHeightWithSpacing();
	ImGui::PushClipRect(hostPos, ImVec2(hostPos.x + maxHostW, hostPos.y + lineH), true);
	ImGui::TextColored(ImVec4(1, 1, 1, 1), "%s", hostname.c_str());
	ImGui::PopClipRect();
	ImGui::SameLine(std::max(0.0f, availW - playersW) + ImGui::GetStyle().WindowPadding.x);
	ImGui::TextColored(ImVec4(1, 1, 1, 1), "%s", players);
	ImGui::Separator();
	if (ImGui::BeginTable("##players", 4, ImGuiTableFlags_ScrollY))
	{
		ImGui::TableSetupScrollFreeze(0, 1);
		ImGui::TableSetupColumn("id", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("0000").x);
		ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("score", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("-2147483648").x);
		ImGui::TableSetupColumn("ping", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("00000").x);
		ImGui::TableHeadersRow();
		for (int i = 0; i < int(entries.size()); ++i)
		{
			const Entry& e = entries[i];
			ImGui::TableNextRow();
			if (localPlayerId >= 0 && e.id == uint16_t(localPlayerId))
				ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(0x70, 0x18, 0x18, 0xCC));
			ImGui::PushStyleColor(ImGuiCol_Text, nameColor(e.color));
			ImGui::TableSetColumnIndex(0);
			ImGui::PushID(i);
			char id[8];
			std::snprintf(id, sizeof(id), "%u", e.id);
			const bool isSelected = selectedPlayerId == int(e.id);
			if (ImGui::Selectable(id, isSelected, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick))
			{
				selectedPlayerId = int(e.id);
				scrollToSelected = false;
				if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
					clicked = e.id, visible = false, render::wakeWindow();
			}
			if (isSelected && scrollToSelected)
			{
				ImGui::SetScrollHereY();
				scrollToSelected = false;
			}
			ImGui::PopID();
			ImGui::TableSetColumnIndex(1);
			ImGui::TextUnformatted(e.name.c_str());
			ImGui::TableSetColumnIndex(2);
			ImGui::Text("%d", e.score);
			ImGui::TableSetColumnIndex(3);
			ImGui::Text("%u", e.ping);
			ImGui::PopStyleColor();
		}
		ImGui::EndTable();
	}
	ImGui::End();
	ImGui::PopStyleVar(3);
	ImGui::PopStyleColor(5);
}

bool handleMessage(HWND window, UINT msg, WPARAM wParam, LPARAM lParam)
{
	if (input::consumeSwallowedEsc(swallowEsc, msg, wParam, lParam))
		return true;
	if (wParam == VK_TAB && (msg == WM_KEYDOWN || msg == WM_KEYUP))
	{
		if (msg == WM_KEYDOWN)
		{
			if (!(lParam & (1 << 30)))
			{
				visible = !visible;
				swallowTab = true;
				std::lock_guard lock(render::uiMutex);
				selectedPlayerId = -1;
				scrollToSelected = false;
			}
			return true;
		}
		if (swallowTab)
		{
			swallowTab = false;
			return true;
		}
		return false;
	}
	if (msg == WM_CHAR && wParam == '\t' && (visible || swallowTab))
		return true;
	if (!visible)
		return false;
	if (msg == WM_KEYDOWN && wParam == VK_ESCAPE)
	{
		visible = false;
		swallowEsc = true;
		return true;
	}
	if (msg == WM_KEYDOWN && (wParam == VK_UP || wParam == VK_DOWN || wParam == VK_PRIOR || wParam == VK_NEXT))
	{
		std::lock_guard lock(render::uiMutex);
		if (!entries.empty())
		{
			constexpr int PageStep = 10;
			int idx = -1;
			if (selectedPlayerId >= 0)
			{
				const auto it = std::ranges::find(entries, uint16_t(selectedPlayerId), &Entry::id);
				if (it != entries.end())
					idx = int(it - entries.begin());
			}
			const int last = int(entries.size()) - 1;
			if (idx < 0)
				idx = (wParam == VK_UP || wParam == VK_PRIOR) ? last : 0;
			else if (wParam == VK_UP)
				idx = std::max(0, idx - 1);
			else if (wParam == VK_DOWN)
				idx = std::min(last, idx + 1);
			else if (wParam == VK_PRIOR)
				idx = std::max(0, idx - PageStep);
			else if (wParam == VK_NEXT)
				idx = std::min(last, idx + PageStep);
			selectedPlayerId = int(entries[idx].id);
			scrollToSelected = true;
		}
		return true;
	}
	if ((msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || msg == WM_INPUT)
	{
		if (msg != WM_INPUT)
			ImGui_ImplWin32_WndProcHandler(window, msg, wParam, lParam);
		return true;
	}
	return false;
}
}
