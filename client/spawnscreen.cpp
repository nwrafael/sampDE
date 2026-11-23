#include "spawnscreen.hpp"

#include "render.hpp"

#include <imgui.h>
#include <windowsx.h>

#include <atomic>

namespace sampde::spawnscreen
{
namespace
{
	struct Button
	{
		const char* label;
		Action action;
		ImVec2 min, max;
	};

	std::atomic<bool> visible;
	std::atomic<Action> pending { Action::None };
	Button buttons[] = { { "<<", Action::Previous }, { "Spawn", Action::Spawn }, { ">>", Action::Next } };
	ImVec2 mouse { -1, -1 };

	bool inside(const Button& b, ImVec2 p)
	{
		return p.x >= b.min.x && p.x < b.max.x && p.y >= b.min.y && p.y < b.max.y;
	}
}

void show(bool v)
{
	visible = v;
	pending = Action::None;
	render::wakeWindow(); // the cursor follows on the window thread
}

Action takeAction()
{
	return pending.exchange(Action::None);
}

bool active()
{
	return visible;
}

void draw()
{
	if (!visible)
		return;
	const ImVec2 screen = ImGui::GetIO().DisplaySize;
	const float h = screen.y * 0.05f, gap = h * 0.3f, arrowW = h * 1.6f, spawnW = h * 3.2f;
	float x = (screen.x - 2 * arrowW - spawnW - 2 * gap) / 2;
	const float y = screen.y * 0.82f;
	ImFont* font = ImGui::GetFont();
	const float size = h * 0.55f;
	auto* dl = ImGui::GetForegroundDrawList();
	for (Button& b : buttons)
	{
		const float w = b.action == Action::Spawn ? spawnW : arrowW;
		b.min = ImVec2(x, y);
		b.max = ImVec2(x + w, y + h);
		x += w + gap;
		dl->AddRectFilled(b.min, b.max, inside(b, mouse) ? IM_COL32(0x40, 0x40, 0x40, 0xD0) : IM_COL32(0, 0, 0, 0xA0));
		dl->AddRect(b.min, b.max, IM_COL32(0xFF, 0xFF, 0xFF, 0xFF), 0, 0, 1.5f);
		const ImVec2 text = font->CalcTextSizeA(size, FLT_MAX, 0, b.label);
		dl->AddText(font, size, ImVec2(b.min.x + (w - text.x) / 2, b.min.y + (h - text.y) / 2), IM_COL32(0xFF, 0xFF, 0xFF, 0xFF), b.label);
	}
}

bool handleMessage(UINT msg, WPARAM wParam, LPARAM lParam)
{
	if (!visible)
		return false;
	switch (msg)
	{
	case WM_KEYDOWN:
		if (lParam & (1 << 30))
			return wParam == VK_LEFT || wParam == VK_RIGHT || wParam == VK_SHIFT;
		if (wParam == VK_LEFT)
			pending = Action::Previous;
		else if (wParam == VK_RIGHT)
			pending = Action::Next;
		else if (wParam == VK_SHIFT)
			pending = Action::Spawn;
		else
			return false;
		return true;
	case WM_KEYUP:
		return wParam == VK_LEFT || wParam == VK_RIGHT || wParam == VK_SHIFT;
	case WM_MOUSEMOVE:
		mouse = ImVec2(float(GET_X_LPARAM(lParam)), float(GET_Y_LPARAM(lParam)));
		return true;
	case WM_LBUTTONDOWN:
		mouse = ImVec2(float(GET_X_LPARAM(lParam)), float(GET_Y_LPARAM(lParam)));
		for (const Button& b : buttons)
			if (inside(b, mouse))
				pending = b.action;
		return true;
	case WM_INPUT:
	case WM_LBUTTONUP:
	case WM_LBUTTONDBLCLK:
	case WM_RBUTTONDOWN:
	case WM_RBUTTONUP:
	case WM_RBUTTONDBLCLK:
	case WM_MBUTTONDOWN:
	case WM_MBUTTONUP:
	case WM_XBUTTONDOWN:
	case WM_XBUTTONUP:
	case WM_MOUSEWHEEL:
	case WM_MOUSEHWHEEL:
		return true;
	}
	return false;
}
}
