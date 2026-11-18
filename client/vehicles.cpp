#include "vehicles.hpp"

#include "game.hpp"
#include "log.hpp"
#include "memory.hpp"

#include <cctype>
#include <cmath>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>

namespace sampde::vehicles
{
namespace
{
	using namespace net;
	using game::command;

	struct Damage
	{
		uint32_t panels = 0, doors = 0;
		uint8_t lights = 0, tyres = 0;
		bool operator==(const Damage&) const = default;
	};

	struct Entry
	{
		int32_t handle = -1;
		int32_t objectiveBlip = -1;
		int8_t engine = -1, lights = -1;
		Damage damage;
		bool deadSent = false;
	};

	std::unordered_map<uint16_t, Entry> pool;
	Client* netClient;
	bool manualEngineLights;

	bool hasDamageManager(const uint8_t* v)
	{
		const int32_t cls = *reinterpret_cast<const int32_t*>(v + 0x890);
		const int32_t sub = *reinterpret_cast<const int32_t*>(v + 0x894);
		return cls == 0 && sub != 5 && sub != 6 && sub != 10;
	}

	Damage readDamage(int32_t car)
	{
		const uint8_t* v = game::vehiclePtr(car);
		if (!v)
			return {};
		if (*reinterpret_cast<const int32_t*>(v + 0x894) == 9) // CBike
			return { 0, 0, 0, uint8_t((v[0x974] ? 2 : 0) | (v[0x975] ? 1 : 0)) };
		if (!hasDamageManager(v))
			return {};
		return {
			.panels = *reinterpret_cast<const uint32_t*>(v + 0x8BC),
			.doors = uint32_t(v[0x8B1] & 7) | (uint32_t(v[0x8B2] & 7) << 8) | (uint32_t(v[0x8B3] & 7) << 16) | (uint32_t(v[0x8B4] & 7) << 24),
			.lights = uint8_t(*reinterpret_cast<const uint32_t*>(v + 0x8B8) & 0xFF),
			.tyres = uint8_t((v[0x8AD] ? 8 : 0) | (v[0x8AE] ? 4 : 0) | (v[0x8AF] ? 2 : 0) | (v[0x8B0] ? 1 : 0)),
		};
	}

	void applyDamage(Entry& e, const Damage& d)
	{
		uint8_t* v = game::vehiclePtr(e.handle);
		if (!v)
			return;
		if (*reinterpret_cast<const int32_t*>(v + 0x894) == 9)
		{
			v[0x974] = (d.tyres & 2) != 0;
			v[0x975] = (d.tyres & 1) != 0;
			e.damage = readDamage(e.handle);
			return;
		}
		if (!hasDamageManager(v))
			return;
		const int32_t lock = *reinterpret_cast<const int32_t*>(v + 0x7EC);
		auto** vtbl = *reinterpret_cast<void***>(v);
		reinterpret_cast<void (*)(void*)>(vtbl[0x1C8 / 8])(v); // CAutomobile::Fix
		*reinterpret_cast<int32_t*>(v + 0x7EC) = lock;
		v[0x8AD] = (d.tyres & 8) != 0, v[0x8AE] = (d.tyres & 4) != 0, v[0x8AF] = (d.tyres & 2) != 0, v[0x8B0] = (d.tyres & 1) != 0;
		for (int i = 0; i < 4; ++i)
		{
			const uint8_t b = (d.doors >> (i * 8)) & 0xFF;
			v[0x8B1 + i] = (b & 4) ? 4 : (b & 3);
		}
		*reinterpret_cast<uint32_t*>(v + 0x8B8) = d.lights;
		*reinterpret_cast<uint32_t*>(v + 0x8BC) = d.panels;
		reinterpret_cast<void (*)(void*)>(vtbl[0x1D0 / 8])(v); // CAutomobile::SetupDamageAfterLoad
		e.damage = readDamage(e.handle);
	}

	void setPlate(int32_t car, std::string_view text)
	{
		using Fn = uint64_t (*)(void* vehicle, const void* modelInfo);
		static const auto fn = reinterpret_cast<Fn>(mem::find(
			"4C 8B DC 55 53 57 41 54 41 57 49 8D AB 18 FF FF FF 48 81 EC C0 01 00 00 48 8B 05 ? ? ? ? 48 33 C4 48 89 45 70 49 89 73 18 45 33 E4 44 38 62 70"));
		uint8_t* v = game::vehiclePtr(car);
		if (!fn || !v)
			return;
		// CustomCarPlate_TextureCreate reads modelInfo + 0x70 (plate text) and + 0x79 (plate style, 0xFF = current town).
		uint8_t fake[0x80] {};
		fake[0x79] = 0xFF;
		size_t out = 0;
		for (size_t i = 0; i < text.size() && out < 8; ++i)
		{
			if (i + 7 < text.size() && text[i] == '{' && text[i + 7] == '}')
			{
				bool hex = true;
				for (size_t k = 1; k <= 6; ++k)
					hex &= std::isxdigit(uint8_t(text[i + k])) != 0;
				if (hex)
				{
					i += 7;
					continue;
				}
			}
			fake[0x70 + out++] = uint8_t(text[i]);
		}
		if (!out)
			fake[0x70] = ' ';
		fn(v, fake);
	}

	void setObjective(Entry& e, int8_t objective)
	{
		if (objective == 1 && e.objectiveBlip == -1)
			command(0x0186, { e.handle, &e.objectiveBlip }); // ADD_BLIP_FOR_CAR
		else if (objective == 0 && e.objectiveBlip != -1)
			command(0x0164, { e.objectiveBlip }), e.objectiveBlip = -1; // REMOVE_BLIP
	}

	void addComponent(int32_t car, uint32_t comp)
	{
		int32_t mod = -1;
		if (comp >= 1000 && comp <= 1193)
			game::loadModel(int32_t(comp)), command(0x06E7, { car, int32_t(comp), &mod }); // ADD_VEHICLE_MOD
	}

	void destroy(uint16_t id)
	{
		const auto it = pool.find(id);
		if (it == pool.end())
			return;
		if (it->second.objectiveBlip != -1)
			command(0x0164, { it->second.objectiveBlip });
		command(0x00A6, { it->second.handle }); // DELETE_CAR
		pool.erase(it);
	}

	// SA-MP positions are the vehicle's centre; CREATE_CAR / SET_CAR_COORDINATES lift it onto its wheels.
	void placeExact(int32_t car, const Vec3& pos)
	{
		if (game::Matrix* m = game::matrixOf(game::vehiclePtr(car)))
			m->pos = { pos.x, pos.y, pos.z };
	}
}

void registerHandlers(Client& client)
{
	netClient = &client;
	client.on(Rpc::WorldVehicleAdd, [](BitStream& bs) {
		WorldVehicleAdd v;
		if (!v.read(bs))
			return;
		destroy(v.vehicleId);
		if (v.model < 400 || v.model > 611)
			return;
		int32_t car = -1;
		game::loadModel(int32_t(v.model));
		command(0x00A5, { int32_t(v.model), v.pos.x, v.pos.y, v.pos.z, &car }); // CREATE_CAR
		if (car == -1)
			return;
		command(0x0175, { car, v.angle }); // SET_CAR_HEADING
		placeExact(car, v.pos);
		const int32_t c1 = int32_t(v.bodyColor1) >= 0 ? int32_t(v.bodyColor1) : int32_t(v.color1);
		const int32_t c2 = int32_t(v.bodyColor2) >= 0 ? int32_t(v.bodyColor2) : int32_t(v.color2);
		command(0x0229, { car, c1, c2 });            // CHANGE_CAR_COLOUR
		command(0x0224, { car, int32_t(v.health) }); // SET_CAR_HEALTH
		if (v.interior)
			command(0x0840, { car, int32_t(v.interior) }); // LINK_CAR_TO_INTERIOR
		if (v.paintjob >= 1 && v.paintjob <= 3)
			command(0x06ED, { car, int32_t(v.paintjob) - 1 }); // CHANGE_VEHICLE_PAINTJOB
		for (const uint8_t m : v.mods)
			if (m)
				addComponent(car, 999u + m);
		if (manualEngineLights)
			command(0x0918, { car, 0 }), command(0x067F, { car, 1 }); // SET_CAR_ENGINE_ON / FORCE_CAR_LIGHTS
		Entry& e = pool[v.vehicleId];
		e.handle = car;
		const Damage dmg { v.panelDamage, v.doorDamage, v.lightDamage, v.tyreDamage };
		if (dmg != Damage {})
			applyDamage(e, dmg);
		else
			e.damage = readDamage(car);
		log("vehicle %u model %u handle %d", v.vehicleId, v.model, car);
	});
	client.on(Rpc::WorldVehicleRemove, [](BitStream& bs) {
		uint16_t id;
		if (bs.Read(id))
			destroy(id);
	});
	client.on(Rpc::SetVehicleHealth, [](BitStream& bs) {
		uint16_t id;
		float health;
		if (bs.Read(id) && bs.Read(health) && pool.contains(id))
			command(0x0224, { pool[id].handle, int32_t(health) });
	});
	client.on(Rpc::SetVehiclePos, [](BitStream& bs) {
		uint16_t id;
		Vec3 pos;
		if (bs.Read(id) && read(bs, pos) && pool.contains(id))
			placeExact(pool[id].handle, pos);
	});
	client.on(Rpc::SetVehicleZAngle, [](BitStream& bs) {
		uint16_t id;
		float angle;
		if (bs.Read(id) && bs.Read(angle) && pool.contains(id))
			command(0x0175, { pool[id].handle, angle });
	});
	client.on(Rpc::LinkVehicleToInterior, [](BitStream& bs) {
		uint16_t id;
		uint8_t interior;
		if (bs.Read(id) && bs.Read(interior) && pool.contains(id))
			command(0x0840, { pool[id].handle, int32_t(interior) });
	});
	client.on(Rpc::SetVehicleVelocity, [](BitStream& bs) {
		uint8_t type;
		Vec3 vel;
		if (!bs.Read(type) || !read(bs, vel))
			return;
		const int32_t ped = game::localPed();
		int32_t car = -1;
		if (!command(0x00DF, { ped }))
			return;
		command(0x03C0, { ped, &car });
		uint8_t* v = game::vehiclePtr(car);
		if (!v || idOf(car) == 0xFFFF)
			return;
		if (type == 0)
			*game::moveSpeed(v) = { vel.x, vel.y, vel.z };
		else if (type == 1)
			*game::turnSpeed(v) = { vel.x, vel.y, vel.z };
	});
	client.on(Rpc::DamageVehicle, [](BitStream& bs) {
		uint16_t id;
		Damage d;
		if (bs.Read(id) && bs.Read(d.panels) && bs.Read(d.doors) && bs.Read(d.lights) && bs.Read(d.tyres) && pool.contains(id))
			applyDamage(pool[id], d);
	});
	client.on(Rpc::SetNumberPlate, [](BitStream& bs) {
		uint16_t id;
		std::string plate;
		if (bs.Read(id) && readStr<uint8_t>(bs, plate) && pool.contains(id))
			setPlate(pool[id].handle, plate);
	});
	client.on(Rpc::ScmEvent, [](BitStream& bs) {
		uint16_t playerId;
		uint32_t event, vehicleId, arg1, arg2;
		if (!bs.Read(playerId) || !bs.Read(event) || !bs.Read(vehicleId) || !bs.Read(arg1) || !bs.Read(arg2))
			return;
		const auto it = pool.find(uint16_t(vehicleId));
		if (it == pool.end())
			return;
		switch (event)
		{
		case 1: command(0x06ED, { it->second.handle, arg1 >= 3 ? -1 : int32_t(arg1) }); break; // CHANGE_VEHICLE_PAINTJOB (-1 clears)
		case 2: addComponent(it->second.handle, arg1); break;
		case 3: command(0x0229, { it->second.handle, int32_t(arg1), int32_t(arg2) }); break;
		}
	});
	client.on(Rpc::RemoveVehicleComponent, [](BitStream& bs) {
		uint16_t id, comp;
		if (bs.Read(id) && bs.Read(comp) && pool.contains(id))
			command(0x06E8, { pool[id].handle, int32_t(comp) }); // REMOVE_VEHICLE_MOD
	});
	client.on(Rpc::SetVehicleParams, [](BitStream& bs) {
		uint16_t id;
		int8_t engine, lights, alarm, doors, bonnet, boot, objective;
		if (!bs.Read(id) || !bs.Read(engine) || !bs.Read(lights) || !bs.Read(alarm) || !bs.Read(doors) || !bs.Read(bonnet)
			|| !bs.Read(boot) || !bs.Read(objective) || !pool.contains(id))
			return;
		int8_t siren = -1, carDoors[4] { -1, -1, -1, -1 };
		if (bs.GetNumberOfUnreadBits() >= 40)
			bs.Read(siren), bs.Read(carDoors[0]), bs.Read(carDoors[1]), bs.Read(carDoors[2]), bs.Read(carDoors[3]);
		Entry& e = pool[id];
		if (engine != -1)
			e.engine = engine, command(0x0918, { e.handle, int32_t(engine == 1) }); // SET_CAR_ENGINE_ON
		if (lights != -1)
			e.lights = lights, command(0x067F, { e.handle, lights == 1 ? 2 : 1 }); // FORCE_CAR_LIGHTS: 2 on, 1 off
		if (alarm != -1)
			if (uint8_t* v = game::vehiclePtr(e.handle))
				*reinterpret_cast<uint16_t*>(v + 0x6A4) = alarm == 1 ? 20000 : 0; // CVehicle::m_nAlarmState (ms)
		if (doors != -1)
			command(0x020A, { e.handle, doors == 1 ? 2 : 1 }); // LOCK_CAR_DOORS: 2 locked, 1 unlocked
		if (bonnet != -1)
			command(0x08A6, { e.handle, 0, bonnet == 1 ? 1.0f : 0.0f }); // OPEN_CAR_DOOR_A_BIT
		if (boot != -1)
			command(0x08A6, { e.handle, 1, boot == 1 ? 1.0f : 0.0f });
		if (siren != -1)
			command(0x0397, { e.handle, int32_t(siren == 1) });
		for (int i = 0; i < 4; ++i)
			if (carDoors[i] != -1)
				command(0x08A6, { e.handle, 2 + i, carDoors[i] == 1 ? 1.0f : 0.0f });
		setObjective(e, objective);
		e.damage = readDamage(e.handle);
	});
	client.on(Rpc::SetVehicleParamsForPlayer, [](BitStream& bs) {
		uint16_t id;
		uint8_t objective, doors;
		if (!bs.Read(id) || !bs.Read(objective) || !bs.Read(doors) || !pool.contains(id))
			return;
		Entry& e = pool[id];
		setObjective(e, objective ? 1 : 0);
		command(0x020A, { e.handle, doors ? 2 : 1 });
	});
	client.on(Rpc::PutPlayerInVehicle, [](BitStream& bs) {
		uint16_t id;
		uint8_t seat;
		if (!bs.Read(id) || !bs.Read(seat) || !pool.contains(id))
			return;
		putIn(game::localPed(), pool[id].handle, seat);
	});
	client.on(Rpc::RemovePlayerFromVehicle, [](BitStream&) {
		const int32_t ped = game::localPed();
		int32_t car = -1;
		if (command(0x00DF, { ped }))                     // IS_CHAR_IN_ANY_CAR
			command(0x03C0, { ped, &car }), command(0x0633, { ped, car }); // TASK_LEAVE_CAR
	});
}

void init(const InitGame& init)
{
	manualEngineLights = init.manualVehicleEngineAndLights;
}

void reset()
{
	manualEngineLights = false;
	while (!pool.empty())
		destroy(pool.begin()->first);
}

void tick(uint16_t localVehicle, bool isDriver)
{
	for (auto& [id, e] : pool)
	{
		if (uint8_t* v = game::vehiclePtr(e.handle))
		{
			if (e.engine == 0 || (e.engine == -1 && manualEngineLights))
				v[0x670] &= ~0x10;
			else if (e.engine == 1 && !(v[0x670] & 0x10))
				command(0x0918, { e.handle, 1 });
		}
		if (!e.deadSent && command(0x0119, { e.handle })) // IS_CAR_DEAD
		{
			int32_t driver = -1;
			command(0x046C, { e.handle, &driver });
			if ((id == localVehicle && isDriver) || (id != localVehicle && driver == -1))
			{
				e.deadSent = true;
				BitStream bs;
				bs.Write(id);
				netClient->rpc(Rpc::VehicleDestroyed, &bs);
			}
		}
	}
	if (const auto it = pool.find(localVehicle); isDriver && it != pool.end())
	{
		const Damage cur = readDamage(it->second.handle);
		if (cur != it->second.damage)
		{
			it->second.damage = cur;
			BitStream bs;
			bs.Write(localVehicle), bs.Write(cur.panels), bs.Write(cur.doors), bs.Write(cur.lights), bs.Write(cur.tyres);
			netClient->rpc(Rpc::DamageVehicle, &bs);
		}
	}
}

int32_t handleOf(uint16_t id)
{
	const auto it = pool.find(id);
	return it == pool.end() ? -1 : it->second.handle;
}

uint16_t idOf(int32_t handle)
{
	for (const auto& [id, e] : pool)
		if (e.handle == handle)
			return id;
	return 0xFFFF;
}

int32_t nearest(const Vec3& pos, float range)
{
	int32_t best = -1;
	for (const auto& [id, e] : pool)
	{
		const game::Matrix* m = game::matrixOf(game::vehiclePtr(e.handle));
		if (!m)
			continue;
		const float d = std::hypot(m->pos.x - pos.x, m->pos.y - pos.y, m->pos.z - pos.z);
		if (d < range)
			range = d, best = e.handle;
	}
	return best;
}

void putIn(int32_t ped, int32_t car, uint8_t seat)
{
	if (seat == 0)
		command(0x036A, { ped, car }); // WARP_CHAR_INTO_CAR
	else
		command(0x0430, { ped, car, int32_t(seat) - 1 }); // WARP_CHAR_INTO_CAR_AS_PASSENGER: game seats skip the driver
}

uint8_t seatOf(int32_t car, int32_t ped)
{
	int32_t occupant = -1, maxSeats = 0;
	command(0x046C, { car, &occupant }); // GET_DRIVER_OF_CAR
	if (occupant == ped)
		return 0;
	command(0x01EA, { car, &maxSeats }); // GET_MAXIMUM_NUMBER_OF_PASSENGERS
	for (int32_t s = 0; s < maxSeats; ++s)
		if (!command(0x0431, { car, s }) && (command(0x0432, { car, s, &occupant }), occupant == ped)) // IS_CAR_PASSENGER_SEAT_FREE / GET_CHAR_IN_CAR_PASSENGER_SEAT
			return uint8_t(s + 1);
	return 0xFF;
}

bool sirenOn(int32_t car)
{
	const uint8_t* v = game::vehiclePtr(car);
	return v && (v[0x675] & 0x80) != 0; // CVehicle::bSirenOrAlarm
}

// SA-MP's quaternion is the inverse of the rotation from the vehicle's axes to the world (see the on-foot heading).
Quat quatOf(const game::Matrix& m)
{
	const float r00 = m.right.x, r10 = m.right.y, r20 = m.right.z;
	const float r01 = m.forward.x, r11 = m.forward.y, r21 = m.forward.z;
	const float r02 = m.up.x, r12 = m.up.y, r22 = m.up.z;
	Quat q;
	const float trace = r00 + r11 + r22;
	if (trace > 0)
	{
		const float s = std::sqrt(trace + 1.0f) * 2;
		q = { s / 4, (r21 - r12) / s, (r02 - r20) / s, (r10 - r01) / s };
	}
	else if (r00 > r11 && r00 > r22)
	{
		const float s = std::sqrt(1.0f + r00 - r11 - r22) * 2;
		q = { (r21 - r12) / s, s / 4, (r01 + r10) / s, (r02 + r20) / s };
	}
	else if (r11 > r22)
	{
		const float s = std::sqrt(1.0f + r11 - r00 - r22) * 2;
		q = { (r02 - r20) / s, (r01 + r10) / s, s / 4, (r12 + r21) / s };
	}
	else
	{
		const float s = std::sqrt(1.0f + r22 - r00 - r11) * 2;
		q = { (r10 - r01) / s, (r02 + r20) / s, (r12 + r21) / s, s / 4 };
	}
	const float len = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
	return len > 0 ? Quat { q.w / len, -q.x / len, -q.y / len, -q.z / len } : Quat {};
}

void setRotation(game::Matrix& m, const Quat& samp)
{
	// Back to the axes rotation: conjugate, then the standard quaternion to matrix columns.
	const float w = samp.w, x = -samp.x, y = -samp.y, z = -samp.z;
	m.right = { 1 - 2 * (y * y + z * z), 2 * (x * y + w * z), 2 * (x * z - w * y) };
	m.forward = { 2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x) };
	m.up = { 2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y) };
}
}
