#pragma once

// Loading screen drawn under the render cover until the connecting screen: SA-MP 0.3.7's (Classic, -t classic) or sampDE's (Modern).
namespace sampde::loadscreen
{
void init(); // render thread, after the ImGui backend and the chat font
// Any thread: a boot milestone at `reached` percent; the bar creeps toward `next` until the following one.
void progress(float reached, float next);
void draw(bool covered); // render thread, inside the ImGui frame
}
