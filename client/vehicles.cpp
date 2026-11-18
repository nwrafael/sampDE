#include "vehicles.hpp"

#include "game.hpp"
#include "log.hpp"

#include <cmath>
#include <unordered_map>

namespace sampde::vehicles
{
namespace
{
	using namespace net;
	using game::command;

	std::unordered_map<uint16_t, int32_t> handles; // SA-MP vehicle id -> script handle

	void destroy(uint16_t id)
	{
		const auto it = handles.find(id);
		if (it == handles.end())
			return;
		command(0x00A6, { it->second }); // DELETE_CAR
		handles.erase(it);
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
		command(0x0175, { car, v.angle });                                // SET_CAR_HEADING
		placeExact(car, v.pos);
		command(0x0229, { car, int32_t(v.color1), int32_t(v.color2) }); // CHANGE_CAR_COLOUR
		command(0x0224, { car, int32_t(v.health) });                    // SET_CAR_HEALTH
		if (v.interior)
			command(0x0840, { car, int32_t(v.interior) }); // LINK_CAR_TO_INTERIOR
		handles[v.vehicleId] = car;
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
		if (bs.Read(id) && bs.Read(health) && handles.contains(id))
			command(0x0224, { handles[id], int32_t(health) });
	});
	client.on(Rpc::SetVehiclePos, [](BitStream& bs) {
		uint16_t id;
		Vec3 pos;
		if (bs.Read(id) && read(bs, pos) && handles.contains(id))
			placeExact(handles[id], pos);
	});
	client.on(Rpc::SetVehicleZAngle, [](BitStream& bs) {
		uint16_t id;
		float angle;
		if (bs.Read(id) && bs.Read(angle) && handles.contains(id))
			command(0x0175, { handles[id], angle });
	});
	client.on(Rpc::LinkVehicleToInterior, [](BitStream& bs) {
		uint16_t id;
		uint8_t interior;
		if (bs.Read(id) && bs.Read(interior) && handles.contains(id))
			command(0x0840, { handles[id], int32_t(interior) });
	});
	client.on(Rpc::SetVehicleParams, [](BitStream& bs) {
		uint16_t id;
		uint8_t engine, lights, alarm, doors;
		if (bs.Read(id) && bs.Read(engine) && bs.Read(lights) && bs.Read(alarm) && bs.Read(doors) && handles.contains(id) && doors != 0xFF)
			command(0x020A, { handles[id], doors == 1 ? 2 : 1 }); // LOCK_CAR_DOORS: 2 locked, 1 unlocked
	});
	client.on(Rpc::PutPlayerInVehicle, [](BitStream& bs) {
		uint16_t id;
		uint8_t seat;
		if (!bs.Read(id) || !bs.Read(seat) || !handles.contains(id))
			return;
		putIn(game::localPed(), handles[id], seat);
	});
	client.on(Rpc::RemovePlayerFromVehicle, [](BitStream&) {
		const int32_t ped = game::localPed();
		int32_t car = -1;
		if (command(0x00DF, { ped }))                     // IS_CHAR_IN_ANY_CAR
			command(0x03C0, { ped, &car }), command(0x0633, { ped, car }); // TASK_LEAVE_CAR
	});
}

void reset()
{
	while (!handles.empty())
		destroy(handles.begin()->first);
}

int32_t handleOf(uint16_t id)
{
	const auto it = handles.find(id);
	return it == handles.end() ? -1 : it->second;
}

uint16_t idOf(int32_t handle)
{
	for (const auto& [id, h] : handles)
		if (h == handle)
			return id;
	return 0xFFFF;
}

int32_t nearest(const Vec3& pos, float range)
{
	int32_t best = -1;
	for (const auto& [id, car] : handles)
	{
		const game::Matrix* m = game::matrixOf(game::vehiclePtr(car));
		if (!m)
			continue;
		const float d = std::hypot(m->pos.x - pos.x, m->pos.y - pos.y, m->pos.z - pos.z);
		if (d < range)
			range = d, best = car;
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
