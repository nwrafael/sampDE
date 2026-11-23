#include "objectselect.hpp"

#include "game.hpp"
#include "labels.hpp"
#include "render.hpp"
#include "world.hpp"

#include <windowsx.h>

#include <atomic>

namespace sampde::objectselect
{
namespace
{
	using namespace net;

	constexpr float PickRange = 150.0f;

	Client* client;
	std::atomic<bool> selecting, freeCamera, clicked, swallowEsc;
	std::atomic<int> mouseX = -1, mouseY = -1;
}

void registerHandlers(Client& c)
{
	client = &c;
	c.on(Rpc::SelectObject, [](BitStream&) {
		clicked = false;
		selecting = true;
		render::wakeWindow();
	});
	c.on(Rpc::CancelEdit, [](BitStream&) {
		selecting = false;
		render::wakeWindow();
	});
}

void reset()
{
	selecting = freeCamera = clicked = false;
	mouseX = mouseY = -1;
}

void tick()
{
	world::ObjectHit hit;
	if (selecting)
	{
		// samp.dll hands the mouse back to the camera while Sprint is held.
		const bool held = game::command(0x00E1, { 0, 16 }); // IS_BUTTON_PRESSED
		if (held != freeCamera.exchange(held))
			render::wakeWindow();
		const int x = mouseX, y = mouseY;
		if (!held && x >= 0)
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
}

bool active()
{
	return selecting;
}

bool cursor()
{
	return selecting && !freeCamera;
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
	if (!selecting)
		return false;
	const bool mouseOwned = !freeCamera;
	switch (msg)
	{
	case WM_KEYDOWN:
		if (wParam != VK_ESCAPE)
			return false;
		// Esc leaves select mode without telling the server, like samp.dll.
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
		mouseX = GET_X_LPARAM(lParam), mouseY = GET_Y_LPARAM(lParam);
		return mouseOwned;
	case WM_LBUTTONUP:
		clicked = mouseOwned;
		return mouseOwned;
	case WM_INPUT:
	case WM_LBUTTONDOWN:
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
