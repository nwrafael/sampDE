// Headless SA-MP client used to validate the net layer against a real server.
#include <client.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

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
	bool spawned = false, botSpectating = false, done = false, stand = !lines.empty() && lines[0] == "@stand", dead = false, driveStraight = false;
	if (stand)
		said = 1;
	uint16_t vehicle = 0xFFFF, trailer = 0;
	uint8_t seat = 0;
	uint8_t health = 100;
	std::unordered_map<uint16_t, Vec3> vehicles;
	std::unordered_map<uint16_t, Vec3> players;
	int exitCode = 1;
	uint16_t myId = 0xFFFF;
	SpawnInfo spawn {};
	Clock::time_point spawnTime, respawnAt, jumpUntil;
	float straightDist = 0.0f;
	bool combatHold = false, faceTarget = false, aimHold = false;
	Vec3 curPos {}, holdPos {};
	Quat holdQuat {};
	uint8_t holdWeapon = 0;
	float aimPitchZ = 0.0f;
	int shootLeft = 0;
	Clock::time_point punchUntil {}, nextShot {}, nextCmdAt {};

	auto pickTarget = [&](uint16_t& id, Vec3& pos) -> bool {
		float best = 1e9f;
		bool found = false;
		const Vec3& ref = combatHold ? holdPos : curPos;
		for (const auto& [pid, ppos] : players)
		{
			if (pid == myId)
				continue;
			const float dx = ppos.x - ref.x, dy = ppos.y - ref.y, dz = ppos.z - ref.z;
			const float d = dx * dx + dy * dy + dz * dz;
			if (d < best)
				best = d, id = pid, pos = ppos, found = true;
		}
		return found;
	};
	auto faceQuat = [](const Vec3& from, const Vec3& to) -> Quat {
		const float h = std::atan2(-(to.x - from.x), to.y - from.y);
		return { std::cos(h / 2), 0, 0, -std::sin(h / 2) };
	};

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
		dead = false;
		health = 100;
		spawnTime = Clock::now();
	});
	client.on(Rpc::SetPlayerHealth, [&](BitStream& bs) {
		float hp = 100.0f;
		if (!bs.Read(hp))
			return;
		health = hp <= 0.0f ? 0 : uint8_t(std::min(hp, 255.0f));
		std::printf("[bot] health %.1f\n", hp);
		if (hp <= 0.0f && spawned && !dead)
		{
			dead = true;
			spawned = false;
			vehicle = 0xFFFF, seat = 0, trailer = 0;
			BitStream d;
			d.Write(uint8_t(255));
			d.Write(uint16_t(0xFFFF));
			client.rpc(Rpc::Death, &d);
			respawnAt = Clock::now() + std::chrono::seconds(3);
			std::puts("[bot] died, respawning in 3s");
		}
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
	client.on(Rpc::ServerQuit, [&](BitStream& bs) {
		ServerQuit q;
		if (q.read(bs))
		{
			players.erase(q.playerId);
			std::printf("[bot] player quit %u reason %u\n", q.playerId, q.reason);
		}
	});
	client.on(Rpc::WorldPlayerAdd, [&](BitStream& bs) {
		WorldPlayerAdd a;
		if (a.read(bs))
		{
			players[a.playerId] = a.pos;
			std::printf("[bot] stream in %u skin %u\n", a.playerId, a.skin);
		}
	});
	client.on(Rpc::WorldPlayerRemove, [&](BitStream& bs) {
		uint16_t id;
		if (bs.Read(id))
			players.erase(id);
	});
	client.on(Rpc::WorldVehicleAdd, [&](BitStream& bs) {
		WorldVehicleAdd v;
		if (v.read(bs))
		{
			vehicles[v.vehicleId] = v.pos;
			std::printf("[bot] vehicle add %u model %u pos %.2f %.2f %.2f\n", v.vehicleId, v.model, v.pos.x, v.pos.y, v.pos.z);
		}
	});
	client.on(Rpc::WorldVehicleRemove, [&](BitStream& bs) {
		uint16_t id;
		if (bs.Read(id))
			vehicles.erase(id);
	});
	client.on(Rpc::SetVehiclePos, [&](BitStream& bs) {
		uint16_t id;
		Vec3 pos;
		if (bs.Read(id) && read(bs, pos))
			vehicles[id] = pos;
	});
	client.on(Rpc::SetPlayerPos, [&](BitStream& bs) {
		if (read(bs, spawn.pos))
		{
			vehicle = 0xFFFF, seat = 0, trailer = 0;
			curPos = holdPos = spawn.pos;
			std::printf("[bot] set pos %.2f %.2f %.2f\n", spawn.pos.x, spawn.pos.y, spawn.pos.z);
		}
	});
	client.on(Rpc::TogglePlayerSpectating, [&](BitStream& bs) {
		uint32_t on = 0;
		if (!bs.Read(on))
			return;
		botSpectating = on != 0;
		std::printf("[bot] spectating %u\n", on);
		if (!botSpectating)
		{
			client.rpc(Rpc::Spawn);
			spawned = true;
			spawnTime = Clock::now();
		}
	});
	client.on(Rpc::PutPlayerInVehicle, [&](BitStream& bs) {
		if (bs.Read(vehicle) && bs.Read(seat))
			std::printf("[bot] put in vehicle %u seat %u\n", vehicle, seat);
	});
	client.on(Rpc::RemovePlayerFromVehicle, [&](BitStream&) {
		vehicle = 0xFFFF, seat = 0, trailer = 0;
		std::puts("[bot] removed from vehicle");
	});
	client.on(Rpc::AttachTrailerToVehicle, [&](BitStream& bs) {
		uint16_t tr, cab;
		if (bs.Read(tr) && bs.Read(cab) && cab == vehicle)
		{
			trailer = tr;
			std::printf("[bot] attach trailer %u to %u\n", tr, cab);
		}
	});
	client.on(Rpc::DetachTrailerFromVehicle, [&](BitStream& bs) {
		uint16_t cab;
		if (bs.Read(cab) && cab == vehicle)
		{
			trailer = 0;
			std::printf("[bot] detach trailer from %u\n", cab);
		}
	});
	client.on(Rpc::DamageVehicle, [](BitStream& bs) {
		uint16_t id;
		uint32_t panels, doors;
		uint8_t lights, tyres;
		if (bs.Read(id) && bs.Read(panels) && bs.Read(doors) && bs.Read(lights) && bs.Read(tyres))
			std::printf("[bot] damage veh %u panels %x doors %x lights %x tyres %x\n", id, panels, doors, lights, tyres);
	});
	client.on(Rpc::ClientCheck, [&](BitStream& bs) {
		ClientCheckRequest req;
		if (!req.read(bs))
			return;
		ClientCheckResponse resp { .type = req.type, .address = req.address, .result = 0 };
		switch (ClientCheckType(req.type))
		{
		case ClientCheckType::EntityFlags:
			resp.address = 0;
			break;
		case ClientCheckType::GtaMemory:
		case ClientCheckType::SampMemory:
		case ClientCheckType::ModelInfo:
		case ClientCheckType::ColModel:
			break;
		case ClientCheckType::SystemUptime:
		{
			const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now().time_since_epoch()).count();
			resp.address = uint32_t(ms);
			break;
		}
		default:
			return;
		}
		std::printf("[bot] clientcheck type=0x%02x req=0x%x off=%u cnt=%u -> addr=0x%x res=0x%02x\n",
			req.type, req.address, req.offset, req.count, resp.address, resp.result);
		BitStream out;
		resp.write(out);
		client.rpc(Rpc::ClientCheck, &out);
	});
	client.on(Packet::PlayerSync, [&](BitStream& bs) {
		OnFootSync s;
		uint16_t id;
		if (s.read(bs, id))
		{
			players[id] = s.pos;
			std::printf("[bot] sync %u pos %.2f %.2f %.2f hp %u keys %u ud %d lr %d vel %.3f %.3f\n", id, s.pos.x, s.pos.y, s.pos.z, s.health, s.keys,
				int16_t(s.upDown), int16_t(s.leftRight), s.velocity.x, s.velocity.y);
		}
	});
	client.on(Packet::VehicleSync, [](BitStream& bs) {
		VehicleSync s;
		uint16_t id;
		if (s.read(bs, id))
			std::printf("[bot] vsync %u veh %u trailer %u siren %u hp %.0f pos %.2f %.2f %.2f\n", id, s.vehicleId, s.trailerId, s.siren, s.health,
				s.pos.x, s.pos.y, s.pos.z);
	});
	client.on(Packet::PassengerSync, [](BitStream& bs) {
		PassengerSync s;
		uint16_t id;
		if (s.read(bs, id))
			std::printf("[bot] psync %u veh %u seat %u pos %.2f %.2f %.2f\n", id, s.vehicleId, s.seat, s.pos.x, s.pos.y, s.pos.z);
	});
	client.on(Packet::UnoccupiedSync, [&](BitStream& bs) {
		UnoccupiedSync s;
		uint16_t id;
		if (s.read(bs, id))
		{
			vehicles[s.vehicleId] = s.pos;
			std::printf("[bot] usync %u veh %u seat %u hp %.0f pos %.2f %.2f %.2f\n", id, s.vehicleId, s.seatId, s.health, s.pos.x, s.pos.y, s.pos.z);
		}
	});
	client.on(Packet::TrailerSync, [&](BitStream& bs) {
		TrailerSync s;
		uint16_t id;
		if (s.read(bs, id))
		{
			vehicles[s.vehicleId] = s.pos;
			std::printf("[bot] tsync %u veh %u pos %.2f %.2f %.2f\n", id, s.vehicleId, s.pos.x, s.pos.y, s.pos.z);
		}
	});
	client.on(Packet::BulletSync, [](BitStream& bs) {
		BulletSync s;
		uint16_t id;
		if (s.read(bs, id))
			std::printf("[bot] bullet %u weapon %u hit %u:%u origin %.2f %.2f %.2f pos %.2f %.2f %.2f\n", id, s.weapon, s.hitType, s.hitId,
				s.origin.x, s.origin.y, s.origin.z, s.hitPos.x, s.hitPos.y, s.hitPos.z);
	});
	client.on(Packet::MarkersSync, [](BitStream& bs) {
		uint32_t count = 0;
		if (!bs.Read(count))
			return;
		for (uint32_t i = 0; i < count; ++i)
		{
			MarkerEntry m;
			if (!readMarkerEntry(bs, m))
				break;
			if (m.active)
				std::printf("[bot] marker %u pos %d %d %d\n", m.playerId, m.x, m.y, m.z);
		}
	});

	if (!client.connect(host, port, name, Client::makeSerial(name)))
		return std::puts("[bot] connect failed"), 1;

	const auto start = Clock::now();
	auto nextSync = start;
	while (!done && Clock::now() - start < std::chrono::seconds(seconds))
	{
		client.poll();
		const auto now = Clock::now();
		if (dead && now >= respawnAt)
		{
			dead = false;
			client.rpc(Rpc::RequestSpawn);
		}
		if (spawned && !botSpectating && vehicle != 0xFFFF && seat == 0 && now >= nextSync)
		{
			static constexpr float Radius = 20.0f, Speed = 15.0f, Step = 0.1f;
			static float angle;
			VehicleSync sync;
			sync.vehicleId = vehicle;
			if (driveStraight)
			{
				straightDist += Speed * Step;
				sync.pos = { spawn.pos.x + 8.0f, spawn.pos.y - 10.0f + straightDist, spawn.pos.z };
				sync.quat = { 1, 0, 0, 0 }; // facing +Y
				sync.velocity = { 0, Speed / 50, 0 };
				if (straightDist >= 45.0f)
					driveStraight = false, straightDist = 0.0f; // transition into curve
			}
			else
			{
				// Drives a circle at 15 m/s.
				angle += Speed / Radius * Step;
				sync.pos = { spawn.pos.x + std::cos(angle) * Radius, spawn.pos.y + std::sin(angle) * Radius, spawn.pos.z };
				sync.quat = { std::cos(angle / 2), 0, 0, -std::sin(angle / 2) };
				sync.velocity = { -std::sin(angle) * Speed / 50, std::cos(angle) * Speed / 50, 0 };
			}
			sync.keys = 8; // accelerate
			sync.trailerId = trailer;
			BitStream bs;
			sync.write(bs);
			client.send(bs);
			if (trailer)
			{
				const float trAngle = angle - 9.0f / Radius;
				TrailerSync tsync;
				tsync.vehicleId = trailer;
				tsync.pos = { spawn.pos.x + std::cos(trAngle) * Radius, spawn.pos.y + std::sin(trAngle) * Radius, spawn.pos.z };
				tsync.quat = { std::cos(trAngle / 2), 0, 0, -std::sin(trAngle / 2) };
				tsync.velocity = { -std::sin(trAngle) * Speed / 50, std::cos(trAngle) * Speed / 50, 0 };
				tsync.turnVelocity = { 0, 0, Speed / Radius / 50 };
				BitStream tbs;
				tsync.write(tbs);
				client.send(tbs);
			}
			nextSync = now + std::chrono::milliseconds(100);
			exitCode = 0;
		}
		else if (spawned && vehicle != 0xFFFF && now >= nextSync)
		{
			PassengerSync sync;
			sync.vehicleId = vehicle;
			sync.seat = seat;
			sync.pos = vehicles.contains(vehicle) ? vehicles[vehicle] : spawn.pos;
			BitStream bs;
			sync.write(bs);
			client.send(bs);
			nextSync = now + std::chrono::milliseconds(100);
			exitCode = 0;
		}
		else if (spawned && !botSpectating && combatHold && now >= nextSync)
		{
			uint16_t tid = 0xFFFF;
			Vec3 tpos {};
			const bool hasTarget = pickTarget(tid, tpos);
			if (faceTarget && hasTarget)
				holdQuat = faceQuat(holdPos, tpos);
			uint16_t keys = 0;
			if (now < punchUntil)
				keys = 4, holdWeapon = 0;
			else if (shootLeft > 0)
				keys = 128 | 4, holdWeapon = 31;
			else if (aimHold)
				keys = 128, holdWeapon = 31;
			OnFootSync sync;
			sync.pos = holdPos;
			sync.quat = holdQuat;
			sync.keys = keys;
			sync.weapon = holdWeapon;
			sync.health = 100;
			BitStream bs;
			sync.write(bs);
			client.send(bs);
			if (aimHold || shootLeft > 0)
			{
				const float h = -2.0f * std::atan2(holdQuat.z, holdQuat.w);
				const float hx = -std::sin(h), hy = std::cos(h), hz = aimPitchZ;
				const float len = std::sqrt(hx * hx + hy * hy + hz * hz);
				AimSync async;
				async.camMode = 53;
				async.camFront = { hx / len, hy / len, hz / len };
				async.camPos = { holdPos.x - async.camFront.x * 2.0f, holdPos.y - async.camFront.y * 2.0f, holdPos.z + 0.7f };
				async.aimZ = -std::asin(std::clamp(async.camFront.z, -1.0f, 1.0f));
				async.camZoom = 63;
				async.weaponState = 2;
				async.aspectRatio = 198;
				BitStream abs;
				async.write(abs);
				client.send(abs);
			}
			if (shootLeft > 0 && now >= nextShot && hasTarget)
			{
				BulletSync bsync { .hitType = 1, .hitId = tid, .origin = { holdPos.x, holdPos.y, holdPos.z + 0.5f },
					.hitPos = { tpos.x, tpos.y, tpos.z + 0.3f }, .offset = { 0.0f, 0.0f, 0.3f }, .weapon = 31 };
				BitStream bbs;
				bsync.write(bbs);
				client.send(bbs);
				--shootLeft;
				nextShot = now + std::chrono::milliseconds(150);
				std::printf("[bot] shot -> %u (%d left)\n", tid, shootLeft);
			}
			nextSync = now + std::chrono::milliseconds(100);
			exitCode = 0;
		}
		else if (spawned && !botSpectating && now >= nextSync)
		{
			OnFootSync sync;
			if (stand)
			{
				sync.pos = { spawn.pos.x, spawn.pos.y + 1.3f, spawn.pos.z };
				sync.quat = { 1, 0, 0, 0 };
				sync.keys = now < jumpUntil ? 32 : 0;
			}
			else
			{
				// Circles like a player: walk, stop, run, stop, sprint, stop.
				static constexpr struct { float speed; uint16_t keys; } Phases[] = { { 1.4f, 1024 }, { 0, 0 }, { 4.5f, 0 }, { 0, 0 }, { 7.0f, 8 }, { 0, 0 } };
				static constexpr float Radius = 8.0f, Step = 0.1f;
				static float angle;
				const float t = std::chrono::duration<float>(now - spawnTime).count();
				const auto& phase = Phases[int(t / 5.0f) % std::size(Phases)];
				angle += phase.speed / Radius * Step;
				sync.pos = { spawn.pos.x + std::cos(angle) * Radius, spawn.pos.y + std::sin(angle) * Radius, spawn.pos.z };
				sync.quat = { std::cos(angle / 2), 0, 0, -std::sin(angle / 2) }; // heading = angle, SA-MP's -z rotation: facing along the circle
				sync.velocity = { -std::sin(angle) * phase.speed / 50, std::cos(angle) * phase.speed / 50, 0 };
				sync.upDown = phase.speed ? uint16_t(-128) : 0;
				sync.keys = phase.keys | (now < jumpUntil ? 32 : 0);
			}
			curPos = sync.pos;
			sync.health = health;
			BitStream bs;
			sync.write(bs);
			client.send(bs);
			nextSync = now + std::chrono::milliseconds(100);
			exitCode = 0;
		}
		if (spawned && said < lines.size() && shootLeft == 0 && now >= punchUntil && now >= nextCmdAt
			&& now - spawnTime > std::chrono::seconds(2 + 3 * said))
		{
			const std::string& say = lines[said++];
			nextCmdAt = now + std::chrono::seconds(3);
			BitStream bs;
			if (say == "@stand")
			{
				stand = true;
				std::puts("[bot] standing near spawn");
			}
			else if (say == "@walk")
			{
				stand = false;
				std::puts("[bot] walking circle");
			}
			else if (say == "@jump")
			{
				jumpUntil = now + std::chrono::milliseconds(250);
				std::puts("[bot] jumping");
			}
			else if (say == "@straight")
			{
				driveStraight = true;
				straightDist = 0.0f;
				std::puts("[bot] driving straight");
			}
			else if (say == "@curve")
			{
				driveStraight = false;
				std::puts("[bot] driving curve");
			}
			else if (say == "@push")
			{
				for (auto& [id, pos] : vehicles)
				{
					if (id == vehicle || id == trailer)
						continue;
					pos.x += 4.0f, pos.y += 2.0f;
					UnoccupiedSync usync { .vehicleId = id, .seatId = 0, .pos = pos, .velocity = { 0.08f, 0.04f, 0 }, .health = 925.0f };
					orthonormalize(usync.roll, usync.direction);
					usync.write(bs);
					client.send(bs);
					std::printf("[bot] pushed unoccupied %u to %.2f %.2f %.2f\n", id, pos.x, pos.y, pos.z);
					break;
				}
			}
			else if (say == "@bullet")
			{
				BulletSync bsync { .hitType = 0, .hitId = 0, .origin = { spawn.pos.x, spawn.pos.y, spawn.pos.z + 0.6f },
					.hitPos = { 1480.0f, 1236.0f, 10.82f }, .offset = { 1480.0f, 1236.0f, 10.82f }, .weapon = 31 };
				bsync.write(bs);
				client.send(bs);
				std::printf("[bot] sent bullet M4 to %.2f %.2f %.2f\n", bsync.hitPos.x, bsync.hitPos.y, bsync.hitPos.z);
			}
			else if (say == "@face")
			{
				if (!combatHold)
					holdPos = curPos;
				combatHold = true, faceTarget = true;
				uint16_t tid = 0xFFFF;
				Vec3 tpos {};
				if (pickTarget(tid, tpos))
				{
					holdQuat = faceQuat(holdPos, tpos);
					std::printf("[bot] face target %u at %.2f %.2f %.2f\n", tid, tpos.x, tpos.y, tpos.z);
				}
			}
			else if (say.rfind("@punch", 0) == 0)
			{
				if (!combatHold)
					holdPos = curPos;
				combatHold = true, faceTarget = true, holdWeapon = 0;
				uint16_t tid = 0xFFFF;
				Vec3 tpos {};
				if (pickTarget(tid, tpos))
				{
					const float dx = holdPos.x - tpos.x, dy = holdPos.y - tpos.y;
					const float d = std::hypot(dx, dy);
					if (d > 0.9f)
						holdPos = d > 1e-3f ? Vec3 { tpos.x + dx / d * 0.75f, tpos.y + dy / d * 0.75f, tpos.z }
											: Vec3 { tpos.x, tpos.y - 0.75f, tpos.z };
					holdQuat = faceQuat(holdPos, tpos);
					std::printf("[bot] punch target %u from %.2f %.2f %.2f\n", tid, holdPos.x, holdPos.y, holdPos.z);
				}
				int ms = 1500;
				if (say.size() > 7)
					ms = std::max(500, std::atoi(say.c_str() + 7));
				punchUntil = now + std::chrono::milliseconds(ms);
			}
			else if (say.rfind("@shoot", 0) == 0)
			{
				if (!combatHold)
					holdPos = curPos;
				combatHold = true, faceTarget = true, holdWeapon = 31;
				int n = 1;
				if (say.size() > 7)
					n = std::max(1, std::atoi(say.c_str() + 7));
				shootLeft = n, nextShot = now;
				std::printf("[bot] shoot %d rounds\n", n);
			}
			else if (say.rfind("@aim", 0) == 0)
			{
				if (!combatHold)
					holdPos = curPos;
				combatHold = true, faceTarget = true, aimHold = true, holdWeapon = 31;
				aimPitchZ = say.size() > 5 ? std::strtof(say.c_str() + 5, nullptr) : 0.45f;
				std::printf("[bot] aim weapon 31 pitchZ %.2f\n", aimPitchZ);
			}
			else if (say[0] == '/')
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
