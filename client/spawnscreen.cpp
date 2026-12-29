#include "spawnscreen.hpp"

#include "render.hpp"
#include "textdraw.hpp"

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
	std::atomic<float> mouseX { -1.0f }, mouseY { -1.0f };
	uint8_t consumedKeys; // nav/spawn keys pressed while visible: only their own releases are swallowed

	uint8_t navBit(WPARAM vk)
	{
		switch (vk)
		{
		case VK_LEFT: return 1;
		case VK_RIGHT: return 2;
		case VK_SHIFT: return 4;
		case VK_RETURN: return 8;
		case VK_SPACE: return 16;
		default: return 0;
		}
	}

	bool inside(const Button& b, ImVec2 p)
	{
		return p.x >= b.min.x && p.x < b.max.x && p.y >= b.min.y && p.y < b.max.y;
	}

	const Button* hitButton(ImVec2 p)
	{
		for (const Button& b : buttons)
			if (inside(b, p))
				return &b;
		return nullptr;
	}
}

void show(bool v)
{
	visible = v;
	pending = Action::None;
	mouseX = -1.0f;
	mouseY = -1.0f;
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
	const ImVec2 mouse(mouseX.load(std::memory_order_relaxed), mouseY.load(std::memory_order_relaxed));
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
	if ((msg == WM_ACTIVATEAPP && !wParam) || (msg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE) || msg == WM_KILLFOCUS)
	{
		consumedKeys = 0;
		return false;
	}
	if (msg == WM_CHAR && ((wParam == '\r' && (consumedKeys & 8)) || (wParam == ' ' && (consumedKeys & 16))))
		return true;
	if (const uint8_t bit = navBit(wParam); bit && msg == WM_KEYUP && (consumedKeys & bit))
	{
		consumedKeys &= ~bit;
		return true;
	}
	if (!visible)
	{
		if (msg == WM_KEYDOWN && !(lParam & (1 << 30)))
			consumedKeys &= ~navBit(wParam);
		return false;
	}
	switch (msg)
	{
	case WM_KEYDOWN:
		if (lParam & (1 << 30))
			return navBit(wParam) != 0;
		if (wParam == VK_LEFT)
			pending = Action::Previous;
		else if (wParam == VK_RIGHT)
			pending = Action::Next;
		else if (wParam == VK_SHIFT || wParam == VK_RETURN || wParam == VK_SPACE)
			pending = Action::Spawn;
		else
			return false;
		consumedKeys |= navBit(wParam);
		return true;
	case WM_MOUSEMOVE:
	{
		const ImVec2 p(float(GET_X_LPARAM(lParam)), float(GET_Y_LPARAM(lParam)));
		mouseX.store(p.x, std::memory_order_relaxed);
		mouseY.store(p.y, std::memory_order_relaxed);
		return !textdraw::selecting();
	}
	case WM_LBUTTONDOWN:
	{
		const ImVec2 p(float(GET_X_LPARAM(lParam)), float(GET_Y_LPARAM(lParam)));
		mouseX.store(p.x, std::memory_order_relaxed);
		mouseY.store(p.y, std::memory_order_relaxed);
		if (const Button* hit = hitButton(p))
		{
			pending = hit->action;
			return true;
		}
		return !textdraw::selecting();
	}
	}
	if (msg == WM_INPUT || (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST))
		return !textdraw::selecting();
	return false;
}
}
