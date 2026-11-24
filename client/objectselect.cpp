#include "objectselect.hpp"

#include "game.hpp"
#include "labels.hpp"
#include "render.hpp"
#include "world.hpp"

#include <imgui.h>
#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <cmath>

namespace sampde::objectselect
{
namespace
{
	using namespace net;

	constexpr float PickRange = 150.0f;

	Client* client;
	std::atomic<bool> selecting, editing, freeCamera, clicked, swallowEsc;
	std::atomic<int> mouseX = -1, mouseY = -1;

	// EditObject, under render::uiMutex. Handles 0..2 are the X/Y/Z axes, 3..5 the move/rotate/save tools.
	enum class Mode { Move, Rotate };
	struct Edit
	{
		bool playerObject = false;
		uint16_t id = 0xFFFF;
		Mode mode = Mode::Move;
		Vec3 pos, rot;
		Vec3 origin;
		float reach = 1.0f;
		ImVec2 boxMin[6], boxMax[6];
		bool shown[6] = {};
		ImVec2 axisPx[3]; // window pixels per metre along each axis
		int hover = -1, drag = -1;
		ImVec2 last;
		bool dirty = false, unsent = false;
		int response = -1;
		ULONGLONG lastSent = 0;
	} edit;

	float& axis(Vec3& v, int i)
	{
		return i == 0 ? v.x : i == 1 ? v.y : v.z;
	}

	void sendEdit(int response)
	{
		BitStream bs;
		bs.Write(edit.playerObject);
		bs.Write(edit.id);
		bs.Write(uint32_t(response));
		bs.Write(edit.pos.x), bs.Write(edit.pos.y), bs.Write(edit.pos.z);
		bs.Write(edit.rot.x), bs.Write(edit.rot.y), bs.Write(edit.rot.z);
		client->rpc(Rpc::EditObject, &bs);
		edit.lastSent = GetTickCount64(), edit.unsent = false;
	}

	int hitTest(ImVec2 p)
	{
		for (int i = 5; i >= 0; --i)
			if (edit.shown[i] && p.x >= edit.boxMin[i].x && p.x < edit.boxMax[i].x && p.y >= edit.boxMin[i].y && p.y < edit.boxMax[i].y)
				return i;
		return -1;
	}

	void dragTo(ImVec2 p)
	{
		const ImVec2 d { p.x - edit.last.x, p.y - edit.last.y };
		edit.last = p;
		const ImVec2 a = edit.axisPx[edit.drag];
		if (edit.mode == Mode::Move)
		{
			const float len2 = a.x * a.x + a.y * a.y;
			if (len2 > 1e-3f)
				axis(edit.pos, edit.drag) += (d.x * a.x + d.y * a.y) / len2;
		}
		else
			axis(edit.rot, edit.drag) = std::fmod(axis(edit.rot, edit.drag) + d.x * 0.5f + 360.0f, 360.0f);
		edit.dirty = true;
	}

	// Icons are drawn on an 18-unit grid (18 px at 1080p), after samp.dll's edit widgets.
	void arrowHead(ImDrawList* dl, ImVec2 tip, ImVec2 dir, float u, ImU32 c)
	{
		const ImVec2 n { -dir.y, dir.x };
		dl->AddTriangleFilled(tip, { tip.x - dir.x * 2 * u + n.x * 1.6f * u, tip.y - dir.y * 2 * u + n.y * 1.6f * u },
			{ tip.x - dir.x * 2 * u - n.x * 1.6f * u, tip.y - dir.y * 2 * u - n.y * 1.6f * u }, c);
	}

	void moveGlyph(ImDrawList* dl, ImVec2 c, float u, ImU32 col)
	{
		const float r = 5.5f * u, w = std::max(1.0f, u);
		dl->AddLine({ c.x - r, c.y }, { c.x + r, c.y }, col, w);
		dl->AddLine({ c.x, c.y - r }, { c.x, c.y + r }, col, w);
		for (const ImVec2 dir : { ImVec2(1, 0), ImVec2(-1, 0), ImVec2(0, 1), ImVec2(0, -1) })
			arrowHead(dl, { c.x + dir.x * r, c.y + dir.y * r }, dir, u, col);
	}

	void rotateGlyph(ImDrawList* dl, ImVec2 c, float u, ImU32 col)
	{
		const float r = 4.5f * u, pi = 3.14159265f;
		dl->PathArcTo({ c.x, c.y + 0.5f * u }, r, pi * 0.8f, pi * 2.2f, 20);
		dl->PathStroke(col, 0, std::max(1.0f, 1.5f * u));
		const ImVec2 end { c.x + std::cos(pi * 0.8f) * r, c.y + 0.5f * u + std::sin(pi * 0.8f) * r };
		arrowHead(dl, { end.x, end.y + 2 * u }, { 0, 1 }, u, col);
	}

	void letterGlyph(ImDrawList* dl, int letter, ImVec2 o, float u, ImU32 col)
	{
		const float w = std::max(1.0f, 1.2f * u), x0 = o.x, x1 = o.x + 4 * u, y0 = o.y, y1 = o.y + 5 * u, ym = o.y + 2.5f * u;
		if (letter == 0)
			dl->AddLine({ x0, y0 }, { x1, y1 }, col, w), dl->AddLine({ x1, y0 }, { x0, y1 }, col, w);
		else if (letter == 1)
			dl->AddLine({ x0, y0 }, { (x0 + x1) / 2, ym }, col, w), dl->AddLine({ x1, y0 }, { (x0 + x1) / 2, ym }, col, w),
				dl->AddLine({ (x0 + x1) / 2, ym }, { (x0 + x1) / 2, y1 }, col, w);
		else
			dl->AddLine({ x0, y0 }, { x1, y0 }, col, w), dl->AddLine({ x1, y0 }, { x0, y1 }, col, w), dl->AddLine({ x0, y1 }, { x1, y1 }, col, w);
	}

	void floppyGlyph(ImDrawList* dl, ImVec2 c, float u, ImU32 col)
	{
		dl->AddRectFilled({ c.x - 5 * u, c.y - 5 * u }, { c.x + 5 * u, c.y + 5 * u }, col, u);
		dl->AddRectFilled({ c.x - 3 * u, c.y - 5 * u }, { c.x + 2 * u, c.y - 1.5f * u }, IM_COL32(40, 40, 40, 255));
		dl->AddRectFilled({ c.x - 3.5f * u, c.y + 0.5f * u }, { c.x + 3.5f * u, c.y + 5 * u }, IM_COL32(90, 90, 90, 255));
	}
}

void registerHandlers(Client& c)
{
	client = &c;
	c.on(Rpc::SelectObject, [](BitStream&) {
		clicked = false;
		selecting = true;
		render::wakeWindow();
	});
	c.on(Rpc::EditObject, [](BitStream& bs) {
		bool playerObject = false;
		uint16_t id;
		Vec3 pos, rot;
		float radius;
		if (!bs.Read(playerObject) || !bs.Read(id) || !world::objectTransform(id, pos, rot, radius))
			return;
		{
			std::lock_guard lock(render::uiMutex);
			edit = {};
			edit.playerObject = playerObject, edit.id = id, edit.pos = edit.origin = pos, edit.rot = rot;
			edit.reach = std::max(radius, 0.5f);
		}
		selecting = false, editing = true;
		render::wakeWindow();
	});
	c.on(Rpc::CancelEdit, [](BitStream&) {
		selecting = editing = false;
		render::wakeWindow();
	});
}

void reset()
{
	selecting = editing = freeCamera = clicked = false;
	mouseX = mouseY = -1;
	std::lock_guard lock(render::uiMutex);
	edit = {};
}

void tick()
{
	world::ObjectHit hit;
	if (selecting || editing)
	{
		// samp.dll hands the mouse back to the camera while Sprint is held.
		const bool held = game::command(0x00E1, { 0, 16 }); // IS_BUTTON_PRESSED
		if (held != freeCamera.exchange(held))
			render::wakeWindow();
		const int x = mouseX, y = mouseY;
		if (selecting && !held && x >= 0)
		{
			Vec3 from, to;
			labels::cursorRay(float(x), float(y), PickRange, from, to);
			hit = world::pickObject(from, to, PickRange);
		}
	}
	if (clicked.exchange(false) && selecting && hit.id != 0xFFFF)
	{
		BitStream bs;
		bs.Write(uint32_t(0)); // samp.dll always sends 0; the server resolves global vs player object
		bs.Write(hit.id);
		bs.Write(uint32_t(hit.model));
		bs.Write(hit.matrix.pos.x), bs.Write(hit.matrix.pos.y), bs.Write(hit.matrix.pos.z);
		client->rpc(Rpc::SelectObject, &bs);
	}
	labels::setHighlight(hit);

	if (!editing)
		return;
	std::lock_guard lock(render::uiMutex);
	if (edit.dirty)
		world::setObjectTransform(edit.id, edit.pos, edit.rot), edit.dirty = false, edit.unsent = true;
	if (edit.response >= 0)
	{
		sendEdit(edit.response);
		edit = {}, editing = false;
		render::wakeWindow();
		return;
	}
	if (edit.unsent && GetTickCount64() - edit.lastSent >= 100)
		sendEdit(2);
	Vec3 pos, rot;
	float radius;
	if (!world::objectTransform(edit.id, pos, rot, radius))
	{
		edit = {}, editing = false; // destroyed under the editor
		render::wakeWindow();
		return;
	}
	edit.origin = pos;
}

bool active()
{
	return selecting || editing;
}

bool cursor()
{
	return (selecting || editing) && !freeCamera;
}

void draw()
{
	if (!editing)
		return;
	for (bool& s : edit.shown)
		s = false;
	ImVec2 centre;
	if (!labels::project(edit.origin, centre))
		return;
	ImDrawList* dl = ImGui::GetForegroundDrawList();
	const float u = std::round(ImGui::GetIO().DisplaySize.y / 1080.0f * 18.0f) / 18.0f;
	const ImU32 axisColor[3] = { IM_COL32(150, 150, 240, 255), IM_COL32(230, 140, 150, 255), IM_COL32(120, 210, 140, 255) };
	for (int i = 0; i < 3; ++i)
	{
		Vec3 p = edit.origin;
		axis(p, i) += edit.reach;
		ImVec2 at;
		if (!labels::project(p, at))
			continue;
		edit.axisPx[i] = { (at.x - centre.x) / edit.reach, (at.y - centre.y) / edit.reach };
		const ImVec2 min { std::round(at.x - 9 * u), std::round(at.y - 8 * u) }, max { min.x + 18 * u, min.y + 16 * u };
		const bool lit = edit.hover == i || edit.drag == i;
		edit.boxMin[i] = min, edit.boxMax[i] = max, edit.shown[i] = edit.drag < 0 || edit.drag == i;
		if (!edit.shown[i])
			continue;
		dl->AddRectFilled(min, max, lit ? IM_COL32(215, 215, 215, 230) : IM_COL32(50, 50, 50, 190), 3 * u);
		const ImVec2 glyph { min.x + 7.5f * u, min.y + 7 * u };
		if (edit.mode == Mode::Move)
			moveGlyph(dl, glyph, u, axisColor[i]);
		else
			rotateGlyph(dl, glyph, u, axisColor[i]);
		letterGlyph(dl, i, { min.x + 11.5f * u, min.y + 9 * u }, u, axisColor[i]);
	}
	// Toolbar under the object: move, rotate, save.
	Vec3 below = edit.origin;
	below.z -= edit.reach;
	ImVec2 bar;
	if (edit.drag >= 0 || !labels::project(below, bar))
		return;
	for (int t = 0; t < 3; ++t)
	{
		const int i = 3 + t;
		const ImVec2 min { std::round(bar.x + (t - 1) * 22 * u - 9 * u), std::round(bar.y - 9 * u) }, max { min.x + 18 * u, min.y + 18 * u };
		edit.boxMin[i] = min, edit.boxMax[i] = max, edit.shown[i] = true;
		const bool on = (t == 0 && edit.mode == Mode::Move) || (t == 1 && edit.mode == Mode::Rotate);
		dl->AddRectFilled(min, max, edit.hover == i ? IM_COL32(215, 215, 215, 230) : on ? IM_COL32(165, 75, 75, 230) : IM_COL32(40, 40, 40, 200), 3 * u);
		const ImVec2 c { min.x + 9 * u, min.y + 9 * u };
		const ImU32 ink = IM_COL32(200, 200, 200, 255);
		if (t == 0)
			moveGlyph(dl, c, u, ink);
		else if (t == 1)
			rotateGlyph(dl, c, u, ink);
		else
			floppyGlyph(dl, c, u, ink);
	}
}

bool handleMessage(HWND window, UINT msg, WPARAM wParam, LPARAM lParam)
{
	if (swallowEsc)
	{
		if ((msg == WM_KEYUP && wParam == VK_ESCAPE) || (msg == WM_KEYDOWN && wParam != VK_ESCAPE))
			swallowEsc = false;
		if (((msg == WM_KEYDOWN || msg == WM_KEYUP) && wParam == VK_ESCAPE) || (msg == WM_CHAR && wParam == 0x1B))
			return true;
	}
	if (!selecting && !editing)
		return false;
	const bool mouseOwned = !freeCamera;
	const ImVec2 at { float(GET_X_LPARAM(lParam)), float(GET_Y_LPARAM(lParam)) };
	switch (msg)
	{
	case WM_KEYDOWN:
		if (wParam != VK_ESCAPE)
			return false;
		// Esc leaves select mode without telling the server, like samp.dll; an edit reports its last state as cancelled.
		if (editing)
			edit.response = 0, edit.drag = -1;
		selecting = false, swallowEsc = true;
		return true;
	case WM_SETCURSOR:
	case WM_NULL:
	{
		POINT pt;
		if (GetCursorPos(&pt) && ScreenToClient(window, &pt))
			mouseX = pt.x, mouseY = pt.y;
		return false;
	}
	case WM_MOUSEMOVE:
		mouseX = int(at.x), mouseY = int(at.y);
		if (editing && mouseOwned)
		{
			if (edit.drag >= 0)
				dragTo(at);
			else
				edit.hover = hitTest(at);
		}
		return mouseOwned;
	case WM_LBUTTONDOWN:
		if (editing && mouseOwned && edit.response < 0)
		{
			const int hit = hitTest(at);
			if (hit >= 0 && hit < 3)
				edit.drag = hit, edit.last = at;
			else if (hit == 3 || hit == 4)
				edit.mode = hit == 3 ? Mode::Move : Mode::Rotate;
			else if (hit == 5)
				edit.response = 1;
		}
		return mouseOwned;
	case WM_LBUTTONUP:
		if (editing)
			edit.drag = -1, edit.hover = hitTest(at);
		else
			clicked = mouseOwned;
		return mouseOwned;
	case WM_INPUT:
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
		return mouseOwned;
	}
	return false;
}
}
