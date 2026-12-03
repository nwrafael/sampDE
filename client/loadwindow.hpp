#pragma once

struct HWND__;
struct IDXGISwapChain;

// The loading screen in its own topmost window, on its own thread and device, from DLL attach until the
// connecting screen: the game presents only a handful of frames while it boots, SA-MP's loading stays fluid.
namespace sampde::loadwindow
{
void open();
void follow(HWND__* window); // the game's swap chain window, once it has one
void followEarly(HWND__* window); // DX12 GDI mode: attach pure GDI child to game HWND before FWindowsWindow::Show
void close(); // any thread
bool owns(IDXGISwapChain* swapChain);
}
