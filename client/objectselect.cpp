#include "objectselect.hpp"
#include "input.hpp"

#include "chat.hpp"
#include "dialog.hpp"
#include "game.hpp"
#include "key_mapping.hpp"
#include "labels.hpp"
#include "render.hpp"
#include "world.hpp"

#include <imgui.h>
#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <cmath>

namespace sampde::textdraw
{
void cancelSelect();
}

namespace sampde::objectselect
{
namespace
{
	using namespace net;

	constexpr float PickRange = 150.0f;

	Client* client;
	std::atomic<bool> selecting, editing, freeCamera, clicked, swallowEsc;
	bool selectPressed;
	std::atomic<int> mouseX = -1, mouseY = -1;

	void clientToScreenPx(HWND window, int x, int y, int& outX, int& outY)
	{
		int screenW = 0, screenH = 0;
		game::screenSize(screenW, screenH);
		RECT rc {};
		if (screenW > 0 && screenH > 0 && window && GetClientRect(window, &rc) && rc.right > 0 && rc.bottom > 0)
		{
			outX = int(std::lround(double(x) * double(screenW) / double(rc.right)));
			outY = int(std::lround(double(y) * double(screenH) / double(rc.bottom)));
			return;
		}
		outX = x;
		outY = y;
	}

	// EditObject / EditAttachedObject, under render::uiMutex. Boxes 0..2 are the X/Y/Z handles, 3.. the toolbar.
	enum class Mode { Move, Rotate, Scale, Save };
	struct Edit
	{
		bool playerObject = false;
		uint16_t id = 0xFFFF;
		int slot = -1; // attachment index when editing an attached object
		world::Attachment attachment;
		Mode mode = Mode::Move;
		Vec3 pos, rot, scale { 1.0f, 1.0f, 1.0f }; // object pos/rot, or attachment offset/rot/scale
		Vec3 origPos, origRot, origScale { 1.0f, 1.0f, 1.0f };
		Vec3 origin, dir[3] { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
		float reach = 1.0f;
		ImVec2 boxMin[7], boxMax[7];
		bool shown[7] = {};
		ImVec2 axisPx[3]; // window pixels per metre along each axis
		int hover = -1;
		std::atomic<int> drag { -1 };
		ImVec2 last;
		bool dirty = false, unsent = false;
		int response = -1;
		ULONGLONG lastSent = 0;

		void reset()
		{
			playerObject = false;
			id = 0xFFFF;
			slot = -1;
			attachment = {};
			mode = Mode::Move;
			pos = {};
			rot = {};
			scale = { 1.0f, 1.0f, 1.0f };
			origPos = {};
			origRot = {};
			origScale = { 1.0f, 1.0f, 1.0f };
			origin = {};
			dir[0] = { 1, 0, 0 };
			dir[1] = { 0, 1, 0 };
			dir[2] = { 0, 0, 1 };
			reach = 1.0f;
			for (int i = 0; i < 7; ++i)
			{
				boxMin[i] = {};
				boxMax[i] = {};
				shown[i] = false;
			}
			for (int i = 0; i < 3; ++i)
				axisPx[i] = {};
			hover = -1;
			drag.store(-1, std::memory_order_release);
			last = {};
			dirty = false;
			unsent = false;
			response = -1;
			lastSent = 0;
		}
	} edit;

	float& axis(Vec3& v, int i)
	{
		return i == 0 ? v.x : i == 1 ? v.y : v.z;
	}

	int toolCount()
	{
		return edit.slot < 0 ? 3 : 4;
	}

	Mode tool(int t)
	{
		return edit.slot < 0 && t == 2 ? Mode::Save : Mode(t);
	}

	void sendEdit(int response)
	{
		BitStream bs;
		if (edit.slot >= 0)
		{
			const world::Attachment& a = edit.attachment;
			bs.Write(uint32_t(response)), bs.Write(uint32_t(edit.slot)), bs.Write(a.model), bs.Write(a.bone);
			for (const Vec3& v : { edit.pos, edit.rot, edit.scale })
				bs.Write(v.x), bs.Write(v.y), bs.Write(v.z);
			bs.Write(abgrToArgb(a.color1)), bs.Write(abgrToArgb(a.color2));
			client->rpc(Rpc::EditAttachedObject, &bs);
			edit.lastSent = GetTickCount64(), edit.unsent = false;
			return;
		}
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
		for (int i = 6; i >= 0; --i)
			if (edit.shown[i] && p.x >= edit.boxMin[i].x && p.x < edit.boxMax[i].x && p.y >= edit.boxMin[i].y && p.y < edit.boxMax[i].y)
				return i;
		return -1;
	}

	void dragTo(ImVec2 p)
	{
		const int dragAxis = edit.drag.load(std::memory_order_acquire);
		if (dragAxis < 0 || dragAxis >= 3)
			return;
		const ImVec2 d { p.x - edit.last.x, p.y - edit.last.y };
		edit.last = p;
		const ImVec2 a = edit.axisPx[dragAxis];
		const float len2 = a.x * a.x + a.y * a.y, metres = len2 > 1e-3f ? (d.x * a.x + d.y * a.y) / len2 : 0.0f;
		if (edit.mode == Mode::Move)
			axis(edit.pos, dragAxis) += metres;
		else if (edit.mode == Mode::Scale)
			axis(edit.scale, dragAxis) = std::max(0.01f, axis(edit.scale, dragAxis) + metres);
		else
		{
			const float px = len2 > 1e-3f ? (d.x * a.x + d.y * a.y) / std::sqrt(len2) : d.x;
			const float v = axis(edit.rot, dragAxis) + px * 0.5f;
			axis(edit.rot, dragAxis) = std::fmod(std::fmod(v, 360.0f) + 360.0f, 360.0f);
		}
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

	void scaleGlyph(ImDrawList* dl, ImVec2 c, float u, ImU32 col)
	{
		const float w = std::max(1.0f, u);
		dl->AddRect({ c.x - 5 * u, c.y - 3.5f * u }, { c.x + 5 * u, c.y + 4 * u }, col, 0, 0, w);
		dl->AddRect({ c.x - 3.5f * u, c.y - 2 * u }, { c.x + 3 * u, c.y + 2 * u }, col, 0, 0, w);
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
		textdraw::cancelSelect();
		editing = false;
		freeCamera = false;
		clicked = false;
		selectPressed = false;
		swallowEsc = false;
		{
			std::lock_guard lock(render::uiMutex);
			edit.reset();
		}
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
		textdraw::cancelSelect();
		labels::setHighlight({});
		{
			std::lock_guard lock(render::uiMutex);
			edit.reset();
			edit.playerObject = playerObject, edit.id = id, edit.pos = edit.origPos = edit.origin = pos, edit.rot = edit.origRot = rot;
			edit.reach = std::max(radius, 0.5f);
		}
		selecting = false, freeCamera = false, clicked = false, selectPressed = false, swallowEsc = false, editing = true;
		render::wakeWindow();
	});
	c.on(Rpc::EditAttachedObject, [](BitStream& bs) {
		uint32_t index;
		world::Attachment a;
		if (!bs.Read(index) || !world::localAttachment(index, a))
			return;
		textdraw::cancelSelect();
		labels::setHighlight({});
		{
			std::lock_guard lock(render::uiMutex);
			edit.reset();
			edit.slot = int(index), edit.attachment = a;
			edit.pos = edit.origPos = a.offset, edit.rot = edit.origRot = a.rot, edit.scale = edit.origScale = a.scale, edit.origin = a.at;
			edit.reach = std::max(a.radius, 0.5f);
		}
		selecting = false, freeCamera = false, clicked = false, selectPressed = false, swallowEsc = false, editing = true;
		render::wakeWindow();
	});
	c.on(Rpc::CancelEdit, [](BitStream&) {
		reset();
		render::wakeWindow();
	});
}

void reset()
{
	selecting = editing = freeCamera = clicked = swallowEsc = false;
	selectPressed = false;
	mouseX = mouseY = -1;
	labels::setHighlight({});
	std::lock_guard lock(render::uiMutex);
	edit.reset();
}

void tick()
{
	world::ObjectHit hit;
	if (selecting || editing)
	{
		// samp.dll hands the mouse back to the camera while Sprint (Space) is held.
		DWORD fgPid = 0;
		GetWindowThreadProcessId(GetForegroundWindow(), &fgPid);
		const bool focused = fgPid == GetCurrentProcessId();
		const bool held = focused && !chat::inputOpen() && !dialog::active()
			&& (game::hidDown(keys::HidSprint) || ((GetAsyncKeyState(VK_SPACE) & 0x8000) != 0));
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
	{
		if (edit.slot >= 0)
			world::setLocalAttachment(uint32_t(edit.slot), edit.pos, edit.rot, edit.scale);
		else
			world::setObjectTransform(edit.id, edit.pos, edit.rot);
		edit.dirty = false, edit.unsent = true;
	}
	if (edit.response >= 0)
	{
		if (edit.response == 0)
		{
			edit.pos = edit.origPos, edit.rot = edit.origRot, edit.scale = edit.origScale;
			if (edit.slot >= 0)
				world::setLocalAttachment(uint32_t(edit.slot), edit.pos, edit.rot, edit.scale);
			else
				world::setObjectTransform(edit.id, edit.pos, edit.rot);
		}
		sendEdit(edit.response);
		edit.reset(), editing = false;
		render::wakeWindow();
		return;
	}
	// Attachments only report the end of the edit: open.mp (like samp.dll's server) ends the edit on any response.
	if (edit.unsent && edit.slot < 0 && GetTickCount64() - edit.lastSent >= 100)
		sendEdit(2);
	Vec3 pos, rot;
	float radius;
	world::Attachment a;
	const bool alive = edit.slot >= 0 ? world::localAttachment(uint32_t(edit.slot), a) : world::objectTransform(edit.id, pos, rot, radius);
	if (!alive)
	{
		edit.reset(), editing = false; // destroyed under the editor
		render::wakeWindow();
		return;
	}
	if (edit.slot < 0)
	{
		edit.origin = pos;
		return;
	}
	// Attachments move along the bone's axes; the slot's object may only be created on a later frame.
	edit.attachment.placed = a.placed;
	if (!a.placed)
		return;
	edit.reach = std::max(a.radius, 0.5f);
	edit.origin = a.at;
	const game::Matrix& m = a.axes;
	edit.dir[0] = { m.right.x, m.right.y, m.right.z }, edit.dir[1] = { m.forward.x, m.forward.y, m.forward.z };
	edit.dir[2] = { m.up.x, m.up.y, m.up.z };
}

bool active()
{
	return selecting || editing;
}

bool isEditingObject(uint16_t id)
{
	if (!editing.load(std::memory_order_acquire))
		return false;
	std::lock_guard lock(render::uiMutex);
	return editing.load(std::memory_order_relaxed) && edit.slot < 0 && edit.id == id;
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
	if ((edit.slot >= 0 && !edit.attachment.placed) || !labels::project(edit.origin, centre))
		return;
	ImDrawList* dl = ImGui::GetForegroundDrawList();
	const float u = std::round(ImGui::GetIO().DisplaySize.y / 1080.0f * 18.0f) / 18.0f;
	const int dragAxis = edit.drag.load(std::memory_order_acquire);
	const ImU32 axisColor[3] = { IM_COL32(150, 150, 240, 255), IM_COL32(230, 140, 150, 255), IM_COL32(120, 210, 140, 255) };
	for (int i = 0; i < 3; ++i)
	{
		const Vec3& d = edit.dir[i];
		const Vec3 p { edit.origin.x + d.x * edit.reach, edit.origin.y + d.y * edit.reach, edit.origin.z + d.z * edit.reach };
		ImVec2 at;
		if (!labels::project(p, at))
			continue;
		edit.axisPx[i] = { (at.x - centre.x) / edit.reach, (at.y - centre.y) / edit.reach };
		const ImVec2 min { std::round(at.x - 9 * u), std::round(at.y - 8 * u) }, max { min.x + 18 * u, min.y + 16 * u };
		const bool lit = edit.hover == i || dragAxis == i;
		edit.boxMin[i] = min, edit.boxMax[i] = max, edit.shown[i] = dragAxis < 0 || dragAxis == i;
		if (!edit.shown[i])
			continue;
		dl->AddRectFilled(min, max, lit ? IM_COL32(215, 215, 215, 230) : IM_COL32(40, 40, 40, 153), 3 * u);
		const ImVec2 glyph { min.x + 7.5f * u, min.y + 7 * u };
		if (edit.mode == Mode::Move)
			moveGlyph(dl, glyph, u, axisColor[i]);
		else if (edit.mode == Mode::Rotate)
			rotateGlyph(dl, glyph, u, axisColor[i]);
		else
			scaleGlyph(dl, glyph, u, axisColor[i]);
		letterGlyph(dl, i, { min.x + 11.5f * u, min.y + 9 * u }, u, axisColor[i]);
	}
	// Toolbar: centred under an object; right of an attachment, at its height.
	Vec3 below = edit.origin;
	below.z -= edit.reach;
	ImVec2 bar = centre;
	if (dragAxis >= 0 || (edit.slot < 0 && !labels::project(below, bar)))
		return;
	const float first = edit.slot < 0 ? bar.x - 22 * u : bar.x + 72 * u;
	for (int t = 0; t < toolCount(); ++t)
	{
		const int i = 3 + t;
		const ImVec2 min { std::round(first + t * 22 * u - 9 * u), std::round(bar.y - 9 * u) }, max { min.x + 18 * u, min.y + 18 * u };
		edit.boxMin[i] = min, edit.boxMax[i] = max, edit.shown[i] = true;
		const Mode m = tool(t);
		dl->AddRectFilled(min, max, edit.hover == i ? IM_COL32(215, 215, 215, 230) : m == edit.mode ? IM_COL32(140, 40, 40, 200) : IM_COL32(40, 40, 40, 153), 3 * u);
		const ImVec2 c { min.x + 9 * u, min.y + 9 * u };
		const ImU32 ink = IM_COL32(200, 200, 200, 255);
		if (m == Mode::Move)
			moveGlyph(dl, c, u, ink);
		else if (m == Mode::Rotate)
			rotateGlyph(dl, c, u, ink);
		else if (m == Mode::Scale)
			scaleGlyph(dl, c, u, ink);
		else
			floppyGlyph(dl, c, u, ink);
	}
}

bool handleMessage(HWND window, UINT msg, WPARAM wParam, LPARAM lParam)
{
	if ((msg == WM_ACTIVATEAPP && !wParam) || (msg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE) || msg == WM_KILLFOCUS)
	{
		swallowEsc = false;
		freeCamera = false;
		selectPressed = false;
		edit.drag.store(-1, std::memory_order_release);
		return false;
	}
	if (input::consumeSwallowedEsc(swallowEsc, msg, wParam, lParam))
		return true;
	if (!selecting && !editing)
	{
		selectPressed = false;
		return false;
	}
	const bool mouseOwned = !freeCamera;
	const ImVec2 at { float(GET_X_LPARAM(lParam)), float(GET_Y_LPARAM(lParam)) };
	switch (msg)
	{
	case WM_KEYDOWN:
		if (wParam != VK_ESCAPE)
			return false;
		// Esc leaves select mode without telling the server, like samp.dll; an edit reports its last state as cancelled.
		if (editing)
			edit.response = 0, edit.drag.store(-1, std::memory_order_release);
		selecting = false, freeCamera = false, selectPressed = false, swallowEsc = true;
		return true;
	case WM_SETCURSOR:
	case WM_NULL:
	{
		POINT pt;
		if (GetCursorPos(&pt) && ScreenToClient(window, &pt))
		{
			int mx = 0, my = 0;
			clientToScreenPx(window, pt.x, pt.y, mx, my);
			mouseX = mx, mouseY = my;
		}
		return false;
	}
	case WM_MOUSEMOVE:
	{
		int mx = 0, my = 0;
		clientToScreenPx(window, int(at.x), int(at.y), mx, my);
		mouseX = mx, mouseY = my;
		if (editing && mouseOwned)
		{
			if (edit.drag.load(std::memory_order_acquire) >= 0)
				dragTo(at);
			else
				edit.hover = hitTest(at);
		}
		return mouseOwned;
	}
	case WM_LBUTTONDOWN:
		if (editing && mouseOwned && edit.response < 0)
		{
			const int hit = hitTest(at);
			if (hit >= 0 && hit < 3)
				edit.drag.store(hit, std::memory_order_release), edit.last = at;
			else if (hit >= 3 && tool(hit - 3) == Mode::Save)
				edit.response = 1;
			else if (hit >= 3)
				edit.mode = tool(hit - 3);
		}
		else if (selecting && mouseOwned)
		{
			int mx = 0, my = 0;
			clientToScreenPx(window, int(at.x), int(at.y), mx, my);
			mouseX = mx, mouseY = my;
			selectPressed = true;
		}
		return mouseOwned;
	case WM_LBUTTONUP:
		if (editing)
			edit.drag.store(-1, std::memory_order_release), edit.hover = hitTest(at);
		else if (selectPressed)
			selectPressed = false, clicked = mouseOwned;
		return mouseOwned;
	}
	if (msg == WM_INPUT || (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST))
		return mouseOwned;
	return false;
}
}
