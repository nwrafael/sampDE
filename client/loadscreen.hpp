#pragma once

// Loading screen drawn under the render cover until the connecting screen: SA-MP 0.3.7's (Classic, -t classic) or sampDE's (Modern).
namespace sampde::loadscreen
{
void init(); // per ImGui context, after its backend (render thread: after the chat font)
// Any thread: a boot milestone at `reached` percent; the bar creeps toward `next`, which the following one
// usually arrives `seconds` later.
void progress(float reached, float next, float seconds);
float percent(); // any thread: current smoothed progress in [0, 100]
void draw(bool covered); // inside the ImGui frame
void forget(); // before the current ImGui context is destroyed
}
