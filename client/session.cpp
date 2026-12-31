#include "session.hpp"

#include "audiostream.hpp"
#include "chat.hpp"
#include "commands.hpp"
#include "custom_models.hpp"
#include "deathwindow.hpp"
#include "dialog.hpp"
#include "far_objects.hpp"
#include "gametext.hpp"
#include "labels.hpp"
#include "map_cache.hpp"
#include "scoreboard.hpp"
#include "game.hpp"
#include "input.hpp"
#include "key_mapping.hpp"
#include "log.hpp"
#include "render.hpp"
#include "spawnscreen.hpp"
#include "menu.hpp"
#include "netstats.hpp"
#include "objectselect.hpp"
#include "textdraw.hpp"
#include "vehicles.hpp"
#include "world.hpp"

#include <client.hpp>

#include <windows.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

namespace sampde::session
{
namespace
{
	using namespace net;

	constexpr uint16_t MaxPlayers = 1000;
	constexpr float DegToRad = std::numbers::pi_v<float> / 180.0f;

	using namespace keys;

	// Sync velocities are per 50 Hz physics step.
	constexpr float StepMs = 20.0f;

	struct Remote
	{
		std::string name;
		uint32_t color = 0xFFFFFFFF;
		int32_t ped = -1;
		OnFootSync sync;
		ULONGLONG syncAt = 0;
		VehicleSync vehSync;
		ULONGLONG vehSyncAt = 0;
		ULONGLONG lastSyncAt = 0;
		uint8_t weapon = 0;
		uint16_t vehicle = 0xFFFF;    // vehicle the ped sits in by sync
		uint8_t seat = 0;
		ULONGLONG taskUntil = 0;       // entering/leaving a vehicle: on-foot movement waits
		uint8_t health = 100, armour = 0;
		uint8_t specialAction = 0;
		bool passengerDriveBy = false;
		int32_t actionProp = -1;
		uint8_t team = 255;
		int32_t markerBlip = -1;
		AimSync aim;
		ULONGLONG aimAt = 0;
		std::array<uint16_t, 11> weaponSkills {};
		uint16_t customSkillMask = 0;
		uint16_t lastAnimId = 0, lastAnimFlags = 0;
		ULONGLONG lastAnimFailAt = 0;
		bool playedSyncedAnim = false;
		int32_t parachuteObj = -1;
		uint16_t parachuteAnim = 0;
	};

	constexpr uint8_t NoTeam = 255;

	constexpr uint32_t InfoColor = 0xA9C4E4FF; // SA-MP's connection messages

	Client client;
	std::string localName, serverHost, serverPassword, serial, hostname;
	ULONGLONG nextScores;
	uint16_t serverPort;
	ULONGLONG reconnectAt;
	std::array<Remote, MaxPlayers> remotes;
	std::vector<uint16_t> streamed;
	uint16_t localId = 0xFFFF;
	uint32_t onFootRate = 40, inCarRate = 40, weaponRate = 40, syncMultiplier = 5, lagCompensation = 1;
	bool lanMode = false, allowInteriorWeapons = true;
	ULONGLONG nextAimSync = 0, lastAimSentAt = 0;
	AimSync lastAimSync {};
	bool hasLastAimSync = false;
	uint32_t showPlayerMarkers = 1;
	uint16_t localVehicle = 0xFFFF;
	uint8_t localSeat = 0xFF;
	uint16_t pendingEnterVeh = 0xFFFF;
	uint16_t pendingExitVeh = 0xFFFF;
	bool spawned, dead, forceClassSelection, zoneNamesEnabled, usePlayerPedAnims, nativeHudHidden;
	ULONGLONG deadAtMs = 0;
	bool hasSpawnedOnce = false;
	bool waitingForSpawnReply = false;
	ULONGLONG lastSetPosLog = 0;
	bool replayingBullet = false;
	bool controllable = true; // TogglePlayerControllable; an open menu freezes on top of it
	bool controlBlocked = false;
	bool vehicleCollisionsDisabled = false;
	int32_t lastMoney = -1, drunkLevel = 0, lastDrunkLevel = 0, appliedDrunkVisual = 0;
	bool explicitDrunkVisual = false;
	bool localDriveBy = false;
	uint16_t localCustomSkillMask = 0;
	uint8_t localAction = 0;
	uint8_t lastInterior = 0;
	int32_t lastWaypointHandle = -1;
	Vec3 lastWaypointPos{};
	uint8_t localTeam = NoTeam;
	int32_t actionProp = -1;
	ULONGLONG nextStats;
	SpawnInfo spawnInfo;
	uint32_t spawnsAvailable = 1;
	int32_t classIndex;
	bool serverPlaced, serverCamera; // set by the server while previewing the current class
	bool interpPosActive, interpTrackActive;
	ULONGLONG nextSync;
	uint16_t lastSentKeys = 0, latchedKeys = 0;
	KeyReleaseHold keyReleaseHold {};
	uint8_t lastSentAdditionalKey = 0, latchedAdditionalKey = 0;
	int16_t lastSentLeftX = 0, lastSentLeftY = 0;
	enum class SpecType : uint8_t { None, Player, Vehicle };
	bool spectating;
	SpecType specType = SpecType::None;
	uint16_t specId = 0xFFFF;
	uint8_t specMode = 1;
	bool specApplied;
	int32_t specTargetPed = -1, specTargetCar = -1;
	uint16_t cameraObject = 0xFFFF;
	bool attachedCamInit = false, attachedCamWasPresent = false;
	float attachedCamYaw = 0.0f, attachedCamPitch = 0.0f;
	POINT attachedCamLastCursor {};
	struct CameraTargetState
	{
		uint16_t object = 0xFFFF, vehicle = 0xFFFF, player = 0xFFFF, actor = 0xFFFF;
		bool operator==(const CameraTargetState&) const = default;
	};
	bool cameraTargetEnabled;
	ULONGLONG nextCameraTarget;
	CameraTargetState lastCameraTarget;
	struct WeaponSlotCache
	{
		uint8_t weapon = 0;
		uint16_t ammo = 0;
	};
	std::array<WeaponSlotCache, WeaponsUpdate::MaxSlots> lastWeapons {};
	uint16_t lastWeaponTargetPlayer = 0xFFFF, lastWeaponTargetActor = 0xFFFF;
	uint8_t lastActiveWeapon = 0;
	ULONGLONG nextWeaponsUpdate = 0;

	bool isFiniteVec3(const Vec3& v)
	{
		return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
	}

	bool isFiniteQuat(const Quat& q)
	{
		return std::isfinite(q.w) && std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z);
	}

	void giveWeapon(int32_t ped, int32_t weapon, int32_t ammo);

	uint32_t optimumSendRate(uint32_t baseRate)
	{
		if (lanMode)
			return 15;
		return std::max<uint32_t>(15, baseRate + uint32_t(streamed.size()) * syncMultiplier);
	}

	bool foreground()
	{
		DWORD pid = 0;
		GetWindowThreadProcessId(GetForegroundWindow(), &pid);
		return pid == GetCurrentProcessId();
	}

	using game::loadModel;
	using game::localPed;

	// SA-MP positions are the ped's centre; SET_CHAR_COORDINATES takes its feet.
	void placeChar(int32_t ped, const Vec3& pos)
	{
		game::command(0x00A1, { ped, pos.x, pos.y, pos.z - 1.0f });
	}

	void setLocalSkin(int32_t skin)
	{
		if (!game::isValidSkin(skin))
		{
			log("session: invalid local skin %d, falling back to 0", skin);
			skin = 0;
		}
		int32_t prevSkin = -1;
		const int32_t ped = localPed();
		if (ped != -1)
			game::command(0x0665, { ped, &prevSkin }); // GET_CHAR_MODEL
		const bool wasLoaded = game::isModelLoaded(skin);
		if (!wasLoaded)
			loadModel(skin);
		if (skin != 0 && !game::isModelLoaded(skin))
		{
			if (!wasLoaded)
				game::releaseModel(skin);
			log("session: local skin %d failed to load, falling back to 0", skin);
			skin = 0;
			loadModel(0);
		}
		game::command(0x09C7, { 0, skin }); // SET_PLAYER_MODEL
		if (skin != 0 && !wasLoaded)
			game::releaseModel(skin);
		game::applyPedAnimGroup(localPed(), skin, usePlayerPedAnims);
		if (skin != 0)
		{
			if (prevSkin == skin)
				game::applyConfiguredSkinVariation(localPed());
			return;
		}
		// CJ's default outfit, as the intro gives it.
		game::command(0x087B, { 0, "vest", "vest", 0 });                 // GIVE_PLAYER_CLOTHES_OUTSIDE_SHOP: torso
		game::command(0x087B, { 0, "jeansdenim", "jeans", 2 });          // legs
		game::command(0x087B, { 0, "sneakerbincblk", "sneaker", 3 });    // feet
		game::command(0x070D, { 0 });                                     // BUILD_PLAYER_MODEL
	}

	void resetInterpCamera()
	{
		if (interpPosActive || interpTrackActive)
		{
			game::command(0x0925); // CAMERA_RESET_NEW_SCRIPTABLES
			interpPosActive = interpTrackActive = false;
		}
	}

	void requestClass(int32_t index, bool resetServerView = true)
	{
		const int32_t count = int32_t(std::max(spawnsAvailable, 1u));
		classIndex = (index % count + count) % count;
		if (resetServerView)
			serverPlaced = serverCamera = false;
		BitStream bs;
		bs.Write(uint16_t(classIndex));
		client.rpc(Rpc::RequestClass, &bs);
	}

	// Original SA-MP connecting screen camera above Santa Maria Beach looking toward LS.
	constexpr Vec3 ConnectCamPos { 1093.0f, -2036.0f, 90.0f };
	constexpr Vec3 ConnectCamLook { 384.0f, -1557.0f, 20.0f };

	// Shows the class's skin where the gamemode didn't place the player or camera itself.
	void previewClass(const SpawnInfo& info)
	{
		setLocalSkin(int32_t(info.skin));
		const int32_t ped = localPed();
		if (!spectating)
		{
			game::setHiddenPed(-1);
			game::command(0x0337, { ped, 1 }); // SET_CHAR_VISIBLE
			game::command(0x04D7, { ped, 0 }); // FREEZE_CHAR_POSITION
			game::command(0x0619, { ped, 1 }); // SET_CHAR_COLLISION
		}
		if (!serverPlaced)
		{
			game::command(0x03CB, { info.pos.x, info.pos.y, info.pos.z }); // LOAD_SCENE
			placeChar(ped, info.pos);
			game::command(0x0173, { ped, info.rotation });
		}
		if (!serverCamera)
		{
			resetInterpCamera();
			Vec3 pos;
			float heading = 0;
			game::command(0x00A0, { ped, &pos.x, &pos.y, &pos.z });
			game::command(0x0172, { ped, &heading });
			const float fx = -std::sin(heading * DegToRad), fy = std::cos(heading * DegToRad);
			game::command(0x015F, { pos.x + fx * 4, pos.y + fy * 4, pos.z + 0.6f, 0.0f, 0.0f, 0.0f }); // SET_FIXED_CAMERA_POSITION
			game::command(0x0160, { pos.x, pos.y, pos.z + 0.3f, 2 });                               // POINT_CAMERA_AT_POINT, jump cut
		}
	}

	void setZoneNames(bool show)
	{
		game::setZoneNames(show);
		game::command(0x09BA, { int32_t(show) }); // DISPLAY_ZONE_NAMES
	}

	void setPedSpectating(int32_t ped, bool on)
	{
		if (on && game::command(0x00DF, { ped })) // IS_CHAR_IN_ANY_CAR
		{
			Vec3 pos;
			game::command(0x00A0, { ped, &pos.x, &pos.y, &pos.z });
			game::command(0x0362, { ped, pos.x, pos.y, pos.z - 1.0f }); // REMOVE_CHAR_FROM_CAR_MAINTAIN_POSITION
		}
		game::setHiddenPed(on ? ped : -1);
		game::command(0x0337, { ped, int32_t(!on) }); // SET_CHAR_VISIBLE
		game::command(0x04D7, { ped, int32_t(on) });  // FREEZE_CHAR_POSITION
		game::command(0x0619, { ped, int32_t(!on) }); // SET_CHAR_COLLISION
	}

	void clearActionProp(int32_t& prop)
	{
		if (prop != -1)
			game::command(0x0108, { prop }), prop = -1; // DELETE_OBJECT
	}

	void clearActionProp()
	{
		clearActionProp(actionProp);
	}

	void applySpecialActionTo(int32_t ped, uint8_t& curAction, int32_t& prop, uint8_t action)
	{
		clearActionProp(prop);
		if (curAction == 11 && action != 11 && action != 13)
			game::command(0x0729, { ped, 0 }); // TASK_USE_MOBILE_PHONE off
		else if (curAction == 2 && action != 2)
			game::command(0x0792, { ped }); // CLEAR_CHAR_TASKS_IMMEDIATELY drops jetpack
		if (action == 0)
		{
			if (curAction != 0 && curAction != 1 && curAction != 11)
				game::command(0x0792, { ped });
			curAction = 0;
			return;
		}
		if (action == 2)
		{
			if (!game::hasTask(ped, 0x517))
				game::command(0x07A7, { ped }); // TASK_JETPACK
			curAction = 2;
			return;
		}
		if (action >= 5 && action <= 8)
		{
			static constexpr const char* DanceAnims[4] = { "DAN_LOOP_A", "DNCE_M_A", "DNCE_M_B", "DNCE_M_D" };
			game::command(0x04ED, { "DANCING" });
			game::command(0x038B);
			game::command(0x0605, { ped, DanceAnims[action - 5], "DANCING", 4.1f, 1, 0, 0, 0, -1 });
			curAction = action;
			return;
		}
		if (action == 10)
		{
			game::command(0x05C4, { ped, -2 }); // TASK_HANDS_UP
			curAction = 10;
			return;
		}
		if (action == 11 || action == 13)
		{
			game::command(0x0729, { ped, int32_t(action == 11) }); // TASK_USE_MOBILE_PHONE
			curAction = action == 11 ? 11 : 0;
			return;
		}
		if (action >= 20 && action <= 23)
		{
			static constexpr int32_t PropModels[4] = { 1484, 1485, 1486, 1546 }; // beer, cigar, wine, sprunk
			const char* anim = action == 21 ? "SMKCIG_PRTL" : "DRNKBR_PRTL";
			const int32_t propModel = PropModels[action - 20];
			const bool propWasLoaded = game::isModelLoaded(propModel);
			if (!propWasLoaded)
				loadModel(propModel);
			Vec3 pos;
			game::command(0x00A0, { ped, &pos.x, &pos.y, &pos.z });
			game::command(0x0107, { propModel, pos.x, pos.y, pos.z, &prop }); // CREATE_OBJECT
			if (!propWasLoaded)
				game::releaseModel(propModel);
			game::command(0x04ED, { "GANGS" });
			game::command(0x038B);
			game::command(0x070A, { ped, prop, 0.0f, 0.0f, 0.0f, 6, 16, "NULL", "NULL", 1 }); // TASK_PICK_UP_OBJECT
			game::command(0x0605, { ped, anim, "GANGS", 4.1f, 1, 0, 0, 0, -1 });
			curAction = action;
			return;
		}
		if (action == 24)
		{
			game::command(0x04ED, { "PED" });
			game::command(0x038B);
			game::command(0x0605, { ped, "handsup", "PED", 4.1f, 0, 0, 0, 1, -1 });
			game::command(0x01B9, { ped, 0 }); // SET_CURRENT_CHAR_WEAPON: unarmed while cuffed
			curAction = 24;
			return;
		}
		if (action == 25)
		{
			game::command(0x04ED, { "CARRY" });
			game::command(0x038B);
			game::command(0x0605, { ped, "CRRY_PRTIAL", "CARRY", 4.1f, 0, 0, 0, 1, -1 });
			curAction = 25;
			return;
		}
		if (action == 68)
		{
			game::command(0x04ED, { "PAULNMAC" });
			game::command(0x038B);
			game::command(0x0605, { ped, "Piss_loop", "PAULNMAC", 4.1f, 1, 0, 0, 0, -1 });
			curAction = 68;
			return;
		}
		curAction = action;
	}

	void applySpecialAction(uint8_t action)
	{
		applySpecialActionTo(localPed(), localAction, actionProp, action);
	}

	uint8_t currentSpecialAction(int32_t ped, uint16_t keys)
	{
		if (game::hasTask(ped, 0x517))
			return localAction = 2;
		if (localAction == 2)
			localAction = 0;
		if (localAction == 11 && !game::hasTask(ped, 0x640))
			localAction = 0;
		if ((localAction >= 5 && localAction <= 8 || localAction == 68) && (keys & (KeyJump | KeySprint | KeySecondaryAttack)))
			game::command(0x0792, { ped }), localAction = 0;
		if ((localAction == 10 || (localAction >= 20 && localAction <= 23) || localAction == 25) && (keys & KeySecondaryAttack))
			clearActionProp(), game::command(0x0792, { ped }), localAction = 0;
		if (localAction != 0)
			return localAction;
		if (game::hasTask(ped, 0x2BC) || game::hasTask(ped, 0x2BD)) // CTaskComplexEnterCarAsPassenger / Driver
			return 3;
		if (game::hasTask(ped, 0x2C1) || game::hasTask(ped, 0x2CA)) // CTaskComplexLeaveCar / LeaveAnyCar
			return 4;
		if (game::command(0x0597, { ped })) // IS_CHAR_DUCKING
			return 1;
		return 0;
	}

	void applyDefaultPlayerStats()
	{
		// SA-MP 0.3.7 defaults all 11 weapon skills (69..79) to 999 (Hitman) unless overridden by server.
		for (int i = 0; i < 11; ++i)
		{
			if (!(localCustomSkillMask & (1u << i)))
				game::command(0x062A, { 69 + i, 999.0f }); // SET_FLOAT_STAT
		}
		// SA-MP defaults driving/flying/bike/cycling stats to 1000 so players don't fall off bikes easily.
		game::command(0x0629, { 160, 1000 }); // DRIVING_SKILL
		game::command(0x0629, { 223, 1000 }); // FLYING_SKILL
		game::command(0x0629, { 229, 1000 }); // BIKE_SKILL
		game::command(0x0629, { 230, 1000 }); // CYCLING_SKILL
	}

	void applySpawn(const SpawnInfo& info)
	{
		clearActionProp(), localAction = 0;
		setLocalSkin(int32_t(info.skin));
		const int32_t ped = localPed();
		setPedSpectating(ped, false);
		resetInterpCamera();
		cameraObject = 0xFFFF, serverCamera = false;
		game::command(0x03CB, { info.pos.x, info.pos.y, info.pos.z }); // LOAD_SCENE
		placeChar(ped, info.pos);
		game::command(0x0223, { ped, 100 });           // SET_CHAR_HEALTH: a new game's CJ starts above SA-MP's 100
		int32_t curArmour = 0;
		game::command(0x04DD, { ped, &curArmour }); // GET_CHAR_ARMOUR
		if (curArmour != 0)
			game::command(0x035F, { ped, -curArmour }); // ADD_ARMOUR_TO_CHAR: reset armour to 0 on spawn
		game::command(0x048F, { ped });                 // REMOVE_ALL_CHAR_WEAPONS
		for (int i = 0; i < 3; ++i)
		{
			if (info.weapons[i] != 0 && info.weapons[i] <= 46 && info.ammo[i] > 0)
				giveWeapon(ped, int32_t(info.weapons[i]), int32_t(std::min<uint32_t>(info.ammo[i], 0x7FFFFFFFu)));
		}
		applyDefaultPlayerStats();
		localDriveBy = false;
		game::clearLastDamage(ped);
		game::command(0x0173, { ped, info.rotation }); // SET_CHAR_HEADING
		game::command(0x02EB);                         // RESTORE_CAMERA_JUMPCUT
		game::command(0x0373);                         // SET_CAMERA_BEHIND_PLAYER
		controllable = true;
		game::command(0x01B4, { 0, int32_t(!menu::active()) }); // SET_PLAYER_CONTROL
		const bool hideHud = render::hideNativeHud();
		nativeHudHidden = hideHud;
		game::command(0x0826, { int32_t(!hideHud) });           // DISPLAY_HUD
		game::command(0x0581, { int32_t(!hideHud) });           // DISPLAY_RADAR
		setZoneNames(zoneNamesEnabled);
		localTeam = info.team;
		if (localId < MaxPlayers)
			remotes[localId].team = localTeam;
		if (!hasSpawnedOnce)
		{
			lastWeapons = {};
			hasSpawnedOnce = true;
		}
		lastWeaponTargetPlayer = lastWeaponTargetActor = 0xFFFF;
		nextWeaponsUpdate = 0;
		log("spawned with skin %u at %.2f %.2f %.2f", info.skin, info.pos.x, info.pos.y, info.pos.z);
	}

	void finishSpawn()
	{
		if (forceClassSelection)
		{
			forceClassSelection = false;
			setZoneNames(false);
			game::command(0x01B4, { 0, 0 });
			spawnscreen::show(true);
			requestClass(classIndex);
		}
		else
		{
			client.rpc(Rpc::Spawn);
			applySpawn(spawnInfo);
			spawned = true;
		}
	}

	// The local ped for our own id, else the streamed-in remote's (-1 when not streamed).
	int32_t pedOf(uint16_t id)
	{
		return id == localId ? localPed() : id < MaxPlayers ? remotes[id].ped : -1;
	}

	bool sameTeam(uint16_t id)
	{
		return localTeam != NoTeam && id < MaxPlayers && remotes[id].team == localTeam;
	}

	uint8_t teamOfPed(uint8_t* ped)
	{
		if (!ped)
			return NoTeam;
		if (ped == game::pedPtr(localPed()))
			return localTeam;
		for (const uint16_t id : streamed)
			if (remotes[id].ped != -1 && game::pedPtr(remotes[id].ped) == ped)
				return remotes[id].team;
		return NoTeam;
	}

	uint32_t defaultColor(uint16_t id)
	{
		static constexpr uint32_t palette[] = {
			0xFF8C13FF, 0xC715FFFF, 0x20B2AAFF, 0xDC143CFF, 0x6495EDFF, 0xF0E68CFF, 0x778899FF, 0xFF1493FF, 0xF4A460FF, 0xEE82EEFF,
			0xFFD720FF, 0x8B4513FF, 0x4949A0FF, 0x148B8BFF, 0x14FF7FFF, 0x556B2FFF, 0x0FD9FAFF, 0x10DC29FF, 0x534081FF, 0x0495CDFF,
			0xEF6CE8FF, 0xBD34DAFF, 0x247C1BFF, 0x0C8E5DFF, 0x635B03FF, 0xCB7ED3FF, 0x65ADEBFF, 0x5C1ACCFF, 0xF2F853FF, 0x11F891FF,
			0x7B39AAFF, 0x53EB10FF, 0x54137DFF, 0x275222FF, 0xF09F5BFF, 0x3D0A4FFF, 0x22F767FF, 0xD63034FF, 0x9A6980FF, 0xDFB935FF,
			0x3793FAFF, 0x90239DFF, 0xE9AB2FFF, 0xAF2FF3FF, 0x057F94FF, 0xB98519FF, 0x388EEAFF, 0x028151FF, 0xA55043FF, 0x0DE018FF,
			0x93AB1CFF, 0x95BAF0FF, 0x369976FF, 0x18F71FFF, 0x4B8987FF, 0x491B9EFF, 0x829DC7FF, 0xBCE635FF, 0xCEA6DFFF, 0x20D4ADFF,
			0x2D74FDFF, 0x3C1C0DFF, 0x12D6D4FF, 0x48C000FF, 0x2A51E2FF, 0xE3AC12FF, 0xFC42A8FF, 0x2FC827FF, 0x1A30BFFF, 0xB740C2FF,
			0x42ACF5FF, 0x2FD9DEFF, 0xFAFB71FF, 0x05D1CDFF, 0xC471BDFF, 0x94436EFF, 0xC1F7ECFF, 0xCE79EEFF, 0xBD1EF2FF, 0x93B7E4FF,
			0x3214AAFF, 0x184D3BFF, 0xAE4B99FF, 0x7E49D7FF, 0x4C436EFF, 0xFA24CCFF, 0xCE76BEFF, 0xA04E0AFF, 0x9F945CFF, 0xDCDE3DFF,
			0x10C9C5FF, 0x70524DFF, 0x0BE472FF, 0x8A2CD7FF, 0x6152C2FF, 0xCF72A9FF, 0xE59338FF, 0xEEDC2DFF, 0xD8C762FF, 0xD8C762FF,
		};
		return palette[id % std::size(palette)];
	}

	bool playerOf(uint16_t id, std::string_view& name, uint32_t& color)
	{
		if (id == localId)
		{
			name = localName, color = id < MaxPlayers ? remotes[id].color : 0xFFFFFFFF;
			return !name.empty();
		}
		if (id >= MaxPlayers || remotes[id].name.empty())
			return false;
		name = remotes[id].name, color = remotes[id].color;
		return true;
	}

	void giveWeapon(int32_t ped, int32_t weapon, int32_t ammo)
	{
		int32_t model = -1;
		game::command(0x0781, { weapon, &model }); // GET_WEAPONTYPE_MODEL
		const bool wasLoaded = model > 0 && game::isModelLoaded(model);
		if (model > 0 && !wasLoaded)
			loadModel(model);
		game::command(0x01B2, { ped, weapon, ammo }); // GIVE_WEAPON_TO_CHAR
		game::command(0x01B9, { ped, weapon });       // SET_CURRENT_CHAR_WEAPON
		if (model > 0 && !wasLoaded)
			game::releaseModel(model);
	}

	void clearMarkerBlip(Remote& r)
	{
		if (r.markerBlip != -1)
			game::command(0x0164, { r.markerBlip }), r.markerBlip = -1; // REMOVE_BLIP
	}

	void createStreamedBlip(Remote& r)
	{
		if (r.ped == -1 || showPlayerMarkers == 0 || (r.color & 0xFF) == 0)
			return;
		clearMarkerBlip(r);
		game::command(0x0187, { r.ped, &r.markerBlip }); // ADD_BLIP_FOR_CHAR
		if (r.markerBlip != -1)
		{
			game::command(0x0165, { r.markerBlip, int32_t(r.color) }); // CHANGE_BLIP_COLOUR
			game::command(0x018B, { r.markerBlip, 2 });                // CHANGE_BLIP_DISPLAY (BLIP_ONLY)
		}
	}

	void clearParachute(Remote& r)
	{
		if (r.parachuteObj != -1)
		{
			game::command(0x0108, { r.parachuteObj }); // DELETE_OBJECT
			r.parachuteObj = -1;
		}
		r.parachuteAnim = 0;
	}

	void updateRemoteParachute(Remote& r, uint16_t animId)
	{
		const char* canopyAnim = nullptr;
		bool canSpawn = false;
		bool loop = false;
		switch (animId)
		{
		case 971: canopyAnim = "PARA_OPEN_O", canSpawn = true; break;
		case 965: canopyAnim = "PARA_FLOAT_O", canSpawn = true, loop = true; break;
		case 963: canopyAnim = "PARA_DECEL_O", canSpawn = true, loop = true; break;
		case 976: canopyAnim = "PARA_STEERL_O", canSpawn = true, loop = true; break;
		case 978: canopyAnim = "PARA_STEERR_O", canSpawn = true, loop = true; break;
		case 967: canopyAnim = "PARA_LAND_O"; break;
		case 969: canopyAnim = "PARA_LAND_WATER_O"; break;
		default: break;
		}
		if (r.ped == -1 || r.weapon != 46 || r.health == 0 || r.vehicle != 0xFFFF || !canopyAnim)
		{
			clearParachute(r);
			return;
		}
		if (r.parachuteObj == -1)
		{
			if (!canSpawn)
				return;
			const bool wasLoaded = game::isModelLoaded(3131);
			if (!wasLoaded)
				loadModel(3131);
			if (game::isModelLoaded(3131))
			{
				Vec3 p {};
				game::command(0x00A0, { r.ped, &p.x, &p.y, &p.z });
				game::command(0x0107, { 3131, p.x, p.y, p.z, &r.parachuteObj }); // CREATE_OBJECT
				if (r.parachuteObj != -1)
				{
					game::command(0x069B, { r.parachuteObj, r.ped, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f }); // ATTACH_OBJECT_TO_CHAR
					game::command(0x018C, { p.x, p.y, p.z, 1039 }); // ADD_ONE_OFF_SOUND (parachute open)
				}
			}
			if (!wasLoaded)
				game::releaseModel(3131);
		}
		if (r.parachuteObj != -1 && r.parachuteAnim != animId)
		{
			if (!game::command(0x04EE, { "PARACHUTE" }))
			{
				game::command(0x04ED, { "PARACHUTE" }); // REQUEST_ANIMATION (async; no 0x038B stall)
				return;
			}
			game::command(0x075A, { r.parachuteObj, canopyAnim, "PARACHUTE", 4.0f, int32_t(loop), 0 }); // PLAY_OBJECT_ANIM
			r.parachuteAnim = animId;
		}
	}

	void removeRemote(uint16_t id, bool clearAttachments = true)
	{
		Remote& r = remotes[id];
		clearMarkerBlip(r);
		clearActionProp(r.actionProp);
		clearParachute(r);
		r.specialAction = 0;
		r.lastAnimId = r.lastAnimFlags = 0;
		r.lastAnimFailAt = 0;
		r.playedSyncedAnim = false;
		if (r.ped != -1)
		{
			if (const int32_t me = localPed(); me != -1)
			{
				uint8_t lastWep = 0;
				uint8_t* lastKiller = nullptr;
				if (game::lastDamage(me, lastWep, lastKiller) && lastKiller == game::pedPtr(r.ped))
					game::clearLastDamage(me);
			}
			game::clearRemotePedSkills(r.ped);
			game::destroyRemotePlayerPed(r.ped);
		}
		r.ped = -1;
		r.syncAt = 0;
		r.vehSyncAt = 0;
		r.lastSyncAt = 0;
		r.aimAt = 0;
		std::erase(streamed, id);
		labels::setPlayer(id, false);
		if (clearAttachments)
			world::clearPlayer(id);
	}

	void createRemote(uint16_t id, int32_t skin, const Vec3& pos, float rotation, bool clearAttachments = true)
	{
		removeRemote(id, clearAttachments);
		Remote& r = remotes[id];
		r.weapon = 0, r.vehicle = 0xFFFF, r.seat = 0, r.taskUntil = 0, r.vehSyncAt = 0, r.lastSyncAt = GetTickCount64(), r.health = 100,
			r.armour = 0, r.specialAction = 0, r.passengerDriveBy = false;
		float spawnZ = pos.z, gz = 0.0f;
		game::command(0x02CE, { pos.x, pos.y, pos.z + 2.0f, &gz }); // GET_GROUND_Z_FOR_3D_COORD
		if (gz != 0.0f && gz > pos.z - 2.0f)
			spawnZ = std::max(pos.z, gz + 1.0f);
		r.ped = game::createRemotePlayerPed(skin, { pos.x, pos.y, spawnZ }, rotation);
		if (r.ped == -1)
			return log("stream in %u %s failed", id, r.name.c_str()), void();
		game::applyPedAnimGroup(r.ped, skin, usePlayerPedAnims);
		if (r.customSkillMask)
		{
			for (int i = 0; i < 11; ++i)
				if (r.customSkillMask & (1u << i))
					game::setRemotePedSkillLevel(r.ped, i, r.weaponSkills[size_t(i)]);
		}
		createStreamedBlip(r);
		streamed.push_back(id);
		log("stream in %u %s ped %d", id, r.name.c_str(), r.ped);
	}

	// SA-MP rotates by -heading about z (open.mp GTAQuat): w = cos(h/2), z = -sin(h/2).
	Quat quatOf(float heading)
	{
		return { std::cos(heading * DegToRad / 2), 0, 0, -std::sin(heading * DegToRad / 2) };
	}

	float headingOf(const Quat& q)
	{
		return -2 * std::atan2(q.z, q.w) / DegToRad;
	}

	void updateRemotePad(Remote& r, ULONGLONG now)
	{
		uint8_t* p = game::pedPtr(r.ped);
		const bool active = p && r.syncAt && r.vehicle == 0xFFFF && now >= r.taskUntil && r.health > 0 && !game::vehicleOf(p);
		const bool driving = p && r.vehSyncAt && r.vehicle != 0xFFFF && r.seat == 0 && r.health > 0;
		game::RemotePadState pad {};
		pad.hasSync = r.syncAt != 0 || r.vehSyncAt != 0;
		pad.active = active;
		const bool aimFresh = r.aimAt && now - r.aimAt < 2000;
		if (aimFresh)
		{
			pad.aimZ = r.aim.aimZ;
			pad.camMode = r.aim.camMode;
		}
		if (active)
		{
			const OnFootSync& s = r.sync;
			const float steps = std::min(float(now - r.syncAt), 250.0f) / StepMs;
			pad.targetPos = { s.pos.x + s.velocity.x * steps, s.pos.y + s.velocity.y * steps, s.pos.z + s.velocity.z * steps };
			pad.velocity = { s.velocity.x, s.velocity.y, s.velocity.z };
			if (s.surfId != 0)
			{
				uint8_t* surfEnt = nullptr;
				bool surfIsVeh = false;
				if (s.surfId >= 1 && s.surfId < 2000)
				{
					surfEnt = game::vehiclePtr(vehicles::handleOf(s.surfId));
					surfIsVeh = true;
				}
				else if (s.surfId > 2000 && s.surfId <= 3000)
				{
					surfEnt = game::objectPtr(world::objectHandle(uint16_t(s.surfId - 2000)));
				}
				const bool validSurfOffset = std::isfinite(s.surfOffset.x) && std::isfinite(s.surfOffset.y) && std::isfinite(s.surfOffset.z)
					&& std::fabs(s.surfOffset.x) <= 100.0f && std::fabs(s.surfOffset.y) <= 100.0f && std::fabs(s.surfOffset.z) <= 100.0f;
				if (surfEnt && validSurfOffset)
				{
					if (const game::Matrix* tm = game::matrixOf(surfEnt))
					{
						pad.targetPos = {
							tm->pos.x + tm->right.x * s.surfOffset.x + tm->forward.x * s.surfOffset.y + tm->up.x * s.surfOffset.z,
							tm->pos.y + tm->right.y * s.surfOffset.x + tm->forward.y * s.surfOffset.y + tm->up.y * s.surfOffset.z,
							tm->pos.z + tm->right.z * s.surfOffset.x + tm->forward.z * s.surfOffset.y + tm->up.z * s.surfOffset.z,
						};
						if (surfIsVeh)
						{
							if (const game::Vec* vvel = game::moveSpeed(surfEnt))
							{
								pad.velocity.x += vvel->x;
								pad.velocity.y += vvel->y;
								pad.velocity.z += vvel->z;
							}
						}
					}
				}
			}
			pad.lr = std::clamp<int16_t>(int16_t(s.leftRight), -128, 128);
			pad.ud = std::clamp<int16_t>(int16_t(s.upDown), -128, 128);
			pad.keys = s.keys;
			pad.crouch = s.specialAction == 1;
			const float speed = std::hypot(s.velocity.x, s.velocity.y) * (1000.0f / StepMs);
			if (pad.lr == 0 && pad.ud == 0 && speed > 0.4f)
				pad.ud = -128;
			pad.aimHeading = headingOf(s.quat) * DegToRad;
			const Vec3& f = r.aim.camFront;
			const bool aimingMode = aimFresh
				&& (r.aim.camMode == 7 || r.aim.camMode == 8 || r.aim.camMode == 46 || r.aim.camMode == 51 || r.aim.camMode == 53
					|| r.aim.camMode == 55 || r.aim.camMode == 65);
			const bool aiming = ((s.keys & (KeyAim | KeyFire)) != 0) || aimingMode;
			if (aiming && aimFresh)
				if (const float len = std::sqrt(f.x * f.x + f.y * f.y + f.z * f.z); len > 1e-4f)
				{
					pad.aimFront = { f.x / len, f.y / len, f.z / len };
					pad.aimPos = { r.aim.camPos.x, r.aim.camPos.y, r.aim.camPos.z };
					pad.hasAimFront = true;
					pad.aimHeading = std::atan2(-f.x, f.y);
				}
			pad.heading = (speed > 0.5f && !aiming) ? std::atan2(-s.velocity.x, s.velocity.y) : pad.aimHeading;
			// Only a fall through unloaded collision leaves the ped metres below its synced spot; small gaps are jumps/stairs.
			if (game::Matrix* m = game::matrixOf(p); m && pad.targetPos.z - m->pos.z > 3.0f && pad.velocity.z > -0.1f)
			{
				float gz = 0.0f;
				game::command(0x02CE, { pad.targetPos.x, pad.targetPos.y, pad.targetPos.z + 2.0f, &gz }); // GET_GROUND_Z_FOR_3D_COORD
				m->pos = pad.targetPos;
				if (gz != 0.0f && gz > pad.targetPos.z - 2.0f)
					m->pos.z = std::max(m->pos.z, gz + 1.0f);
				*game::moveSpeed(p) = { pad.velocity.x, pad.velocity.y, std::max(0.0f, pad.velocity.z) };
				game::command(0x0792, { r.ped }); // CLEAR_CHAR_TASKS_IMMEDIATELY: recover from unloaded-collision fall
			}
		}
		else if (driving)
		{
			const VehicleSync& s = r.vehSync;
			pad.lr = std::clamp<int16_t>(int16_t(s.leftRight), -128, 128);
			pad.ud = std::clamp<int16_t>(int16_t(s.upDown), -128, 128);
			pad.keys = s.keys;
			if (aimFresh)
			{
				const Vec3& f = r.aim.camFront;
				if (const float len = std::sqrt(f.x * f.x + f.y * f.y + f.z * f.z); len > 1e-4f)
				{
					pad.aimFront = { f.x / len, f.y / len, f.z / len };
					pad.aimPos = { r.aim.camPos.x, r.aim.camPos.y, r.aim.camPos.z };
					pad.hasAimFront = true;
					pad.aimHeading = std::atan2(-f.x, f.y);
				}
			}
		}
		game::setRemotePad(r.ped, pad);
	}

	Quat slerpQuat(const Quat& a, const Quat& b, float t)
	{
		float dot = a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z;
		Quat dst = b;
		if (dot < 0.0f)
			dot = -dot, dst = { -dst.w, -dst.x, -dst.y, -dst.z };
		Quat out;
		if (dot > 0.9995f)
		{
			out = { a.w + (dst.w - a.w) * t, a.x + (dst.x - a.x) * t, a.y + (dst.y - a.y) * t, a.z + (dst.z - a.z) * t };
		}
		else
		{
			const float theta = std::acos(std::clamp(dot, -1.0f, 1.0f));
			const float sinT = std::sin(theta);
			const float w0 = std::sin((1.0f - t) * theta) / sinT;
			const float w1 = std::sin(t * theta) / sinT;
			out = { a.w * w0 + dst.w * w1, a.x * w0 + dst.x * w1, a.y * w0 + dst.y * w1, a.z * w0 + dst.z * w1 };
		}
		const float len = std::sqrt(out.w * out.w + out.x * out.x + out.y * out.y + out.z * out.z);
		return len > 1e-6f ? Quat { out.w / len, out.x / len, out.y / len, out.z / len } : dst;
	}

	void updateRemoteVehicle(Remote& r, ULONGLONG now, float frameDt)
	{
		if (r.vehicle == 0xFFFF || r.seat != 0 || !r.vehSyncAt || r.health == 0 || (r.vehicle == localVehicle && localSeat == 0))
			return;
		uint8_t* v = game::vehiclePtr(vehicles::handleOf(r.vehicle));
		game::Matrix* m = game::matrixOf(v);
		if (!m)
			return;
		if ((v[0x6A] >> 3) == 0)
			v[0x6A] = uint8_t((v[0x6A] & 7) | (3 << 3)); // STATUS_PHYSICS

		const VehicleSync& s = r.vehSync;
		const float steps = std::min(float(now - r.vehSyncAt), 250.0f) / StepMs;
		const float tx = s.pos.x + s.velocity.x * steps;
		const float ty = s.pos.y + s.velocity.y * steps;
		const float tz = s.pos.z + s.velocity.z * steps;
		const float ex = tx - m->pos.x;
		const float ey = ty - m->pos.y;
		const float ez = tz - m->pos.z;
		const float errDist = std::hypot(ex, ey, ez);

		if (errDist > 15.0f)
		{
			vehicles::setRotation(*m, s.quat);
			m->pos = { tx, ty, tz };
			*game::moveSpeed(v) = { s.velocity.x, s.velocity.y, s.velocity.z };
			*game::turnSpeed(v) = { 0.0f, 0.0f, 0.0f };
			return;
		}

		game::Vec* vel = game::moveSpeed(v);
		const float syncSpeed = std::hypot(s.velocity.x, s.velocity.y, s.velocity.z);
		if (syncSpeed < 0.005f && std::hypot(ex, ey) < 0.15f && std::abs(ez) < 0.45f)
		{
			vel->x *= 0.8f;
			vel->y *= 0.8f;
		}
		else
		{
			constexpr float Gain = 0.14f;
			auto clampCorr = [](float d) { return std::clamp(d * Gain, -0.35f, 0.35f); };
			vel->x = s.velocity.x + clampCorr(ex);
			vel->y = s.velocity.y + clampCorr(ey);
			vel->z = s.velocity.z + clampCorr(ez);
		}
		const float rotAlpha = 1.0f - std::exp(-std::clamp(frameDt, 0.004f, 0.05f) * 14.0f);
		vehicles::setRotation(*m, slerpQuat(vehicles::quatOf(*m), s.quat, rotAlpha));
		*game::turnSpeed(v) = { 0.0f, 0.0f, 0.0f };
	}

	struct FrameInput
	{
		bool active = false;
		bool keyStateValid = false;
		bool keyStateAnyDown = false;
		std::array<uint8_t, 256> keyState {};
		VkBitMask edgePressed {};
		VkBitMask heldKeys {};
		InputTransitionFilter transitionFilter {};
	};
	FrameInput frameInput {};

	bool rawKeyDown(int vk)
	{
		if (!frameInput.active)
			return false;
		return resolveRawKeyDown(
			vk,
			frameInput.heldKeys,
			frameInput.keyStateValid,
			frameInput.keyStateAnyDown,
			frameInput.keyState,
			[](int k) { return (GetAsyncKeyState(k) & 0x8000) != 0; });
	}

	void refreshFrameInput()
	{
		const VkBitMask edges = input::drainGameplayKeyDown();
		// Check in-process UI flags first so unfocused / UI-captured frames issue zero Win32 IPC calls.
		frameInput.active = !chat::inputOpen() && !dialog::active() && !chat::paused() && !menu::active() && foreground();
		frameInput.keyStateValid = frameInput.active && GetKeyboardState(frameInput.keyState.data()) != FALSE;
		frameInput.keyStateAnyDown = false;
		if (frameInput.keyStateValid)
		{
			for (const uint8_t b : frameInput.keyState)
			{
				if (b & 0x80)
				{
					frameInput.keyStateAnyDown = true;
					break;
				}
			}
		}
		if (!frameInput.active)
		{
			frameInput.edgePressed = {};
			frameInput.heldKeys = {};
			frameInput.transitionFilter.update(false, frameInput.edgePressed, [](int) { return false; }, false);
			return;
		}
		frameInput.edgePressed = edges;
		frameInput.heldKeys = input::gameplayKeyHeld();
		const bool enterHid = game::hidDown(HidEnterCar) || game::hidPressed(HidEnterCar);
		frameInput.transitionFilter.update(true, frameInput.edgePressed, rawKeyDown, enterHid);
	}

	bool frameKeyDown(int vk)
	{
		if (!frameInput.active || vk < 0 || vk >= 256)
			return false;
		if (vkMaskTest(frameInput.edgePressed, vk))
			return true;
		if (frameInput.transitionFilter.isVkSuppressed(vk))
			return false;
		return rawKeyDown(vk);
	}

	bool hidActive(int action)
	{
		if (action == HidEnterCar && frameInput.transitionFilter.isEnterCarHidSuppressed())
			return false;
		return game::hidDown(action) || game::hidPressed(action);
	}

	bool aimingKeyDown()
	{
		return frameInput.active && hidActive(HidEnterAndExitTargeting);
	}

	uint16_t padKeys(int32_t rightX = 0, int32_t rightY = 0)
	{
		if (!frameInput.active)
			return 0;
		KeyContext ctx {};
		ctx.inVehicle = localVehicle != 0xFFFF;
		ctx.rightX = rightX;
		ctx.rightY = rightY;
		if (!ctx.inVehicle)
		{
			uint8_t weapon = 0;
			uint32_t ammoInClip = 0;
			const bool hasWeapon = game::localActiveWeapon(weapon, ammoInClip);
			ctx.suppressFire = shouldSuppressFire(false, hasWeapon, weapon, ammoInClip);
			ctx.enteringCarAsDriver = game::enterExitVehicleTask(localPed()).kind == game::EnterExitTask::Kind::EnterDriver;
		}
		return mapPadKeys(ctx, hidActive, frameKeyDown);
	}

	// SA-MP 0.3.7 mutually exclusive additional keys (precedence: Y=1, N=2, H=3).
	uint8_t currentAdditionalKey()
	{
		if (!frameInput.active)
			return AdditionalKeyNone;
		return mapAdditionalKey(hidActive, frameKeyDown);
	}

	// Driver or passenger sync; false when the player is not in a server vehicle.
	bool sendVehicleSync(int32_t ped, uint16_t keys, uint8_t additionalKey)
	{
		int32_t car = -1, driver = -1;
		const uint16_t id = game::command(0x00DF, { ped }) ? (game::command(0x03C0, { ped, &car }), vehicles::idOf(car)) : 0xFFFF;
		if (id != localVehicle)
		{
			BitStream bs;
			if (localVehicle != 0xFFFF)
			{
				if (pendingExitVeh != localVehicle)
					bs.Write(localVehicle), client.rpc(Rpc::ExitVehicle, &bs);
				pendingExitVeh = 0xFFFF;
			}
			localVehicle = id;
			localDriveBy = false;
			if (id != 0xFFFF)
			{
				clearActionProp(), localAction = 0;
				if (pendingEnterVeh != id)
				{
					game::command(0x046C, { car, &driver }); // GET_DRIVER_OF_CAR
					BitStream enter;
					enter.Write(id), enter.Write(uint8_t(driver != ped));
					client.rpc(Rpc::EnterVehicle, &enter);
				}
				pendingEnterVeh = 0xFFFF;
			}
		}
		if (id == 0xFFFF)
		{
			localSeat = 0xFF;
			return false;
		}
		int32_t health = 100, armour = 0, leftX = 0, leftY = 0, weapon = 0;
		game::command(0x0226, { ped, &health });
		game::command(0x04DD, { ped, &armour });
		game::command(0x0470, { ped, &weapon });
		if (frameInput.active)
			mapVehicleSteering(game::hidDown, hidActive, leftX, leftY);
		const uint8_t seat = vehicles::seatOf(car, ped);
		localSeat = seat == 0 ? 0 : (seat == 0xFF ? 1 : seat);
		BitStream bs;
		if (seat == 0)
		{
			uint8_t* v = game::vehiclePtr(car);
			const game::Matrix* m = game::matrixOf(v);
			if (!m)
				return true;
			VehicleSync sync;
			sync.vehicleId = id;
			sync.leftRight = uint16_t(leftX), sync.upDown = uint16_t(leftY), sync.keys = keys;
			sync.quat = vehicles::quatOf(*m);
			sync.pos = { m->pos.x, m->pos.y, m->pos.z };
			const game::Vec speed = *game::moveSpeed(v);
			sync.velocity = { speed.x, speed.y, speed.z };
			int32_t carHealth = 1000;
			game::command(0x0227, { car, &carHealth }); // GET_CAR_HEALTH
			sync.health = float(carHealth);
			sync.playerHealth = uint8_t(std::clamp(health, 0, 255)), sync.playerArmour = uint8_t(std::clamp(armour, 0, 255));
			sync.weapon = packWeaponAndKey(uint8_t(weapon), additionalKey);
			sync.siren = vehicles::sirenOn(car);
			uint32_t subType = 0;
			std::memcpy(&subType, v + 0x894, sizeof(subType)); // CVehicle::m_nVehicleSubType (4=Plane, 6=Train)
			if (subType == 4)
			{
				float gear = 0.0f;
				std::memcpy(&gear, v + 0xD54, sizeof(gear)); // CPlane::m_fLandingGearStatus
				sync.landingGear = gear != 0.0f;
			}
			int32_t carModel = 0;
			game::command(0x0441, { car, &carModel }); // GET_CAR_MODEL
			if (carModel == 520 || carModel == 525 || carModel == 443 || carModel == 406 || carModel == 530 || carModel == 486 || carModel == 592)
			{
				uint16_t thrust = 0;
				std::memcpy(&thrust, v + 0xBD4, sizeof(thrust)); // CAutomobile::m_wMiscComponentAngle
				sync.hydraThrust = thrust;
			}
			else if (subType == 6 || carModel == 537 || carModel == 538 || carModel == 449)
			{
				float trainSpd = 0.0f;
				std::memcpy(&trainSpd, v + 0x8AC, sizeof(trainSpd)); // CTrain::m_fTrainSpeed
				sync.hydraThrust = std::bit_cast<uint32_t>(trainSpd);
			}
			sync.trailerId = vehicles::trailerOf(car);
			sync.write(bs);
			client.send(bs);
			vehicles::noteSynced(id);
			if (sync.trailerId)
				vehicles::sendTrailerSync(sync.trailerId);
			return true;
		}
		PassengerSync sync;
		sync.vehicleId = id;
		sync.seat = localSeat;
		sync.driveBy = localDriveBy || game::hasTask(ped, 0x3FD) || ((keys & 0x04) != 0 && weapon >= 22 && weapon <= 33);
		sync.cuffed = localAction == 24;
		sync.weapon = packWeaponAndKey(uint8_t(weapon), additionalKey);
		sync.health = uint8_t(std::clamp(health, 0, 255)), sync.armour = uint8_t(std::clamp(armour, 0, 255));
		sync.leftRight = uint16_t(leftX), sync.upDown = uint16_t(leftY), sync.keys = keys;
		game::command(0x00A0, { ped, &sync.pos.x, &sync.pos.y, &sync.pos.z });
		sync.write(bs);
		client.send(bs);
		return true;
	}

	void sendSync(uint16_t keys, uint8_t additionalKey, int32_t leftX, int32_t leftY)
	{
		if (!spawned || spectating)
			return;
		int32_t ped = -1, health = 100, armour = 0;
		float heading = 0;
		OnFootSync sync;
		game::command(0x01F5, { 0, &ped });
		if (sendVehicleSync(ped, keys, additionalKey))
			return;
		game::command(0x00A0, { ped, &sync.pos.x, &sync.pos.y, &sync.pos.z });
		game::command(0x0172, { ped, &heading }); // GET_CHAR_HEADING
		game::command(0x0226, { ped, &health });  // GET_CHAR_HEALTH
		game::command(0x04DD, { ped, &armour });  // GET_CHAR_ARMOUR
		sync.quat = quatOf(heading);
		sync.health = uint8_t(std::clamp(health, 0, 255));
		sync.armour = uint8_t(std::clamp(armour, 0, 255));
		int32_t weapon = 0;
		game::command(0x0470, { ped, &weapon }); // GET_CURRENT_CHAR_WEAPON
		sync.weapon = packWeaponAndKey(uint8_t(weapon), additionalKey);

		sync.leftRight = uint16_t(leftX);
		sync.upDown = uint16_t(leftY);
		sync.keys = keys;
		sync.specialAction = currentSpecialAction(ped, sync.keys);

		if (uint8_t* p = game::pedPtr(ped))
		{
			if (const game::Matrix* pm = game::matrixOf(p))
				sync.quat = vehicles::quatOf(*pm);
			const game::Vec v = *game::moveSpeed(p);
			sync.velocity = { v.x, v.y, v.z };
			uint8_t* contact = nullptr;
			std::memcpy(&contact, p + 0xA30, sizeof(contact)); // CPed::m_pContactEntity
			if (contact)
			{
				uint16_t surfId = vehicles::idOfPtr(contact);
				if (surfId == 0xFFFF)
				{
					if (const uint16_t objId = world::objectIdOf(contact); objId != 0xFFFF)
						surfId = uint16_t(2000 + objId);
				}
				if (surfId != 0xFFFF)
				{
					if (const game::Matrix* cm = game::matrixOf(contact))
					{
						const float dx = sync.pos.x - cm->pos.x;
						const float dy = sync.pos.y - cm->pos.y;
						const float dz = sync.pos.z - cm->pos.z;
						sync.surfId = surfId;
						sync.surfOffset = {
							dx * cm->right.x + dy * cm->right.y + dz * cm->right.z,
							dx * cm->forward.x + dy * cm->forward.y + dz * cm->forward.z,
							dx * cm->up.x + dy * cm->up.y + dz * cm->up.z,
						};
					}
				}
			}
		}
		game::pedAnimation(ped, sync.animId, sync.animFlags);
		BitStream bs;
		sync.write(bs);
		client.send(bs);
	}

	void sendSpectatorSync(uint16_t keys, int32_t leftX, int32_t leftY)
	{
		if (specType != SpecType::None && !specApplied)
			return;
		SpectatorSync sync;
		sync.leftRight = uint16_t(leftX);
		sync.upDown = uint16_t(leftY);
		sync.keys = keys;
		if (uint8_t* cam = game::activeCam())
		{
			const auto* src = reinterpret_cast<const float*>(cam + 0x11C);
			sync.pos = { src[0], src[1], src[2] };
		}
		else
		{
			game::command(0x00A0, { localPed(), &sync.pos.x, &sync.pos.y, &sync.pos.z });
		}
		// Avoid sending a pre-jump camera pos before CCamera::Process moves to the spectated target (would stream it out).
		if (specMode != 2 && (specTargetCar != -1 || specTargetPed != -1))
		{
			Vec3 targetPos {};
			if (specTargetCar != -1)
				game::command(0x00AA, { specTargetCar, &targetPos.x, &targetPos.y, &targetPos.z });
			else
				game::command(0x00A0, { specTargetPed, &targetPos.x, &targetPos.y, &targetPos.z });
			const float dx = targetPos.x - sync.pos.x, dy = targetPos.y - sync.pos.y, dz = targetPos.z - sync.pos.z;
			if (dx * dx + dy * dy + dz * dz > 80.0f * 80.0f)
				sync.pos = targetPos;
		}
		BitStream bs;
		sync.write(bs);
		client.send(bs);
	}

	void applySpectateCar(int32_t car, uint8_t mode)
	{
		if (mode == 3)
		{
			game::command(0x0679, { car, -4.5f, 0.0f, 1.0f, 0.0f, 0.0f, 0.2f, 0.0f, 2 }); // ATTACH_CAMERA_TO_VEHICLE
			return;
		}
		game::command(0x0158, { car, mode == 2 ? 15 : 18, 2 }); // POINT_CAMERA_AT_CAR: MODE_FIXED / MODE_BEHINDCAR
	}

	void applySpectatePed(int32_t ped, uint8_t mode)
	{
		if (mode == 3)
		{
			game::command(0x067C, { ped, -3.0f, 0.0f, 0.8f, 0.0f, 0.0f, 0.3f, 0.0f, 2 }); // ATTACH_CAMERA_TO_CHAR
			return;
		}
		game::command(0x0159, { ped, mode == 2 ? 15 : 4, 2 }); // POINT_CAMERA_AT_CHAR: MODE_FIXED / MODE_FOLLOWPED
	}

	void loadSceneIfFar(const Vec3& target)
	{
		Vec3 cam {};
		if (uint8_t* c = game::activeCam())
		{
			const auto* src = reinterpret_cast<const float*>(c + 0x11C);
			cam = { src[0], src[1], src[2] };
		}
		const float dx = target.x - cam.x, dy = target.y - cam.y;
		if (dx * dx + dy * dy > 100.0f * 100.0f)
		{
			game::command(0x04E4, { target.x, target.y });           // REQUEST_COLLISION
			game::command(0x03CB, { target.x, target.y, target.z }); // LOAD_SCENE
			game::command(0x038B);                                   // LOAD_ALL_MODELS_NOW
		}
	}

	void updateSpectate()
	{
		if (!spectating || cameraObject != 0xFFFF)
			return;
		if (specType == SpecType::Vehicle)
		{
			const int32_t car = vehicles::handleOf(specId);
			if (car == -1)
			{
				specApplied = false, specTargetCar = -1;
				return;
			}
			if (!specApplied || specTargetCar != car)
			{
				Vec3 pos {};
				game::command(0x00AA, { car, &pos.x, &pos.y, &pos.z }); // GET_CAR_COORDINATES
				loadSceneIfFar(pos);
				applySpectateCar(car, specMode);
				specApplied = true, specTargetPed = -1, specTargetCar = car;
				log("spectate car %u handle %d mode %u", specId, car, specMode);
			}
			return;
		}
		if (specType == SpecType::Player)
		{
			if (specId == localId || specId >= MaxPlayers || remotes[specId].ped == -1)
			{
				specApplied = false, specTargetPed = -1, specTargetCar = -1;
				return;
			}
			const Remote& r = remotes[specId];
			const int32_t ped = r.ped;
			const int32_t car = r.vehicle != 0xFFFF ? vehicles::handleOf(r.vehicle) : -1;
			const int32_t activeCar = (car != -1 && game::command(0x00DB, { ped, car })) ? car : -1;
			if (!specApplied || specTargetPed != ped || specTargetCar != activeCar)
			{
				Vec3 pos {};
				if (activeCar != -1)
					game::command(0x00AA, { activeCar, &pos.x, &pos.y, &pos.z });
				else
					game::command(0x00A0, { ped, &pos.x, &pos.y, &pos.z });
				loadSceneIfFar(pos);
				if (activeCar != -1)
					applySpectateCar(activeCar, specMode);
				else
					applySpectatePed(ped, specMode);
				specApplied = true, specTargetPed = ped, specTargetCar = activeCar;
				log("spectate player %u ped %d car %d mode %u", specId, ped, activeCar, specMode);
			}
		}
	}

	void updateAttachedCamera()
	{
		if (cameraObject == 0xFFFF)
			return;
		const int32_t handle = world::objectHandle(cameraObject);
		const game::Matrix* m = game::matrixOf(game::objectPtr(handle));
		if (!m)
		{
			if (attachedCamWasPresent)
			{
				cameraObject = 0xFFFF;
				attachedCamInit = attachedCamWasPresent = false;
			}
			return;
		}
		attachedCamWasPresent = true;
		if (!attachedCamInit)
		{
			attachedCamYaw = std::atan2(-m->forward.x, m->forward.y);
			attachedCamPitch = std::asin(std::clamp(m->forward.z, -0.99f, 0.99f));
			GetCursorPos(&attachedCamLastCursor);
			attachedCamInit = true;
		}
		else if (foreground() && !chat::inputOpen() && !dialog::active() && !objectselect::active() && !menu::active()
			&& !scoreboard::active())
		{
			POINT pt {};
			if (GetCursorPos(&pt))
			{
				const long dx = pt.x - attachedCamLastCursor.x;
				const long dy = pt.y - attachedCamLastCursor.y;
				if ((dx != 0 || dy != 0) && std::abs(dx) < 500 && std::abs(dy) < 500)
				{
					constexpr float Sens = 0.0025f;
					attachedCamYaw -= float(dx) * Sens;
					attachedCamPitch = std::clamp(attachedCamPitch - float(dy) * Sens, -1.48f, 1.48f);
				}
				attachedCamLastCursor = pt;
			}
		}
		else
		{
			GetCursorPos(&attachedCamLastCursor);
		}
		const float cosP = std::cos(attachedCamPitch);
		const Vec3 front { -std::sin(attachedCamYaw) * cosP, std::cos(attachedCamYaw) * cosP, std::sin(attachedCamPitch) };
		game::command(0x015F, { m->pos.x, m->pos.y, m->pos.z, 0.0f, 0.0f, 0.0f });
		game::command(0x0160, { m->pos.x + front.x, m->pos.y + front.y, m->pos.z + front.z, 2 });
	}

	CameraTargetState scanCameraTarget(bool includeWorld)
	{
		CameraTargetState hit;
		Vec3 from, look;
		game::command(0x068D, { &from.x, &from.y, &from.z });    // GET_ACTIVE_CAMERA_COORDINATES
		game::command(0x068E, { &look.x, &look.y, &look.z }); // GET_ACTIVE_CAMERA_POINT_AT
		const float dx = look.x - from.x, dy = look.y - from.y, dz = look.z - from.z;
		const float len = std::hypot(dx, dy, dz);
		if (len < 1e-4f)
			return hit;
		constexpr float Range = 100.0f;
		const Vec3 to { from.x + dx / len * Range, from.y + dy / len * Range, from.z + dz / len * Range };
		float nearest = Range;
		if (includeWorld)
		{
			if (const world::ObjectHit obj = world::pickObject(from, to, nearest); obj.id != 0xFFFF)
			{
				const auto& p = obj.matrix.pos;
				nearest = std::hypot(p.x - from.x, p.y - from.y, p.z - from.z);
				hit.object = obj.id;
			}
			if (const uint16_t veh = vehicles::rayHit(from, to, localVehicle, nearest); veh != 0xFFFF)
				hit = { 0xFFFF, veh, 0xFFFF, 0xFFFF };
		}
		if (const uint16_t actor = world::actorHit(from, to, nearest); actor != 0xFFFF)
			hit = { 0xFFFF, 0xFFFF, 0xFFFF, actor };
		for (const uint16_t id : streamed)
		{
			if (id == localId || remotes[id].ped == -1)
				continue;
			Vec3 p;
			game::command(0x00A0, { remotes[id].ped, &p.x, &p.y, &p.z });
			const float t = world::segmentHit(from, to, p, 0.6f);
			if (t >= 0.0f && t < nearest)
				nearest = t, hit = { 0xFFFF, 0xFFFF, id, 0xFFFF };
		}
		return hit;
	}

	void updateCameraTarget(ULONGLONG now)
	{
		if (!cameraTargetEnabled || !spawned || now < nextCameraTarget)
			return;
		nextCameraTarget = now + 100;
		const CameraTargetState hit = scanCameraTarget(true);
		if (hit == lastCameraTarget)
			return;
		lastCameraTarget = hit;
		log("camtarget %u %u %u %u", hit.object, hit.vehicle, hit.player, hit.actor);
		BitStream bs;
		bs.Write(hit.object);
		bs.Write(hit.vehicle);
		bs.Write(hit.player);
		bs.Write(hit.actor);
		client.rpc(Rpc::CameraTarget, &bs);
	}

	void updateWeapons(ULONGLONG now)
	{
		if (!spawned || dead)
			return;
		const int32_t ped = localPed();
		int32_t activeWep = 0;
		game::command(0x0470, { ped, &activeWep }); // GET_CURRENT_CHAR_WEAPON
		const bool weaponChanged = uint8_t(activeWep) != lastActiveWeapon;
		if (!weaponChanged && now < nextWeaponsUpdate)
			return;
		lastActiveWeapon = uint8_t(activeWep);
		nextWeaponsUpdate = now + 100;
		WeaponsUpdate pkt;
		if (localVehicle == 0xFFFF && aimingKeyDown())
		{
			const CameraTargetState hit = scanCameraTarget(false);
			pkt.targetPlayer = hit.player;
			pkt.targetActor = hit.actor;
		}
		for (uint8_t s = 0; s < WeaponsUpdate::MaxSlots; ++s)
		{
			uint8_t w = 0;
			uint16_t a = 0;
			if (!game::weaponSlot(ped, s, w, a))
				continue;
			if (w != lastWeapons[s].weapon || a != lastWeapons[s].ammo)
			{
				lastWeapons[s] = { w, a };
				pkt.slots[pkt.count++] = { s, w, a };
			}
		}
		if (pkt.count == 0 && pkt.targetPlayer == lastWeaponTargetPlayer && pkt.targetActor == lastWeaponTargetActor)
			return;
		lastWeaponTargetPlayer = pkt.targetPlayer;
		lastWeaponTargetActor = pkt.targetActor;
		BitStream bs;
		pkt.write(bs);
		client.send(bs);
	}

	void resetWorld()
	{
		for (const uint16_t id : std::vector(streamed))
			removeRemote(id);
		world::reset();
		far_objects::reset();
		map_cache::shutdownServer();
		labels::reset();
		gametext::reset();
		textdraw::reset();
		objectselect::reset();
		menu::reset();
		dialog::show(-1, 0, {}, {}, {}, {});
		deathwindow::reset();
		scoreboard::reset();
		netstats::reset();
		vehicles::reset();
		audiostream::stop();
		if (spectating)
			setPedSpectating(localPed(), false);
		localId = 0xFFFF;
		localVehicle = 0xFFFF, localSeat = 0xFF;
		pendingEnterVeh = 0xFFFF, pendingExitVeh = 0xFFFF;
		localTeam = NoTeam;
		showPlayerMarkers = 1;
		for (Remote& r : remotes)
		{
			r.name.clear();
			r.color = 0xFFFFFFFF;
			r.team = NoTeam, r.customSkillMask = 0, r.weaponSkills.fill(0), clearMarkerBlip(r), clearParachute(r);
			r.weapon = 0, r.vehicle = 0xFFFF, r.seat = 0, r.health = 100, r.armour = 0, r.taskUntil = 0, r.passengerDriveBy = false;
			r.lastAnimId = r.lastAnimFlags = 0, r.lastAnimFailAt = 0, r.playedSyncedAnim = false;
		}
		spawned = dead = forceClassSelection = zoneNamesEnabled = usePlayerPedAnims = serverPlaced = serverCamera = nativeHudHidden = false;
		deadAtMs = 0, hasSpawnedOnce = false;
		waitingForSpawnReply = false;
		controllable = true, controlBlocked = false;
		lastMoney = -1, classIndex = 0, spawnInfo = {};
		lastSetPosLog = 0;
		spectating = false, specType = SpecType::None, specId = 0xFFFF, specMode = 1, specApplied = false;
		specTargetPed = specTargetCar = -1, cameraObject = 0xFFFF;
		attachedCamInit = attachedCamWasPresent = false, attachedCamYaw = attachedCamPitch = 0.0f;
		cameraTargetEnabled = false, nextCameraTarget = 0, lastCameraTarget = {};
		lastWeapons = {};
		lastWeaponTargetPlayer = lastWeaponTargetActor = 0xFFFF;
		lastActiveWeapon = 0;
		nextWeaponsUpdate = 0;
		onFootRate = 40, inCarRate = 40, weaponRate = 40, syncMultiplier = 5, lagCompensation = 1;
		lanMode = false, allowInteriorWeapons = true;
		nextAimSync = lastAimSentAt = 0;
		hasLastAimSync = false;
		commands::clearServerNetStats();
		lastSentKeys = latchedKeys = 0;
		keyReleaseHold.reset();
		lastSentAdditionalKey = latchedAdditionalKey = 0;
		lastSentLeftX = lastSentLeftY = 0;
		drunkLevel = lastDrunkLevel = 0;
		explicitDrunkVisual = false;
		localDriveBy = false;
		localCustomSkillMask = 0;
		lastInterior = 0, lastWaypointHandle = -1, lastWaypointPos = {};
		if (appliedDrunkVisual)
			appliedDrunkVisual = 0, game::command(0x052C, { 0, 0 });
		if (localPed() != -1)
		{
			game::command(0x03FD, { 0, 0 }); // SET_PLAYER_DRUNK_HANDLING
			applyDefaultPlayerStats();
		}
		clearActionProp(), localAction = 0;
		game::setWantedLevel(0);
		setZoneNames(false);
		game::setStuntBonus(false);
		game::setVehicleFriendlyFire(false);
		vehicleCollisionsDisabled = false;
		game::setVehicleCollisionsDisabled(false, nullptr, nullptr);
		spawnscreen::show(false);
		enterConnecting();
	}

	void connect()
	{
		setZoneNames(false);
		chat::add("Connecting to " + serverHost + ":" + std::to_string(serverPort) + "...", InfoColor);
		log("connecting to %s:%u as %s", serverHost.c_str(), serverPort, localName.c_str());
		client.connect(serverHost, serverPort, localName, serial, serverPassword);
	}

	void registerHandlers()
	{
		world::registerHandlers(client, pedOf);
		labels::registerHandlers(client, pedOf);
		objectselect::registerHandlers(client);
		gametext::registerHandlers(client);
		textdraw::registerHandlers(client);
		menu::registerHandlers(client);
		deathwindow::registerHandlers(client, playerOf);
		vehicles::registerHandlers(client);
		audiostream::registerHandlers(client);
		game::isSameTeam = [](uint8_t* pedA, uint8_t* pedB) -> bool {
			const uint8_t a = teamOfPed(pedA);
			return a != NoTeam && a == teamOfPed(pedB);
		};
		game::onPedDamagePre = [](uint8_t* victim, uint8_t* attacker, float rawDamage, uint32_t weapon, uint32_t bodypart) -> bool {
			for (const uint16_t id : streamed)
			{
				const Remote& r = remotes[id];
				if (r.ped == -1 || game::pedPtr(r.ped) != victim)
					continue;
				if (replayingBullet)
					return false;
				const bool validWeapon = weapon <= 18 || (weapon >= 22 && weapon <= 46) || (weapon >= 49 && weapon <= 51);
				if (spawned && attacker && attacker == game::pedPtr(localPed()) && rawDamage > 0.0f && validWeapon
					&& !sameTeam(id) && (!r.syncAt || r.health > 0 || r.armour > 0))
				{
					BitStream bs;
					bs.Write(false);
					bs.Write(id);
					bs.Write(rawDamage);
					bs.Write(weapon);
					bs.Write(bodypart);
					client.rpc(Rpc::GiveTakeDamage, &bs);
				}
				return false; // remote peds only change health via sync
			}
			if (attacker && victim == game::pedPtr(localPed()))
			{
				const bool isBulletWeapon = (weapon >= 22 && weapon <= 34) || weapon == 38;
				for (const uint16_t id : streamed)
				{
					if (remotes[id].ped == -1 || game::pedPtr(remotes[id].ped) != attacker)
						continue;
					if (sameTeam(id))
						return false;
					if (lagCompensation == 1 && !replayingBullet && isBulletWeapon)
						return false; // under lagcomp=1, remote bullet damage arrives authoritatively via BulletSync
					break;
				}
			}
			uint16_t actorId = 0xFFFF;
			bool invuln = true;
			if (world::actorOfPed(victim, actorId, invuln))
				return !invuln;
			return true;
		};
		game::onPedDamagePost = [](uint8_t* victim, uint8_t* attacker, float damage, uint32_t weapon, uint32_t bodypart) {
			if (!spawned || damage <= 0.0f)
				return;
			const uint8_t* me = game::pedPtr(localPed());
			const bool validTakeWeapon = weapon <= 18 || (weapon >= 22 && weapon <= 46) || (weapon >= 49 && weapon <= 54);
			if (me && victim == me)
			{
				uint16_t attackerId = 0xFFFF;
				if (attacker && validTakeWeapon)
				{
					for (const uint16_t id : streamed)
					{
						if (remotes[id].ped != -1 && game::pedPtr(remotes[id].ped) == attacker)
						{
							attackerId = id;
							break;
						}
					}
				}
				BitStream bs;
				bs.Write(true);
				bs.Write(attackerId);
				bs.Write(damage);
				bs.Write(weapon);
				bs.Write(bodypart);
				client.rpc(Rpc::GiveTakeDamage, &bs);
				return;
			}
			uint16_t actorId = 0xFFFF;
			bool invuln = true;
			if (world::actorOfPed(victim, actorId, invuln) && !invuln && attacker == me && validTakeWeapon)
			{
				BitStream bs;
				bs.Write(false);
				bs.Write(actorId);
				bs.Write(damage);
				bs.Write(weapon);
				bs.Write(bodypart);
				client.rpc(Rpc::GiveActorDamage, &bs);
			}
		};
		game::onBulletImpact = [](uint8_t* owner, uint32_t weapon, uint8_t* hitEntity, const game::Vec& origin, const game::Vec& end,
								   const game::Vec* hitPos, int32_t incrementalDamage) {
			if (!spawned || replayingBullet || incrementalDamage > 0 || lagCompensation == 0)
				return;
			if ((weapon < 22 || weapon > 34) && weapon != 38)
				return;
			const int32_t me = localPed();
			const uint8_t* myPed = game::pedPtr(me);
			if (!myPed)
				return;
			bool isLocal = owner == myPed;
			if (!isLocal && localVehicle != 0xFFFF && owner == game::vehiclePtr(vehicles::handleOf(localVehicle)))
			{
				int32_t curWeapon = 0;
				game::command(0x0470, { me, &curWeapon }); // GET_CURRENT_CHAR_WEAPON
				isLocal = uint32_t(curWeapon) == weapon;
			}
			if (!isLocal)
				return;
			if (!hitEntity && weapon == 34)
				return; // SA-MP skips BULLET_HIT_TYPE_NONE on Sniper Rifle misses
			BulletSync pkt;
			pkt.origin = { origin.x, origin.y, origin.z };
			pkt.weapon = uint8_t(weapon);
			if (!hitEntity)
			{
				pkt.hitPos = { 0.0f, 0.0f, 0.0f };
				pkt.offset = { 0.0f, 0.0f, 0.0f };
			}
			else
			{
				const Vec3 hp = hitPos ? Vec3 { hitPos->x, hitPos->y, hitPos->z } : Vec3 { end.x, end.y, end.z };
				pkt.hitPos = hp;
				pkt.offset = hp;
				const uint8_t type = hitEntity[0x6A] & 7;
				if (type == 3)
				{
					for (const uint16_t id : streamed)
					{
						if (remotes[id].ped != -1 && game::pedPtr(remotes[id].ped) == hitEntity)
						{
							if (!sameTeam(id))
							{
								pkt.hitType = 1, pkt.hitId = id;
								if (const game::Matrix* m = game::matrixOf(hitEntity))
									pkt.offset = { hp.x - m->pos.x, hp.y - m->pos.y, hp.z - m->pos.z };
							}
							break;
						}
					}
				}
				else if (type == 2)
				{
					if (const uint16_t id = vehicles::idOfPtr(hitEntity); id != 0xFFFF)
					{
						pkt.hitType = 2, pkt.hitId = id;
						if (const game::Matrix* m = game::matrixOf(hitEntity))
							pkt.offset = bulletOffsetToLocal(hp, { m->pos.x, m->pos.y, m->pos.z },
								{ m->right.x, m->right.y, m->right.z }, { m->forward.x, m->forward.y, m->forward.z },
								{ m->up.x, m->up.y, m->up.z });
					}
				}
				else if (type == 4)
				{
					if (const uint16_t id = world::objectIdOf(hitEntity); id != 0xFFFF)
					{
						pkt.hitType = 3, pkt.hitId = id;
						if (const game::Matrix* m = game::matrixOf(hitEntity))
							pkt.offset = bulletOffsetToLocal(hp, { m->pos.x, m->pos.y, m->pos.z },
								{ m->right.x, m->right.y, m->right.z }, { m->forward.x, m->forward.y, m->forward.z },
								{ m->up.x, m->up.y, m->up.z });
					}
				}
			}
			BitStream bs;
			pkt.write(bs);
			client.send(bs);
		};
		client.onEvent = [](Event e) {
			static constexpr const char* names[] = { "joined", "failed", "full", "banned", "bad password", "kicked", "lost", "encryption failed" };
			log("net: %s", names[int(e)]);
			const ULONGLONG retry = GetTickCount64() + 3000;
			switch (e)
			{
			case Event::Joined: chat::add("Connected. Joining the game...", InfoColor), map_cache::initForServer(serverHost, serverPort); break;
			case Event::Failed: chat::add("The server didn't respond. Retrying..", InfoColor), reconnectAt = retry; break;
			case Event::Full: chat::add("The server is full. Retrying...", InfoColor), reconnectAt = retry; break;
			case Event::Banned: chat::add("You are banned from this server.", InfoColor), render::setConnecting(false); break;
			case Event::BadPassword: chat::add("Wrong server password.", InfoColor), render::setConnecting(false); break;
			case Event::Kicked: chat::add("Server closed the connection.", InfoColor), render::setConnecting(false), resetWorld(); break;
			case Event::Lost: chat::add("Lost connection to the server. Reconnecting..", InfoColor), render::setConnecting(true), resetWorld(), reconnectAt = retry; break;
			case Event::EncryptionFailed: chat::add("Failed to initialize encryption.", InfoColor), render::setConnecting(false); break;
			}
		};
		client.on(Rpc::ConnectionRejected, [](BitStream& bs) {
			uint8_t reason = 0;
			if (!bs.Read(reason))
				return;
			log("net: connection rejected (reason=%u)", reason);
			switch (reason)
			{
			case 1: chat::add("CONNECTION REJECTED: Incorrect Version.", InfoColor); break;
			case 2:
				chat::add("CONNECTION REJECTED: Unacceptable NickName", InfoColor);
				chat::add("Please choose another nick between and 3-20 characters", InfoColor);
				chat::add("Please use only a-z, A-Z, 0-9", InfoColor);
				chat::add("Use /quit to exit or press ESC and select Quit Game", InfoColor);
				break;
			case 3: chat::add("CONNECTION REJECTED: Bad mod version.", InfoColor); break;
			case 4: chat::add("CONNECTION REJECTED: Unable to allocate a player slot.", InfoColor); break;
			default: chat::add("CONNECTION REJECTED.", InfoColor); break;
			}
			render::setConnecting(false);
			reconnectAt = 0;
			client.disconnect();
		});
		client.on(Rpc::InitGame, [](BitStream& bs) {
			InitGame init;
			if (!init.read(bs))
				return log("net: bad InitGame");
			localId = init.playerId;
			onFootRate = init.onFootRate;
			inCarRate = init.inCarRate;
			weaponRate = init.weaponRate ? init.weaponRate : 40;
			syncMultiplier = init.multiplier;
			lanMode = init.lanMode;
			allowInteriorWeapons = init.allowInteriorWeapons;
			lagCompensation = init.lagCompensation;
			showPlayerMarkers = init.showPlayerMarkers;
			if (localId < MaxPlayers)
				remotes[localId].name = localName, remotes[localId].color = defaultColor(localId);
			usePlayerPedAnims = init.usePlayerPedAnims;
			log("connected to '%s' as id %u (usePlayerPedAnims=%d onFootRate=%u lan=%d mult=%u lagcomp=%u intWep=%d)",
				init.hostname.c_str(), localId, int(usePlayerPedAnims), onFootRate, int(lanMode), syncMultiplier,
				lagCompensation, int(allowInteriorWeapons));
			chat::add("Connected to {B9C9BF}" + init.hostname, InfoColor);
			hostname = init.hostname;
			spawnsAvailable = init.spawnsAvailable;
			world::init(init);
			labels::init(init);
			vehicles::init(init);
			zoneNamesEnabled = init.zoneNames;
			setZoneNames(false);
			game::setStuntBonus(init.stuntBonus);
			game::setVehicleFriendlyFire(init.vehicleFriendlyFire != 0);
			game::command(0x01B4, { 0, 0 }); // SET_PLAYER_CONTROL
			if (!spectating)
			{
				spawnscreen::show(true);
				requestClass(0, false); // keep pre-spawn camera/pos set during OnPlayerConnect before InitGame
			}
			render::setConnecting(false);
		});
		client.on(Rpc::RequestClass, [](BitStream& bs) {
			RequestClassResponse res;
			if (!res.read(bs) || !res.allowed)
				return;
			spawnInfo = res.info;
			if (!spectating)
				previewClass(spawnInfo);
		});
		client.on(Rpc::RequestSpawn, [](BitStream& bs) {
			uint8_t allow = 0;
			if (!bs.Read(allow))
				return;
			const bool requested = waitingForSpawnReply;
			waitingForSpawnReply = false;
			if (allow != 2 && !(allow != 0 && requested))
				return;
			if (spectating)
			{
				setPedSpectating(localPed(), false);
				spectating = false, specType = SpecType::None, specId = 0xFFFF, specApplied = false;
				specTargetPed = specTargetCar = -1;
			}
			dead = false;
			spawnscreen::show(false);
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
				remotes[j.playerId].name = j.name, remotes[j.playerId].color = j.color ? j.color : defaultColor(j.playerId);
		});
		client.on(Rpc::ServerQuit, [](BitStream& bs) {
			ServerQuit q;
			if (q.read(bs) && q.playerId < MaxPlayers)
			{
				removeRemote(q.playerId);
				remotes[q.playerId].name.clear();
				remotes[q.playerId].team = NoTeam;
				remotes[q.playerId].customSkillMask = 0;
				remotes[q.playerId].weaponSkills.fill(0);
			}
		});
		client.on(Rpc::WorldPlayerAdd, [](BitStream& bs) {
			WorldPlayerAdd a;
			if (!a.read(bs) || a.playerId >= MaxPlayers)
				return;
			Remote& r = remotes[a.playerId];
			r.team = a.team;
			r.color = a.color;
			for (int i = 0; i < 11; ++i)
				r.weaponSkills[size_t(i)] = std::min<uint16_t>(a.skills[size_t(i)], 999);
			r.customSkillMask = 0x7FFu;
			if (spectating && specType == SpecType::Player && a.playerId == specId)
				loadSceneIfFar(a.pos);
			createRemote(a.playerId, int32_t(a.skin), a.pos, a.rotation);
			if (r.ped != -1
				&& (a.fightingStyle == 4 || a.fightingStyle == 5 || a.fightingStyle == 6 || a.fightingStyle == 7
					|| a.fightingStyle == 15 || a.fightingStyle == 16))
				game::command(0x07FE, { r.ped, int32_t(a.fightingStyle), 6 });
		});
		client.on(Rpc::SetPlayerPos, [](BitStream& bs) {
			Vec3 pos;
			if (!read(bs, pos))
				return;
			const int32_t ped = localPed();
			if (spawned)
			{
				const ULONGLONG now = GetTickCount64();
				if (now - lastSetPosLog >= 500)
				{
					Vec3 cur;
					game::command(0x00A0, { ped, &cur.x, &cur.y, &cur.z });
					const float dist = std::sqrt((pos.x - cur.x) * (pos.x - cur.x) + (pos.y - cur.y) * (pos.y - cur.y)
						+ (pos.z - cur.z) * (pos.z - cur.z));
					log("session: SetPlayerPos (%.2f,%.2f,%.2f) from (%.2f,%.2f,%.2f) d=%.2f",
						pos.x, pos.y, pos.z, cur.x, cur.y, cur.z, dist);
					lastSetPosLog = now;
				}
			}
			clearActionProp(), localAction = 0;
			placeChar(ped, pos), serverPlaced = true;
			map_cache::notifyTeleport(GetTickCount64());
		});
		client.on(Rpc::SetPlayerCameraPos, [](BitStream& bs) {
			Vec3 pos;
			if (read(bs, pos))
			{
				if (interpPosActive)
				{
					game::command(0x0930, { 0 }); // CAMERA_PERSIST_POS
					interpPosActive = false;
					if (!interpTrackActive)
						game::command(0x0925); // CAMERA_RESET_NEW_SCRIPTABLES
				}
				if (!spawned || spectating)
					loadSceneIfFar(pos);
				cameraObject = 0xFFFF, attachedCamInit = attachedCamWasPresent = false;
				game::command(0x015F, { pos.x, pos.y, pos.z, 0.0f, 0.0f, 0.0f }), serverCamera = true;
				if (spectating && specMode == 2)
					specApplied = false;
			}
		});
		client.on(Rpc::SetPlayerCameraLookAt, [](BitStream& bs) {
			Vec3 pos;
			uint8_t cut = 2;
			if (!read(bs, pos))
				return;
			bs.Read(cut);
			if (cut != 1 && cut != 2)
				cut = 2;
			if (interpTrackActive)
			{
				game::command(0x092F, { 0 }); // CAMERA_PERSIST_TRACK
				interpTrackActive = false;
				if (!interpPosActive)
					game::command(0x0925); // CAMERA_RESET_NEW_SCRIPTABLES
			}
			cameraObject = 0xFFFF, attachedCamInit = attachedCamWasPresent = false;
			game::command(0x0160, { pos.x, pos.y, pos.z, int32_t(cut) }), serverCamera = true; // CAMERA_MOVE 1 / CAMERA_CUT 2 match SA's switch styles
		});
		client.on(Rpc::InterpolateCamera, [](BitStream& bs) {
			bool setPos;
			Vec3 from, to;
			int32_t time = 0;
			uint8_t cut;
			if (!bs.Read(setPos) || !read(bs, from) || !read(bs, to) || !bs.Read(time) || !bs.Read(cut) || time <= 0)
				return;
			cameraObject = 0xFFFF, attachedCamInit = attachedCamWasPresent = false, serverCamera = true;
			if (setPos)
			{
				if (!spawned || spectating)
					loadSceneIfFar(from);
				game::command(0x0930, { 1 }); // CAMERA_PERSIST_POS
				game::command(0x0936, { from.x, from.y, from.z, to.x, to.y, to.z, time, int32_t(cut == 1) });
				interpPosActive = true;
			}
			else
			{
				game::command(0x092F, { 1 }); // CAMERA_PERSIST_TRACK
				game::command(0x0920, { from.x, from.y, from.z, to.x, to.y, to.z, time, int32_t(cut == 1) });
				interpTrackActive = true;
			}
		});
		client.on(Rpc::AttachCameraToObject, [](BitStream& bs) {
			uint16_t id = 0xFFFF;
			if (!bs.Read(id))
				return;
			resetInterpCamera();
			cameraObject = id, attachedCamInit = attachedCamWasPresent = false, serverCamera = true;
			updateAttachedCamera();
		});
		client.on(Rpc::SetPlayerPosFindZ, [](BitStream& bs) {
			Vec3 pos;
			if (!read(bs, pos) || !isFiniteVec3(pos))
				return;
			clearActionProp(), localAction = 0;
			serverPlaced = true;
			game::command(0x04E4, { pos.x, pos.y });        // REQUEST_COLLISION
			game::command(0x03CB, { pos.x, pos.y, pos.z }); // LOAD_SCENE
			game::command(0x038B);                          // LOAD_ALL_MODELS_NOW
			game::command(0x02CE, { pos.x, pos.y, pos.z, &pos.z }); // GET_GROUND_Z_FOR_3D_COORD
			placeChar(localPed(), { pos.x, pos.y, pos.z + 1.5f });
			map_cache::notifyTeleport(GetTickCount64());
		});
		client.on(Rpc::SetPlayerHealth, [](BitStream& bs) {
			float health = 0.0f;
			if (!bs.Read(health) || !std::isfinite(health))
				return;
			const int32_t ped = localPed();
			const float clamped = std::max(0.0f, health);
			if (uint8_t* p = game::pedPtr(ped))
			{
				float maxHealth = 100.0f;
				std::memcpy(&maxHealth, p + 0x770, sizeof(maxHealth));
				if (clamped > maxHealth)
					std::memcpy(p + 0x770, &clamped, sizeof(clamped)); // CPed::m_fMaxHealth
				std::memcpy(p + 0x76C, &clamped, sizeof(clamped)); // CPed::m_fHealth
			}
			else
			{
				game::command(0x0223, { ped, int32_t(clamped) });
			}
			game::clearLastDamage(ped);
		});
		client.on(Rpc::SetPlayerArmour, [](BitStream& bs) {
			float armour = 0.0f;
			if (!bs.Read(armour) || !std::isfinite(armour))
				return;
			const int32_t ped = localPed();
			const float clamped = std::max(0.0f, armour);
			if (uint8_t* p = game::pedPtr(ped))
			{
				std::memcpy(p + 0x774, &clamped, sizeof(clamped)); // CPed::m_fArmour
			}
			else
			{
				int32_t current = 0;
				game::command(0x04DD, { ped, &current }); // GET_CHAR_ARMOUR
				game::command(0x035F, { ped, int32_t(clamped) - current }); // ADD_ARMOUR_TO_CHAR
			}
		});
		client.on(Rpc::SetPlayerTeam, [](BitStream& bs) {
			uint16_t id = 0;
			uint8_t team = NoTeam;
			if (!bs.Read(id) || !bs.Read(team) || id >= MaxPlayers)
				return;
			remotes[id].team = team;
			if (id == localId)
				localTeam = team;
		});
		client.on(Rpc::SetPlayerDrunkLevel, [](BitStream& bs) {
			int32_t level = 0;
			if (bs.Read(level))
			{
				drunkLevel = std::max<int32_t>(0, level);
				explicitDrunkVisual = false;
			}
		});
		client.on(Rpc::SetPlayerDrunkVisuals, [](BitStream& bs) {
			int32_t level = 0;
			if (bs.Read(level))
			{
				const int32_t clamped = std::clamp<int32_t>(level, 0, 255);
				appliedDrunkVisual = clamped;
				explicitDrunkVisual = (clamped != 0);
				game::command(0x052C, { 0, clamped }); // SET_PLAYER_DRUNKNESS
			}
		});
		client.on(Rpc::SetPlayerDrunkHandling, [](BitStream& bs) {
			int32_t level = 0;
			if (bs.Read(level))
				game::command(0x03FD, { 0, level }); // SET_PLAYER_DRUNK_HANDLING
		});
		client.on(Rpc::NetStats, [](BitStream& bs) {
			Client::NetStats st {};
			if (Client::parseNetStats(bs, st))
				commands::setServerNetStats(st);
		});
		client.on(Rpc::EnableStuntBonus, [](BitStream& bs) {
			bool enable = false;
			if (bs.Read(enable))
				game::setStuntBonus(enable);
		});
		client.on(Rpc::SetPlayerShopName, [](BitStream& bs) {
			char name[32];
			if (!bs.Read(name, sizeof(name)))
				return;
			char clamped[16];
			const size_t len = strnlen(name, 15);
			if (len == 0)
				return;
			std::memcpy(clamped, name, len);
			clamped[len] = '\0';
			game::command(0x075E, { clamped }); // LOAD_SHOP
		});
		client.on(Rpc::DisableVehicleCollisions, [](BitStream& bs) {
			bool disable = false;
			if (bs.Read(disable))
				vehicleCollisionsDisabled = disable;
		});
		client.on(Rpc::SetPlayerWantedLevel, [](BitStream& bs) {
			uint8_t level = 0;
			if (bs.Read(level))
				game::setWantedLevel(level);
		});
		client.on(Rpc::PlayCrimeReport, [](BitStream& bs) {
			uint16_t suspect = 0;
			uint32_t inVehicle = 0, model = 0, colour = 0, crime = 0;
			game::Vec pos;
			if (!bs.Read(suspect) || !bs.Read(inVehicle) || !bs.Read(model) || !bs.Read(colour) || !bs.Read(crime) || !bs.Read(pos.x) || !bs.Read(pos.y) || !bs.Read(pos.z))
				return;
			game::playCrimeReport(int32_t(crime), pos, inVehicle != 0, int32_t(model), int32_t(colour));
		});
		client.on(Rpc::SetFightingStyle, [](BitStream& bs) {
			uint16_t id = 0;
			uint8_t style = 0;
			if (!bs.Read(id) || !bs.Read(style))
				return;
			if (style != 4 && style != 5 && style != 6 && style != 7 && style != 15 && style != 16)
				return;
			if (const int32_t ped = pedOf(id); ped != -1)
				game::command(0x07FE, { ped, int32_t(style), 6 }); // GIVE_MELEE_ATTACK_TO_CHAR
		});
		client.on(Rpc::SetPlayerSkillLevel, [](BitStream& bs) {
			uint16_t id = 0, level = 0;
			uint32_t skill = 0;
			if (!bs.Read(id) || !bs.Read(skill) || !bs.Read(level) || skill > 10)
				return;
			const uint16_t clamped = std::min<uint16_t>(level, 999);
			if (id == localId)
			{
				localCustomSkillMask |= uint16_t(1u << skill);
				game::command(0x062A, { int32_t(69 + skill), float(clamped) }); // SET_FLOAT_STAT
			}
			else if (id < MaxPlayers)
			{
				Remote& r = remotes[id];
				r.weaponSkills[size_t(skill)] = clamped;
				r.customSkillMask |= uint16_t(1u << skill);
				if (r.ped != -1)
					game::setRemotePedSkillLevel(r.ped, int(skill), clamped);
			}
		});
		client.on(Rpc::SetSpecialAction, [](BitStream& bs) {
			uint8_t action = 0;
			if (bs.Read(action))
				applySpecialAction(action);
		});
		client.on(Rpc::SetPlayerSkin, [](BitStream& bs) {
			uint32_t id, skin;
			if (!bs.Read(id) || !bs.Read(skin))
				return;
			if (id == localId)
				return setLocalSkin(int32_t(skin));
			if (id >= MaxPlayers || remotes[id].ped == -1)
				return;
			Remote& r = remotes[id];
			if (r.vehicle == 0xFFFF && game::setRemotePedSkin(r.ped, int32_t(skin)))
			{
				game::applyPedAnimGroup(r.ped, int32_t(skin), usePlayerPedAnims);
				if (r.weapon > 0 && r.weapon <= 46)
					giveWeapon(r.ped, r.weapon, 9999);
				return;
			}
			const uint16_t savedVehicle = r.vehicle;
			const uint8_t savedSeat = r.seat;
			const uint8_t savedWeapon = r.weapon;
			const uint8_t savedHealth = r.health;
			const uint8_t savedArmour = r.armour;
			const uint8_t savedSpecialAction = r.specialAction;
			const OnFootSync savedSync = r.sync;
			const ULONGLONG savedSyncAt = r.syncAt;
			const VehicleSync savedVehSync = r.vehSync;
			const ULONGLONG savedVehSyncAt = r.vehSyncAt;
			const AimSync savedAim = r.aim;
			const ULONGLONG savedAimAt = r.aimAt;
			Vec3 pos;
			float heading = 0;
			game::command(0x00A0, { r.ped, &pos.x, &pos.y, &pos.z });
			game::command(0x0172, { r.ped, &heading });
			createRemote(uint16_t(id), int32_t(skin), pos, heading, false);
			if (r.ped == -1)
				return;
			r.health = savedHealth;
			r.armour = savedArmour;
			game::command(0x0223, { r.ped, int32_t(savedHealth) }); // SET_CHAR_HEALTH
			if (savedArmour > 0)
			{
				int32_t current = 0;
				game::command(0x04DD, { r.ped, &current }); // GET_CHAR_ARMOUR
				game::command(0x035F, { r.ped, int32_t(savedArmour) - current }); // ADD_ARMOUR_TO_CHAR
			}
			if (savedWeapon > 0 && savedWeapon <= 46)
			{
				r.weapon = savedWeapon;
				giveWeapon(r.ped, savedWeapon, 9999);
			}
			r.sync = savedSync;
			r.syncAt = savedSyncAt;
			r.aim = savedAim;
			r.aimAt = savedAimAt;
			if (savedVehicle != 0xFFFF)
			{
				if (const int32_t car = vehicles::handleOf(savedVehicle); car != -1)
				{
					vehicles::putIn(r.ped, car, savedSeat);
					r.vehicle = savedVehicle;
					r.seat = savedSeat;
					r.vehSync = savedVehSync;
					r.vehSyncAt = savedVehSyncAt;
				}
			}
			if (savedSpecialAction != 0 && savedSpecialAction != 1)
				applySpecialActionTo(r.ped, r.specialAction, r.actionProp, savedSpecialAction);
		});
		client.on(Rpc::SetPlayerInterior, [](BitStream& bs) {
			uint8_t interior;
			if (!bs.Read(interior))
				return;
			game::command(0x04BB, { int32_t(interior) });             // SET_AREA_VISIBLE
			game::command(0x0860, { localPed(), int32_t(interior) }); // SET_CHAR_AREA_VISIBLE
			world::setInterior(interior);
			map_cache::notifyInteriorChange(interior, GetTickCount64());
			lastInterior = interior;
		});
		client.on(Rpc::SetPlayerFacingAngle, [](BitStream& bs) {
			float angle;
			if (bs.Read(angle))
				game::command(0x0173, { localPed(), angle });
		});
		client.on(Rpc::TogglePlayerControllable, [](BitStream& bs) {
			uint8_t enable;
			if (bs.Read(enable))
				controllable = enable != 0, game::command(0x01B4, { 0, int32_t(controllable && !menu::active() && !spectating) }); // SET_PLAYER_CONTROL
		});
		client.on(Rpc::SetPlayerCameraBehindPlayer, [](BitStream&) {
			resetInterpCamera();
			cameraObject = 0xFFFF, serverCamera = false;
			game::command(0x02EB); // RESTORE_CAMERA_JUMPCUT
			game::command(0x0373); // SET_CAMERA_BEHIND_PLAYER
		});
		client.on(Rpc::TogglePlayerSpectating, [](BitStream& bs) {
			uint32_t enable = 0;
			if (!bs.Read(enable))
				return;
			const int32_t ped = localPed();
			if (enable)
			{
				spawned = false, dead = false;
				localVehicle = 0xFFFF, localSeat = 0xFF;
				spawnscreen::show(false);
				resetInterpCamera();
				spectating = true, serverCamera = false, specType = SpecType::None, specId = 0xFFFF, specMode = 1;
				specApplied = false, specTargetPed = specTargetCar = -1, cameraObject = 0xFFFF;
				nextSync = 0;
				lastSentKeys = latchedKeys = 0;
				keyReleaseHold.reset();
				lastSentAdditionalKey = latchedAdditionalKey = 0;
				lastSentLeftX = lastSentLeftY = 0;
				setPedSpectating(ped, true);
				game::command(0x01B4, { 0, 0 }); // SET_PLAYER_CONTROL
				return;
			}
			if (!spectating)
				return;
			spectating = false, specType = SpecType::None, specId = 0xFFFF;
			specApplied = false, specTargetPed = specTargetCar = -1, cameraObject = 0xFFFF;
			setPedSpectating(ped, false);
			finishSpawn();
		});
		client.on(Rpc::SpectatePlayer, [](BitStream& bs) {
			uint16_t id = 0;
			uint8_t mode = 1;
			if (!bs.Read(id) || !bs.Read(mode))
				return;
			resetInterpCamera();
			cameraObject = 0xFFFF, specType = SpecType::Player, specId = id, specMode = mode;
			specApplied = false, specTargetPed = specTargetCar = -1;
		});
		client.on(Rpc::SpectateVehicle, [](BitStream& bs) {
			uint16_t id = 0;
			uint8_t mode = 1;
			if (!bs.Read(id) || !bs.Read(mode))
				return;
			resetInterpCamera();
			cameraObject = 0xFFFF, specType = SpecType::Vehicle, specId = id, specMode = mode;
			specApplied = false, specTargetPed = specTargetCar = -1;
		});
		client.on(Rpc::ToggleCameraTarget, [](BitStream& bs) {
			bool enabled = false;
			if (!bs.Read(enabled))
				return;
			cameraTargetEnabled = enabled;
			if (!enabled)
				lastCameraTarget = {};
		});
		client.on(Rpc::ApplyAnimation, [](BitStream& bs) {
			uint16_t id;
			std::string lib, name;
			float delta;
			bool loop, lockX, lockY, freeze;
			uint32_t time;
			if (!bs.Read(id) || !readStr<uint8_t>(bs, lib) || !readStr<uint8_t>(bs, name) || !bs.Read(delta) || !bs.Read(loop)
				|| !bs.Read(lockX) || !bs.Read(lockY) || !bs.Read(freeze) || !bs.Read(time) || lib.empty() || name.empty()
				|| lib.size() > 15 || name.size() > 23 || !std::isfinite(delta))
				return;
			const int32_t ped = pedOf(id);
			if (ped == -1)
				return;
			const bool isPed = _stricmp(lib.c_str(), "PED") == 0;
			if (!isPed && !game::command(0x04EE, { lib.c_str() })) // HAS_ANIMATION_LOADED
			{
				game::command(0x04ED, { lib.c_str() }); // REQUEST_ANIMATION
				game::command(0x038B);                  // LOAD_ALL_MODELS_NOW
				if (!game::command(0x04EE, { lib.c_str() }))
					return;
			}
			game::command(0x0605, { ped, name.c_str(), lib.c_str(), delta, int32_t(loop), int32_t(lockX), int32_t(lockY), int32_t(freeze),
				int32_t(time) }); // TASK_PLAY_ANIM
		});
		client.on(Rpc::ClearAnimations, [](BitStream& bs) {
			uint16_t id;
			if (!bs.Read(id))
				return;
			const int32_t ped = pedOf(id);
			if (ped == -1 || game::command(0x00DF, { ped })) // IS_CHAR_IN_ANY_CAR: 0x0792 would eject the ped
				return;
			game::command(0x0792, { ped }); // CLEAR_CHAR_TASKS_IMMEDIATELY
		});
		client.on(Rpc::SetPlayerColor, [](BitStream& bs) {
			uint16_t id;
			uint32_t color;
			if (bs.Read(id) && bs.Read(color) && id < MaxPlayers)
			{
				Remote& r = remotes[id];
				r.color = color;
				if ((color & 0xFF) == 0)
					clearMarkerBlip(r);
				else if (r.markerBlip != -1)
					game::command(0x0165, { r.markerBlip, int32_t(color) }); // CHANGE_BLIP_COLOUR
				else if (r.ped != -1)
					createStreamedBlip(r);
			}
		});
		client.on(Rpc::SetPlayerName, [](BitStream& bs) {
			uint16_t id;
			std::string name;
			uint8_t ok;
			if (bs.Read(id) && readStr<uint8_t>(bs, name) && bs.Read(ok) && ok && id < MaxPlayers)
				remotes[id].name = name, localName = id == localId ? name : localName;
		});
		client.on(Rpc::WorldPlayerDeath, [](BitStream& bs) {
			uint16_t id;
			if (bs.Read(id) && id < MaxPlayers && remotes[id].ped != -1)
			{
				Remote& r = remotes[id];
				game::command(0x0223, { r.ped, 0 }); // SET_CHAR_HEALTH: the game plays the death
				r.health = 0;
				r.syncAt = 0;
				r.vehSyncAt = 0;
				r.vehicle = 0xFFFF;
			}
		});
		client.on(Rpc::ShowDialog, [](BitStream& bs) {
			int16_t id;
			uint8_t style;
			std::string title, button1, button2, body;
			if (bs.Read(id) && bs.Read(style) && readStr<uint8_t>(bs, title) && readStr<uint8_t>(bs, button1) && readStr<uint8_t>(bs, button2)
				&& readCompressedStr(bs, body))
				dialog::show(id, style, std::move(title), std::move(button1), std::move(button2), std::move(body));
		});
		client.on(Rpc::UpdateScoresPingsIps, [](BitStream& bs) {
			std::vector<scoreboard::Entry> entries;
			scoreboard::Entry e;
			while (bs.GetNumberOfUnreadBits() >= 80 && bs.Read(e.id) && bs.Read(e.score) && bs.Read(e.ping))
			{
				if (e.id >= MaxPlayers)
					continue;
				e.name = remotes[e.id].name;
				e.color = remotes[e.id].color;
				entries.push_back(e);
			}
			std::ranges::sort(entries, {}, &scoreboard::Entry::id);
			scoreboard::update(hostname, std::move(entries), localId < MaxPlayers ? int(localId) : -1);
		});
		client.on(Rpc::ForceClassSelection, [](BitStream&) { forceClassSelection = true; });
		client.on(Rpc::GameModeRestart, [](BitStream&) {
			chat::add("The server is restarting..", InfoColor);
			resetWorld();
		});
		client.on(Rpc::WorldPlayerRemove, [](BitStream& bs) {
			uint16_t id;
			if (bs.Read(id) && id < MaxPlayers)
				removeRemote(id);
		});
		client.on(Rpc::ClientCheck, [](BitStream& bs) {
			ClientCheckRequest req;
			if (!req.read(bs))
				return;
			auto safeChecksum = [](const uint8_t* base, uint16_t offset, uint16_t count, size_t maxBytes) -> uint8_t {
				if (!base || !clientCheckBoundsValid(offset, count) || offset >= maxBytes)
					return 0;
				const size_t n = std::min<size_t>({ count, 256u, maxBytes - offset });
				const uint8_t* ptr = base + offset;
				MEMORY_BASIC_INFORMATION mbi {};
				if (!VirtualQuery(ptr, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT)
					return 0;
				const DWORD prot = mbi.Protect & 0xFF;
				if ((mbi.Protect & PAGE_GUARD) || prot == PAGE_NOACCESS)
					return 0;
				if (uintptr_t(ptr) + n > uintptr_t(mbi.BaseAddress) + mbi.RegionSize)
					return 0;
				return clientCheckChecksum(ptr, n);
			};
			ClientCheckResponse resp { .type = req.type, .address = req.address, .result = 0 };
			switch (ClientCheckType(req.type))
			{
			case ClientCheckType::EntityFlags:
			{
				uint8_t* ped = game::pedPtr(game::localPed());
				uint8_t* veh = ped ? game::vehicleOf(ped) : nullptr;
				const bool isDriver = veh && *reinterpret_cast<uint8_t* const*>(veh + 0x6A8) == ped;
				resp.address = game::physicalFlags(veh ? veh : ped);
				resp.result = isDriver ? 2 : 1;
				break;
			}
			case ClientCheckType::GtaMemory:
				// 32-bit gta_sa.exe 1.0 addresses (0x400000..0x856E00) are unmapped on x64 DE.
				if (req.address >= 0x400000u && req.address <= 0x856E00u && clientCheckBoundsValid(req.offset, req.count))
					resp.result = 0;
				break;
			case ClientCheckType::SampMemory:
			{
				HMODULE mod = nullptr;
				static int anchor = 0;
				if (req.address <= 0xC3500u && clientCheckBoundsValid(req.offset, req.count)
					&& GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
						reinterpret_cast<LPCSTR>(&anchor), &mod)
					&& mod)
				{
					const auto* base = reinterpret_cast<const uint8_t*>(mod);
					const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
					if (dos->e_magic == IMAGE_DOS_SIGNATURE)
					{
						const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
						if (nt->Signature == IMAGE_NT_SIGNATURE && req.address < nt->OptionalHeader.SizeOfImage)
							resp.result = safeChecksum(base + req.address, req.offset, req.count, nt->OptionalHeader.SizeOfImage - req.address);
					}
				}
				break;
			}
			case ClientCheckType::ModelInfo:
			{
				size_t maxSize = 0;
				const uint8_t* mi = custom_models::modelInfo(req.address, &maxSize);
				resp.result = safeChecksum(mi, req.offset, req.count, maxSize);
				break;
			}
			case ClientCheckType::ColModel:
			{
				size_t maxSize = 0;
				const uint8_t* col = custom_models::colModel(req.address, &maxSize);
				resp.result = safeChecksum(col, req.offset, req.count, maxSize);
				break;
			}
			case ClientCheckType::SystemUptime:
				resp.address = clientCheckUptimeMask(GetTickCount());
				break;
			default:
				log("clientcheck: unknown type=0x%02x addr=0x%x off=%u cnt=%u", req.type, req.address, req.offset, req.count);
				return;
			}
			log("clientcheck: type=0x%02x req=0x%x off=%u cnt=%u -> addr=0x%x res=0x%02x",
				req.type, req.address, req.offset, req.count, resp.address, resp.result);
			BitStream out;
			resp.write(out);
			client.rpc(Rpc::ClientCheck, &out);
		});
		client.on(Packet::VehicleSync, [](BitStream& bs) {
			VehicleSync s;
			uint16_t id;
			if (!s.read(bs, id) || id >= MaxPlayers || remotes[id].ped == -1)
				return;
			if (!isFiniteVec3(s.pos) || !isFiniteQuat(s.quat) || !isFiniteVec3(s.velocity) || !std::isfinite(s.health))
				return;
			const int32_t car = vehicles::handleOf(s.vehicleId);
			uint8_t* v = game::vehiclePtr(car);
			game::Matrix* m = game::matrixOf(v);
			if (!m)
				return;
			Remote& r = remotes[id];
			const bool first = !r.vehSyncAt || r.vehicle != s.vehicleId || r.seat != 0;
			if (r.vehicle != s.vehicleId || r.seat != 0 || !game::command(0x00DB, { r.ped, car })) // IS_CHAR_IN_CAR
				vehicles::putIn(r.ped, car, 0);
			if ((v[0x6A] >> 3) == 0)
				v[0x6A] = uint8_t((v[0x6A] & 7) | (3 << 3)); // STATUS_PHYSICS
			r.vehicle = s.vehicleId, r.seat = 0;
			r.syncAt = 0;
			r.health = s.playerHealth, r.armour = s.playerArmour;
			s.weapon = unpackWeapon(s.weapon);
			if (s.weapon <= 46)
				r.weapon = s.weapon;
			r.vehSync = s;
			r.vehSyncAt = r.lastSyncAt = GetTickCount64();
			const float jump = std::hypot(s.pos.x - m->pos.x, s.pos.y - m->pos.y, s.pos.z - m->pos.z);
			if (first || jump > 15.0f)
			{
				vehicles::setRotation(*m, s.quat);
				m->pos = { s.pos.x, s.pos.y, s.pos.z };
				*game::moveSpeed(v) = { s.velocity.x, s.velocity.y, s.velocity.z };
				*game::turnSpeed(v) = { 0.0f, 0.0f, 0.0f };
			}
			game::command(0x0224, { car, int32_t(s.health) });     // SET_CAR_HEALTH
			game::command(0x0397, { car, int32_t(s.siren) });      // SWITCH_CAR_SIREN
			v[0x675] = s.siren ? uint8_t(v[0x675] | 0x80u) : uint8_t(v[0x675] & ~0x80u);
			uint32_t subType = 0;
			std::memcpy(&subType, v + 0x894, sizeof(subType)); // CVehicle::m_nVehicleSubType (4=Plane, 6=Train)
			if (subType == 4)
			{
				const float gear = s.landingGear ? 1.0f : 0.0f;
				std::memcpy(v + 0xD54, &gear, sizeof(gear)); // CPlane::m_fLandingGearStatus
			}
			int32_t carModel = 0;
			game::command(0x0441, { car, &carModel }); // GET_CAR_MODEL
			if (carModel == 520 || carModel == 525 || carModel == 443 || carModel == 406 || carModel == 530 || carModel == 486 || carModel == 592)
			{
				const uint16_t thrust = uint16_t(s.hydraThrust & 0xFFFFu);
				std::memcpy(v + 0xBD4, &thrust, sizeof(thrust)); // CAutomobile::m_wMiscComponentAngle
			}
			else if (subType == 6 || carModel == 537 || carModel == 538 || carModel == 449)
			{
				const float trainSpd = std::bit_cast<float>(s.hydraThrust);
				if (std::isfinite(trainSpd))
					std::memcpy(v + 0x8AC, &trainSpd, sizeof(trainSpd)); // CTrain::m_fTrainSpeed
			}
			if (s.vehicleId != localVehicle)
				vehicles::setTrailer(s.vehicleId, s.trailerId);
			vehicles::noteSynced(s.vehicleId);
		});
		client.on(Packet::PassengerSync, [](BitStream& bs) {
			PassengerSync s;
			uint16_t id;
			if (!s.read(bs, id) || id >= MaxPlayers || remotes[id].ped == -1)
				return;
			const int32_t car = vehicles::handleOf(s.vehicleId);
			const uint8_t seat = std::max<uint8_t>(s.seat, 1);
			Remote& r = remotes[id];
			if (car != -1 && (r.vehicle != s.vehicleId || r.seat != seat || !game::command(0x00DB, { r.ped, car })))
			{
				vehicles::putIn(r.ped, car, seat);
				r.passengerDriveBy = false;
			}
			r.vehicle = s.vehicleId, r.seat = seat;
			r.syncAt = 0;
			r.vehSyncAt = 0;
			r.lastSyncAt = GetTickCount64();
			r.health = s.health, r.armour = s.armour;
			s.weapon = unpackWeapon(s.weapon);
			if (s.weapon <= 46 && s.weapon != r.weapon)
			{
				r.weapon = s.weapon;
				if (s.weapon != 0)
					giveWeapon(r.ped, int32_t(s.weapon), 9999);
				else
					game::command(0x01B9, { r.ped, 0 }); // SET_CURRENT_CHAR_WEAPON
			}
			if (s.driveBy != r.passengerDriveBy)
			{
				r.passengerDriveBy = s.driveBy;
				if (s.driveBy)
					game::command(0x0713, { r.ped, -1, -1, 0.0f, 0.0f, 0.0f, 100.0f, 8, 1, 100 }); // TASK_DRIVE_BY
				else
					game::command(0x0687, { r.ped }); // CLEAR_CHAR_TASKS
			}
			if (s.cuffed)
				r.specialAction = 24;
			else if (r.specialAction == 24)
				r.specialAction = 0;
		});
		client.on(Rpc::EnterVehicle, [](BitStream& bs) {
			uint16_t id, vehicle;
			uint8_t passenger;
			if (!bs.Read(id) || !bs.Read(vehicle) || !bs.Read(passenger) || id >= MaxPlayers || remotes[id].ped == -1)
				return;
			const int32_t car = vehicles::handleOf(vehicle);
			if (car == -1)
				return;
			Remote& r = remotes[id];
			r.taskUntil = GetTickCount64() + 6000;
			if (passenger)
				game::command(0x05CA, { r.ped, car, 6000, -1 }); // TASK_ENTER_CAR_AS_PASSENGER, any seat
			else
				game::command(0x05CB, { r.ped, car, 6000 }); // TASK_ENTER_CAR_AS_DRIVER
		});
		client.on(Rpc::ExitVehicle, [](BitStream& bs) {
			uint16_t id, vehicle;
			if (!bs.Read(id) || !bs.Read(vehicle) || id >= MaxPlayers || remotes[id].ped == -1)
				return;
			const int32_t car = vehicles::handleOf(vehicle);
			Remote& r = remotes[id];
			if (car != -1 && game::command(0x00DB, { r.ped, car }))
				game::command(0x0633, { r.ped, car }), r.taskUntil = GetTickCount64() + 3000; // TASK_LEAVE_CAR
		});
		client.on(Packet::PlayerSync, [](BitStream& bs) {
			OnFootSync s;
			uint16_t id;
			if (!s.read(bs, id) || id >= MaxPlayers || remotes[id].ped == -1)
				return;
			if (!isFiniteVec3(s.pos) || !isFiniteQuat(s.quat) || !isFiniteVec3(s.velocity) || !isFiniteVec3(s.surfOffset))
				return;
			Remote& r = remotes[id];
			if (r.vehicle != 0xFFFF)
			{
				r.vehSyncAt = 0;
				uint8_t* rp = game::pedPtr(r.ped);
				const bool inCar = rp && game::vehicleOf(rp) != nullptr;
				if (!inCar)
				{
					r.vehicle = 0xFFFF;
				}
				else if (GetTickCount64() >= r.taskUntil)
				{
					// On foot again without (or after) the exit animation.
					game::command(0x0362, { r.ped, s.pos.x, s.pos.y, s.pos.z - 1.0f }); // REMOVE_CHAR_FROM_CAR_MAINTAIN_POSITION
					r.vehicle = 0xFFFF;
				}
			}
			const bool first = !r.syncAt;
			s.weapon = unpackWeapon(s.weapon);
			if (s.weapon != r.weapon && s.weapon <= 46)
			{
				r.weapon = s.weapon;
				game::command(0x048F, { r.ped }); // REMOVE_ALL_CHAR_WEAPONS
				if (r.weapon)
					giveWeapon(r.ped, r.weapon, 9999);
			}
			if (s.health != r.health)
				game::command(0x0223, { r.ped, int32_t(s.health) }); // SET_CHAR_HEALTH
			if (s.armour != r.armour)
			{
				int32_t current = 0;
				game::command(0x04DD, { r.ped, &current }); // GET_CHAR_ARMOUR
				game::command(0x035F, { r.ped, int32_t(s.armour) - current }); // ADD_ARMOUR_TO_CHAR
			}
			if (s.specialAction != r.specialAction)
				applySpecialActionTo(r.ped, r.specialAction, r.actionProp, s.specialAction);
			r.sync = s;
			r.health = s.health, r.armour = s.armour;
			r.syncAt = r.lastSyncAt = GetTickCount64();
			if (first)
			{
				placeChar(r.ped, s.pos);
				game::command(0x0173, { r.ped, headingOf(s.quat) });
			}
			if (s.animId != r.lastAnimId || s.animFlags != r.lastAnimFlags)
			{
				if (s.animId != 0 && s.animId != 1189 && r.vehicle == 0xFFFF && r.health > 0)
				{
					if (r.lastAnimFailAt == 0 || r.syncAt - r.lastAnimFailAt >= 250)
					{
						if (game::playPedAnimById(r.ped, s.animId, s.animFlags))
						{
							r.lastAnimId = s.animId;
							r.lastAnimFlags = s.animFlags;
							r.lastAnimFailAt = 0;
							r.playedSyncedAnim = true;
						}
						else
						{
							r.lastAnimFailAt = r.syncAt;
						}
					}
				}
				else
				{
					r.lastAnimId = s.animId;
					r.lastAnimFlags = s.animFlags;
					r.lastAnimFailAt = 0;
					if ((s.animId == 0 || s.animId == 1189) && r.playedSyncedAnim)
					{
						if (!game::command(0x00DF, { r.ped }))
							game::command(0x0792, { r.ped }); // CLEAR_CHAR_TASKS_IMMEDIATELY
						r.playedSyncedAnim = false;
					}
				}
			}
			updateRemoteParachute(r, s.animId);
		});
		client.on(Packet::BulletSync, [](BitStream& bs) {
			if (lagCompensation == 0)
				return;
			BulletSync s;
			uint16_t id;
			if (!s.read(bs, id) || id >= MaxPlayers || remotes[id].ped == -1)
				return;
			if ((s.weapon < 22 || s.weapon > 34) && s.weapon != 38)
				return;
			auto finite3 = [](const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); };
			if (!finite3(s.origin) || !finite3(s.hitPos) || !finite3(s.offset))
				return;
			uint8_t* ped = game::pedPtr(remotes[id].ped);
			if (!ped)
				return;
			uint8_t* targetEntity = nullptr;
			Vec3 targetPos = s.hitPos;
			if (s.hitType == 1)
			{
				if (s.hitId == localId)
					targetEntity = game::pedPtr(localPed());
				else if (s.hitId < MaxPlayers && remotes[s.hitId].ped != -1)
					targetEntity = game::pedPtr(remotes[s.hitId].ped);
				if (targetEntity)
					if (const game::Matrix* tm = game::matrixOf(targetEntity))
						targetPos = { tm->pos.x + s.offset.x, tm->pos.y + s.offset.y, tm->pos.z + s.offset.z };
			}
			else if (s.hitType == 2)
			{
				targetEntity = game::vehiclePtr(vehicles::handleOf(s.hitId));
				if (targetEntity)
					if (const game::Matrix* tm = game::matrixOf(targetEntity))
						targetPos = bulletOffsetToWorld(s.offset, { tm->pos.x, tm->pos.y, tm->pos.z },
							{ tm->right.x, tm->right.y, tm->right.z }, { tm->forward.x, tm->forward.y, tm->forward.z },
							{ tm->up.x, tm->up.y, tm->up.z });
			}
			else if (s.hitType == 3 || s.hitType == 4)
			{
				targetEntity = game::objectPtr(world::objectHandle(s.hitId));
				if (targetEntity)
					if (const game::Matrix* tm = game::matrixOf(targetEntity))
						targetPos = bulletOffsetToWorld(s.offset, { tm->pos.x, tm->pos.y, tm->pos.z },
							{ tm->right.x, tm->right.y, tm->right.z }, { tm->forward.x, tm->forward.y, tm->forward.z },
							{ tm->up.x, tm->up.y, tm->up.z });
			}
			replayingBullet = true;
			game::fireBulletVisual(
				ped, s.weapon, { s.origin.x, s.origin.y, s.origin.z }, { targetPos.x, targetPos.y, targetPos.z }, targetEntity);
			replayingBullet = false;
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
				if (m.playerId >= MaxPlayers || m.playerId == localId)
					continue;
				Remote& r = remotes[m.playerId];
				if (r.ped != -1)
					continue;
				if (!m.active || showPlayerMarkers != 1 || (r.color & 0xFF) == 0)
				{
					clearMarkerBlip(r);
					continue;
				}
				const Vec3 pos { float(m.x), float(m.y), float(m.z) };
				if (r.markerBlip != -1 && game::setBlipPos(r.markerBlip, { pos.x, pos.y, pos.z }))
					continue;
				clearMarkerBlip(r);
				game::command(0x018A, { pos.x, pos.y, pos.z, &r.markerBlip }); // ADD_BLIP_FOR_COORD
				if (r.markerBlip != -1)
				{
					game::command(0x0165, { r.markerBlip, int32_t(r.color) }); // CHANGE_BLIP_COLOUR
					game::command(0x018B, { r.markerBlip, 2 });                // CHANGE_BLIP_DISPLAY (BLIP_ONLY)
				}
			}
		});
		client.on(Packet::AimSync, [](BitStream& bs) {
			AimSync a;
			uint16_t id;
			if (!a.read(bs, id) || id >= MaxPlayers)
				return;
			auto finite3 = [](const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); };
			if (!finite3(a.camFront) || !finite3(a.camPos))
				return;
			remotes[id].aim = a;
			remotes[id].aimAt = GetTickCount64();
		});
	}

	std::string narrow(const wchar_t* s)
	{
		return s ? encoding::wideToUtf8(s) : std::string {};
	}

	bool parseLaunchArgs(std::string& name, std::string& host, uint16_t& port, std::string& password)
	{
		int argc = 0;
		wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
		port = 7777;
		for (int i = 1; i + 1 < argc; ++i)
		{
			const std::wstring_view flag = argv[i];
			if (flag == L"-n")
				name = narrow(argv[++i]);
			else if (flag == L"-h")
				host = narrow(argv[++i]);
			else if (flag == L"-p")
				port = uint16_t(_wtoi(argv[++i]));
			else if (flag == L"-z")
				password = narrow(argv[++i]);
		}
		LocalFree(argv);
		return !name.empty() && !host.empty();
	}
}

bool launchArgs(std::string& name, std::string& host, uint16_t& port, std::string& password)
{
	return parseLaunchArgs(name, host, port, password);
}

bool hasServer()
{
	std::string name, host, password;
	uint16_t port = 7777;
	return parseLaunchArgs(name, host, port, password);
}

void enterConnecting()
{
	render::setConnecting(true);
	setZoneNames(false);
	game::setClock(false);
	game::command(0x0826, { 0 }); // DISPLAY_HUD
	game::command(0x0581, { 0 }); // DISPLAY_RADAR
	controllable = false;
	game::command(0x01B4, { 0, 0 }); // SET_PLAYER_CONTROL
	const int32_t ped = localPed();
	if (ped != -1)
	{
		setPedSpectating(ped, true);
		placeChar(ped, ConnectCamPos);
	}
	resetInterpCamera();
	game::command(0x015F, { ConnectCamPos.x, ConnectCamPos.y, ConnectCamPos.z, 0.0f, 0.0f, 0.0f }); // SET_FIXED_CAMERA_POSITION
	game::command(0x0160, { ConnectCamLook.x, ConnectCamLook.y, ConnectCamLook.z, 2 });           // POINT_CAMERA_AT_POINT, jump cut
	game::command(0x01B6, { 1 });                                                                 // FORCE_WEATHER_NOW: SA-MP holds sunny LA until InitGame
	game::command(0x04E4, { ConnectCamPos.x, ConnectCamPos.y });                                  // REQUEST_COLLISION
	game::command(0x03CB, { ConnectCamPos.x, ConnectCamPos.y, ConnectCamPos.z });                 // LOAD_SCENE
	game::command(0x038B);                                                                        // LOAD_ALL_MODELS_NOW
	game::sweepAmbientEntities();
}

bool start()
{
	std::string name, host, password;
	uint16_t port = 7777;
	if (!parseLaunchArgs(name, host, port, password))
		return false;

	localName = std::move(name);
	serverHost = std::move(host);
	serverPort = port;
	serverPassword = std::move(password);
	registerHandlers();
	wchar_t computer[MAX_COMPUTERNAME_LENGTH + 1];
	DWORD size = MAX_COMPUTERNAME_LENGTH + 1;
	GetComputerNameW(computer, &size);
	serial = Client::makeSerial(narrow(computer));
	chat::add("{FFFFFF}sampDE {B9C9BF}0.3.7-R5 {FFFFFF}Started", InfoColor);
	reconnectAt = GetTickCount64() + 3000; // samp.dll: first attempt only 3 s after CNetGame is created
	return true;
}

void tick()
{
	const ULONGLONG now = GetTickCount64();
	if (reconnectAt && now >= reconnectAt)
		reconnectAt = 0, connect();
	client.poll();
	bool commandSentThisTick = false;
	for (const std::string& text : chat::takeOutgoing())
	{
		log("say %s", text.c_str());
		if (commands::handle(text, client))
			continue;
		BitStream bs;
		if (text[0] == '/')
		{
			bs.Write(uint32_t(text.size()));
			bs.Write(text.data(), unsigned(text.size()));
			client.rpc(Rpc::ServerCommand, &bs);
			commandSentThisTick = true;
		}
		else
		{
			writeStr8(bs, text);
			client.rpc(Rpc::Chat, &bs);
		}
	}
	if (scoreboard::active() && now >= nextScores)
		nextScores = now + 1000, client.rpc(Rpc::UpdateScoresPingsIps);
	if (const int id = scoreboard::takeClicked(); id >= 0)
	{
		BitStream bs;
		bs.Write(uint16_t(id)), bs.Write(uint8_t(0)); // source: scoreboard
		client.rpc(Rpc::ClickPlayer, &bs);
	}
	for (const dialog::Response& r : dialog::takeResponses())
	{
		BitStream bs;
		bs.Write(r.id), bs.Write(uint8_t(r.button1)), bs.Write(r.listItem);
		writeStr8(bs, r.text);
		client.rpc(Rpc::DialogResponse, &bs);
	}
	switch (spawnscreen::takeAction())
	{
	case spawnscreen::Action::Previous: requestClass(classIndex - 1); break;
	case spawnscreen::Action::Next: requestClass(classIndex + 1); break;
	case spawnscreen::Action::Spawn: waitingForSpawnReply = true, client.rpc(Rpc::RequestSpawn); break;
	case spawnscreen::Action::None: break;
	}
	for (const int id : textdraw::takeClicked())
	{
		BitStream bs;
		bs.Write(uint16_t(id));
		client.rpc(Rpc::ClickTextDraw, &bs);
	}
	while (const auto ev = menu::takeEvent())
	{
		BitStream bs;
		if (ev->selected)
		{
			bs.Write(ev->row);
			client.rpc(Rpc::MenuSelect, &bs);
		}
		else
		{
			client.rpc(Rpc::MenuQuit, &bs);
		}
	}
	if (const bool blocked = menu::active() || spectating; blocked != controlBlocked)
	{
		controlBlocked = blocked;
		game::command(0x01B4, { 0, int32_t(controllable && !blocked) }); // SET_PLAYER_CONTROL
	}
	world::tick(spawned);
	updateSpectate();
	updateAttachedCamera();
	refreshFrameInput();
	updateCameraTarget(now);
	updateWeapons(now);
	if (spawned && !dead && !spectating && now >= nextAimSync)
	{
		if (uint8_t* cam = game::activeCam())
		{
			const int16_t mode = *reinterpret_cast<const int16_t*>(cam + 0x28);
			const auto* front = reinterpret_cast<const float*>(cam + 0x110);
			const auto* pos = reinterpret_cast<const float*>(cam + 0x11C);
			const float fov = *reinterpret_cast<const float*>(cam + 0x08);
			if (std::isfinite(front[0]) && std::isfinite(front[1]) && std::isfinite(front[2]) && std::isfinite(pos[0])
				&& std::isfinite(pos[1]) && std::isfinite(pos[2]) && std::isfinite(fov))
			{
				AimSync sync;
				sync.camMode = uint8_t(std::clamp<int16_t>(mode, 0, 255));
				const float len = std::sqrt(front[0] * front[0] + front[1] * front[1] + front[2] * front[2]);
				sync.camFront = len > 1e-4f ? Vec3 { front[0] / len, front[1] / len, front[2] / len } : Vec3 { 0, 1, 0 };
				sync.camPos = { pos[0], pos[1], pos[2] };
				sync.aimZ = -std::asin(std::clamp(sync.camFront.z, -1.0f, 1.0f));
				sync.camZoom = uint8_t(std::clamp(std::lround((fov - 35.0f) / 35.0f * 63.0f), 0L, 63L));
				sync.weaponState = game::localWeaponState();
				int w = 0, h = 0;
				game::screenSize(w, h);
				const float ar = h > 0 ? float(w) / float(h) : 4.0f / 3.0f;
				sync.aspectRatio = uint8_t(std::clamp(std::lround((ar - 1.0f) * 255.0f), 0L, 255L));
				const bool changed = !hasLastAimSync || sync.camMode != lastAimSync.camMode || sync.camZoom != lastAimSync.camZoom
					|| sync.weaponState != lastAimSync.weaponState || sync.aspectRatio != lastAimSync.aspectRatio
					|| std::abs(sync.aimZ - lastAimSync.aimZ) > 1e-3f
					|| std::abs(sync.camFront.x - lastAimSync.camFront.x) > 1e-3f
					|| std::abs(sync.camFront.y - lastAimSync.camFront.y) > 1e-3f
					|| std::abs(sync.camFront.z - lastAimSync.camFront.z) > 1e-3f
					|| std::abs(sync.camPos.x - lastAimSync.camPos.x) > 1e-2f
					|| std::abs(sync.camPos.y - lastAimSync.camPos.y) > 1e-2f
					|| std::abs(sync.camPos.z - lastAimSync.camPos.z) > 1e-2f;
				if (changed || now - lastAimSentAt >= 500)
				{
					BitStream bs;
					sync.write(bs);
					client.send(bs);
					lastAimSync = sync;
					hasLastAimSync = true;
					lastAimSentAt = now;
				}
				nextAimSync = now + std::max<uint32_t>(weaponRate, 40u);
			}
		}
	}
	labels::tick();
	objectselect::tick();
	{
		game::Vec listener {};
		if (spawned && !spectating)
		{
			if (const game::Matrix* m = game::matrixOf(game::pedPtr(localPed())))
				listener = m->pos;
		}
		else if (const uint8_t* cam = game::activeCam())
		{
			listener = *reinterpret_cast<const game::Vec*>(cam + 0x11C);
		}
		audiostream::tick(listener, game::radioVolume());
	}
	static ULONGLONG prevRemoteTick = 0;
	const float frameDt = prevRemoteTick ? std::clamp(float(now - prevRemoteTick) / 1000.0f, 0.004f, 0.05f) : (1.0f / 60.0f);
	prevRemoteTick = now;
	for (const uint16_t id : streamed)
	{
		Remote& r = remotes[id];
		const bool paused = r.lastSyncAt != 0 && now - r.lastSyncAt >= 2000;
		if (const game::Matrix* m = game::matrixOf(game::pedPtr(r.ped)))
			labels::setPlayer(id, true, { m->pos.x, m->pos.y, m->pos.z }, r.name, r.color, r.health, r.armour, paused);
		updateRemotePad(r, now);
		updateRemoteVehicle(r, now, frameDt);
	}
	// SA-MP's F4: return to class selection after next death (samp.dll 0x10007CFB).
	static bool f4Held;
	const bool f4 = frameInput.active && (GetAsyncKeyState(VK_F4) & 0x8000) != 0 && (GetAsyncKeyState(VK_MENU) & 0x8000) == 0;
	if (f4 && !f4Held && !forceClassSelection && (spawned || dead))
	{
		forceClassSelection = true;
		chat::add("Returning to class selection after next death", InfoColor);
	}
	f4Held = f4;

	// Sync native GTA SA DE HUD/radar with F10 hold, F5 NetStats, Tab scoreboard, and F7 mode 0.
	if (spawned)
	{
		const bool wantHideHud = render::hideNativeHud();
		if (wantHideHud != nativeHudHidden)
		{
			nativeHudHidden = wantHideHud;
			game::command(0x0826, { int32_t(!wantHideHud) }); // DISPLAY_HUD
			game::command(0x0581, { int32_t(!wantHideHud) }); // DISPLAY_RADAR
		}
	}

	// Publish live RakNet & pool stats for F5 NetStats overlay (10Hz throttle, zero allocations).
	static ULONGLONG nextNetStatsAt = 0;
	if (now >= nextNetStatsAt)
	{
		nextNetStatsAt = now + 100;
		netstats::Snapshot snap {};
		Client::NetStats rs {};
		if (client.stats(rs))
		{
			snap.connected = true;
			snap.inVehicle = localVehicle != 0xFFFF;
			snap.sendRate = optimumSendRate(snap.inVehicle ? inCarRate : onFootRate);
			vehicles::poolCounts(snap.vehicles, snap.vehicleModels);
			snap.players = uint32_t(streamed.size()) + (spawned ? 1u : 0u);
			snap.objects = world::objectCount();
			snap.packetsSent = rs.packetsSent;
			snap.packetsReceived = rs.packetsReceived;
			snap.messagesSent = rs.messagesSent;
			snap.messagesReceived = rs.messagesReceived;
			snap.messageResends = rs.messageResends;
			snap.messagesOnResendQueue = rs.messagesOnResendQueue;
			snap.bytesSent = rs.bytesSent;
			snap.bytesReceived = rs.bytesReceived;
			snap.bitsPerSecond = rs.bitsPerSecond;
		}
		netstats::update(snap);
	}

	// SA-MP's G: enter the nearest vehicle as a passenger.
	static bool gHeld;
	const bool g = frameInput.active && frameKeyDown(VkG);
	if (g && !gHeld && spawned && localVehicle == 0xFFFF)
	{
		const int32_t ped = localPed();
		Vec3 pos;
		game::command(0x00A0, { ped, &pos.x, &pos.y, &pos.z });
		if (const int32_t car = vehicles::nearest(pos, 8.0f); car != -1 && !game::command(0x00DF, { ped }))
			game::command(0x05CA, { ped, car, 6000, -1 }); // TASK_ENTER_CAR_AS_PASSENGER, any free seat
	}
	gHeld = g;

	// SA-MP's H: toggle passenger drive-by shooting (weapons 22..33) while seated as a passenger.
	static bool hDriveByHeld = false;
	const bool hDown = frameInput.active && frameKeyDown(VkH);
	if (spawned && localVehicle != 0xFFFF && localSeat > 0 && localSeat != 0xFF && controllable && !dead && !spectating && localAction != 24)
	{
		if (hDown && !hDriveByHeld)
		{
			const int32_t ped = localPed();
			if (!localDriveBy)
			{
				int32_t weapon = 0;
				game::command(0x0470, { ped, &weapon }); // GET_CURRENT_CHAR_WEAPON
				if (weapon >= 22 && weapon <= 33)
				{
					game::command(0x0713, { ped, -1, -1, 0.0f, 0.0f, 0.0f, 100.0f, 8, 1, 100 }); // TASK_DRIVE_BY
					localDriveBy = true;
				}
			}
			else
			{
				game::command(0x0687, { ped }); // CLEAR_CHAR_TASKS
				localDriveBy = false;
			}
		}
	}
	else if (localDriveBy)
	{
		localDriveBy = false;
	}
	hDriveByHeld = hDown;

	if (spawned && game::command(0x0118, { localPed() })) // IS_CHAR_DEAD
	{
		uint8_t reason = 255;
		uint8_t* killerEntity = nullptr;
		game::lastDamage(localPed(), reason, killerEntity);
		uint16_t killerId = 0xFFFF;
		if (killerEntity && (reason <= 46 || (reason >= 49 && reason <= 51)))
		{
			for (const uint16_t id : streamed)
			{
				uint8_t* rp = game::pedPtr(remotes[id].ped);
				if (rp && (rp == killerEntity || (remotes[id].seat == 0 && game::vehicleOf(rp) == killerEntity)))
				{
					killerId = id;
					break;
				}
			}
		}
		BitStream bs;
		bs.Write(reason);
		bs.Write(killerId);
		client.rpc(Rpc::Death, &bs);
		game::clearLastDamage(localPed());
		spawned = false, dead = true, deadAtMs = now;
		localVehicle = 0xFFFF, localSeat = 0xFF, pendingEnterVeh = 0xFFFF, pendingExitVeh = 0xFFFF;
	}
	else if (dead && now - deadAtMs >= 2500)
	{
		// SA-MP 0.3.7 2500 ms death timer: resurrect directly without SP Wasted/hospital flow.
		dead = false;
		deadAtMs = 0;
		localVehicle = 0xFFFF, localSeat = 0xFF, pendingEnterVeh = 0xFFFF, pendingExitVeh = 0xFFFF;
		gametext::clear(2);
		game::resurrectLocalPed(localPed(), { spawnInfo.pos.x, spawnInfo.pos.y, spawnInfo.pos.z }, spawnInfo.rotation);
		finishSpawn();
	}
	if (spawned && !dead)
	{
		const game::EnterExitTask task = game::enterExitVehicleTask(localPed());
		const uint16_t taskVid = task.vehicleHandle != -1 ? vehicles::idOf(task.vehicleHandle) : 0xFFFF;
		if ((task.kind == game::EnterExitTask::Kind::EnterDriver || task.kind == game::EnterExitTask::Kind::EnterPassenger)
			&& taskVid != 0xFFFF)
		{
			if (taskVid != pendingEnterVeh)
			{
				BitStream enter;
				enter.Write(taskVid);
				enter.Write(uint8_t(task.kind == game::EnterExitTask::Kind::EnterPassenger));
				client.rpc(Rpc::EnterVehicle, &enter);
				pendingEnterVeh = taskVid;
			}
		}
		else if (task.kind == game::EnterExitTask::Kind::Leave)
		{
			const uint16_t exitVid = taskVid != 0xFFFF ? taskVid : localVehicle;
			if (exitVid != 0xFFFF && exitVid != pendingExitVeh)
			{
				BitStream exitBs;
				exitBs.Write(exitVid);
				client.rpc(Rpc::ExitVehicle, &exitBs);
				pendingExitVeh = exitVid;
			}
		}
		else if (task.kind == game::EnterExitTask::Kind::None)
		{
			if (localVehicle == 0xFFFF)
				pendingEnterVeh = 0xFFFF;
			else
				pendingExitVeh = 0xFFFF;
		}
	}
	if (spawned)
	{
		if (drunkLevel > 0)
			--drunkLevel;
		if (!explicitDrunkVisual)
		{
			const int32_t visual = drunkLevel > 2000 ? std::clamp((drunkLevel - 2000) / 50, 1, 255) : 0;
			if (visual != appliedDrunkVisual)
				appliedDrunkVisual = visual, game::command(0x052C, { 0, visual }); // SET_PLAYER_DRUNKNESS
		}
		if (drunkLevel > 2000 && localVehicle != 0xFFFF && localSeat == 0)
		{
			if (uint8_t* v = game::vehiclePtr(vehicles::handleOf(localVehicle)))
			{
				const game::Vec* vel = game::moveSpeed(v);
				const float speed = std::hypot(vel->x, vel->y);
				if (speed > 0.05f)
				{
					const float strength = std::clamp(float(drunkLevel - 2000) / 10000.0f, 0.0f, 1.0f);
					game::turnSpeed(v)->z += std::sin(float(now) * 0.002f) * strength * std::min(speed, 0.35f) * 0.02f;
				}
			}
		}
	}
	if (spawned && now >= nextStats)
	{
		nextStats = now + 1000;
		int32_t money = 0;
		game::command(0x010B, { 0, &money }); // GET_SCORE
		if (money != lastMoney || drunkLevel != lastDrunkLevel)
		{
			lastMoney = money;
			lastDrunkLevel = drunkLevel;
			BitStream bs;
			bs.Write(uint8_t(Packet::StatsUpdate));
			bs.Write(money);
			bs.Write(drunkLevel);
			client.send(bs);
		}
	}
	if (spawned || spectating)
	{
		int32_t leftX = 0, leftY = 0, rightX = 0, rightY = 0;
		if (frameInput.active)
			game::command(0x0494, { 0, &leftX, &leftY, &rightX, &rightY });
		else
		{
			latchedKeys = 0, latchedAdditionalKey = 0;
			keyReleaseHold.reset();
		}
		const uint16_t curKeys = padKeys(rightX, rightY);
		const uint8_t curAddKey = spectating ? uint8_t(AdditionalKeyNone) : currentAdditionalKey();
		latchedKeys |= curKeys;
		if (curAddKey != AdditionalKeyNone)
			latchedAdditionalKey = curAddKey;
		uint16_t effKeys = curKeys | latchedKeys;
		uint8_t effAddKey = spectating ? uint8_t(AdditionalKeyNone) : (curAddKey ? curAddKey : latchedAdditionalKey);
		const ULONGLONG syncNow = GetTickCount64();
		if (frameInput.active)
			keyReleaseHold.apply(syncNow, effKeys, effAddKey);
		const int16_t curLeftX = int16_t(leftX);
		const int16_t curLeftY = int16_t(leftY);
		const bool keyChanged = shouldImmediateSync(
			spectating, localVehicle != 0xFFFF,
			effKeys, lastSentKeys,
			effAddKey, lastSentAdditionalKey,
			curLeftX, lastSentLeftX,
			curLeftY, lastSentLeftY);
		if (commandSentThisTick && !spectating)
		{
			nextSync = std::max(nextSync, syncNow + optimumSendRate(localVehicle == 0xFFFF ? onFootRate : inCarRate));
		}
		else if (keyChanged || syncNow >= nextSync)
		{
			const uint32_t sendRate = optimumSendRate(spectating || localVehicle == 0xFFFF ? onFootRate : inCarRate);
			nextSync = syncNow + sendRate;
			spectating ? sendSpectatorSync(effKeys, leftX, leftY) : sendSync(effKeys, effAddKey, leftX, leftY);
			const uint8_t sentAddKey = spectating ? uint8_t(AdditionalKeyNone) : effAddKey;
			if (frameInput.active)
				keyReleaseHold.onSent(syncNow, std::max<uint64_t>(50, sendRate), effKeys, lastSentKeys, sentAddKey, lastSentAdditionalKey);
			lastSentKeys = effKeys;
			lastSentAdditionalKey = sentAddKey;
			lastSentLeftX = (spectating || localVehicle != 0xFFFF) ? int16_t(0) : curLeftX;
			lastSentLeftY = (spectating || localVehicle != 0xFFFF) ? int16_t(0) : curLeftY;
			latchedKeys = 0;
			latchedAdditionalKey = 0;
		}
	}
	if (localId != 0xFFFF)
	{
		if (spawned)
		{
			Vec3 localPos;
			game::command(0x00A0, { localPed(), &localPos.x, &localPos.y, &localPos.z });
			vehicles::tick(localVehicle, localSeat, localPos, [](const Vec3& pos, float dSq) {
				for (const uint16_t id : streamed)
				{
					Vec3 p;
					game::command(0x00A0, { remotes[id].ped, &p.x, &p.y, &p.z });
					const float dx = p.x - pos.x, dy = p.y - pos.y, dz = p.z - pos.z;
					if (dx * dx + dy * dy + dz * dz < dSq)
						return true;
				}
				return false;
			});
		}
		else
		{
			// Keep polling pending vehicle spawns while spectating or in class selection without emitting unoccupied sync.
			vehicles::tick(0xFFFF, 0xFF, Vec3 {}, [](const Vec3&, float) { return true; });
		}
	}
	if (spawned)
	{
		int32_t interior = 0;
		game::command(0x077E, { &interior }); // GET_AREA_VISIBLE
		if (uint8_t(interior) != lastInterior)
		{
			lastInterior = uint8_t(interior);
			world::setInterior(lastInterior);
			map_cache::notifyInteriorChange(lastInterior, now);
			BitStream bs;
			bs.Write(lastInterior);
			client.rpc(Rpc::InteriorChange, &bs);
		}
		if (!allowInteriorWeapons && lastInterior != 0 && !dead)
		{
			int32_t curWeapon = 0;
			game::command(0x0470, { localPed(), &curWeapon }); // GET_CURRENT_CHAR_WEAPON
			if (curWeapon != 0)
				game::command(0x01B9, { localPed(), 0 }); // SET_CURRENT_CHAR_WEAPON (fist)
		}
	}
	game::setVehicleCollisionsDisabled(vehicleCollisionsDisabled,
		vehicleCollisionsDisabled && spawned ? game::pedPtr(localPed()) : nullptr,
		vehicleCollisionsDisabled && spawned && localVehicle != 0xFFFF ? game::vehiclePtr(vehicles::handleOf(localVehicle)) : nullptr);
}

void bridgeTick()
{
	if (!spawned)
		return;
	int32_t handle = -1;
	game::Vec raw{};
	if (!game::waypoint(handle, raw))
	{
		lastWaypointHandle = -1;
		return;
	}
	if (handle == lastWaypointHandle && raw.x == lastWaypointPos.x && raw.y == lastWaypointPos.y)
		return;
	lastWaypointHandle = handle;
	lastWaypointPos = { raw.x, raw.y, raw.z };
	Vec3 pos = lastWaypointPos;
	if (pos.z == 0.0f)
		game::command(0x02CE, { pos.x, pos.y, 1000.0f, &pos.z }); // GET_GROUND_Z_FOR_3D_COORD
	log("waypoint handle 0x%X pos %.2f %.2f %.2f", handle, pos.x, pos.y, pos.z);
	BitStream bs;
	bs.Write(pos.x);
	bs.Write(pos.y);
	bs.Write(pos.z);
	client.rpc(Rpc::MapMarker, &bs);
}
}
