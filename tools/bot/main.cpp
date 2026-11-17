// Headless SA-MP client used to validate the net layer against a real server.
#include <client.hpp>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>
#include <thread>

using namespace sampde::net;
using Clock = std::chrono::steady_clock;

int main(int argc, char** argv)
{
	const char* host = argc > 1 ? argv[1] : "127.0.0.1";
	const uint16_t port = argc > 2 ? uint16_t(std::atoi(argv[2])) : 7777;
	const char* name = argc > 3 ? argv[3] : "sampde_bot";
	const int seconds = argc > 4 ? std::atoi(argv[4]) : 15;
	// Lines to say after spawning, ';'-separated and 3 s apart; a leading '/' sends one as a command.
	std::vector<std::string> lines;
	std::istringstream script(argc > 5 ? argv[5] : "hello from sampDE");
	for (std::string line; std::getline(script, line, ';');)
		if (!line.empty())
			lines.push_back(line);
	size_t said = 0;

	Client client;
	bool spawned = false, done = false;
	uint16_t vehicle = 0xFFFF;
	int exitCode = 1;
	uint16_t myId = 0xFFFF;
	SpawnInfo spawn {};
	Clock::time_point spawnTime;

	client.onEvent = [&](Event e) {
		static const char* names[] = { "joined", "failed", "full", "banned", "bad password", "kicked", "lost" };
		std::printf("[bot] event: %s\n", names[int(e)]);
		if (e != Event::Joined)
			done = true;
	};
	client.on(Rpc::InitGame, [&](BitStream& bs) {
		InitGame init;
		if (!init.read(bs))
			return std::puts("[bot] bad InitGame"), void();
		myId = init.playerId;
		std::printf("[bot] InitGame: id %u host '%s' onfoot rate %u\n", init.playerId, init.hostname.c_str(), init.onFootRate);
		BitStream req;
		req.Write(uint16_t(0));
		client.rpc(Rpc::RequestClass, &req);
	});
	client.on(Rpc::RequestClass, [&](BitStream& bs) {
		RequestClassResponse res;
		if (!res.read(bs))
			return std::puts("[bot] bad RequestClass"), void();
		spawn = res.info;
		std::printf("[bot] class: allowed %u skin %u pos %.2f %.2f %.2f\n", res.allowed, res.info.skin, res.info.pos.x, res.info.pos.y, res.info.pos.z);
		client.rpc(Rpc::RequestSpawn);
	});
	client.on(Rpc::SetSpawnInfo, [&](BitStream& bs) { spawn.read(bs); });
	client.on(Rpc::RequestSpawn, [&](BitStream& bs) {
		uint32_t allow = 0;
		bs.Read(allow);
		std::printf("[bot] spawn response %u\n", allow);
		if (!allow)
			return;
		client.rpc(Rpc::Spawn);
		spawned = true;
		spawnTime = Clock::now();
	});
	client.on(Rpc::ClientMessage, [](BitStream& bs) {
		ClientMessage msg;
		if (msg.read(bs))
			std::printf("[bot] message %08X: %s\n", msg.color, msg.text.c_str());
	});
	client.on(Rpc::Chat, [](BitStream& bs) {
		Chat msg;
		if (msg.read(bs))
			std::printf("[bot] chat %u: %s\n", msg.playerId, msg.text.c_str());
	});
	client.on(Rpc::ServerJoin, [](BitStream& bs) {
		ServerJoin j;
		if (j.read(bs))
			std::printf("[bot] player joined %u %s\n", j.playerId, j.name.c_str());
	});
	client.on(Rpc::ServerQuit, [](BitStream& bs) {
		ServerQuit q;
		if (q.read(bs))
			std::printf("[bot] player quit %u reason %u\n", q.playerId, q.reason);
	});
	client.on(Rpc::WorldPlayerAdd, [](BitStream& bs) {
		WorldPlayerAdd a;
		if (a.read(bs))
			std::printf("[bot] stream in %u skin %u\n", a.playerId, a.skin);
	});
	client.on(Rpc::PutPlayerInVehicle, [&](BitStream& bs) {
		uint8_t seat;
		if (bs.Read(vehicle) && bs.Read(seat))
			std::printf("[bot] put in vehicle %u seat %u\n", vehicle, seat);
	});
	client.on(Packet::PlayerSync, [](BitStream& bs) {
		OnFootSync s;
		uint16_t id;
		if (s.read(bs, id))
			std::printf("[bot] sync %u pos %.2f %.2f %.2f hp %u keys %u ud %d lr %d vel %.3f %.3f\n", id, s.pos.x, s.pos.y, s.pos.z, s.health, s.keys,
				int16_t(s.upDown), int16_t(s.leftRight), s.velocity.x, s.velocity.y);
	});

	if (!client.connect(host, port, name, Client::makeSerial(name)))
		return std::puts("[bot] connect failed"), 1;

	const auto start = Clock::now();
	auto nextSync = start;
	while (!done && Clock::now() - start < std::chrono::seconds(seconds))
	{
		client.poll();
		const auto now = Clock::now();
		if (spawned && vehicle != 0xFFFF && now >= nextSync)
		{
			// Drives a circle at 15 m/s.
			static constexpr float Radius = 20.0f, Speed = 15.0f, Step = 0.1f;
			static float angle;
			angle += Speed / Radius * Step;
			VehicleSync sync;
			sync.vehicleId = vehicle;
			sync.pos = { spawn.pos.x + std::cos(angle) * Radius, spawn.pos.y + std::sin(angle) * Radius, spawn.pos.z };
			sync.quat = { std::cos(angle / 2), 0, 0, -std::sin(angle / 2) };
			sync.velocity = { -std::sin(angle) * Speed / 50, std::cos(angle) * Speed / 50, 0 };
			sync.keys = 8; // accelerate
			BitStream bs;
			sync.write(bs);
			client.send(bs);
			nextSync = now + std::chrono::milliseconds(100);
		}
		else if (spawned && now >= nextSync)
		{
			// Circles like a player: walk, stop, run, stop, sprint, stop.
			static constexpr struct { float speed; uint16_t keys; } Phases[] = { { 1.4f, 1024 }, { 0, 0 }, { 4.5f, 0 }, { 0, 0 }, { 7.0f, 8 }, { 0, 0 } };
			static constexpr float Radius = 8.0f, Step = 0.1f;
			static float angle;
			const float t = std::chrono::duration<float>(now - spawnTime).count();
			const auto& phase = Phases[int(t / 5.0f) % std::size(Phases)];
			angle += phase.speed / Radius * Step;
			OnFootSync sync;
			sync.pos = { spawn.pos.x + std::cos(angle) * Radius, spawn.pos.y + std::sin(angle) * Radius, spawn.pos.z };
			sync.quat = { std::cos(angle / 2), 0, 0, -std::sin(angle / 2) }; // heading = angle, SA-MP's -z rotation: facing along the circle
			sync.velocity = { -std::sin(angle) * phase.speed / 50, std::cos(angle) * phase.speed / 50, 0 };
			sync.upDown = phase.speed ? uint16_t(-128) : 0;
			sync.keys = phase.keys;
			sync.health = 100;
			BitStream bs;
			sync.write(bs);
			client.send(bs);
			nextSync = now + std::chrono::milliseconds(100);
			exitCode = 0;
		}
		if (spawned && said < lines.size() && now - spawnTime > std::chrono::seconds(2 + 3 * said))
		{
			const std::string& say = lines[said++];
			BitStream bs;
			if (say[0] == '/')
			{
				bs.Write(uint32_t(say.size()));
				bs.Write(say.data(), unsigned(say.size()));
				client.rpc(Rpc::ServerCommand, &bs);
			}
			else
			{
				writeStr8(bs, say);
				client.rpc(Rpc::Chat, &bs);
			}
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	std::printf("[bot] exiting, my id %u\n", myId);
	return exitCode;
}
