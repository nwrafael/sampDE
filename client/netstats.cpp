// SA-MP 0.3.7 F5 Client Network Stats overlay (matches samp.dll CNetStats::Draw @ 0x10060D70).
#include "netstats.hpp"

#include "render.hpp"

#include <windows.h>
#include <psapi.h>

#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>

namespace sampde::netstats
{
namespace
{
	Snapshot current {};
	std::atomic<bool> isConnected { false };

	// 1-second rate window (matches samp.dll CNetStats::Draw GetTickCount() - lastTick > 1000).
	ULONGLONG lastRateTick = 0;
	uint64_t lastBytesSent = 0;
	uint64_t lastBytesRecv = 0;
	double downloadKBps = 0.0;
	double uploadKBps = 0.0;

	void drawLine(ImDrawList* dl, ImFont* font, float size, ImVec2 pos, ImU32 color, const char* text)
	{
		for (const ImVec2 d : { ImVec2(-1, 0), ImVec2(1, 0), ImVec2(0, -1), ImVec2(0, 1) })
			dl->AddText(font, size, ImVec2(pos.x + d.x, pos.y + d.y), IM_COL32(0, 0, 0, 0xFF), text);
		dl->AddText(font, size, pos, color, text);
	}
}

void update(const Snapshot& snapshot)
{
	std::lock_guard lock(render::uiMutex);
	const ULONGLONG now = GetTickCount64();
	if (!snapshot.connected)
	{
		current = {};
		isConnected.store(false, std::memory_order_release);
		lastRateTick = 0;
		lastBytesSent = lastBytesRecv = 0;
		downloadKBps = uploadKBps = 0.0;
		return;
	}
	if (lastRateTick == 0)
	{
		lastRateTick = now;
		lastBytesSent = snapshot.bytesSent;
		lastBytesRecv = snapshot.bytesReceived;
	}
	else if (now - lastRateTick >= 1000)
	{
		const double dtSec = double(now - lastRateTick) / 1000.0;
		const uint64_t rxDelta = snapshot.bytesReceived >= lastBytesRecv ? snapshot.bytesReceived - lastBytesRecv : 0;
		const uint64_t txDelta = snapshot.bytesSent >= lastBytesSent ? snapshot.bytesSent - lastBytesSent : 0;
		downloadKBps = (double(rxDelta) / 1024.0) / dtSec;
		uploadKBps = (double(txDelta) / 1024.0) / dtSec;
		lastBytesRecv = snapshot.bytesReceived;
		lastBytesSent = snapshot.bytesSent;
		lastRateTick = now;
	}
	current = snapshot;
	isConnected.store(true, std::memory_order_release);
}

void reset()
{
	update({});
}

bool connected()
{
	return isConnected.load(std::memory_order_acquire);
}

void draw()
{
	if (!current.connected)
		return;

	const ImVec2 screen = ImGui::GetIO().DisplaySize;
	ImDrawList* dl = ImGui::GetForegroundDrawList();
	ImFont* font = ImGui::GetFont();
	const float size = std::max(14.0f, std::round(screen.y / 1080.0f * 18.0f));
	const float lineH = size + 3.0f;
	float y = 10.0f;
	const float x = 10.0f;

	// samp.dll header color: ARGB 0xFF8888EE (R=0x88, G=0x88, B=0xEE)
	constexpr ImU32 HeaderColor = IM_COL32(0x88, 0x88, 0xEE, 0xFF);
	constexpr ImU32 BodyColor = IM_COL32(0xFF, 0xFF, 0xFF, 0xFF);

	auto emit = [&](ImU32 color, const char* fmt, auto... args) {
		char buf[256];
		std::snprintf(buf, sizeof(buf), fmt, args...);
		drawLine(dl, font, size, ImVec2(x, y), color, buf);
		y += lineH;
	};

	drawLine(dl, font, size, ImVec2(x, y), HeaderColor, "Client Network Stats");
	y += lineH;

	emit(BodyColor, "Download Rate: %.2f KB/s", downloadKBps);
	emit(BodyColor, "Upload Rate: %.2f KB/s", uploadKBps);
	emit(BodyColor, "Vehicles: %u", current.vehicles);
	emit(BodyColor, "Vehicle Models: %u", current.vehicleModels);
	emit(BodyColor, "Players: %u", current.players);
	emit(BodyColor, "ObjectSlotsUsed: %u", current.objects);
	emit(BodyColor, "%s: %u", current.inVehicle ? "InCar Send Rate" : "OnFoot Send Rate", current.sendRate);

	PROCESS_MEMORY_COUNTERS pmc {};
	if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)))
	{
		emit(BodyColor, "Process Mem: %lluKB Working Set: %lluKB",
			static_cast<unsigned long long>(pmc.PagefileUsage >> 10),
			static_cast<unsigned long long>(pmc.WorkingSetSize >> 10));
	}

	const double packetLoss = current.messagesSent > 0
		? std::min(100.0, 100.0 * double(current.messageResends) / double(current.messagesSent))
		: 0.0;

	emit(BodyColor, "Messages in Send buffer: %u", current.messagesOnResendQueue);
	emit(BodyColor, "Messages sent: %u", current.messagesSent);
	emit(BodyColor, "Bytes sent: %llu", static_cast<unsigned long long>(current.bytesSent));
	emit(BodyColor, "Messages resent: %u", current.messageResends);
	emit(BodyColor, "Packetloss: %.1f%%", packetLoss);
	emit(BodyColor, "Messages received: %u", current.messagesReceived);
	emit(BodyColor, "Bytes received: %llu", static_cast<unsigned long long>(current.bytesReceived));
	emit(BodyColor, "Packets sent: %u", current.packetsSent);
	emit(BodyColor, "Packets received: %u", current.packetsReceived);
	emit(BodyColor, "Inst. KBits per second: %.1f", current.bitsPerSecond / 1000.0);
}
}
