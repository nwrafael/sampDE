// SA-MP 0.3.7 wire protocol. Layouts mirror open.mp's NetCode (MPL-2.0).
#pragma once

#include <raknet/BitStream.h>
#include <raknet/StringCompressor.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>

namespace sampde::net
{
using RakNet::BitStream;

constexpr uint32_t NetGameVersion = 4057;
constexpr std::string_view VersionString = "0.3.7-R5";
constexpr int MaxPlayerName = 24;
constexpr int MaxVehicleModels = 212;

struct Vec3
{
	float x = 0, y = 0, z = 0;
};

struct Quat
{
	float w = 1, x = 0, y = 0, z = 0;
};

inline bool isFinite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
inline bool isFinite(const Quat& q) { return std::isfinite(q.w) && std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z); }

enum class Rpc : uint8_t
{
	SetPlayerName = 11,
	SetPlayerPos = 12,
	SetPlayerPosFindZ = 13,
	SetPlayerHealth = 14,
	TogglePlayerControllable = 15,
	PlaySound = 16,
	SetWorldBounds = 17,
	GivePlayerMoney = 18,
	SetPlayerFacingAngle = 19,
	ResetPlayerMoney = 20,
	ResetPlayerWeapons = 21,
	GivePlayerWeapon = 22,
	ClickPlayer = 23,
	SetVehicleParams = 24,
	ClientJoin = 25,
	EnterVehicle = 26,
	SelectObject = 27,
	CancelEdit = 28,
	SetPlayerTime = 29,
	TogglePlayerClock = 30,
	WorldPlayerAdd = 32,
	SetPlayerShopName = 33,
	SetPlayerSkillLevel = 34,
	SetPlayerDrunkLevel = 35,
	Create3DTextLabel = 36,
	DisableCheckpoint = 37,
	SetRaceCheckpoint = 38,
	DisableRaceCheckpoint = 39,
	GameModeRestart = 40,
	PlayAudioStream = 41,
	StopAudioStream = 42,
	RemoveBuilding = 43,
	CreateObject = 44,
	SetObjectPos = 45,
	SetObjectRot = 46,
	DestroyObject = 47,
	SetPlayerVirtualWorld = 48, // 0.3.DL only; virtual worlds are server-side in 0.3.7
	ServerCommand = 50,
	Spawn = 52,
	Death = 53,
	NpcJoin = 54,
	DeathMessage = 55,
	SetMapIcon = 56,
	RemoveVehicleComponent = 57,
	Delete3DTextLabel = 58,
	ChatBubble = 59,
	UpdateTime = 60,
	ShowDialog = 61,
	DialogResponse = 62,
	DestroyPickup = 63,
	LinkVehicleToInterior = 65,
	SetPlayerArmour = 66,
	SetArmedWeapon = 67,
	SetSpawnInfo = 68,
	SetPlayerTeam = 69,
	PutPlayerInVehicle = 70,
	RemovePlayerFromVehicle = 71,
	SetPlayerColor = 72,
	DisplayGameText = 73,
	ForceClassSelection = 74,
	AttachObjectToPlayer = 75,
	InitMenu = 76,
	ShowMenu = 77,
	HideMenu = 78,
	CreateExplosion = 79,
	ShowNameTagForPlayer = 80,
	AttachCameraToObject = 81,
	InterpolateCamera = 82,
	ClickTextDraw = 83,
	SetObjectMaterial = 84,
	StopFlashGangZone = 85,
	ApplyAnimation = 86,
	ClearAnimations = 87,
	SetSpecialAction = 88,
	SetFightingStyle = 89,
	SetPlayerVelocity = 90,
	SetVehicleVelocity = 91,
	SetPlayerDrunkVisuals = 92,
	ClientMessage = 93,
	SetWorldTime = 94,
	CreatePickup = 95,
	ScmEvent = 96,
	PickedUpWeapon = 97,
	SetVehicleTireStatus = 98,
	MoveObject = 99,
	Chat = 101,
	NetStats = 102,
	ClientCheck = 103,
	EnableStuntBonus = 104,
	TextDrawSetString = 105,
	DamageVehicle = 106,
	SetCheckpoint = 107,
	ShowGangZone = 108,
	ToggleWidescreen = 111,
	PlayCrimeReport = 112,
	SetPlayerAttachedObject = 113,
	GiveTakeDamage = 115,
	EditAttachedObject = 116,
	EditObject = 117,
	InteriorChange = 118,
	MapMarker = 119,
	HideGangZone = 120,
	FlashGangZone = 121,
	StopObject = 122,
	SetNumberPlate = 123,
	TogglePlayerSpectating = 124,
	SpectatePlayer = 126,
	SpectateVehicle = 127,
	RequestClass = 128,
	RequestSpawn = 129,
	ConnectionRejected = 130,
	PickedUpPickup = 131,
	MenuSelect = 132,
	SetPlayerWantedLevel = 133,
	ShowTextDraw = 134,
	HideTextDraw = 135,
	VehicleDestroyed = 136,
	ServerJoin = 137,
	ServerQuit = 138,
	InitGame = 139,
	MenuQuit = 140,
	RemovePlayerMapIcon = 144,
	SetPlayerAmmo = 145,
	SetPlayerGravity = 146,
	SetVehicleHealth = 147,
	AttachTrailerToVehicle = 148,
	DetachTrailerFromVehicle = 149,
	SetPlayerDrunkHandling = 150,
	DestroyWeaponPickup = 151,
	SetPlayerWeather = 152,
	SetPlayerSkin = 153,
	ExitVehicle = 154,
	UpdateScoresPingsIps = 155,
	SetPlayerInterior = 156,
	SetPlayerCameraPos = 157,
	SetPlayerCameraLookAt = 158,
	SetVehiclePos = 159,
	SetVehicleZAngle = 160,
	SetVehicleParamsForPlayer = 161,
	SetPlayerCameraBehindPlayer = 162,
	WorldPlayerRemove = 163,
	WorldVehicleAdd = 164,
	WorldVehicleRemove = 165,
	WorldPlayerDeath = 166,
	DisableVehicleCollisions = 167,
	CameraTarget = 168,
	SetObjectNoCameraCol = 169,
	ToggleCameraTarget = 170,
	ShowActor = 171,
	HideActor = 172,
	ApplyActorAnimation = 173,
	ClearActorAnimations = 174,
	SetActorFacingAngle = 175,
	SetActorPos = 176,
	GiveActorDamage = 177,
	SetActorHealth = 178,
};

enum class Packet : uint8_t
{
	VehicleSync = 200,
	RconCommand = 201,
	AimSync = 203,
	WeaponsUpdate = 204,
	StatsUpdate = 205,
	BulletSync = 206,
	PlayerSync = 207,
	MarkersSync = 208,
	UnoccupiedSync = 209,
	TrailerSync = 210,
	PassengerSync = 211,
	SpectatorSync = 212,
};

inline void writeStr8(BitStream& bs, std::string_view s)
{
	const size_t n = std::min<size_t>(s.size(), 255);
	bs.Write(uint8_t(n));
	if (n)
		bs.Write(s.data(), unsigned(n));
}

inline void writeStr32(BitStream& bs, std::string_view s)
{
	bs.Write(uint32_t(s.size()));
	if (!s.empty())
		bs.Write(s.data(), unsigned(s.size()));
}

template <typename Len>
inline bool readStr(BitStream& bs, std::string& out)
{
	Len len = 0;
	if (!bs.Read(len))
		return false;
	const int unreadBits = bs.GetNumberOfUnreadBits();
	if (unreadBits < 0 || uint64_t(len) > uint64_t(unreadBits) / 8)
		return false;
	std::string tmp(len, '\0');
	if (len > 0 && !bs.Read(tmp.data(), unsigned(len)))
		return false;
	out = std::move(tmp);
	return true;
}

// RakNet's Huffman-coded string (dialog bodies, 3D text labels).
inline bool readCompressedStr(BitStream& bs, std::string& out)
{
	auto* sc = RakNet::StringCompressor::Instance();
	if (!sc)
		return false;
	char buffer[4096];
	if (!sc->DecodeString(buffer, sizeof(buffer), &bs))
		return false;
	buffer[sizeof(buffer) - 1] = '\0';
	out = buffer;
	return true;
}

inline bool read(BitStream& bs, Vec3& v) { return bs.Read(v.x) && bs.Read(v.y) && bs.Read(v.z); }
inline void write(BitStream& bs, const Vec3& v) { bs.Write(v.x), bs.Write(v.y), bs.Write(v.z); }

struct ClientJoin
{
	std::string_view name;
	uint32_t challengeResponse;
	std::string_view serial;

	void write(BitStream& bs) const
	{
		bs.Write(NetGameVersion);
		bs.Write(uint8_t(1));
		writeStr8(bs, name);
		bs.Write(challengeResponse);
		writeStr8(bs, serial);
		writeStr8(bs, VersionString);
		bs.Write(challengeResponse);
	}
};

struct InitGame
{
	bool zoneNames, usePlayerPedAnims, allowInteriorWeapons, useLimitGlobalChatRadius;
	float limitGlobalChatRadius;
	bool stuntBonus;
	float nameTagDrawDistance;
	bool disableEnterExits, disableNameTagLOS, manualVehicleEngineAndLights;
	uint32_t spawnsAvailable;
	uint16_t playerId;
	bool showNameTags;
	uint32_t showPlayerMarkers;
	uint8_t worldTime, weather;
	float gravity;
	bool lanMode;
	uint32_t deathDropMoney;
	bool instagib;
	uint32_t onFootRate, inCarRate, weaponRate, multiplier, lagCompensation;
	std::string hostname;
	std::array<uint8_t, MaxVehicleModels> vehicleModels;
	uint32_t vehicleFriendlyFire;

	bool read(BitStream& bs)
	{
		return bs.Read(zoneNames) && bs.Read(usePlayerPedAnims) && bs.Read(allowInteriorWeapons) && bs.Read(useLimitGlobalChatRadius)
			&& bs.Read(limitGlobalChatRadius) && bs.Read(stuntBonus) && bs.Read(nameTagDrawDistance)
			&& bs.Read(disableEnterExits) && bs.Read(disableNameTagLOS) && bs.Read(manualVehicleEngineAndLights)
			&& bs.Read(spawnsAvailable) && bs.Read(playerId) && bs.Read(showNameTags) && bs.Read(showPlayerMarkers)
			&& bs.Read(worldTime) && bs.Read(weather) && bs.Read(gravity) && bs.Read(lanMode) && bs.Read(deathDropMoney) && bs.Read(instagib)
			&& bs.Read(onFootRate) && bs.Read(inCarRate) && bs.Read(weaponRate) && bs.Read(multiplier) && bs.Read(lagCompensation)
			&& readStr<uint8_t>(bs, hostname) && bs.Read((char*)vehicleModels.data(), MaxVehicleModels) && bs.Read(vehicleFriendlyFire);
	}
};

struct ServerJoin
{
	uint16_t playerId;
	uint32_t color;
	uint8_t isNpc;
	std::string name;

	bool read(BitStream& bs) { return bs.Read(playerId) && bs.Read(color) && bs.Read(isNpc) && readStr<uint8_t>(bs, name); }
};

struct ServerQuit
{
	uint16_t playerId;
	uint8_t reason;

	bool read(BitStream& bs) { return bs.Read(playerId) && bs.Read(reason); }
};

struct SpawnInfo
{
	uint8_t team;
	uint32_t skin;
	uint8_t unused;
	Vec3 pos;
	float rotation;
	std::array<uint32_t, 3> weapons, ammo;

	bool read(BitStream& bs)
	{
		return bs.Read(team) && bs.Read(skin) && bs.Read(unused) && net::read(bs, pos) && bs.Read(rotation)
			&& bs.Read((char*)weapons.data(), sizeof(weapons)) && bs.Read((char*)ammo.data(), sizeof(ammo));
	}
};

struct RequestClassResponse
{
	uint8_t allowed;
	SpawnInfo info;

	bool read(BitStream& bs) { return bs.Read(allowed) && info.read(bs); }
};

struct ClientMessage
{
	uint32_t color;
	std::string text;

	bool read(BitStream& bs) { return bs.Read(color) && readStr<uint32_t>(bs, text); }
};

struct Chat
{
	uint16_t playerId;
	std::string text;

	bool read(BitStream& bs) { return bs.Read(playerId) && readStr<uint8_t>(bs, text); }
};

struct WorldPlayerAdd
{
	uint16_t playerId;
	uint8_t team;
	uint32_t skin;
	Vec3 pos;
	float rotation;
	uint32_t color;
	uint8_t fightingStyle;
	std::array<uint16_t, 11> skills;

	bool read(BitStream& bs)
	{
		return bs.Read(playerId) && bs.Read(team) && bs.Read(skin) && net::read(bs, pos) && bs.Read(rotation)
			&& bs.Read(color) && bs.Read(fightingStyle) && bs.Read((char*)skills.data(), sizeof(skills));
	}
};

enum AdditionalKey : uint8_t
{
	AdditionalKeyNone = 0,
	AdditionalKeyYes = 1,      // Y (KEY_YES = 65536)
	AdditionalKeyNo = 2,       // N (KEY_NO = 131072)
	AdditionalKeyCtrlBack = 3, // H (KEY_CTRL_BACK = 262144)
};

inline uint8_t packWeaponAndKey(uint8_t weapon, uint8_t additionalKey)
{
	return uint8_t((weapon & 0x3F) | ((additionalKey & 0x03) << 6));
}

inline uint8_t unpackWeapon(uint8_t packed)
{
	return uint8_t(packed & 0x3F);
}

inline uint8_t unpackAdditionalKey(uint8_t packed)
{
	return uint8_t((packed >> 6) & 0x03);
}

struct OnFootSync
{
	uint16_t leftRight = 0, upDown = 0, keys = 0;
	Vec3 pos;
	Quat quat;
	uint8_t health = 100, armour = 0;
	uint8_t weapon = 0; // low 6 bits weapon, high 2 bits additional key
	uint8_t specialAction = 0;
	Vec3 velocity;
	Vec3 surfOffset;
	uint16_t surfId = 0;
	uint16_t animId = 0, animFlags = 0;

	void write(BitStream& bs) const
	{
		bs.Write(uint8_t(Packet::PlayerSync));
		bs.Write(leftRight), bs.Write(upDown), bs.Write(keys);
		net::write(bs, pos);
		bs.Write(quat.w), bs.Write(quat.x), bs.Write(quat.y), bs.Write(quat.z);
		bs.Write(health), bs.Write(armour), bs.Write(weapon), bs.Write(specialAction);
		net::write(bs, velocity), net::write(bs, surfOffset);
		bs.Write(surfId), bs.Write(animId), bs.Write(animFlags);
	}

	// Server -> client form: packet id already consumed.
	bool read(BitStream& bs, uint16_t& playerId)
	{
		bool has = false;
		if (!bs.Read(playerId))
			return false;
		leftRight = 0;
		if (!bs.Read(has))
			return false;
		if (has && !bs.Read(leftRight))
			return false;
		upDown = 0;
		has = false;
		if (!bs.Read(has))
			return false;
		if (has && !bs.Read(upDown))
			return false;
		uint8_t ha = 0;
		if (!bs.Read(keys) || !net::read(bs, pos) || !bs.ReadNormQuat(quat.w, quat.x, quat.y, quat.z)
			|| !bs.Read(ha) || !bs.Read(weapon) || !bs.Read(specialAction)
			|| !bs.ReadVector(velocity.x, velocity.y, velocity.z))
			return false;
		health = (ha >> 4) == 0x0F ? 100 : (ha >> 4) * 7;
		armour = (ha & 0x0F) == 0x0F ? 100 : (ha & 0x0F) * 7;
		surfId = 0;
		surfOffset = {};
		has = false;
		if (bs.Read(has) && has)
		{
			if (!bs.Read(surfId) || !net::read(bs, surfOffset))
				return false;
		}
		animId = animFlags = 0;
		has = false;
		if (bs.Read(has) && has)
		{
			if (!bs.Read(animId) || !bs.Read(animFlags))
				return false;
		}
		return true;
	}
};

struct VehicleSync
{
	uint16_t vehicleId = 0, leftRight = 0, upDown = 0, keys = 0;
	Quat quat;
	Vec3 pos, velocity;
	float health = 1000;
	uint8_t playerHealth = 100, playerArmour = 0;
	uint8_t weapon = 0; // low 6 bits weapon, high 2 bits additional key
	bool siren = false, landingGear = false;
	uint16_t trailerId = 0;
	uint32_t hydraThrust = 0; // or train speed

	void write(BitStream& bs) const
	{
		bs.Write(uint8_t(Packet::VehicleSync));
		bs.Write(vehicleId), bs.Write(leftRight), bs.Write(upDown), bs.Write(keys);
		bs.Write(quat.w), bs.Write(quat.x), bs.Write(quat.y), bs.Write(quat.z);
		net::write(bs, pos), net::write(bs, velocity);
		bs.Write(health), bs.Write(playerHealth), bs.Write(playerArmour), bs.Write(weapon);
		bs.Write(uint8_t(siren)), bs.Write(uint8_t(landingGear)), bs.Write(trailerId), bs.Write(hydraThrust);
	}

	// Server -> client form: packet id already consumed.
	bool read(BitStream& bs, uint16_t& playerId)
	{
		uint16_t hp;
		uint8_t ha;
		bool has = false;
		if (!bs.Read(playerId) || !bs.Read(vehicleId) || !bs.Read(leftRight) || !bs.Read(upDown) || !bs.Read(keys)
			|| !bs.ReadNormQuat(quat.w, quat.x, quat.y, quat.z) || !net::read(bs, pos) || !bs.ReadVector(velocity.x, velocity.y, velocity.z)
			|| !bs.Read(hp) || !bs.Read(ha) || !bs.Read(weapon) || !bs.Read(siren) || !bs.Read(landingGear))
			return false;
		health = hp;
		playerHealth = (ha >> 4) == 0x0F ? 100 : (ha >> 4) * 7;
		playerArmour = (ha & 0x0F) == 0x0F ? 100 : (ha & 0x0F) * 7;
		hydraThrust = 0, trailerId = 0;
		if (bs.Read(has) && has && !bs.Read(hydraThrust))
			return false;
		has = false;
		if (bs.Read(has) && has && !bs.Read(trailerId))
			return false;
		return true;
	}
};

struct PassengerSync
{
	uint16_t vehicleId = 0;
	uint8_t seat = 0;
	bool driveBy = false, cuffed = false;
	uint8_t weapon = 0; // low 6 bits weapon, high 2 bits additional key
	uint8_t health = 100, armour = 0;
	uint16_t leftRight = 0, upDown = 0, keys = 0;
	Vec3 pos;

	void write(BitStream& bs) const
	{
		bs.Write(uint8_t(Packet::PassengerSync));
		const uint16_t bits = uint16_t((seat & 0x3F) | (driveBy ? 0x40 : 0) | (cuffed ? 0x80 : 0) | (uint16_t(weapon) << 8));
		bs.Write(vehicleId), bs.Write(bits);
		bs.Write(health), bs.Write(armour), bs.Write(leftRight), bs.Write(upDown), bs.Write(keys);
		net::write(bs, pos);
	}

	bool read(BitStream& bs, uint16_t& playerId)
	{
		uint16_t bits;
		if (!bs.Read(playerId) || !bs.Read(vehicleId) || !bs.Read(bits) || !bs.Read(health) || !bs.Read(armour) || !bs.Read(leftRight)
			|| !bs.Read(upDown) || !bs.Read(keys) || !net::read(bs, pos))
			return false;
		seat = uint8_t(bits & 0x3F);
		driveBy = (bits & 0x40) != 0;
		cuffed = (bits & 0x80) != 0;
		weapon = uint8_t(bits >> 8);
		return true;
	}
};

struct UnoccupiedSync
{
	uint16_t vehicleId = 0;
	uint8_t seatId = 0;
	Vec3 roll { 1, 0, 0 }, direction { 0, 1, 0 }, pos, velocity, turnVelocity;
	float health = 1000;

	void write(BitStream& bs) const
	{
		bs.Write(uint8_t(Packet::UnoccupiedSync));
		bs.Write(vehicleId), bs.Write(seatId);
		net::write(bs, roll), net::write(bs, direction), net::write(bs, pos);
		net::write(bs, velocity), net::write(bs, turnVelocity);
		bs.Write(health);
	}

	bool read(BitStream& bs, uint16_t& playerId)
	{
		return bs.Read(playerId) && bs.Read(vehicleId) && bs.Read(seatId) && net::read(bs, roll) && net::read(bs, direction)
			&& net::read(bs, pos) && net::read(bs, velocity) && net::read(bs, turnVelocity) && bs.Read(health);
	}
};

// open.mp rejects UnoccupiedSync unless |1 - |roll||, |1 - |dir|| and |dot(roll, dir)| are all < 1e-6.
inline void orthonormalize(Vec3& roll, Vec3& dir)
{
	if (!isFinite(roll))
		roll = { 1, 0, 0 };
	if (!isFinite(dir))
		dir = { 0, 1, 0 };
	double rx = roll.x, ry = roll.y, rz = roll.z;
	const double rl = std::sqrt(rx * rx + ry * ry + rz * rz);
	roll = (std::isfinite(rl) && rl > 1e-6) ? Vec3 { float(rx / rl), float(ry / rl), float(rz / rl) } : Vec3 { 1, 0, 0 };
	double dx = dir.x, dy = dir.y, dz = dir.z;
	const double dot = dx * roll.x + dy * roll.y + dz * roll.z;
	dx -= dot * roll.x, dy -= dot * roll.y, dz -= dot * roll.z;
	const double dl = std::sqrt(dx * dx + dy * dy + dz * dz);
	dir = (std::isfinite(dl) && dl > 1e-6) ? Vec3 { float(dx / dl), float(dy / dl), float(dz / dl) }
										   : (std::abs(roll.x) < 0.9f ? Vec3 { 0, -roll.z, roll.y } : Vec3 { -roll.y, roll.x, 0 });
	const float df = roll.x * dir.x + roll.y * dir.y + roll.z * dir.z;
	dir.x -= df * roll.x, dir.y -= df * roll.y, dir.z -= df * roll.z;
	const float lf = std::sqrt(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
	if (std::isfinite(lf) && lf > 1e-6f)
		dir.x /= lf, dir.y /= lf, dir.z /= lf;
	else
		dir = std::abs(roll.x) < 0.9f ? Vec3 { 0, 1, 0 } : Vec3 { 0, 0, 1 };
}

struct TrailerSync
{
	uint16_t vehicleId = 0;
	Vec3 pos;
	Quat quat;
	Vec3 velocity, turnVelocity;

	void write(BitStream& bs) const
	{
		bs.Write(uint8_t(Packet::TrailerSync));
		bs.Write(vehicleId);
		net::write(bs, pos);
		bs.Write(quat.w), bs.Write(quat.x), bs.Write(quat.y), bs.Write(quat.z);
		net::write(bs, velocity), net::write(bs, turnVelocity);
	}

	bool read(BitStream& bs, uint16_t& playerId)
	{
		return bs.Read(playerId) && bs.Read(vehicleId) && net::read(bs, pos) && bs.Read(quat.w) && bs.Read(quat.x) && bs.Read(quat.y)
			&& bs.Read(quat.z) && net::read(bs, velocity) && net::read(bs, turnVelocity);
	}
};

struct SpectatorSync
{
	uint16_t leftRight = 0, upDown = 0, keys = 0;
	Vec3 pos;

	void write(BitStream& bs) const
	{
		bs.Write(uint8_t(Packet::SpectatorSync));
		bs.Write(leftRight), bs.Write(upDown), bs.Write(keys);
		net::write(bs, pos);
	}

	bool read(BitStream& bs, uint16_t& playerId)
	{
		bool has = false;
		if (!bs.Read(playerId))
			return false;
		bs.Read(has);
		leftRight = 0;
		if (has)
			bs.Read(leftRight);
		bs.Read(has);
		upDown = 0;
		if (has)
			bs.Read(upDown);
		return bs.Read(keys) && net::read(bs, pos);
	}
};

struct BulletSync
{
	uint8_t hitType = 0;
	uint16_t hitId = 0xFFFF;
	Vec3 origin, hitPos, offset;
	uint8_t weapon = 0;

	void write(BitStream& bs) const
	{
		bs.Write(uint8_t(Packet::BulletSync));
		bs.Write(hitType), bs.Write(hitId);
		net::write(bs, origin), net::write(bs, hitPos), net::write(bs, offset);
		bs.Write(weapon);
	}

	bool read(BitStream& bs, uint16_t& playerId)
	{
		return bs.Read(playerId) && bs.Read(hitType) && bs.Read(hitId) && net::read(bs, origin)
			&& net::read(bs, hitPos) && net::read(bs, offset) && bs.Read(weapon);
	}
};

struct MarkerEntry
{
	uint16_t playerId = 0;
	bool active = false;
	int16_t x = 0, y = 0, z = 0;
};

inline bool readMarkerEntry(BitStream& bs, MarkerEntry& out)
{
	if (!bs.Read(out.playerId) || !bs.Read(out.active))
		return false;
	if (!out.active)
		return true;
	return bs.Read(out.x) && bs.Read(out.y) && bs.Read(out.z);
}

struct WeaponsUpdate
{
	static constexpr uint8_t MaxSlots = 13;
	uint16_t targetPlayer = 0xFFFF;
	uint16_t targetActor = 0xFFFF;
	struct Slot
	{
		uint8_t slot = 0;
		uint8_t weapon = 0;
		uint16_t ammo = 0;
	};
	std::array<Slot, MaxSlots> slots {};
	uint8_t count = 0;

	void write(BitStream& bs) const
	{
		bs.Write(uint8_t(Packet::WeaponsUpdate));
		bs.Write(targetPlayer);
		bs.Write(targetActor);
		for (uint8_t i = 0; i < count && i < MaxSlots; ++i)
			bs.Write(slots[i].slot), bs.Write(slots[i].weapon), bs.Write(slots[i].ammo);
	}

	bool read(BitStream& bs)
	{
		if (!bs.Read(targetPlayer) || !bs.Read(targetActor))
			return false;
		count = 0;
		uint8_t slot = 0, weapon = 0;
		uint16_t ammo = 0;
		while (count < MaxSlots && bs.Read(slot))
		{
			if (slot >= MaxSlots || !bs.Read(weapon) || !bs.Read(ammo))
				return false;
			slots[count++] = { slot, weapon, ammo };
		}
		return true;
	}
};

struct AimSync
{
	uint8_t camMode = 4;
	Vec3 camFront { 0, 1, 0 };
	Vec3 camPos;
	float aimZ = 0;
	uint8_t camZoom = 63;
	uint8_t weaponState = 0;
	uint8_t aspectRatio = 85;

	void write(BitStream& bs) const
	{
		bs.Write(uint8_t(Packet::AimSync));
		bs.Write(camMode);
		net::write(bs, camFront);
		net::write(bs, camPos);
		bs.Write(aimZ);
		bs.Write(uint8_t((camZoom & 0x3F) | ((weaponState & 0x03) << 6)));
		bs.Write(aspectRatio);
	}

	bool read(BitStream& bs, uint16_t& playerId)
	{
		uint8_t zoomWep = 0;
		if (!bs.Read(playerId) || !bs.Read(camMode) || !net::read(bs, camFront) || !net::read(bs, camPos)
			|| !bs.Read(aimZ) || !bs.Read(zoomWep) || !bs.Read(aspectRatio))
			return false;
		camZoom = zoomWep & 0x3F;
		weaponState = (zoomWep >> 6) & 0x03;
		return true;
	}
};

struct WorldVehicleAdd
{
	uint16_t vehicleId;
	uint32_t model;
	Vec3 pos;
	float angle;
	uint8_t color1, color2;
	float health;
	uint8_t interior;
	uint32_t doorDamage, panelDamage;
	uint8_t lightDamage, tyreDamage, siren;
	std::array<uint8_t, 14> mods;
	uint8_t paintjob;
	uint32_t bodyColor1, bodyColor2;

	bool read(BitStream& bs)
	{
		return bs.Read(vehicleId) && bs.Read(model) && net::read(bs, pos) && bs.Read(angle) && bs.Read(color1) && bs.Read(color2)
			&& bs.Read(health) && bs.Read(interior) && bs.Read(doorDamage) && bs.Read(panelDamage) && bs.Read(lightDamage)
			&& bs.Read(tyreDamage) && bs.Read(siren) && bs.Read((char*)mods.data(), sizeof(mods)) && bs.Read(paintjob)
			&& bs.Read(bodyColor1) && bs.Read(bodyColor2);
	}
};

enum class ClientCheckType : uint8_t
{
	EntityFlags = 0x02,
	GtaMemory = 0x05,
	SampMemory = 0x45,
	ModelInfo = 0x46,
	ColModel = 0x47,
	SystemUptime = 0x48,
};

inline uint8_t clientCheckChecksum(const uint8_t* data, size_t count)
{
	uint8_t sum = 0;
	for (size_t i = 0; i < count; ++i)
		sum ^= uint8_t(data[i] & 0xCC);
	return sum;
}

struct ClientCheckRequest
{
	uint8_t type = 0;
	uint32_t address = 0;
	uint16_t offset = 0;
	uint16_t count = 0;

	bool read(BitStream& bs)
	{
		return bs.Read(type) && bs.Read(address) && bs.Read(offset) && bs.Read(count);
	}

	void write(BitStream& bs) const
	{
		bs.Write(type);
		bs.Write(address);
		bs.Write(offset);
		bs.Write(count);
	}
};

struct ClientCheckResponse
{
	uint8_t type = 0;
	uint32_t address = 0;
	uint8_t result = 0;

	bool read(BitStream& bs)
	{
		return bs.Read(type) && bs.Read(address) && bs.Read(result);
	}

	void write(BitStream& bs) const
	{
		bs.Write(type);
		bs.Write(address);
		bs.Write(result);
	}
};

struct RconCommand
{
	std::string cmd;

	void write(BitStream& bs) const
	{
		bs.Write(uint8_t(Packet::RconCommand));
		writeStr32(bs, cmd);
	}

	// Server side: packet id byte is already consumed.
	bool read(BitStream& bs)
	{
		return readStr<uint32_t>(bs, cmd);
	}
};

// Project a world-space bullet hit position into an entity's orthonormal local basis (right, forward, up).
inline Vec3 bulletOffsetToLocal(const Vec3& hitPos, const Vec3& entityPos, const Vec3& right, const Vec3& forward, const Vec3& up)
{
	const float dx = hitPos.x - entityPos.x;
	const float dy = hitPos.y - entityPos.y;
	const float dz = hitPos.z - entityPos.z;
	return {
		dx * right.x + dy * right.y + dz * right.z,
		dx * forward.x + dy * forward.y + dz * forward.z,
		dx * up.x + dy * up.y + dz * up.z,
	};
}

// Reconstruct a world-space hit position from a local-space offset and an entity's orthonormal basis.
inline Vec3 bulletOffsetToWorld(const Vec3& offset, const Vec3& entityPos, const Vec3& right, const Vec3& forward, const Vec3& up)
{
	return {
		entityPos.x + right.x * offset.x + forward.x * offset.y + up.x * offset.z,
		entityPos.y + right.y * offset.x + forward.y * offset.y + up.y * offset.z,
		entityPos.z + right.z * offset.x + forward.z * offset.y + up.z * offset.z,
	};
}

inline bool clientCheckBoundsValid(uint16_t offset, uint16_t count)
{
	return offset <= 0x100u && count >= 2u && count <= 0x100u;
}

inline uint32_t clientCheckUptimeMask(uint32_t tickCount)
{
	return (tickCount & 0x0FFFFFFFu) | 0x30000000u;
}

inline uint32_t abgrToArgb(uint32_t c)
{
	return (c & 0xFF00FF00u) | ((c & 0x00FF0000u) >> 16) | ((c & 0x000000FFu) << 16);
}

// GTA SA vehicle-model (400..611) x upgrade-component (1000..1193) compatibility matrix (carmods.dat / open.mp).
inline bool isValidVehicleComponent(uint16_t vehicleModel, uint16_t componentId)
{
	static constexpr uint32_t MaxVehicleComponents = 194;
	static constexpr std::array<uint32_t, MaxVehicleModels * 6> table = {
		0x033C2700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x021A27FA, 0x00000000, 0x00FFFE00, 0x00000007, 0x0003C000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x023B2785, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02BC4703, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x03BA278A, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x028E078A, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02310744, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x0228073A, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02BD4701, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x023A2780, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x0228077A, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x027A27CA, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x0282278A, 0x00000000, 0x00FFFE00, 0x00000007, 0x0003C000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x023E07C0, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x03703730, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x031D2775, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02BE4788, 0x00000000, 0x00FFFE00, 0x00000007, 0x0003C000, 0x00000000,
		0x02010771, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x029A0FCE, 0x00000000, 0x00FFFE00, 0x00000007, 0x0000C000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x03382700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x023F8795, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x029F078C, 0x00000000, 0x00FFFE00, 0x00000007, 0x0003C000, 0x00000000,
		0x029627EA, 0x00000000, 0x00FFFE00, 0x00000007, 0x0003C000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x0236C782, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x029E1FCA, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0xFC000437, 0x00000000, 0x021C0000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x03FE6007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00001B87, 0x00000001, 0x01E00000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x039E07D2, 0x00000000, 0x00FFFE00, 0x00000007, 0x0003C000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x023CC700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00030000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x038E07D6, 0x00000000, 0x00FFFE00, 0x00000007, 0x0003C000, 0x00000000,
		0x023D0709, 0x00000000, 0x00FFFE00, 0x00000007, 0x0000C000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x029E1F8A, 0x00000000, 0x00FFFE00, 0x00000007, 0x0003C000, 0x00000000,
		0x029C077A, 0x00000000, 0x00FFFE00, 0x00000007, 0x0003C000, 0x00000000,
		0x02BD076C, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0xFFFFFE00, 0x00000007, 0x00000000, 0x000001F8,
		0x02000700, 0x00000000, 0x00FFFFFE, 0x00000007, 0xC0000000, 0x00002007,
		0xFE000700, 0x00000003, 0x00FFFE00, 0x00000007, 0x00003C00, 0x00000600,
		0xCE000700, 0xFF800000, 0x00FFFE01, 0x00000007, 0x3C000000, 0x00000000,
		0x02000700, 0x000003FC, 0x00FFFE00, 0x00000007, 0x003C0000, 0x00001800,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x007FE000, 0x00FFFE00, 0x00000007, 0x03C00000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000047, 0x0000003E, 0x3C000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00001C00, 0x00FFFE00, 0x0000000F, 0x00000000, 0x0003C000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x000003C0, 0xC0000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x029607C2, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x03FFE7CF, 0x00000000, 0x00FFFE00, 0x00000007, 0x0003C000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x031727F1, 0x00000000, 0x00FFFE00, 0x00000007, 0x00030000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x025627F0, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x039E07C2, 0x00000000, 0x00FFFE00, 0x00000007, 0x0003C000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000,
		0x02000700, 0x00000000, 0x00FFFE00, 0x00000007, 0x00000000, 0x00000000
	};
	if ((componentId == 1192u || componentId == 1193u) && vehicleModel == 576u)
		return true;
	if (componentId < 1000u || componentId >= 1000u + MaxVehicleComponents - 2u)
		return false;
	if (vehicleModel < 400u || vehicleModel >= 400u + MaxVehicleModels)
		return false;
	const uint32_t c = uint32_t(componentId - 1000u);
	const uint32_t m = uint32_t(vehicleModel - 400u);
	return (table[m * 6u + (c >> 5)] & (1u << (c & 0x1Fu))) != 0;
}
}
