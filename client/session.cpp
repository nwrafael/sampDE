#include "session.hpp"

#include "chat.hpp"
#include "game.hpp"
#include "log.hpp"

#include <client.hpp>

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <string>
#include <utility>

namespace sampde::session
{
namespace
{
	using namespace net;

	constexpr uint16_t MaxPlayers = 1000;
	constexpr float DegToRad = std::numbers::pi_v<float> / 180.0f;

	// SA-MP on-foot key bits and the pad buttons that drive them.
	enum : uint16_t { KeyAction = 1, KeyCrouch = 2, KeyFire = 4, KeySprint = 8, KeySecondaryAttack = 16, KeyJump = 32, KeyAim = 128, KeyWalk = 1024 };
	constexpr std::pair<int32_t, uint16_t> PadKeys[] = { { 4, KeyAction }, { 18, KeyCrouch }, { 17, KeyFire }, { 16, KeySprint }, { 15, KeySecondaryAttack },
		{ 14, KeyJump }, { 6, KeyAim } };

	// Sync velocities are per 50 Hz physics step.
	constexpr float StepMs = 20.0f;

	struct Remote
	{
		std::string name;
		uint32_t color = 0xFFFFFFFF;
		int32_t ped = -1;
	};

	Client client;
	std::string localName;
	std::array<Remote, MaxPlayers> remotes;
	Vec3 lastPos;
	ULONGLONG lastPosAt;
	uint16_t localId = 0xFFFF;
	uint32_t onFootRate = 40;
	bool spawned;
	SpawnInfo spawnInfo;
	ULONGLONG nextSync;

	bool loadModel(int32_t model)
	{
		game::command(0x0247, { model }); // REQUEST_MODEL
		game::command(0x038B);            // LOAD_ALL_MODELS_NOW
		return true;
	}

	void applySpawn(const SpawnInfo& info)
	{
		loadModel(int32_t(info.skin));
		game::command(0x09C7, { 0, int32_t(info.skin) }); // SET_PLAYER_MODEL
		int32_t ped = -1;
		game::command(0x01F5, { 0, &ped }); // GET_PLAYER_CHAR
		game::command(0x03CB, { info.pos.x, info.pos.y, info.pos.z }); // LOAD_SCENE
		game::command(0x00A1, { ped, info.pos.x, info.pos.y, info.pos.z });
		game::command(0x0173, { ped, info.rotation }); // SET_CHAR_HEADING
		game::command(0x0373);                         // SET_CAMERA_BEHIND_PLAYER
		log("spawned with skin %u at %.2f %.2f %.2f", info.skin, info.pos.x, info.pos.y, info.pos.z);
	}

	void removeRemote(uint16_t id)
	{
		Remote& r = remotes[id];
		if (r.ped != -1)
			game::command(0x009B, { r.ped }); // DELETE_CHAR
		r.ped = -1;
	}

	void sendSync()
	{
		int32_t ped = -1, health = 100, armour = 0;
		float heading = 0;
		OnFootSync sync;
		game::command(0x01F5, { 0, &ped });
		game::command(0x00A0, { ped, &sync.pos.x, &sync.pos.y, &sync.pos.z });
		game::command(0x0172, { ped, &heading }); // GET_CHAR_HEADING
		game::command(0x0226, { ped, &health });  // GET_CHAR_HEALTH
		game::command(0x04DD, { ped, &armour });  // GET_CHAR_ARMOUR
		sync.quat = { std::cos(heading * DegToRad / 2), 0, 0, std::sin(heading * DegToRad / 2) };
		sync.health = uint8_t(std::clamp(health, 0, 255));
		sync.armour = uint8_t(std::clamp(armour, 0, 255));

		int32_t leftX = 0, leftY = 0, rightX = 0, rightY = 0;
		game::command(0x0494, { 0, &leftX, &leftY, &rightX, &rightY }); // GET_POSITION_OF_ANALOGUE_STICKS
		sync.leftRight = uint16_t(leftX);
		sync.upDown = uint16_t(leftY);
		for (const auto [button, key] : PadKeys)
			if (game::command(0x00E1, { 0, button })) // IS_BUTTON_PRESSED
				sync.keys |= key;

		const ULONGLONG now = GetTickCount64();
		const float steps = float(now - lastPosAt) / StepMs;
		const Vec3 d { sync.pos.x - lastPos.x, sync.pos.y - lastPos.y, sync.pos.z - lastPos.z };
		if (lastPosAt && steps > 0 && d.x * d.x + d.y * d.y + d.z * d.z < 100.0f) // no velocity across teleports
			sync.velocity = { d.x / steps, d.y / steps, d.z / steps };
		lastPos = sync.pos;
		lastPosAt = now;
		BitStream bs;
		sync.write(bs);
		client.send(bs);
	}

	void registerHandlers()
	{
		client.onEvent = [](Event e) {
			static constexpr const char* names[] = { "joined", "failed", "full", "banned", "bad password", "kicked", "lost" };
			log("net: %s", names[int(e)]);
		};
		client.on(Rpc::InitGame, [](BitStream& bs) {
			InitGame init;
			if (!init.read(bs))
				return log("net: bad InitGame");
			localId = init.playerId;
			onFootRate = init.onFootRate;
			if (localId < MaxPlayers)
				remotes[localId].name = localName;
			log("connected to '%s' as id %u", init.hostname.c_str(), localId);
			BitStream req;
			req.Write(uint16_t(0));
			client.rpc(Rpc::RequestClass, &req);
		});
		client.on(Rpc::RequestClass, [](BitStream& bs) {
			RequestClassResponse res;
			if (!res.read(bs) || !res.allowed)
				return;
			spawnInfo = res.info;
			client.rpc(Rpc::RequestSpawn);
		});
		client.on(Rpc::RequestSpawn, [](BitStream& bs) {
			uint32_t allow = 0;
			if (!bs.Read(allow) || !allow)
				return;
			client.rpc(Rpc::Spawn);
			applySpawn(spawnInfo);
			spawned = true;
		});
		client.on(Rpc::SetSpawnInfo, [](BitStream& bs) {
			spawnInfo.read(bs);
		});
		client.on(Rpc::ClientMessage, [](BitStream& bs) {
			ClientMessage msg;
			if (msg.read(bs))
				chat::add(msg.text, msg.color);
		});
		client.on(Rpc::Chat, [](BitStream& bs) {
			Chat msg;
			if (!msg.read(bs) || msg.playerId >= MaxPlayers)
				return;
			const Remote& r = remotes[msg.playerId];
			char color[16];
			std::snprintf(color, sizeof(color), "{%06X}", r.color >> 8);
			chat::add(color + r.name + ": {FFFFFF}" + msg.text, r.color);
		});
		client.on(Rpc::ServerJoin, [](BitStream& bs) {
			ServerJoin j;
			if (j.read(bs) && j.playerId < MaxPlayers)
				remotes[j.playerId].name = j.name, remotes[j.playerId].color = j.color ? j.color : 0xFFFFFFFF;
		});
		client.on(Rpc::ServerQuit, [](BitStream& bs) {
			ServerQuit q;
			if (q.read(bs) && q.playerId < MaxPlayers)
				removeRemote(q.playerId), remotes[q.playerId].name.clear();
		});
		client.on(Rpc::WorldPlayerAdd, [](BitStream& bs) {
			WorldPlayerAdd a;
			if (!a.read(bs) || a.playerId >= MaxPlayers)
				return;
			removeRemote(a.playerId);
			Remote& r = remotes[a.playerId];
			loadModel(int32_t(a.skin));
			game::command(0x009A, { 4, int32_t(a.skin), a.pos.x, a.pos.y, a.pos.z, &r.ped }); // CREATE_CHAR
			game::command(0x0173, { r.ped, a.rotation });
			log("stream in %u %s ped %d", a.playerId, r.name.c_str(), r.ped);
		});
		client.on(Rpc::WorldPlayerRemove, [](BitStream& bs) {
			uint16_t id;
			if (bs.Read(id) && id < MaxPlayers)
				removeRemote(id);
		});
		client.on(Packet::PlayerSync, [](BitStream& bs) {
			OnFootSync s;
			uint16_t id;
			if (!s.read(bs, id) || id >= MaxPlayers || remotes[id].ped == -1)
				return;
			const int32_t ped = remotes[id].ped;
			game::command(0x00A1, { ped, s.pos.x, s.pos.y, s.pos.z - 1.0f }); // SET_CHAR_COORDINATES places feet at z
			game::command(0x0173, { ped, 2 * std::atan2(s.quat.z, s.quat.w) / DegToRad });
		});
	}

	std::string narrow(const wchar_t* s)
	{
		std::string out(WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr), '\0');
		WideCharToMultiByte(CP_UTF8, 0, s, -1, out.data(), int(out.size()), nullptr, nullptr);
		out.pop_back();
		return out;
	}
}

bool start()
{
	int argc = 0;
	wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	std::string name, host;
	uint16_t port = 7777;
	for (int i = 1; i + 1 < argc; ++i)
	{
		const std::wstring_view flag = argv[i];
		if (flag == L"-n")
			name = narrow(argv[++i]);
		else if (flag == L"-h")
			host = narrow(argv[++i]);
		else if (flag == L"-p")
			port = uint16_t(_wtoi(argv[++i]));
	}
	LocalFree(argv);
	if (name.empty() || host.empty())
		return false;

	localName = name;
	registerHandlers();
	wchar_t computer[MAX_COMPUTERNAME_LENGTH + 1];
	DWORD size = MAX_COMPUTERNAME_LENGTH + 1;
	GetComputerNameW(computer, &size);
	log("connecting to %s:%u as %s", host.c_str(), port, name.c_str());
	return client.connect(host, port, name, Client::makeSerial(narrow(computer)));
}

void tick()
{
	client.poll();
	for (const std::string& text : chat::takeOutgoing())
	{
		if (text == "/q" || text == "/quit")
		{
			client.disconnect();
			TerminateProcess(GetCurrentProcess(), 0);
		}
		BitStream bs;
		if (text[0] == '/')
		{
			bs.Write(uint32_t(text.size()));
			bs.Write(text.data(), unsigned(text.size()));
			client.rpc(Rpc::ServerCommand, &bs);
		}
		else
		{
			writeStr8(bs, text);
			client.rpc(Rpc::Chat, &bs);
		}
	}
	if (spawned && GetTickCount64() >= nextSync)
	{
		nextSync = GetTickCount64() + onFootRate;
		sendSync();
	}
}
}
