#include "vehicles.hpp"

#include "encoding.hpp"
#include "game.hpp"
#include "log.hpp"
#include "memory.hpp"
#include "vehicle_palette.hpp"
#include "world.hpp"

#include <safetyhook.hpp>

#include <algorithm>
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

	constexpr ULONGLONG UnoccupiedRateMs = 70;
	constexpr float UnoccupiedRangeSq = 90.0f * 90.0f;
	constexpr ULONGLONG MaxVehStreamMs = 12000;
	constexpr ULONGLONG VehStreamRetryMs = 2000;
	constexpr ULONGLONG DeadCheckRateMs = 70;

	struct VehicleParams
	{
		int8_t engine = -1, lights = -1, alarm = -1, doors = -1, bonnet = -1, boot = -1, objective = -1;
		int8_t siren = -1;
		int8_t carDoors[4] { -1, -1, -1, -1 };
		int8_t carWindows[4] { -1, -1, -1, -1 };

		void merge(const VehicleParams& other)
		{
			if (other.engine != -1) engine = other.engine;
			if (other.lights != -1) lights = other.lights;
			if (other.alarm != -1) alarm = other.alarm;
			if (other.doors != -1) doors = other.doors;
			if (other.bonnet != -1) bonnet = other.bonnet;
			if (other.boot != -1) boot = other.boot;
			if (other.objective != -1) objective = other.objective;
			if (other.siren != -1) siren = other.siren;
			for (int i = 0; i < 4; ++i)
			{
				if (other.carDoors[i] != -1) carDoors[i] = other.carDoors[i];
				if (other.carWindows[i] != -1) carWindows[i] = other.carWindows[i];
			}
		}
	};

	struct PendingSpawn
	{
		WorldVehicleAdd data;
		ULONGLONG requestAt = 0;
		ULONGLONG lastRetryAt = 0;
		bool modelPinned = false;
		int32_t carriageModel = 0;
		bool carriagePinned = false;
		bool hasPlate = false;
		std::string plate;
		bool hasParams = false;
		VehicleParams params;
		bool hasParamsForPlayer = false;
		uint8_t pfObjective = 0;
		uint8_t pfDoors = 0;
		uint16_t pendingTrailerId = 0;
	};

	struct PendingComponent
	{
		uint16_t vehicleId = 0xFFFF;
		uint32_t comp = 0;
		ULONGLONG requestAt = 0;
		ULONGLONG lastRetryAt = 0;
	};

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
		uint16_t model = 0;
		int8_t engine = -1, lights = -1;
		uint8_t color1 = 0, color2 = 0;
		uint16_t trailer = 0;
		Damage damage;
		bool deadSent = false;
		ULONGLONG submergedSince = 0;
		uint32_t spawnTick = 0;
		ULONGLONG spawnMs = 0;
		bool hasSiren = false;
		bool sirenActive = false;
		Vec3 spawnPos, syncPos, syncRight { 1, 0, 0 }, syncForward { 0, 1, 0 };
		float syncHealth = 1000;
		bool syncMoving = false;
	};

	int32_t trainCarriageModel(uint16_t model)
	{
		if (model == 537)
			return 569;
		if (model == 538)
			return 570;
		return 0;
	}

	bool isEmergencyVehicleModel(uint16_t model)
	{
		return model == 407 || model == 416 || model == 427 || model == 490 || model == 523
			|| model == 528 || model == 544 || (model >= 596 && model <= 599) || model == 601;
	}

	std::unordered_map<uint16_t, Entry> pool;
	std::unordered_map<int32_t, uint16_t> handleToId;
	std::unordered_map<const uint8_t*, uint16_t> ptrToId;
	std::unordered_map<uint16_t, PendingSpawn> pendingSpawns;
	std::vector<PendingComponent> pendingComponents;
	std::unordered_map<uint16_t, uint16_t> pendingTrailerAttach; // cabId -> trailerId
	uint16_t pendingPutVehicleId = 0xFFFF;
	uint8_t pendingPutSeat = 0;
	uint32_t tickCounter = 0;
	uint32_t spawnedThisTick = 0;
	world::PendingModelRefCounter pendingModelRefs;
	Client* netClient;
	bool manualEngineLights;
	uint16_t activeLocalVehicle = 0xFFFF, activeLocalTrailer = 0;
	uint8_t activeLocalSeat = 0xFF;
	ULONGLONG nextUnoccupied;
	ULONGLONG nextDeadCheck;
	uint16_t unoccupiedCursor;
	int suppressScmEvent = 0;

	struct ScopedSuppressScmEvent
	{
		ScopedSuppressScmEvent() { ++suppressScmEvent; }
		~ScopedSuppressScmEvent() { --suppressScmEvent; }
	};

	// UE4 UGTAGameInstance::VehicleColorDB element layout (verified from AGTAVehicle::SetVehicleColor).
	struct VehicleColorDbEntry
	{
		uint32_t pad[2] {};
		int32_t colorId = 0;
		uint32_t modelFilter[2] {};
		vehicle_palette::LinearColor primary {};
		vehicle_palette::LinearColor secondary {};
	};
	static_assert(sizeof(VehicleColorDbEntry) == 52);

	safetyhook::InlineHook setVehicleColorHook;
	safetyhook::InlineHook addVehicleUpgradeHook;
	safetyhook::InlineHook setRemapHook;
	safetyhook::InlineHook updateUEColorsHook;

	void hookedSetVehicleColor(void* actor, int32_t slot, int32_t colorId, float dirt)
	{
		if (actor && vehicle_palette::isExtendedColor(colorId))
		{
			auto** vtbl = *reinterpret_cast<void***>(actor);
			using GetWorldFn = uint8_t* (*)(void*);
			uint8_t* world = vtbl ? reinterpret_cast<GetWorldFn>(vtbl[344 / 8])(actor) : nullptr;
			uint8_t* uworld = world ? *reinterpret_cast<uint8_t**>(world + 0x30) : nullptr;
			uint8_t* gameInst = uworld ? *reinterpret_cast<uint8_t**>(uworld + 624) : nullptr;
			uint8_t* colorDb = gameInst ? *reinterpret_cast<uint8_t**>(gameInst + 1168) : nullptr;
			if (colorDb)
			{
				const vehicle_palette::LinearColor lin = vehicle_palette::extendedLinear(uint8_t(colorId));
				VehicleColorDbEntry entry {};
				entry.colorId = colorId;
				entry.primary = lin;
				entry.secondary = lin;
				auto*& dataPtr = *reinterpret_cast<VehicleColorDbEntry**>(colorDb + 48);
				auto& numRef = *reinterpret_cast<int32_t*>(colorDb + 56);
				VehicleColorDbEntry* const origData = dataPtr;
				const int32_t origNum = numRef;
				dataPtr = &entry;
				numRef = 1;
				setVehicleColorHook.call<void>(actor, slot, colorId, dirt);
				dataPtr = origData;
				numRef = origNum;
				return;
			}
		}
		setVehicleColorHook.call<void>(actor, slot, colorId, dirt);
	}

	uint64_t hookedAddVehicleUpgrade(uint8_t* v, int32_t upgradeModelId)
	{
		const uint64_t ret = addVehicleUpgradeHook.call<uint64_t>(v, upgradeModelId);
		if (!suppressScmEvent && v && upgradeModelId >= 1000 && upgradeModelId <= 1193)
			if (const uint16_t id = idOfPtr(v); id != 0xFFFF)
				sendScmEvent(id, 2, upgradeModelId, 0);
		return ret;
	}

	uint64_t hookedSetRemap(uint8_t* v, int32_t remapIndex)
	{
		const uint64_t ret = setRemapHook.call<uint64_t>(v, remapIndex);
		if (!suppressScmEvent && v)
			if (const uint16_t id = idOfPtr(v); id != 0xFFFF)
				sendScmEvent(id, 1, remapIndex < 0 ? 3 : remapIndex, 0);
		return ret;
	}

	void hookedUpdateUEColors(uint8_t* v)
	{
		updateUEColorsHook.call<void>(v);
		if (!suppressScmEvent && v)
			if (const uint16_t id = idOfPtr(v); id != 0xFFFF)
			{
				Entry& e = pool[id];
				const uint8_t c1 = v[0x67C], c2 = v[0x67D];
				if (c1 != e.color1 || c2 != e.color2)
				{
					e.color1 = c1, e.color2 = c2;
					sendScmEvent(id, 3, int32_t(c1), int32_t(c2));
				}
			}
	}

	bool patchByte(uint8_t* addr, uint8_t value)
	{
		return mem::patch(addr, &value, 1);
	}

	void patchColorMasks()
	{
		struct MaskSite
		{
			const char* name;
			std::string_view pattern;
			size_t offsets[4];
		};
		// Four UE4 bridge sites mask CVehicle::m_nPrimary/Secondary/Tertiary/QuaternaryColor with & 0x7F;
		// changing the imm8 operand from 0x7F to 0xFF preserves SA-MP extended color IDs 128..255.
		static constexpr MaskSite sites[] = {
			{ "UE_Color_1",
				"0F B6 83 7C 06 00 00 83 E0 7F 48 89 7C 24 68 89 44 24 20 33 FF 0F B6 83 7D 06 00 00 83 E0 7F",
				{ 9, 30, 44, 58 } },
			{ "UE_Color_2",
				"0F B6 83 7C 06 00 00 83 E0 7F 89 44 24 78 0F B6 83 7D 06 00 00 83 E0 7F 89 44 24 7C",
				{ 9, 23, 37, 57 } },
			{ "UE_Color_3",
				"44 0F B6 83 7C 06 00 00 33 D2 48 8B 4B 20 41 83 E0 7F E8 ? ? ? ? 44 0F B6 83 7D 06 00 00",
				{ 17, 41, 70, 99 } },
			{ "UE_Color_4",
				"0F B6 83 7C 06 00 00 83 E0 7F 4C 89 64 24 58 89 44 24 30 45 33 E4 0F B6 83 7D 06 00 00 83 E0 7F",
				{ 9, 31, 45, 62 } },
		};
		int patched = 0;
		for (const auto& s : sites)
		{
			uint8_t* base = mem::find(s.pattern);
			if (!base)
			{
				log("vehicles: color mask site %s not found", s.name);
				continue;
			}
			for (const size_t off : s.offsets)
				if (base[off - 2] == 0x83 && base[off - 1] == 0xE0 && base[off] == 0x7F && patchByte(base + off, 0xFF))
					++patched;
		}
		log("vehicles: unmasked %d/16 UE4 color-id sites", patched);
	}

	void installEngineHooks()
	{
		static bool installed = false;
		if (installed)
			return;
		installed = true;

		patchColorMasks();

		if (uint8_t* addr = mem::find(
				"48 89 5C 24 20 55 56 57 41 56 41 57 48 8D 6C 24 C9 48 81 EC F0 00 00 00 48 8B 01 41 8B F8 0F 29 B4 24 E0 00 00 00"))
			setVehicleColorHook = safetyhook::create_inline(addr, reinterpret_cast<void*>(&hookedSetVehicleColor));
		else
			log("vehicles: AGTAVehicle::SetVehicleColor not found");

		if (uint8_t* addr = mem::find(
				"40 53 56 57 48 83 EC 30 48 63 FA 4C 8D 4C 24 58 4C 89 64 24 60 8B D7 4C 89 74 24 28 48 8B D9 4C 89 7C 24 20 4C 8D 3D ? ? ? ? 49 8B B4 FF E0"))
			addVehicleUpgradeHook = safetyhook::create_inline(addr, reinterpret_cast<void*>(&hookedAddVehicleUpgrade));
		else
			log("vehicles: CVehicle::AddVehicleUpgrade not found");

		if (uint8_t* addr = mem::find(
				"48 89 5C 24 10 57 48 83 EC 20 48 8B 79 20 8B DA 48 85 FF 0F 84 DB 00 00 00 E8 ? ? ? ? 48 8B 57 10 4C 8D 40 30"))
			setRemapHook = safetyhook::create_inline(addr, reinterpret_cast<void*>(&hookedSetRemap));
		else
			log("vehicles: CVehicle::SetRemap not found");

		if (uint8_t* addr = mem::find(
				"40 53 48 83 EC 30 48 8B D9 48 8B 49 20 48 85 C9 0F 84 CF 00 00 00 48 8B 01 48 89 7C 24 40 0F 29 74 24 20 FF 90 58 06 00 00 48 8B B8 78 04 00 00"))
			updateUEColorsHook = safetyhook::create_inline(addr, reinterpret_cast<void*>(&hookedUpdateUEColors));
		else
			log("vehicles: CVehicle::UpdateUEColors not found");
	}

	void setWindowOpen(uint8_t* v, uint8_t carNode, bool open)
	{
		using Fn = void (*)(void*, uint8_t, bool);
		static const auto fn = reinterpret_cast<Fn>(mem::find(
			"48 89 5C 24 10 48 89 74 24 18 55 57 41 56 48 8B EC 48 83 EC 30 48 8B 79 20 BE FF FF FF FF 0F B6 CA 45 0F B6 F0"));
		if (!fn || !v || !*reinterpret_cast<void**>(v + 0x20))
			return;
		fn(v, carNode, open);
	}

	float distSq(const Vec3& a, const Vec3& b)
	{
		const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
		return dx * dx + dy * dy + dz * dz;
	}

	Vec3 clampVelocity(const game::Vec& v)
	{
		const float sq = v.x * v.x + v.y * v.y + v.z * v.z;
		if (sq <= 99.0f * 99.0f)
			return { v.x, v.y, v.z };
		const float s = 99.0f / std::sqrt(sq);
		return { v.x * s, v.y * s, v.z * s };
	}

	Vec3 clampTurn(const game::Vec& v)
	{
		return { std::clamp(v.x, -0.999f, 0.999f), std::clamp(v.y, -0.999f, 0.999f), std::clamp(v.z, -0.999f, 0.999f) };
	}

	void refreshBaseline(Entry& e)
	{
		uint8_t* v = game::vehiclePtr(e.handle);
		const game::Matrix* m = game::matrixOf(v);
		if (!m)
			return;
		int32_t hp = 1000;
		command(0x0227, { e.handle, &hp });
		e.syncPos = { m->pos.x, m->pos.y, m->pos.z };
		e.syncRight = { m->right.x, m->right.y, m->right.z };
		e.syncForward = { m->forward.x, m->forward.y, m->forward.z };
		e.syncHealth = float(hp);
		e.syncMoving = false;
	}

	bool hasUnoccupiedDelta(const Entry& e, const game::Matrix& m, const game::Vec& vel, const game::Vec& turn, float health)
	{
		const bool moving = vel.x * vel.x + vel.y * vel.y + vel.z * vel.z > 1e-5f
			|| turn.x * turn.x + turn.y * turn.y + turn.z * turn.z > 1e-5f;
		const float dotR = m.right.x * e.syncRight.x + m.right.y * e.syncRight.y + m.right.z * e.syncRight.z;
		const float dotF = m.forward.x * e.syncForward.x + m.forward.y * e.syncForward.y + m.forward.z * e.syncForward.z;
		return moving || e.syncMoving || distSq({ m.pos.x, m.pos.y, m.pos.z }, e.syncPos) > 0.05f * 0.05f || dotR < 0.9995f
			|| dotF < 0.9995f || std::abs(health - e.syncHealth) >= 1.0f;
	}

	void emitUnoccupied(uint16_t id, Entry& e, uint8_t seat)
	{
		uint8_t* v = game::vehiclePtr(e.handle);
		const game::Matrix* m = game::matrixOf(v);
		if (!m)
			return;
		const game::Vec vel = *game::moveSpeed(v), turn = *game::turnSpeed(v);
		int32_t hp = 1000;
		command(0x0227, { e.handle, &hp });
		UnoccupiedSync s;
		s.vehicleId = id;
		s.seatId = seat;
		s.roll = { m->right.x, m->right.y, m->right.z };
		s.direction = { m->forward.x, m->forward.y, m->forward.z };
		orthonormalize(s.roll, s.direction);
		s.pos = { m->pos.x, m->pos.y, m->pos.z };
		s.velocity = clampVelocity(vel);
		s.turnVelocity = clampTurn(turn);
		s.health = float(hp);
		BitStream bs;
		s.write(bs);
		netClient->send(bs);
		e.syncPos = s.pos, e.syncRight = s.roll, e.syncForward = s.direction, e.syncHealth = s.health;
		e.syncMoving = vel.x * vel.x + vel.y * vel.y + vel.z * vel.z > 1e-5f
			|| turn.x * turn.x + turn.y * turn.y + turn.z * turn.z > 1e-5f;
	}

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
		const bool tyresRepaired = (e.damage.tyres & ~d.tyres) != 0;
		const bool onlyLightsOrTyres = (d.panels == e.damage.panels && d.doors == e.damage.doors && !tyresRepaired);
		if (!onlyLightsOrTyres)
		{
			int32_t savedHealth = 1000;
			command(0x0227, { e.handle, &savedHealth }); // GET_CAR_HEALTH
			const int32_t lock = *reinterpret_cast<const int32_t*>(v + 0x7EC);
			auto** vtbl = *reinterpret_cast<void***>(v);
			reinterpret_cast<void (*)(void*)>(vtbl[0x1C8 / 8])(v); // CAutomobile::Fix
			*reinterpret_cast<int32_t*>(v + 0x7EC) = lock;
			command(0x0224, { e.handle, savedHealth }); // SET_CAR_HEALTH: preserve pre-Fix HP
		}
		v[0x8AD] = (d.tyres & 8) != 0, v[0x8AE] = (d.tyres & 4) != 0, v[0x8AF] = (d.tyres & 2) != 0, v[0x8B0] = (d.tyres & 1) != 0;
		for (int i = 0; i < 4; ++i)
		{
			const uint8_t b = (d.doors >> (i * 8)) & 0xFF;
			v[0x8B1 + i] = (b & 4) ? 4 : (b & 3);
		}
		*reinterpret_cast<uint32_t*>(v + 0x8B8) = d.lights;
		*reinterpret_cast<uint32_t*>(v + 0x8BC) = d.panels;
		if (!onlyLightsOrTyres)
		{
			auto** vtbl = *reinterpret_cast<void***>(v);
			reinterpret_cast<void (*)(void*)>(vtbl[0x1D0 / 8])(v); // CAutomobile::SetupDamageAfterLoad
		}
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
			if (uint32_t rgb = 0; encoding::parseHexColor6(text, i, rgb))
			{
				i += 7;
				continue;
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

	void cancelPendingComponents(uint16_t vehicleId, uint32_t onlyComp = 0)
	{
		for (auto it = pendingComponents.begin(); it != pendingComponents.end(); )
		{
			if (it->vehicleId == vehicleId && (onlyComp == 0 || it->comp == onlyComp))
			{
				const int32_t comp = int32_t(it->comp);
				it = pendingComponents.erase(it);
				if (pendingModelRefs.release(comp))
					game::releaseModel(comp);
			}
			else
			{
				++it;
			}
		}
	}

	void addComponent(uint16_t vehicleId, int32_t car, uint32_t comp)
	{
		ScopedSuppressScmEvent guard;
		if (comp < 1000 || comp > 1193)
			return;
		uint8_t* v = game::vehiclePtr(car);
		if (!v || *reinterpret_cast<const int32_t*>(v + 0x890) != 0) // only CAutomobile supports tuning components
			return;
		int32_t model = 0;
		command(0x0441, { car, &model }); // GET_CAR_MODEL
		if (model < 400 || model > 611 || !net::isValidVehicleComponent(uint16_t(model), uint16_t(comp)))
			return;
		if (game::isModelLoaded(int32_t(comp)))
		{
			int32_t mod = -1;
			command(0x06E7, { car, int32_t(comp), &mod }); // ADD_VEHICLE_MOD
			return;
		}
		for (const PendingComponent& pc : pendingComponents)
			if (pc.vehicleId == vehicleId && pc.comp == comp)
				return;
		const ULONGLONG now = GetTickCount64();
		game::requestModel(int32_t(comp));
		pendingModelRefs.add(int32_t(comp));
		pendingComponents.push_back(PendingComponent { vehicleId, comp, now, now });
	}

	void evict(int32_t ped, const Vec3& pos)
	{
		if (ped != -1 && game::pedPtr(ped))
			command(0x0362, { ped, pos.x, pos.y, pos.z }); // WARP_CHAR_FROM_CAR_TO_COORD
	}

	void destroy(uint16_t id)
	{
		if (pendingPutVehicleId == id)
			pendingPutVehicleId = 0xFFFF;
		cancelPendingComponents(id);
		const auto it = pool.find(id);
		if (it == pool.end())
			return;
		const int32_t car = it->second.handle;
		// Evict occupants and break tow links before DELETE_CAR, which deletes peds left inside.
		if (const game::Matrix* m = game::matrixOf(game::vehiclePtr(car)))
		{
			const Vec3 pos { m->pos.x, m->pos.y, m->pos.z };
			int32_t ped = -1, maxSeats = 0;
			command(0x046C, { car, &ped });
			evict(ped, pos);
			command(0x01EA, { car, &maxSeats });
			for (int32_t s = 0; s < maxSeats; ++s)
				if (!command(0x0431, { car, s }))
					command(0x0432, { car, s, &ped }), evict(ped, pos);
		}
		if (command(0x07AB, { -1, car }))
			command(0x07AC, { -1, car });
		for (auto& [cid, ce] : pool)
			if (ce.trailer == id)
			{
				if (command(0x07AB, { car, ce.handle }))
					command(0x07AC, { car, ce.handle });
				ce.trailer = 0;
			}
		if (it->second.objectiveBlip != -1)
			command(0x0164, { it->second.objectiveBlip });
		const uint16_t model = it->second.model;
		handleToId.erase(car);
		if (const uint8_t* ptr = game::vehiclePtr(car))
			if (const auto pit = ptrToId.find(ptr); pit != ptrToId.end() && pit->second == id)
				ptrToId.erase(pit);
		command(0x00A6, { car }); // DELETE_CAR
		pool.erase(it);
		if (model == 537 || model == 538)
		{
			for (uint16_t k = 1; k <= 3; ++k)
			{
				const uint16_t cid = uint16_t(id + k);
				if (const auto cit = pool.find(cid); cit != pool.end() && (cit->second.model == 569 || cit->second.model == 570))
					destroy(cid);
			}
		}
	}

	// SA-MP positions are the vehicle's centre; CREATE_CAR / SET_CAR_COORDINATES lift it onto its wheels.
	void placeExact(int32_t car, const Vec3& pos)
	{
		if (game::Matrix* m = game::matrixOf(game::vehiclePtr(car)))
			m->pos = { pos.x, pos.y, pos.z };
	}

	void applyVehicleParams(Entry& e, const VehicleParams& p)
	{
		if (p.engine != -1)
			e.engine = p.engine, command(0x0918, { e.handle, int32_t(p.engine == 1) }); // SET_CAR_ENGINE_ON
		if (p.lights != -1)
			e.lights = p.lights, command(0x067F, { e.handle, p.lights == 1 ? 2 : 1 }); // FORCE_CAR_LIGHTS: 2 on, 1 off
		if (p.alarm != -1)
			if (uint8_t* v = game::vehiclePtr(e.handle))
				*reinterpret_cast<uint16_t*>(v + 0x6A4) = p.alarm == 1 ? 20000 : 0; // CVehicle::m_nAlarmState (ms)
		if (p.doors != -1)
			command(0x020A, { e.handle, p.doors == 1 ? 2 : 1 }); // LOCK_CAR_DOORS: 2 locked, 1 unlocked
		uint8_t* v = game::vehiclePtr(e.handle);
		const bool isAuto = v && *reinterpret_cast<const int32_t*>(v + 0x890) == 0;
		if (isAuto && p.bonnet != -1)
			command(0x08A6, { e.handle, 0, p.bonnet == 1 ? 1.0f : 0.0f }); // OPEN_CAR_DOOR_A_BIT
		if (isAuto && p.boot != -1)
			command(0x08A6, { e.handle, 1, p.boot == 1 ? 1.0f : 0.0f });
		if (p.siren != -1)
		{
			e.sirenActive = (p.siren == 1);
			command(0x0397, { e.handle, int32_t(e.sirenActive) });
			if (e.hasSiren)
			{
				if (uint8_t* v = game::vehiclePtr(e.handle))
					v[0x675] = e.sirenActive ? uint8_t(v[0x675] | 0x80u) : uint8_t(v[0x675] & ~0x80u);
			}
		}
		if (isAuto)
		{
			for (int i = 0; i < 4; ++i)
				if (p.carDoors[i] != -1)
					command(0x08A6, { e.handle, 2 + i, p.carDoors[i] == 1 ? 1.0f : 0.0f });
			// SA-MP carWindows[0..3] = driver, passenger, backLeft, backRight -> car nodes { 10, 8, 11, 9 }.
			// 0 = open (rolled down), 1 = closed (rolled up), -1/other = unchanged.
			static constexpr uint8_t windowNodes[4] = { 10, 8, 11, 9 };
			for (int i = 0; i < 4; ++i)
				if (p.carWindows[i] == 0 || p.carWindows[i] == 1)
					setWindowOpen(v, windowNodes[i], p.carWindows[i] == 0);
		}
		setObjective(e, p.objective);
		e.damage = readDamage(e.handle);
	}

	void cancelPending(uint16_t id)
	{
		if (pendingPutVehicleId == id)
			pendingPutVehicleId = 0xFFFF;
		cancelPendingComponents(id);
		pendingTrailerAttach.erase(id);
		for (auto it = pendingTrailerAttach.begin(); it != pendingTrailerAttach.end(); )
		{
			if (it->second == id)
				it = pendingTrailerAttach.erase(it);
			else
				++it;
		}
		const auto it = pendingSpawns.find(id);
		if (it == pendingSpawns.end())
			return;
		const bool release = it->second.modelPinned;
		const int32_t model = int32_t(it->second.data.model);
		const bool releaseCarriage = it->second.carriagePinned;
		const int32_t carriage = it->second.carriageModel;
		pendingSpawns.erase(it);
		if (release && pendingModelRefs.release(model))
			game::releaseModel(model);
		if (releaseCarriage && carriage != 0 && pendingModelRefs.release(carriage))
			game::releaseModel(carriage);
	}

	void finalizeSpawn(const PendingSpawn& ps, bool releasePin)
	{
		const WorldVehicleAdd& v = ps.data;
		++spawnedThisTick;
		ScopedSuppressScmEvent guard;
		int32_t car = -1;
		const int32_t carriage = ps.carriageModel != 0 ? ps.carriageModel : trainCarriageModel(uint16_t(v.model));
		bool loadedCarriageSync = false;
		if (v.model == 537 || v.model == 538 || v.model == 449)
		{
			if (carriage != 0 && !game::isModelLoaded(carriage))
			{
				game::loadModel(carriage);
				loadedCarriageSync = true;
			}
			const int32_t trainType = (v.model == 537) ? 0 : (v.model == 538) ? 1 : 8;
			command(0x06D8, { trainType, v.pos.x, v.pos.y, v.pos.z, 0, &car }); // CREATE_MISSION_TRAIN
			if (car != -1)
				command(0x06DC, { car, 0.0f }); // SET_TRAIN_CRUISE_SPEED
		}
		else
		{
			command(0x00A5, { int32_t(v.model), v.pos.x, v.pos.y, v.pos.z, &car }); // CREATE_CAR
		}
		if (releasePin && pendingModelRefs.release(int32_t(v.model)))
			game::releaseModel(int32_t(v.model));
		if (ps.carriagePinned && carriage != 0 && pendingModelRefs.release(carriage))
			game::releaseModel(carriage);
		if (loadedCarriageSync && carriage != 0)
			game::releaseModel(carriage);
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
				addComponent(v.vehicleId, car, 999u + m);
		if (manualEngineLights)
			command(0x0918, { car, 0 }), command(0x067F, { car, 1 }); // SET_CAR_ENGINE_ON / FORCE_CAR_LIGHTS
		Entry& e = pool[v.vehicleId];
		e.handle = car;
		e.spawnTick = tickCounter;
		e.spawnMs = GetTickCount64();
		handleToId[car] = v.vehicleId;
		if (const uint8_t* ptr = game::vehiclePtr(car))
			ptrToId[ptr] = v.vehicleId;
		e.model = uint16_t(v.model);
		e.hasSiren = (v.siren != 0);
		e.sirenActive = false;
		e.spawnPos = v.pos;
		if (const uint8_t* ptr = game::vehiclePtr(car))
			e.color1 = ptr[0x67C], e.color2 = ptr[0x67D];
		const Damage dmg { v.panelDamage, v.doorDamage, v.lightDamage, v.tyreDamage };
		if (dmg != Damage {})
			applyDamage(e, dmg);
		else
			e.damage = readDamage(car);
		if (ps.hasPlate)
			setPlate(car, ps.plate);
		if (ps.hasParams)
			applyVehicleParams(e, ps.params);
		if (ps.hasParamsForPlayer)
		{
			setObjective(e, ps.pfObjective ? 1 : 0);
			command(0x020A, { e.handle, ps.pfDoors ? 2 : 1 });
		}
		refreshBaseline(e);
		if (ps.pendingTrailerId != 0)
		{
			if (pool.contains(ps.pendingTrailerId))
			{
				pendingTrailerAttach.erase(v.vehicleId);
				setTrailer(v.vehicleId, ps.pendingTrailerId);
			}
			else
			{
				pendingTrailerAttach[v.vehicleId] = ps.pendingTrailerId;
			}
		}
		for (auto it = pendingTrailerAttach.begin(); it != pendingTrailerAttach.end(); )
		{
			if (it->second == v.vehicleId && pool.contains(it->first))
			{
				const uint16_t cabId = it->first;
				it = pendingTrailerAttach.erase(it);
				setTrailer(cabId, v.vehicleId);
			}
			else
			{
				++it;
			}
		}
		log("vehicle %u model %u handle %d", v.vehicleId, v.model, car);
	}
}

void registerHandlers(Client& client)
{
	netClient = &client;
	installEngineHooks();
	client.on(Rpc::WorldVehicleAdd, [](BitStream& bs) {
		WorldVehicleAdd v;
		if (!v.read(bs))
			return;
		cancelPending(v.vehicleId);
		destroy(v.vehicleId);
		if (v.model < 400 || v.model > 611)
			return;
		const int32_t carriage = trainCarriageModel(uint16_t(v.model));
		const bool modelLoaded = game::isModelLoaded(int32_t(v.model));
		const bool carriageLoaded = (carriage == 0) || game::isModelLoaded(carriage);
		if (spawnedThisTick == 0 && modelLoaded && carriageLoaded)
		{
			PendingSpawn ps;
			ps.data = v;
			ps.carriageModel = carriage;
			finalizeSpawn(ps, false);
			return;
		}
		const ULONGLONG now = GetTickCount64();
		PendingSpawn ps;
		ps.data = v;
		ps.requestAt = now;
		ps.lastRetryAt = now;
		ps.carriageModel = carriage;
		if (!modelLoaded)
		{
			game::requestModel(int32_t(v.model));
			pendingModelRefs.add(int32_t(v.model));
			ps.modelPinned = true;
		}
		if (!carriageLoaded)
		{
			game::requestModel(carriage);
			pendingModelRefs.add(carriage);
			ps.carriagePinned = true;
		}
		pendingSpawns[v.vehicleId] = std::move(ps);
	});
	client.on(Rpc::WorldVehicleRemove, [](BitStream& bs) {
		uint16_t id;
		if (bs.Read(id))
		{
			cancelPending(id);
			destroy(id);
		}
	});
	client.on(Rpc::SetVehicleHealth, [](BitStream& bs) {
		uint16_t id;
		float health;
		if (!bs.Read(id) || !bs.Read(health) || !std::isfinite(health))
			return;
		if (const auto it = pool.find(id); it != pool.end())
		{
			command(0x0224, { it->second.handle, int32_t(health) });
			it->second.syncHealth = health;
			if (health > 250.0f)
				it->second.deadSent = false, it->second.submergedSince = 0;
		}
		else if (const auto pit = pendingSpawns.find(id); pit != pendingSpawns.end())
			pit->second.data.health = health;
	});
	client.on(Rpc::SetVehiclePos, [](BitStream& bs) {
		uint16_t id;
		Vec3 pos;
		if (!bs.Read(id) || !read(bs, pos) || !isFinite(pos))
			return;
		if (const auto it = pool.find(id); it != pool.end())
			placeExact(it->second.handle, pos), refreshBaseline(it->second);
		else if (const auto pit = pendingSpawns.find(id); pit != pendingSpawns.end())
			pit->second.data.pos = pos;
	});
	client.on(Rpc::SetVehicleZAngle, [](BitStream& bs) {
		uint16_t id;
		float angle;
		if (!bs.Read(id) || !bs.Read(angle) || !std::isfinite(angle))
			return;
		if (const auto it = pool.find(id); it != pool.end())
			command(0x0175, { it->second.handle, angle }), refreshBaseline(it->second);
		else if (const auto pit = pendingSpawns.find(id); pit != pendingSpawns.end())
			pit->second.data.angle = angle;
	});
	client.on(Rpc::LinkVehicleToInterior, [](BitStream& bs) {
		uint16_t id;
		uint8_t interior;
		if (!bs.Read(id) || !bs.Read(interior))
			return;
		if (const auto it = pool.find(id); it != pool.end())
			command(0x0840, { it->second.handle, int32_t(interior) });
		else if (const auto pit = pendingSpawns.find(id); pit != pendingSpawns.end())
			pit->second.data.interior = interior;
	});
	client.on(Rpc::SetVehicleVelocity, [](BitStream& bs) {
		uint8_t type;
		Vec3 vel;
		if (!bs.Read(type) || !read(bs, vel) || !isFinite(vel))
			return;
		const int32_t ped = game::localPed();
		int32_t car = -1;
		if (!command(0x00DF, { ped }))
			return;
		command(0x03C0, { ped, &car });
		uint8_t* v = game::vehiclePtr(car);
		if (!v || idOf(car) == 0xFFFF || seatOf(car, ped) != 0)
			return;
		if (type == 0)
			*game::moveSpeed(v) = { vel.x, vel.y, vel.z };
		else if (type == 1)
			*game::turnSpeed(v) = { vel.x, vel.y, vel.z };
	});
	client.on(Rpc::DamageVehicle, [](BitStream& bs) {
		uint16_t id;
		Damage d;
		if (!bs.Read(id) || !bs.Read(d.panels) || !bs.Read(d.doors) || !bs.Read(d.lights) || !bs.Read(d.tyres))
			return;
		if (const auto it = pool.find(id); it != pool.end())
			applyDamage(it->second, d);
		else if (const auto pit = pendingSpawns.find(id); pit != pendingSpawns.end())
		{
			pit->second.data.panelDamage = d.panels;
			pit->second.data.doorDamage = d.doors;
			pit->second.data.lightDamage = d.lights;
			pit->second.data.tyreDamage = d.tyres;
		}
	});
	client.on(Rpc::SetVehicleTireStatus, [](BitStream& bs) {
		uint16_t id;
		uint8_t tireBits;
		if (!bs.Read(id) || !bs.Read(tireBits) || !pool.contains(id))
			return;
		Entry& e = pool[id];
		uint8_t* v = game::vehiclePtr(e.handle);
		if (!v)
			return;
		if (*reinterpret_cast<const int32_t*>(v + 0x894) == 9) // CBike
		{
			v[0x975] = (tireBits & 1) != 0; // rear
			v[0x974] = (tireBits & 2) != 0; // front
		}
		else if (hasDamageManager(v)) // CAutomobile
		{
			v[0x8B0] = (tireBits & 1) != 0; // BR
			v[0x8AF] = (tireBits & 2) != 0; // FR
			v[0x8AE] = (tireBits & 4) != 0; // BL
			v[0x8AD] = (tireBits & 8) != 0; // FL
		}
		e.damage = readDamage(e.handle);
	});
	client.on(Rpc::SetNumberPlate, [](BitStream& bs) {
		uint16_t id;
		std::string plate;
		if (!bs.Read(id) || !readStr<uint8_t>(bs, plate))
			return;
		if (const auto it = pool.find(id); it != pool.end())
			setPlate(it->second.handle, plate);
		else if (const auto pit = pendingSpawns.find(id); pit != pendingSpawns.end())
			pit->second.hasPlate = true, pit->second.plate = std::move(plate);
	});
	client.on(Rpc::ScmEvent, [](BitStream& bs) {
		uint16_t playerId;
		uint32_t event, vehicleId, arg1, arg2;
		if (!bs.Read(playerId) || !bs.Read(event) || !bs.Read(vehicleId) || !bs.Read(arg1) || !bs.Read(arg2))
			return;
		if (vehicleId > 0xFFFFu)
			return;
		const auto it = pool.find(uint16_t(vehicleId));
		if (it == pool.end())
			return;
		ScopedSuppressScmEvent guard;
		switch (event)
		{
		case 1: command(0x06ED, { it->second.handle, arg1 >= 3 ? -1 : int32_t(arg1) }); break; // CHANGE_VEHICLE_PAINTJOB (-1 clears)
		case 2: addComponent(uint16_t(vehicleId), it->second.handle, arg1); break;
		case 3:
			command(0x0229, { it->second.handle, int32_t(arg1), int32_t(arg2) });
			if (const uint8_t* ptr = game::vehiclePtr(it->second.handle))
				it->second.color1 = ptr[0x67C], it->second.color2 = ptr[0x67D];
			break;
		}
	});
	client.on(Rpc::RemoveVehicleComponent, [](BitStream& bs) {
		uint16_t id, comp;
		if (bs.Read(id) && bs.Read(comp) && comp >= 1000 && comp <= 1193)
		{
			cancelPendingComponents(id, comp);
			if (pool.contains(id))
				command(0x06E8, { pool[id].handle, int32_t(comp) }); // REMOVE_VEHICLE_MOD
		}
	});
	client.on(Rpc::SetVehicleParams, [](BitStream& bs) {
		uint16_t id;
		VehicleParams p;
		if (!bs.Read(id) || !bs.Read(p.engine) || !bs.Read(p.lights) || !bs.Read(p.alarm) || !bs.Read(p.doors) || !bs.Read(p.bonnet)
			|| !bs.Read(p.boot) || !bs.Read(p.objective))
			return;
		if (bs.GetNumberOfUnreadBits() >= 40)
			bs.Read(p.siren), bs.Read(p.carDoors[0]), bs.Read(p.carDoors[1]), bs.Read(p.carDoors[2]), bs.Read(p.carDoors[3]);
		if (bs.GetNumberOfUnreadBits() >= 32)
			bs.Read(p.carWindows[0]), bs.Read(p.carWindows[1]), bs.Read(p.carWindows[2]), bs.Read(p.carWindows[3]);
		if (const auto it = pool.find(id); it != pool.end())
			applyVehicleParams(it->second, p);
		else if (const auto pit = pendingSpawns.find(id); pit != pendingSpawns.end())
			pit->second.hasParams = true, pit->second.params.merge(p);
	});
	client.on(Rpc::SetVehicleParamsForPlayer, [](BitStream& bs) {
		uint16_t id;
		uint8_t objective, doors;
		if (!bs.Read(id) || !bs.Read(objective) || !bs.Read(doors))
			return;
		if (const auto it = pool.find(id); it != pool.end())
		{
			setObjective(it->second, objective ? 1 : 0);
			command(0x020A, { it->second.handle, doors ? 2 : 1 });
		}
		else if (const auto pit = pendingSpawns.find(id); pit != pendingSpawns.end())
		{
			pit->second.hasParamsForPlayer = true;
			pit->second.pfObjective = objective;
			pit->second.pfDoors = doors;
		}
	});
	client.on(Rpc::AttachTrailerToVehicle, [](BitStream& bs) {
		uint16_t trailerId, vehicleId;
		if (!bs.Read(trailerId) || !bs.Read(vehicleId))
			return;
		if (const auto pit = pendingSpawns.find(vehicleId); pit != pendingSpawns.end())
		{
			pit->second.pendingTrailerId = trailerId;
			return;
		}
		if (pool.contains(vehicleId) && !pool.contains(trailerId) && pendingSpawns.contains(trailerId))
		{
			pendingTrailerAttach[vehicleId] = trailerId;
			return;
		}
		setTrailer(vehicleId, trailerId);
	});
	client.on(Rpc::DetachTrailerFromVehicle, [](BitStream& bs) {
		uint16_t vehicleId;
		if (!bs.Read(vehicleId))
			return;
		pendingTrailerAttach.erase(vehicleId);
		if (const auto pit = pendingSpawns.find(vehicleId); pit != pendingSpawns.end())
			pit->second.pendingTrailerId = 0;
		setTrailer(vehicleId, 0);
	});
	client.on(Packet::TrailerSync, [](BitStream& bs) {
		TrailerSync s;
		uint16_t playerId;
		if (!s.read(bs, playerId) || s.vehicleId == activeLocalVehicle || s.vehicleId == activeLocalTrailer)
			return;
		if (!isFinite(s.pos) || !isFinite(s.quat) || !isFinite(s.velocity) || !isFinite(s.turnVelocity))
			return;
		const auto it = pool.find(s.vehicleId);
		if (it == pool.end())
			return;
		uint8_t* v = game::vehiclePtr(it->second.handle);
		game::Matrix* m = game::matrixOf(v);
		if (!m)
			return;
		setRotation(*m, s.quat);
		m->pos = { s.pos.x, s.pos.y, s.pos.z };
		*game::moveSpeed(v) = { s.velocity.x, s.velocity.y, s.velocity.z };
		*game::turnSpeed(v) = { s.turnVelocity.x, s.turnVelocity.y, s.turnVelocity.z };
		refreshBaseline(it->second);
	});
	client.on(Packet::UnoccupiedSync, [](BitStream& bs) {
		UnoccupiedSync s;
		uint16_t playerId;
		if (!s.read(bs, playerId))
			return;
		if (!isFinite(s.pos) || !isFinite(s.roll) || !isFinite(s.direction)
			|| !isFinite(s.velocity) || !isFinite(s.turnVelocity) || !std::isfinite(s.health))
			return;
		if (s.vehicleId == activeLocalVehicle && (activeLocalSeat == 0 || s.seatId == 0 || activeLocalSeat <= s.seatId))
			return;
		const auto it = pool.find(s.vehicleId);
		if (it == pool.end())
			return;
		uint8_t* v = game::vehiclePtr(it->second.handle);
		game::Matrix* m = game::matrixOf(v);
		if (!m)
			return;
		int32_t driver = -1;
		command(0x046C, { it->second.handle, &driver });
		if (driver != -1 || command(0x07AB, { it->second.handle, -1 })) // driven or attached as trailer
			return;
		const float rollLenSq = s.roll.x * s.roll.x + s.roll.y * s.roll.y + s.roll.z * s.roll.z;
		const float dirLenSq = s.direction.x * s.direction.x + s.direction.y * s.direction.y + s.direction.z * s.direction.z;
		if (!std::isfinite(rollLenSq) || !std::isfinite(dirLenSq) || rollLenSq < 1e-12f || dirLenSq < 1e-12f)
			return;
		const float cx = s.roll.y * s.direction.z - s.roll.z * s.direction.y;
		const float cy = s.roll.z * s.direction.x - s.roll.x * s.direction.z;
		const float cz = s.roll.x * s.direction.y - s.roll.y * s.direction.x;
		const float crossLenSq = cx * cx + cy * cy + cz * cz;
		if (!std::isfinite(crossLenSq) || crossLenSq < 1e-12f * rollLenSq * dirLenSq)
			return;
		Vec3 roll = s.roll;
		Vec3 dir = s.direction;
		orthonormalize(roll, dir);
		m->right = { roll.x, roll.y, roll.z };
		m->forward = { dir.x, dir.y, dir.z };
		m->up = { roll.y * dir.z - roll.z * dir.y, roll.z * dir.x - roll.x * dir.z,
			roll.x * dir.y - roll.y * dir.x };
		m->pos = { s.pos.x, s.pos.y, s.pos.z };
		*game::moveSpeed(v) = { s.velocity.x, s.velocity.y, s.velocity.z };
		*game::turnSpeed(v) = { s.turnVelocity.x, s.turnVelocity.y, s.turnVelocity.z };
		command(0x0224, { it->second.handle, int32_t(s.health) });
		it->second.syncPos = s.pos, it->second.syncRight = roll, it->second.syncForward = dir;
		it->second.syncHealth = s.health, it->second.syncMoving = false;
	});
	client.on(Rpc::PutPlayerInVehicle, [](BitStream& bs) {
		uint16_t id;
		uint8_t seat;
		if (!bs.Read(id) || !bs.Read(seat))
			return;
		if (const auto it = pool.find(id); it != pool.end())
		{
			const uint8_t* v = game::vehiclePtr(it->second.handle);
			const bool ueReady = v && *reinterpret_cast<void* const*>(v + 0x20) != nullptr;
			if ((tickCounter - it->second.spawnTick) >= 2 && ueReady)
			{
				pendingPutVehicleId = 0xFFFF;
				putIn(game::localPed(), it->second.handle, seat);
				return;
			}
			pendingPutVehicleId = id;
			pendingPutSeat = seat;
		}
		else if (pendingSpawns.contains(id))
		{
			pendingPutVehicleId = id;
			pendingPutSeat = seat;
		}
	});
	client.on(Rpc::RemovePlayerFromVehicle, [](BitStream&) {
		pendingPutVehicleId = 0xFFFF;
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
	activeLocalVehicle = 0xFFFF, activeLocalTrailer = 0, activeLocalSeat = 0xFF;
	pendingPutVehicleId = 0xFFFF, pendingPutSeat = 0;
	spawnedThisTick = 0;
	pendingTrailerAttach.clear();
	nextUnoccupied = 0, nextDeadCheck = 0, unoccupiedCursor = 0;
	for (const PendingComponent& pc : pendingComponents)
		if (pendingModelRefs.release(int32_t(pc.comp)))
			game::releaseModel(int32_t(pc.comp));
	pendingComponents.clear();
	while (!pendingSpawns.empty())
		cancelPending(pendingSpawns.begin()->first);
	pendingModelRefs.clear();
	while (!pool.empty())
		destroy(pool.begin()->first);
	handleToId.clear();
	ptrToId.clear();
}

void pollPendingSpawns()
{
	if (pendingSpawns.empty() || spawnedThisTick >= 1)
		return;
	const ULONGLONG now = GetTickCount64();
	for (auto it = pendingSpawns.begin(); it != pendingSpawns.end(); )
	{
		PendingSpawn& ps = it->second;
		const int32_t model = int32_t(ps.data.model);
		const int32_t carriage = ps.carriageModel;
		const bool modelLoaded = game::isModelLoaded(model);
		const bool carriageLoaded = (carriage == 0) || game::isModelLoaded(carriage);
		if (modelLoaded && carriageLoaded)
		{
			PendingSpawn ready = std::move(ps);
			const bool release = ready.modelPinned;
			it = pendingSpawns.erase(it);
			finalizeSpawn(ready, release);
			break;
		}
		if (now >= ps.requestAt && now - ps.requestAt >= MaxVehStreamMs)
		{
			const uint16_t id = it->first;
			const bool release = ps.modelPinned;
			const bool releaseCarriage = ps.carriagePinned;
			log("vehicle %u: model %d stream timed out after %llums", id, model,
				static_cast<unsigned long long>(now - ps.requestAt));
			it = pendingSpawns.erase(it);
			if (pendingPutVehicleId == id)
				pendingPutVehicleId = 0xFFFF;
			pendingTrailerAttach.erase(id);
			if (release && pendingModelRefs.release(model))
				game::releaseModel(model);
			if (releaseCarriage && carriage != 0 && pendingModelRefs.release(carriage))
				game::releaseModel(carriage);
			continue;
		}
		if (now >= ps.lastRetryAt && now - ps.lastRetryAt >= VehStreamRetryMs)
		{
			if (!modelLoaded)
				game::requestModel(model);
			if (!carriageLoaded)
				game::requestModel(carriage);
			ps.lastRetryAt = now;
		}
		++it;
	}
}

namespace
{
	void pollPendingPutIn(ULONGLONG now)
	{
		if (pendingPutVehicleId == 0xFFFF)
			return;
		const auto it = pool.find(pendingPutVehicleId);
		if (it == pool.end())
		{
			if (!pendingSpawns.contains(pendingPutVehicleId))
				pendingPutVehicleId = 0xFFFF;
			return;
		}
		const Entry& e = it->second;
		if ((tickCounter - e.spawnTick) < 2)
			return;
		const uint8_t* v = game::vehiclePtr(e.handle);
		const bool ueReady = v && *reinterpret_cast<void* const*>(v + 0x20) != nullptr;
		if (!ueReady && (now < e.spawnMs || now - e.spawnMs < 250))
			return;
		const uint8_t seat = pendingPutSeat;
		pendingPutVehicleId = 0xFFFF;
		putIn(game::localPed(), e.handle, seat);
	}

	void pollPendingComponents(ULONGLONG now)
	{
		if (pendingComponents.empty())
			return;
		for (auto it = pendingComponents.begin(); it != pendingComponents.end(); )
		{
			const auto pit = pool.find(it->vehicleId);
			if (pit == pool.end())
			{
				const int32_t comp = int32_t(it->comp);
				it = pendingComponents.erase(it);
				if (pendingModelRefs.release(comp))
					game::releaseModel(comp);
				continue;
			}
			const int32_t comp = int32_t(it->comp);
			if (game::isModelLoaded(comp))
			{
				if (game::vehiclePtr(pit->second.handle))
				{
					ScopedSuppressScmEvent guard;
					int32_t mod = -1;
					command(0x06E7, { pit->second.handle, comp, &mod }); // ADD_VEHICLE_MOD
				}
				it = pendingComponents.erase(it);
				if (pendingModelRefs.release(comp))
					game::releaseModel(comp);
				continue;
			}
			if (now >= it->requestAt && now - it->requestAt >= MaxVehStreamMs)
			{
				it = pendingComponents.erase(it);
				if (pendingModelRefs.release(comp))
					game::releaseModel(comp);
				continue;
			}
			if (now >= it->lastRetryAt && now - it->lastRetryAt >= VehStreamRetryMs)
			{
				game::requestModel(comp);
				it->lastRetryAt = now;
			}
			++it;
		}
	}
}

void tick(uint16_t localVehicle, uint8_t localSeat, const Vec3& localPos, CloserPred closerRemote)
{
	++tickCounter;
	const ULONGLONG now = GetTickCount64();
	pollPendingSpawns();
	spawnedThisTick = 0;
	pollPendingPutIn(now);
	pollPendingComponents(now);

	activeLocalVehicle = localVehicle;
	activeLocalSeat = localSeat;
	const bool isDriver = localVehicle != 0xFFFF && localSeat == 0;
	Entry* localEntry = nullptr;
	if (localVehicle != 0xFFFF)
		if (const auto it = pool.find(localVehicle); it != pool.end())
			localEntry = &it->second;
	activeLocalTrailer = isDriver && localEntry ? trailerOf(localEntry->handle) : 0;

	// SA-MP 0.3.7 addsiren: allow horn tap to toggle siren state on non-emergency vehicles.
	static bool hornHeld = false;
	if (isDriver && localEntry && localEntry->hasSiren && !isEmergencyVehicleModel(localEntry->model))
	{
		const bool hornDown = game::hidDown(11); // HidHorn
		if (hornDown && !hornHeld)
		{
			localEntry->sirenActive = !localEntry->sirenActive;
			command(0x0397, { localEntry->handle, int32_t(localEntry->sirenActive) });
			if (uint8_t* v = game::vehiclePtr(localEntry->handle))
				v[0x675] = localEntry->sirenActive ? uint8_t(v[0x675] | 0x80u) : uint8_t(v[0x675] & ~0x80u);
		}
		hornHeld = hornDown;
	}
	else
	{
		hornHeld = false;
	}

	const bool checkDead = now >= nextDeadCheck;
	if (checkDead)
		nextDeadCheck = now + DeadCheckRateMs;

	for (auto& [id, e] : pool)
	{
		if (uint8_t* v = game::vehiclePtr(e.handle))
		{
			if (e.engine == 0 || (e.engine == -1 && manualEngineLights))
				v[0x670] &= ~0x10;
			else if (e.engine == 1 && !(v[0x670] & 0x10))
				command(0x0918, { e.handle, 1 });
			if (e.hasSiren && e.sirenActive && !isEmergencyVehicleModel(e.model))
				v[0x675] |= 0x80u;
		}
		if (checkDead && !e.deadSent)
		{
			bool destroyed = command(0x0119, { e.handle }); // IS_CAR_DEAD
			if (!destroyed)
			{
				const uint8_t* v = game::vehiclePtr(e.handle);
				const int32_t subType = v ? *reinterpret_cast<const int32_t*>(v + 0x894) : -1;
				const bool amphibious = (subType == 5) || e.model == 539 || e.model == 460 || e.model == 447 || e.model == 417;
				if (!amphibious && command(0x02BF, { e.handle })) // IS_CAR_IN_WATER
				{
					if (e.submergedSince == 0)
						e.submergedSince = now;
					else if (now - e.submergedSince >= 1500)
						destroyed = true;
				}
				else
				{
					e.submergedSince = 0;
				}
			}
			if (destroyed)
			{
				int32_t driver = -1;
				command(0x046C, { e.handle, &driver });
				if ((id == localVehicle && (isDriver || driver == -1)) || (id != localVehicle && driver == -1))
				{
					e.deadSent = true;
					BitStream bs;
					bs.Write(id);
					netClient->rpc(Rpc::VehicleDestroyed, &bs);
				}
			}
		}
	}
	if (isDriver && localEntry)
	{
		const Damage cur = readDamage(localEntry->handle);
		if (cur != localEntry->damage)
		{
			localEntry->damage = cur;
			BitStream bs;
			bs.Write(localVehicle), bs.Write(cur.panels), bs.Write(cur.doors), bs.Write(cur.lights), bs.Write(cur.tyres);
			netClient->rpc(Rpc::DamageVehicle, &bs);
		}
	}

	if (now < nextUnoccupied)
		return;
	nextUnoccupied = now + UnoccupiedRateMs;

	if (localVehicle != 0xFFFF && localSeat > 0 && localSeat != 0xFF)
	{
		if (!localEntry)
			return;
		int32_t driver = -1;
		command(0x046C, { localEntry->handle, &driver });
		uint8_t* v = game::vehiclePtr(localEntry->handle);
		const game::Matrix* m = game::matrixOf(v);
		int32_t hp = 1000;
		command(0x0227, { localEntry->handle, &hp });
		if (driver == -1 && m && !command(0x07AB, { localEntry->handle, -1 })
			&& hasUnoccupiedDelta(*localEntry, *m, *game::moveSpeed(v), *game::turnSpeed(v), float(hp)))
			emitUnoccupied(localVehicle, *localEntry, localSeat);
		return;
	}

	uint16_t pickAfter = 0xFFFF, pickWrap = 0xFFFF;
	for (const auto& [id, e] : pool)
	{
		if (id == localVehicle || id == activeLocalTrailer)
			continue;
		uint8_t* v = game::vehiclePtr(e.handle);
		const game::Matrix* m = game::matrixOf(v);
		if (!m)
			continue;
		const float dSq = distSq(localPos, { m->pos.x, m->pos.y, m->pos.z });
		if (dSq >= UnoccupiedRangeSq)
			continue;
		int32_t driver = -1, hp = 1000;
		command(0x046C, { e.handle, &driver });
		if (driver != -1 || command(0x07AB, { e.handle, -1 }))
			continue;
		command(0x0227, { e.handle, &hp });
		if (!hasUnoccupiedDelta(e, *m, *game::moveSpeed(v), *game::turnSpeed(v), float(hp)))
			continue;
		if (closerRemote && closerRemote({ m->pos.x, m->pos.y, m->pos.z }, dSq))
			continue;
		if (id > unoccupiedCursor)
			pickAfter = std::min(pickAfter, id);
		else
			pickWrap = std::min(pickWrap, id);
	}
	if (const uint16_t pick = pickAfter != 0xFFFF ? pickAfter : pickWrap; pick != 0xFFFF)
	{
		unoccupiedCursor = pick;
		emitUnoccupied(pick, pool[pick], 0);
	}
}

int32_t handleOf(uint16_t id)
{
	const auto it = pool.find(id);
	return it == pool.end() ? -1 : it->second.handle;
}

uint16_t idOf(int32_t handle)
{
	const auto it = handleToId.find(handle);
	return it != handleToId.end() ? it->second : 0xFFFF;
}

uint16_t idOfPtr(const uint8_t* ptr)
{
	if (!ptr)
		return 0xFFFF;
	const auto it = ptrToId.find(ptr);
	return it != ptrToId.end() ? it->second : 0xFFFF;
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
	{
		command(0x036A, { ped, car }); // WARP_CHAR_INTO_CAR
		// Remote CPlayerPed drivers must not flip vehicle status to STATUS_PLAYER (0), which runs player pad/braking logic.
		if (ped != game::localPed())
			if (uint8_t* v = game::vehiclePtr(car); v && (v[0x6A] >> 3) == 0)
				v[0x6A] = uint8_t((v[0x6A] & 7) | (3 << 3)); // STATUS_PHYSICS
	}
	else
	{
		int32_t maxSeats = 0;
		command(0x01EA, { car, &maxSeats }); // GET_MAXIMUM_NUMBER_OF_PASSENGERS
		if (int32_t(seat) - 1 < maxSeats)
			command(0x0430, { ped, car, int32_t(seat) - 1 }); // WARP_CHAR_INTO_CAR_AS_PASSENGER: game seats skip the driver
	}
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

uint16_t trailerOf(int32_t cab)
{
	if (!game::vehiclePtr(cab) || !command(0x07AB, { -1, cab })) // IS_TRAILER_ATTACHED_TO_CAB
		return 0;
	for (const auto& [id, e] : pool)
		if (e.handle != cab && game::vehiclePtr(e.handle) && command(0x07AB, { e.handle, cab }))
			return id;
	return 0;
}

void setTrailer(uint16_t cabId, uint16_t trailerId)
{
	const auto cabIt = pool.find(cabId);
	if (cabIt == pool.end() || !game::vehiclePtr(cabIt->second.handle))
		return;
	const int32_t cab = cabIt->second.handle;
	if (!trailerId)
	{
		if (cabIt->second.trailer || command(0x07AB, { -1, cab }))
			command(0x07AC, { -1, cab }); // DETACH_TRAILER_FROM_CAB
		cabIt->second.trailer = 0;
		return;
	}
	const auto trIt = pool.find(trailerId);
	if (trIt == pool.end() || !game::vehiclePtr(trIt->second.handle))
		return;
	const int32_t tr = trIt->second.handle;
	if (cabIt->second.trailer && cabIt->second.trailer != trailerId)
		command(0x07AC, { -1, cab });
	if (!command(0x07AB, { tr, cab }))
		command(0x0893, { tr, cab }); // PUT_TRAILER_ON_CAB
	cabIt->second.trailer = trailerId;
}

void sendTrailerSync(uint16_t trailerId)
{
	const auto it = pool.find(trailerId);
	if (it == pool.end())
		return;
	uint8_t* v = game::vehiclePtr(it->second.handle);
	const game::Matrix* m = game::matrixOf(v);
	if (!m)
		return;
	TrailerSync s;
	s.vehicleId = trailerId;
	s.pos = { m->pos.x, m->pos.y, m->pos.z };
	s.quat = quatOf(*m);
	s.velocity = clampVelocity(*game::moveSpeed(v));
	s.turnVelocity = clampTurn(*game::turnSpeed(v));
	BitStream bs;
	s.write(bs);
	netClient->send(bs);
	refreshBaseline(it->second);
}

void sendScmEvent(uint16_t vehicleId, int32_t event, int32_t arg1, int32_t arg2)
{
	if (!netClient)
		return;
	BitStream bs;
	bs.Write(int32_t(vehicleId));
	bs.Write(arg1);
	bs.Write(arg2);
	bs.Write(event);
	netClient->rpc(Rpc::ScmEvent, &bs);
}

void noteSynced(uint16_t id)
{
	if (const auto it = pool.find(id); it != pool.end())
		refreshBaseline(it->second);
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

std::vector<DebugEntry> debugInfo()
{
	std::vector<DebugEntry> out;
	out.reserve(pool.size());
	for (const auto& [id, e] : pool)
	{
		const game::Matrix* m = game::matrixOf(game::vehiclePtr(e.handle));
		if (!m)
			continue;
		int32_t hp = 1000, seats = 0;
		command(0x0227, { e.handle, &hp });
		command(0x01EA, { e.handle, &seats });
		out.push_back({ id, e.model, seats, float(hp), { m->pos.x, m->pos.y, m->pos.z }, e.spawnPos });
	}
	return out;
}

void poolCounts(uint32_t& outVehicles, uint32_t& outModels)
{
	outVehicles = uint32_t(pool.size());
	std::array<bool, 212> seen {};
	uint32_t models = 0;
	for (const auto& [id, e] : pool)
	{
		if (e.model >= 400 && e.model <= 611)
		{
			const size_t idx = size_t(e.model - 400);
			if (!seen[idx])
			{
				seen[idx] = true;
				++models;
			}
		}
	}
	outModels = models;
}

uint16_t rayHit(const Vec3& from, const Vec3& to, uint16_t skip, float& nearest)
{
	uint16_t best = 0xFFFF;
	for (const auto& [id, e] : pool)
	{
		uint8_t* v = id != skip ? game::vehiclePtr(e.handle) : nullptr;
		const game::Matrix* m = v ? game::matrixOf(v) : nullptr;
		const uint8_t* col = v ? game::colModelOf(v) : nullptr;
		if (!m || !col)
			continue;
		const auto* s = reinterpret_cast<const float*>(col + 0x18); // CColModel bounding sphere: centre, radius
		const Vec3 c { m->pos.x + m->right.x * s[0] + m->forward.x * s[1] + m->up.x * s[2],
			m->pos.y + m->right.y * s[0] + m->forward.y * s[1] + m->up.y * s[2], m->pos.z + m->right.z * s[0] + m->forward.z * s[1] + m->up.z * s[2] };
		const float t = world::segmentHit(from, to, c, s[3]);
		if (t >= 0.0f && t < nearest)
			nearest = t, best = id;
	}
	return best;
}
}
