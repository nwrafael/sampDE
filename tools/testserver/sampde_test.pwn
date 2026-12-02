#include <open.mp>

main() {}

forward Report();
public Report()
{
	new Float:x, Float:y, Float:z, Float:hp, name[MAX_PLAYER_NAME];
	for (new i = 0; i < MAX_PLAYERS; i++)
	{
		if (!IsPlayerConnected(i) || GetPlayerState(i) == PLAYER_STATE_NONE) continue;
		GetPlayerPos(i, x, y, z);
		GetPlayerHealth(i, hp);
		GetPlayerName(i, name, sizeof(name));
		new KEY:keys, ud, lr, Float:vx, Float:vy, Float:vz;
		GetPlayerKeys(i, keys, ud, lr);
		GetPlayerVelocity(i, vx, vy, vz);
		printf("[test] pos %d %s %.2f %.2f %.2f hp %.1f state %d anim %d flags 0x%x keys %d ud %d lr %d vel %.3f %.3f %.3f",
			i, name, x, y, z, hp, GetPlayerState(i), GetPlayerAnimationIndex(i), GetPlayerAnimationFlags(i), _:keys, ud, lr, vx, vy, vz);
	}
}

public OnGameModeInit()
{
	SetGameModeText("sampDE test");
	// Las Venturas airport apron: flat for 10 m around, so sync tests are not skewed by terrain.
	AddPlayerClass(0, 1477.0, 1230.0, 10.82, 0.0, WEAPON_FIST, 0, WEAPON_FIST, 0, WEAPON_FIST, 0);
	AddPlayerClass(105, 1477.0, 1230.0, 10.82, 0.0, WEAPON_FIST, 0, WEAPON_FIST, 0, WEAPON_FIST, 0);
	AddPlayerClass(280, 1477.0, 1230.0, 10.82, 0.0, WEAPON_FIST, 0, WEAPON_FIST, 0, WEAPON_FIST, 0);
	SetTimer("Report", 2000, true);
	// Streamed-in CreateObject (RPC 44) with embedded material text.
	new streamMat = CreateObject(1271, 1488.0, 1246.0, 11.2, 0.0, 0.0, 0.0);
	SetObjectMaterialText(streamMat, "{FFFF00}RPC 44\n{FFFFFF}Streamed", 0, OBJECT_MATERIAL_SIZE_256x128, "Arial", 28, true, 0xFFFFFFFF, 0xFF202060, OBJECT_MATERIAL_TEXT_ALIGN_CENTER);
	return 1;
}

new bool:camTargetOn[MAX_PLAYERS];
new camLastObj[MAX_PLAYERS] = { INVALID_OBJECT_ID, ... };
new camLastVeh[MAX_PLAYERS] = { INVALID_VEHICLE_ID, ... };
new camLastPlayer[MAX_PLAYERS] = { INVALID_PLAYER_ID, ... };
new camLastActor[MAX_PLAYERS] = { INVALID_ACTOR_ID, ... };
new camTargetObj = INVALID_OBJECT_ID, camTargetVeh = INVALID_VEHICLE_ID, camTargetActor = INVALID_ACTOR_ID;
new stateLastDrunk[MAX_PLAYERS], SPECIAL_ACTION:stateLastAction[MAX_PLAYERS];

public OnPlayerConnect(playerid)
{
	camTargetOn[playerid] = false;
	camLastObj[playerid] = INVALID_OBJECT_ID;
	camLastVeh[playerid] = INVALID_VEHICLE_ID;
	camLastPlayer[playerid] = INVALID_PLAYER_ID;
	camLastActor[playerid] = INVALID_ACTOR_ID;
	stateLastDrunk[playerid] = 0;
	stateLastAction[playerid] = SPECIAL_ACTION_NONE;
	new name[MAX_PLAYER_NAME];
	GetPlayerName(playerid, name, sizeof(name));
	printf("[test] connect %d %s", playerid, name);
	SendClientMessage(playerid, 0xFFFFFFFF, "Welcome to the sampDE test server.");
	return 1;
}

public OnPlayerDisconnect(playerid, reason)
{
	camTargetOn[playerid] = false;
	printf("[test] disconnect %d reason %d", playerid, reason);
	return 1;
}

public OnPlayerRequestClass(playerid, classid)
{
	printf("[test] request class %d %d", playerid, classid);
	// Class 0 keeps the client's default preview; the others are staged like typical gamemodes do.
	if (classid > 0)
	{
		SetPlayerPos(playerid, 1480.0, 1240.0, 10.82);
		SetPlayerFacingAngle(playerid, 180.0);
		SetPlayerCameraPos(playerid, 1480.0, 1235.0, 11.6);
		SetPlayerCameraLookAt(playerid, 1480.0, 1240.0, 11.0);
	}
	return 1;
}

public OnPlayerSpawn(playerid)
{
	printf("[test] spawn %d", playerid);
	return 1;
}

public OnPlayerText(playerid, text[])
{
	printf("[test] text %d %s", playerid, text);
	return 1;
}

// /rpctest [id]: applies player RPCs one by one and checks what the client syncs back.
new rpcTarget, rpcStep, rpcTimer;

Check(const name[], bool:ok, Float:a, Float:b = 0.0, Float:c = 0.0)
{
	printf("[rpctest] %s %s %.2f %.2f %.2f", ok ? ("ok") : ("FAIL"), name, a, b, c);
}

forward RpcStep();
public RpcStep()
{
	new p = rpcTarget, Float:x, Float:y, Float:z, Float:v;
	GetPlayerPos(p, x, y, z);
	switch (rpcStep++)
	{
		case 0: SetPlayerPos(p, 1482.0, 1236.0, 10.82);
		case 1:
		{
			Check("SetPlayerPos", floatabs(x - 1482.0) < 1.0 && floatabs(y - 1236.0) < 1.0 && floatabs(z - 10.82) < 1.0, x, y, z);
			SetPlayerPosFindZ(p, 1472.0, 1224.0, 60.0);
		}
		case 2:
		{
			Check("SetPlayerPosFindZ", floatabs(x - 1472.0) < 1.0 && floatabs(y - 1224.0) < 1.0 && floatabs(z - 10.82) < 1.0, x, y, z);
			SetPlayerHealth(p, 50.0);
		}
		case 3:
		{
			GetPlayerHealth(p, v);
			Check("SetPlayerHealth", floatabs(v - 50.0) < 1.0, v);
			SetPlayerArmour(p, 75.0);
		}
		case 4:
		{
			GetPlayerArmour(p, v);
			Check("SetPlayerArmour up", floatabs(v - 75.0) < 1.0, v);
			SetPlayerArmour(p, 20.0);
		}
		case 5:
		{
			GetPlayerArmour(p, v);
			Check("SetPlayerArmour down", floatabs(v - 20.0) < 1.0, v);
			SetPlayerFacingAngle(p, 90.0);
		}
		case 6:
		{
			GetPlayerFacingAngle(p, v);
			Check("SetPlayerFacingAngle", floatabs(v - 90.0) < 5.0, v);
			SetPlayerHealth(p, 100.0);
			SetPlayerArmour(p, 0.0);
			SetCameraBehindPlayer(p);
			KillTimer(rpcTimer);
			print("[rpctest] done");
		}
	}
}

new worldObject = INVALID_OBJECT_ID, worldPickups[2] = { -1, -1 }, testGangZones[3] = { INVALID_GANG_ZONE, INVALID_GANG_ZONE, INVALID_GANG_ZONE }, testActor = INVALID_ACTOR_ID;
new attachVeh = INVALID_VEHICLE_ID, attachObjs[4] = { INVALID_OBJECT_ID, INVALID_OBJECT_ID, INVALID_OBJECT_ID, INVALID_OBJECT_ID };
new Text:testGlobalTD[8] = { INVALID_TEXT_DRAW, ... }, Text:previewTD = INVALID_TEXT_DRAW, PlayerText:testPlayerTD[MAX_PLAYERS] = { INVALID_PLAYER_TEXT_DRAW, ... }, PlayerText:testPlayerSelectTD[MAX_PLAYERS] = { INVALID_PLAYER_TEXT_DRAW, ... }, tdTimer = -1, tdTick;
new Menu:testMenu = INVALID_MENU;
new camObj = INVALID_OBJECT_ID;
new selObjs[2] = { INVALID_OBJECT_ID, INVALID_OBJECT_ID };
new editObj = INVALID_OBJECT_ID, editPObj = INVALID_OBJECT_ID;
new vtestCar, vtestDmgCar, vtestTruck, vtestTrailer, botTruck, botTrailer, unoccLogs, trailerLogs;

forward TdUpdate(playerid);
public TdUpdate(playerid)
{
	tdTick++;
	new buf[64];
	format(buf, sizeof(buf), "Player TD tick: ~y~%d", tdTick);
	if (IsPlayerConnected(playerid) && testPlayerTD[playerid] != INVALID_PLAYER_TEXT_DRAW)
		PlayerTextDrawSetString(playerid, testPlayerTD[playerid], buf);
	if (testGlobalTD[3] != INVALID_TEXT_DRAW)
	{
		format(buf, sizeof(buf), "Font3 ~g~Global %d", tdTick);
		TextDrawSetString(testGlobalTD[3], buf);
	}
}

forward VtestLaunch(playerid, vehicleid, Float:vx, Float:vy, Float:wz);
public VtestLaunch(playerid, vehicleid, Float:vx, Float:vy, Float:wz)
{
	SetVehicleVelocity(vehicleid, vx, vy, 0.02);
	if (wz != 0.0) SetVehicleAngularVelocity(vehicleid, 0.0, 0.0, wz);
	SetTimerEx("VtestCheckVel", 900, false, "dd", playerid, vehicleid);
}

forward VtestCheckVel(playerid, vehicleid);
public VtestCheckVel(playerid, vehicleid)
{
	new Float:vx, Float:vy, Float:vz;
	GetVehicleVelocity(vehicleid, vx, vy, vz);
	printf("[vtest] %s SetVehicleVelocity %.3f %.3f %.3f trailer %d", (floatabs(vx) + floatabs(vy) > 0.02) ? ("ok") : ("FAIL"), vx, vy, vz, GetVehicleTrailer(vehicleid));
}
new matObjs[4] = { INVALID_OBJECT_ID, INVALID_OBJECT_ID, INVALID_OBJECT_ID, INVALID_OBJECT_ID };

public OnPlayerCommandText(playerid, cmdtext[])
{
	if (!strcmp(cmdtext, "/rpctest", true, 8))
	{
		rpcTarget = cmdtext[8] ? strval(cmdtext[9]) : playerid;
		rpcStep = 0;
		rpcTimer = SetTimer("RpcStep", 1500, true);
		return 1;
	}
	if (!strcmp(cmdtext, "/stopaudio", true, 10) && (!cmdtext[10] || cmdtext[10] == ' '))
		return StopAudioStreamForPlayer(playerid), 1;
	if (!strcmp(cmdtext, "/audio ", true, 7))
	{
		new url[128], p = 7, sp, Float:x, Float:y, Float:z, Float:dist, bool:usePos;
		while (cmdtext[p] == ' ') p++;
		sp = strfind(cmdtext, " ", false, p);
		if (sp == -1)
			strmid(url, cmdtext, p, strlen(cmdtext));
		else
		{
			strmid(url, cmdtext, p, sp);
			p = sp + 1;
			while (cmdtext[p] == ' ') p++;
			x = floatstr(cmdtext[p]);
			if ((sp = strfind(cmdtext, " ", false, p)) != -1)
			{
				p = sp + 1;
				while (cmdtext[p] == ' ') p++;
				y = floatstr(cmdtext[p]);
				if ((sp = strfind(cmdtext, " ", false, p)) != -1)
				{
					p = sp + 1;
					while (cmdtext[p] == ' ') p++;
					z = floatstr(cmdtext[p]);
					if ((sp = strfind(cmdtext, " ", false, p)) != -1)
					{
						p = sp + 1;
						while (cmdtext[p] == ' ') p++;
						dist = floatstr(cmdtext[p]);
						usePos = true;
					}
				}
			}
		}
		return PlayAudioStreamForPlayer(playerid, url, x, y, z, dist, usePos), 1;
	}
	// Optional trailing player id applies the command to someone else (the bot drives the game client this way).
	new arg = strval(cmdtext[strfind(cmdtext, " ") + 1]), target = playerid;
	new space2 = strfind(cmdtext, " ", false, strfind(cmdtext, " ") + 1);
	if (space2 != -1) target = strval(cmdtext[space2 + 1]);
	if (!strcmp(cmdtext, "/skin ", true, 6)) return SetPlayerSkin(target, arg), 1;
	if (!strcmp(cmdtext, "/botskin ", true, 9))
	{
		for (new i = 0; i < MAX_PLAYERS; i++)
			if (i != playerid && IsPlayerConnected(i)) SetPlayerSkin(i, arg);
		return 1;
	}
	if (!strcmp(cmdtext, "/int ", true, 5)) return SetPlayerInterior(target, arg), 1;
	if (!strcmp(cmdtext, "/vtest", true, 6) && (!cmdtext[6] || cmdtext[6] == ' '))
	{
		new step = cmdtext[6] ? arg : 0;
		new Float:x, Float:y, Float:z, Float:a;
		GetPlayerPos(target, x, y, z);
		GetPlayerFacingAngle(target, a);
		new Float:fx = -floatsin(a, degrees), Float:fy = floatcos(a, degrees);
		new Float:rx = fy, Float:ry = -fx;
		if (step == 0)
		{
			if (IsValidVehicle(vtestCar)) DestroyVehicle(vtestCar);
			if (IsValidVehicle(vtestDmgCar)) DestroyVehicle(vtestDmgCar);
			vtestCar = CreateVehicle(560, x + fx * 7.5 - rx * 2.6, y + fy * 7.5 - ry * 2.6, z, a + 32.0, 1, 1, -1);
			ChangeVehiclePaintjob(vtestCar, 0);
			AddVehicleComponent(vtestCar, 1138); // Alien spoiler
			AddVehicleComponent(vtestCar, 1080); // Switch rims
			AddVehicleComponent(vtestCar, 1028); // Alien exhaust
			AddVehicleComponent(vtestCar, 1032); // Alien roof vent
			AddVehicleComponent(vtestCar, 1010); // Nitro 10x
			SetVehicleNumberPlate(vtestCar, "SAMPDE");
			LinkVehicleToInterior(vtestCar, GetPlayerInterior(target));
			SetVehicleParamsEx(vtestCar, VEHICLE_PARAMS_ON, VEHICLE_PARAMS_ON, VEHICLE_PARAMS_OFF, VEHICLE_PARAMS_OFF, VEHICLE_PARAMS_ON, VEHICLE_PARAMS_ON, VEHICLE_PARAMS_ON);

			vtestDmgCar = CreateVehicle(426, x + fx * 7.5 + rx * 2.8, y + fy * 7.5 + ry * 2.8, z, a + 205.0, 0, 0, -1);
			ChangeVehicleColours(vtestDmgCar, 3, 1);
			SetVehicleHealth(vtestDmgCar, 350.0);
			SetVehicleParamsEx(vtestDmgCar, VEHICLE_PARAMS_ON, VEHICLE_PARAMS_ON, VEHICLE_PARAMS_OFF, VEHICLE_PARAMS_OFF, VEHICLE_PARAMS_OFF, VEHICLE_PARAMS_OFF, VEHICLE_PARAMS_OFF);
			UpdateVehicleDamageStatus(vtestDmgCar, VEHICLE_PANEL_STATUS:0x03333333,
				CARDOOR_BONNET_DAMAGED | CARDOOR_BONNET_OPEN | CARDOOR_DRIVER_OPEN | CARDOOR_DRIVER_DAMAGED | CARDOOR_PASSENGER_MISSING,
				CARLIGHT_DRIVER_BROKEN, CARTYRE_FRONT_LEFT_POPPED | CARTYRE_REAR_LEFT_POPPED);
		}
		else if (step == 1 && IsValidVehicle(vtestCar))
		{
			RemoveVehicleComponent(vtestCar, 1138);
			ChangeVehiclePaintjob(vtestCar, 3);
			ChangeVehicleColours(vtestCar, 6, 0);
			SetVehicleNumberPlate(vtestCar, "{00FF00}M2RPC");
			SetVehicleParamsEx(vtestCar, VEHICLE_PARAMS_ON, VEHICLE_PARAMS_OFF, VEHICLE_PARAMS_ON, VEHICLE_PARAMS_ON, VEHICLE_PARAMS_OFF, VEHICLE_PARAMS_OFF, VEHICLE_PARAMS_OFF);
		}
		else if (step == 2 && IsValidVehicle(vtestCar))
		{
			unoccLogs = 0;
			SetVehiclePos(vtestCar, x + fx * 4.0, y + fy * 4.0, z + 0.3);
			SetVehicleZAngle(vtestCar, a);
			if (IsValidVehicle(vtestDmgCar))
			{
				SetVehiclePos(vtestDmgCar, x + fx * 13.0, y + fy * 13.0, z + 0.3);
				SetVehicleZAngle(vtestDmgCar, a + 90.0);
			}
			PutPlayerInVehicle(target, vtestCar, 0);
			SetTimerEx("VtestLaunch", 600, false, "ddfff", target, vtestCar, fx * 0.45, fy * 0.45, 0.0);
		}
		return 1;
	}
	if (!strcmp(cmdtext, "/vout", true, 5) && (!cmdtext[5] || cmdtext[5] == ' '))
	{
		if (cmdtext[5]) target = arg;
		return RemovePlayerFromVehicle(target), 1;
	}
	if (!strcmp(cmdtext, "/vseat ", true, 7))
	{
		if (!IsValidVehicle(vtestCar))
		{
			new Float:x, Float:y, Float:z, Float:a;
			GetPlayerPos(target, x, y, z);
			GetPlayerFacingAngle(target, a);
			vtestCar = CreateVehicle(560, x - floatsin(a, degrees) * 5.0, y + floatcos(a, degrees) * 5.0, z, a, 1, 1, -1);
		}
		PutPlayerInVehicle(target, vtestCar, arg);
		return 1;
	}
	if (!strcmp(cmdtext, "/botseat ", true, 9))
	{
		if (IsValidVehicle(vtestCar))
			for (new i = 0; i < MAX_PLAYERS; i++)
				if (i != playerid && IsPlayerConnected(i)) PutPlayerInVehicle(i, vtestCar, arg);
		return 1;
	}
	// No-argument commands: the optional id is the first word.
	if (strfind(cmdtext, " ") != -1) target = arg;
	if (!strcmp(cmdtext, "/freeze", true, 7)) return TogglePlayerControllable(target, false), 1;
	if (!strcmp(cmdtext, "/unfreeze", true, 9)) return TogglePlayerControllable(target, true), 1;
	if (!strcmp(cmdtext, "/camback", true, 8)) return SetCameraBehindPlayer(target), 1;
	if (!strcmp(cmdtext, "/kill", true, 5)) return SetPlayerHealth(target, 0.0), 1;
	if (!strcmp(cmdtext, "/fall", true, 5) && (!cmdtext[5] || cmdtext[5] == ' '))
	{
		new Float:x, Float:y, Float:z;
		GetPlayerPos(target, x, y, z);
		SetPlayerPos(target, x, y, z + 12.0);
		return 1;
	}
	if (!strcmp(cmdtext, "/gun", true, 4) && (!cmdtext[4] || cmdtext[4] == ' '))
	{
		if (cmdtext[4] && arg)
			return GivePlayerWeapon(playerid, WEAPON:arg, 50), 1;
		GivePlayerWeapon(playerid, WEAPON_DEAGLE, 50);
		GivePlayerWeapon(playerid, WEAPON_M4, 50);
		return 1;
	}
	if (!strcmp(cmdtext, "/crime", true, 6)) return PlayCrimeReportForPlayer(playerid, target, cmdtext[6] && arg ? arg : 16), 1;
	if (!strcmp(cmdtext, "/anim", true, 5)) return ApplyAnimation(target, "PED", "WALK_DRUNK", 4.1, true, true, true, false, 0, SYNC_ALL), 1;
	if (!strcmp(cmdtext, "/stopanim", true, 9)) return ClearAnimations(target, SYNC_ALL), 1;
	if (!strcmp(cmdtext, "/classsel", true, 9)) return ForceClassSelection(target), SetPlayerHealth(target, 0.0), 1;
	if (!strcmp(cmdtext, "/money", true, 6))
	{
		new msg[32];
		format(msg, sizeof(msg), "money %d", GetPlayerMoney(target));
		return SendClientMessage(playerid, 0xFFFF00FF, msg), 1;
	}
	if (!strcmp(cmdtext, "/car", true, 4))
	{
		new Float:x, Float:y, Float:z, Float:a;
		GetPlayerPos(playerid, x, y, z);
		GetPlayerFacingAngle(playerid, a);
		CreateVehicle(arg ? arg : 411, x - floatsin(a, degrees) * 6, y + floatcos(a, degrees) * 6, z, a + 90.0, 1, 1, -1);
		return 1;
	}
	if (!strcmp(cmdtext, "/far", true, 4) && (!cmdtext[4] || cmdtext[4] == ' '))
	{
		if (cmdtext[4]) target = arg;
		return SetPlayerPos(target, 2065.0, 1007.8, 10.67), 1;
	}
	if (!strcmp(cmdtext, "/botcar", true, 7))
	{
		for (new i = 0; i < MAX_PLAYERS; i++)
		{
			if (i == playerid || !IsPlayerConnected(i)) continue;
			new Float:x, Float:y, Float:z;
			GetPlayerPos(i, x, y, z);
			new vid = CreateVehicle(411, x, y, z, 0.0, 3, 3, -1);
			PutPlayerInVehicle(i, vid, 0);
			new msg[48];
			format(msg, sizeof(msg), "Bot %d in vehicle %d.", i, vid);
			SendClientMessage(playerid, 0xFFFFFFFF, msg);
		}
		return 1;
	}
	if (!strcmp(cmdtext, "/vtruck", true, 7))
	{
		if (IsValidVehicle(vtestTruck)) DestroyVehicle(vtestTruck);
		if (IsValidVehicle(vtestTrailer)) DestroyVehicle(vtestTrailer);
		new Float:x, Float:y, Float:z, Float:a;
		GetPlayerPos(target, x, y, z);
		GetPlayerFacingAngle(target, a);
		new Float:fx = -floatsin(a, degrees), Float:fy = floatcos(a, degrees);
		trailerLogs = 0;
		vtestTruck = CreateVehicle(515, x + fx * 6.0, y + fy * 6.0, z + 0.5, a, 1, 3, -1);
		vtestTrailer = CreateVehicle(584, x - fx * 4.0, y - fy * 4.0, z + 0.5, a, 1, 1, -1);
		PutPlayerInVehicle(target, vtestTruck, 0);
		AttachTrailerToVehicle(vtestTrailer, vtestTruck);
		SetTimerEx("VtestLaunch", 700, false, "ddfff", target, vtestTruck, fx * 0.28, fy * 0.28, 0.02);
		return 1;
	}
	if (!strcmp(cmdtext, "/bottruck", true, 9))
	{
		if (IsValidVehicle(botTruck)) DestroyVehicle(botTruck);
		if (IsValidVehicle(botTrailer)) DestroyVehicle(botTrailer);
		trailerLogs = 0;
		for (new i = 0; i < MAX_PLAYERS; i++)
		{
			if (i == playerid || !IsPlayerConnected(i)) continue;
			new Float:x, Float:y, Float:z;
			GetPlayerPos(i, x, y, z);
			botTruck = CreateVehicle(515, x, y, z + 0.5, 0.0, 0, 1, -1);
			botTrailer = CreateVehicle(584, x, y - 9.0, z + 0.5, 0.0, 1, 1, -1);
			PutPlayerInVehicle(i, botTruck, 0);
			AttachTrailerToVehicle(botTrailer, botTruck);
			break;
		}
		return 1;
	}
	if (!strcmp(cmdtext, "/botdetach", true, 10))
	{
		if (IsValidVehicle(botTruck)) DetachTrailerFromVehicle(botTruck);
		return 1;
	}
	if (!strcmp(cmdtext, "/vunocc", true, 7))
	{
		new Float:x, Float:y, Float:z, Float:a;
		GetPlayerPos(target, x, y, z);
		GetPlayerFacingAngle(target, a);
		unoccLogs = 0;
		CreateVehicle(411, x - floatsin(a, degrees) * 7.0, y + floatcos(a, degrees) * 7.0, z + 2.5, a + 45.0, 6, 1, -1);
		return 1;
	}
	if (!strcmp(cmdtext, "/botunocc", true, 9))
	{
		unoccLogs = 0;
		new Float:x, Float:y, Float:z;
		GetPlayerPos(playerid, x, y, z);
		CreateVehicle(429, x + 2.0, y, z, 0.0, 6, 0, -1);
		return 1;
	}
	if (!strcmp(cmdtext, "/dlg", true, 4))
	{
		switch (arg)
		{
			case 0: ShowPlayerDialog(playerid, 100, DIALOG_STYLE_MSGBOX, "Welcome", "{FFFFFF}Hello {00FF00}sampDE{FFFFFF}!\nSecond line of the body.", "OK", "Close");
			case 1: ShowPlayerDialog(playerid, 101, DIALOG_STYLE_INPUT, "Login", "Enter your {FFFF00}nickname{A9C4E4}:", "Login", "Cancel");
			case 2: ShowPlayerDialog(playerid, 102, DIALOG_STYLE_LIST, "Weapons", "Desert Eagle\n{FF0000}Shotgun\nM4\nSniper Rifle", "Select", "Cancel");
			case 3: ShowPlayerDialog(playerid, 103, DIALOG_STYLE_PASSWORD, "Register", "Choose a password:", "Register", "");
			case 4: ShowPlayerDialog(playerid, 104, DIALOG_STYLE_TABLIST, "Shop", "Deagle\t$5000\t100\nSawnoff\t$5000\t100\nPistol\t$1000\t50", "Buy", "Cancel");
			default: ShowPlayerDialog(playerid, 105, DIALOG_STYLE_TABLIST_HEADERS, "Players", "Name\tScore\tPing\nsampde_test\t10\t20\nwalker\t5\t40", "OK", "");
		}
		return 1;
	}
	if (!strcmp(cmdtext, "/watch", true, 6))
	{
		// Camera over the bot's driving circle (radius 20 around the class 0 spawn).
		SetPlayerCameraPos(playerid, 1477.0, 1195.0, 35.0);
		SetPlayerCameraLookAt(playerid, 1477.0, 1230.0, 10.8, CAMERA_CUT);
		return 1;
	}
	if (!strcmp(cmdtext, "/labels", true, 7))
	{
		// A world label in front of the player, one on the bot and one on a car; the bot gets armour and a chat bubble.
		new Float:x, Float:y, Float:z, Float:a;
		GetPlayerPos(playerid, x, y, z);
		GetPlayerFacingAngle(playerid, a);
		Create3DTextLabel("{FFFF00}World label\n{FFFFFF}second {00FF00}line", 0xFFFFFFFF, x - floatsin(a, degrees) * 5, y + floatcos(a, degrees) * 5, z + 0.5, 40.0, 0, false);
		new car = CreateVehicle(411, x - floatsin(a + 30.0, degrees) * 10, y + floatcos(a + 30.0, degrees) * 10, z, a, 1, 1, -1);
		Attach3DTextLabelToVehicle(Create3DTextLabel("Car label", 0x00FFFFFF, 0.0, 0.0, 0.0, 40.0, 0, false), car, 0.0, 0.0, 1.5);
		for (new i = 0; i < MAX_PLAYERS; i++)
		{
			if (i == playerid || !IsPlayerConnected(i)) continue;
			Attach3DTextLabelToPlayer(Create3DTextLabel("Player label", 0xFF8000FF, 0.0, 0.0, 0.0, 40.0, 0, false), i, 0.0, 0.0, 0.6);
			SetPlayerArmour(i, 50.0), SetPlayerHealth(i, 70.0);
			SetPlayerChatBubble(i, "Hello from the {00FF00}bubble", 0xFFFFFFFF, 50.0, 60000);
		}
		return 1;
	}
	if (!strcmp(cmdtext, "/ptest", true, 6))
	{
		// Pickups with a "+" label at the same spot: projection check.
		new Float:x, Float:y, Float:z, Float:a;
		GetPlayerPos(playerid, x, y, z);
		GetPlayerFacingAngle(playerid, a);
		for (new i = -1; i <= 1; i++)
		{
			new Float:px = x - floatsin(a + i * 35.0, degrees) * 9, Float:py = y + floatcos(a + i * 35.0, degrees) * 9, Float:pz = z + (i == 0 ? 2.0 : 0.0);
			CreatePickup(1240, 1, px, py, pz, -1);
			Create3DTextLabel("+", 0xFF0000FF, px, py, pz, 40.0, 0, false);
		}
		return 1;
	}
	if (!strcmp(cmdtext, "/td", true, 3) && (!cmdtext[3] || cmdtext[3] == ' '))
	{
		if (tdTimer != -1) KillTimer(tdTimer), tdTimer = -1;
		for (new i = 0; i < sizeof(testGlobalTD); i++)
			if (testGlobalTD[i] != INVALID_TEXT_DRAW) TextDrawDestroy(testGlobalTD[i]), testGlobalTD[i] = INVALID_TEXT_DRAW;
		if (testPlayerTD[playerid] != INVALID_PLAYER_TEXT_DRAW)
			PlayerTextDrawDestroy(playerid, testPlayerTD[playerid]), testPlayerTD[playerid] = INVALID_PLAYER_TEXT_DRAW;
		if (testPlayerSelectTD[playerid] != INVALID_PLAYER_TEXT_DRAW)
			PlayerTextDrawDestroy(playerid, testPlayerSelectTD[playerid]), testPlayerSelectTD[playerid] = INVALID_PLAYER_TEXT_DRAW;
		if (!strcmp(cmdtext, "/td off", true))
			return CancelSelectTextDraw(playerid), SendClientMessage(playerid, 0xFFFFFFFF, "Textdraws hidden."), 1;

		// Font 0 (Gothic), centered with box.
		testGlobalTD[0] = TextDrawCreate(320.0, 40.0, "~y~Font 0 ~w~Center Box");
		TextDrawFont(testGlobalTD[0], TEXT_DRAW_FONT:0);
		TextDrawAlignment(testGlobalTD[0], TEXT_DRAW_ALIGN:2);
		TextDrawLetterSize(testGlobalTD[0], 0.55, 1.9);
		TextDrawTextSize(testGlobalTD[0], 20.0, 260.0);
		TextDrawUseBox(testGlobalTD[0], true);
		TextDrawBoxColour(testGlobalTD[0], 0x00000099);
		TextDrawSetOutline(testGlobalTD[0], 2);
		TextDrawSetShadow(testGlobalTD[0], 0);
		TextDrawShowForAll(testGlobalTD[0]);

		// Font 1 (Subtitles), left-aligned, wrapped box, ~x~ colours + ~n~.
		testGlobalTD[1] = TextDrawCreate(40.0, 120.0, "~r~Font 1 ~w~Left box wraps long lines cleanly~n~~g~Second line");
		TextDrawFont(testGlobalTD[1], TEXT_DRAW_FONT:1);
		TextDrawAlignment(testGlobalTD[1], TEXT_DRAW_ALIGN:1);
		TextDrawLetterSize(testGlobalTD[1], 0.42, 1.3);
		TextDrawTextSize(testGlobalTD[1], 240.0, 0.0);
		TextDrawUseBox(testGlobalTD[1], true);
		TextDrawBoxColour(testGlobalTD[1], 0x112244AA);
		TextDrawSetOutline(testGlobalTD[1], 1);
		TextDrawSetShadow(testGlobalTD[1], 0);
		TextDrawShowForAll(testGlobalTD[1]);

		// Font 2 (Menu), right-aligned, shadow=2, box.
		testGlobalTD[2] = TextDrawCreate(600.0, 120.0, "~b~~h~Font 2 Right~n~~w~Shadow 2");
		TextDrawFont(testGlobalTD[2], TEXT_DRAW_FONT:2);
		TextDrawAlignment(testGlobalTD[2], TEXT_DRAW_ALIGN:3);
		TextDrawLetterSize(testGlobalTD[2], 0.45, 1.4);
		TextDrawTextSize(testGlobalTD[2], 420.0, 0.0);
		TextDrawUseBox(testGlobalTD[2], true);
		TextDrawBoxColour(testGlobalTD[2], 0x220022AA);
		TextDrawSetOutline(testGlobalTD[2], 0);
		TextDrawSetShadow(testGlobalTD[2], 2);
		TextDrawShowForAll(testGlobalTD[2]);

		// Font 3 (Pricedown), global changing string via TextDrawSetString.
		testGlobalTD[3] = TextDrawCreate(40.0, 230.0, "Font3 ~g~Global 0");
		TextDrawFont(testGlobalTD[3], TEXT_DRAW_FONT:3);
		TextDrawLetterSize(testGlobalTD[3], 0.55, 1.8);
		TextDrawColour(testGlobalTD[3], 0xFFCC44FF);
		TextDrawSetOutline(testGlobalTD[3], 2);
		TextDrawShowForAll(testGlobalTD[3]);

		// Player textdraw: Font 1, centered, non-proportional, changing string via PlayerTextDrawSetString.
		testPlayerTD[playerid] = CreatePlayerTextDraw(playerid, 320.0, 310.0, "Player TD tick: ~y~0");
		PlayerTextDrawFont(playerid, testPlayerTD[playerid], TEXT_DRAW_FONT:1);
		PlayerTextDrawAlignment(playerid, testPlayerTD[playerid], TEXT_DRAW_ALIGN:2);
		PlayerTextDrawLetterSize(playerid, testPlayerTD[playerid], 0.45, 1.4);
		PlayerTextDrawTextSize(playerid, testPlayerTD[playerid], 20.0, 220.0);
		PlayerTextDrawUseBox(playerid, testPlayerTD[playerid], true);
		PlayerTextDrawBoxColour(playerid, testPlayerTD[playerid], 0x00440099);
		PlayerTextDrawSetProportional(playerid, testPlayerTD[playerid], false);
		PlayerTextDrawSetOutline(playerid, testPlayerTD[playerid], 1);
		PlayerTextDrawShow(playerid, testPlayerTD[playerid]);

		// Font 4 (Sprite): LD_SPAC:shoot (disambiguated TXD) + tinted selectable LD_SPAC:white button.
		testGlobalTD[4] = TextDrawCreate(460.0, 220.0, "LD_SPAC:shoot");
		TextDrawFont(testGlobalTD[4], TEXT_DRAW_FONT:4);
		TextDrawTextSize(testGlobalTD[4], 140.0, 90.0);
		TextDrawColour(testGlobalTD[4], 0xFFFFFFFF);
		TextDrawShowForAll(testGlobalTD[4]);

		testGlobalTD[5] = TextDrawCreate(460.0, 320.0, "LD_SPAC:white");
		TextDrawFont(testGlobalTD[5], TEXT_DRAW_FONT:4);
		TextDrawTextSize(testGlobalTD[5], 140.0, 22.0);
		TextDrawColour(testGlobalTD[5], 0x2288CCDD);
		TextDrawSetSelectable(testGlobalTD[5], true);
		TextDrawShowForAll(testGlobalTD[5]);

		// Clickable menu-like set (global boxed, player unboxed, close button).
		testGlobalTD[6] = TextDrawCreate(40.0, 350.0, "~w~Menu: ~g~Sprite / Action");
		TextDrawFont(testGlobalTD[6], TEXT_DRAW_FONT:1);
		TextDrawAlignment(testGlobalTD[6], TEXT_DRAW_ALIGN:1);
		TextDrawLetterSize(testGlobalTD[6], 0.42, 1.3);
		TextDrawTextSize(testGlobalTD[6], 240.0, 0.0);
		TextDrawUseBox(testGlobalTD[6], true);
		TextDrawBoxColour(testGlobalTD[6], 0x113311CC);
		TextDrawSetOutline(testGlobalTD[6], 1);
		TextDrawSetSelectable(testGlobalTD[6], true);
		TextDrawShowForAll(testGlobalTD[6]);

		testGlobalTD[7] = TextDrawCreate(40.0, 378.0, "~w~Close Menu");
		TextDrawFont(testGlobalTD[7], TEXT_DRAW_FONT:1);
		TextDrawAlignment(testGlobalTD[7], TEXT_DRAW_ALIGN:1);
		TextDrawLetterSize(testGlobalTD[7], 0.42, 1.3);
		TextDrawTextSize(testGlobalTD[7], 240.0, 0.0);
		TextDrawUseBox(testGlobalTD[7], true);
		TextDrawBoxColour(testGlobalTD[7], 0x441111CC);
		TextDrawSetOutline(testGlobalTD[7], 1);
		TextDrawSetSelectable(testGlobalTD[7], true);
		TextDrawShowForAll(testGlobalTD[7]);

		testPlayerSelectTD[playerid] = CreatePlayerTextDraw(playerid, 460.0, 355.0, "Player Selectable");
		PlayerTextDrawFont(playerid, testPlayerSelectTD[playerid], TEXT_DRAW_FONT:2);
		PlayerTextDrawLetterSize(playerid, testPlayerSelectTD[playerid], 0.38, 1.2);
		PlayerTextDrawColour(playerid, testPlayerSelectTD[playerid], 0xFFFFFFFF);
		PlayerTextDrawSetOutline(playerid, testPlayerSelectTD[playerid], 1);
		PlayerTextDrawSetSelectable(playerid, testPlayerSelectTD[playerid], true);
		PlayerTextDrawShow(playerid, testPlayerSelectTD[playerid]);

		SelectTextDraw(playerid, 0xFF8800FF);

		tdTick = 0;
		tdTimer = SetTimerEx("TdUpdate", 500, true, "d", playerid);
		return SendClientMessage(playerid, 0xFFFFFFFF, "Textdraws shown (/td off to hide)."), 1;
	}
	if (!strcmp(cmdtext, "/gt", true, 3) && (!cmdtext[3] || cmdtext[3] == ' '))
	{
		new s1 = strfind(cmdtext, " ");
		if (s1 == -1) return 1;
		new style = strval(cmdtext[s1 + 1]);
		new s2 = strfind(cmdtext, " ", false, s1 + 1);
		if (s2 == -1 || !cmdtext[s2 + 1]) HideGameTextForAll(style);
		else GameTextForAll(cmdtext[s2 + 1], 5000, style);
		return 1;
	}
	if (!strcmp(cmdtext, "/death", true, 6) && (!cmdtext[6] || cmdtext[6] == ' '))
	{
		new bot = INVALID_PLAYER_ID;
		for (new i = 0; i < MAX_PLAYERS; i++)
			if (i != playerid && IsPlayerConnected(i)) { bot = i; break; }
		SetPlayerColor(playerid, 0x33AA33FF);
		if (bot != INVALID_PLAYER_ID)
		{
			SetPlayerColor(bot, 0xFF4444FF);
			SendDeathMessage(playerid, bot, WEAPON_FIST);
			SendDeathMessage(playerid, bot, WEAPON_DEAGLE);
			SendDeathMessage(bot, playerid, WEAPON_M4);
			SendDeathMessage(INVALID_PLAYER_ID, bot, WEAPON_COLLISION);
			SendDeathMessage(playerid, bot, WEAPON_SNIPER);
			SendDeathMessage(bot, playerid, WEAPON:255);
		}
		else
		{
			SendDeathMessage(playerid, playerid, WEAPON_DEAGLE);
			SendDeathMessage(INVALID_PLAYER_ID, playerid, WEAPON_COLLISION);
			SendDeathMessage(INVALID_PLAYER_ID, playerid, WEAPON:255);
		}
		return 1;
	}
	if (!strcmp(cmdtext, "/world", true, 6))
	{
		WorldTest(target);
		return 1;
	}
	if (!strcmp(cmdtext, "/clearworld", true, 11))
	{
		DestroyObject(worldObject), DestroyPickup(worldPickups[0]), DestroyPickup(worldPickups[1]);
		RemovePlayerMapIcon(target, 0), DisablePlayerCheckpoint(target), DisablePlayerRaceCheckpoint(target);
		ResetPlayerMoney(target), ResetPlayerWeapons(target);
		return 1;
	}
	if (!strcmp(cmdtext, "/gz", true, 3) && (!cmdtext[3] || cmdtext[3] == ' '))
	{
		if (!strcmp(cmdtext, "/gz stop", true))
		{
			if (testGangZones[2] != INVALID_GANG_ZONE)
				GangZoneStopFlashForPlayer(playerid, testGangZones[2]);
			return 1;
		}
		if (!strcmp(cmdtext, "/gz off", true))
		{
			for (new i = 0; i < sizeof(testGangZones); i++)
			{
				if (testGangZones[i] != INVALID_GANG_ZONE)
				{
					GangZoneDestroy(testGangZones[i]);
					testGangZones[i] = INVALID_GANG_ZONE;
				}
			}
			return 1;
		}
		for (new i = 0; i < sizeof(testGangZones); i++)
			if (testGangZones[i] != INVALID_GANG_ZONE)
				GangZoneDestroy(testGangZones[i]);
		testGangZones[0] = GangZoneCreate(1400.0, 1150.0, 1500.0, 1250.0);
		testGangZones[1] = GangZoneCreate(1500.0, 1150.0, 1600.0, 1250.0);
		testGangZones[2] = GangZoneCreate(1400.0, 1250.0, 1550.0, 1380.0);
		GangZoneShowForPlayer(playerid, testGangZones[0], 0xFF000088);
		GangZoneShowForPlayer(playerid, testGangZones[1], 0x00FF0088);
		GangZoneShowForPlayer(playerid, testGangZones[2], 0x0088FF88);
		GangZoneFlashForPlayer(playerid, testGangZones[2], 0xFFFF00CC);
		SendClientMessage(playerid, 0xFFFFFFFF, "Gang zones created (/gz stop, /gz off).");
		return 1;
	}
	if (!strcmp(cmdtext, "/bounds", true, 7) && (!cmdtext[7] || cmdtext[7] == ' '))
	{
		if (!strcmp(cmdtext, "/bounds off", true))
		{
			SetPlayerWorldBounds(playerid, 20000.0, -20000.0, 20000.0, -20000.0);
			return SendClientMessage(playerid, 0xFFFFFFFF, "World bounds cleared."), 1;
		}
		new Float:x, Float:y, Float:z;
		GetPlayerPos(playerid, x, y, z);
		SetPlayerWorldBounds(playerid, x + 5.0, x - 5.0, y + 5.0, y - 5.0);
		return SendClientMessage(playerid, 0xFFFFFFFF, "World bounds set (+-5m around you; /bounds off to clear)."), 1;
	}
	if (!strcmp(cmdtext, "/gravity", true, 8) && (!cmdtext[8] || cmdtext[8] == ' '))
	{
		new Float:g = cmdtext[8] && cmdtext[9] ? floatstr(cmdtext[9]) : 0.002;
		SetPlayerGravity(playerid, g);
		new msg[48];
		format(msg, sizeof(msg), "Gravity set to %.4f", g);
		return SendClientMessage(playerid, 0xFFFFFFFF, msg), 1;
	}
	if (!strcmp(cmdtext, "/weather ", true, 9))
		return SetWeather(strval(cmdtext[9])), 1;
	if (!strcmp(cmdtext, "/time ", true, 6))
		return SetWorldTime(strval(cmdtext[6])), 1;
	if (!strcmp(cmdtext, "/clock ", true, 7))
		return TogglePlayerClock(playerid, strval(cmdtext[7]) != 0), 1;
	if (!strcmp(cmdtext, "/enex", true, 5))
	{
		SetPlayerPos(playerid, 2020.5, 1007.8, 10.82);
		SetPlayerFacingAngle(playerid, 270.0);
		return SendClientMessage(playerid, 0xFFFFFFFF, "Teleported to Four Dragons entrance."), 1;
	}
	if (!strcmp(cmdtext, "/fall", true, 5))
	{
		new Float:x, Float:y, Float:z;
		GetPlayerPos(playerid, x, y, z);
		SetPlayerPos(playerid, x, y, z + 60.0);
		return 1;
	}
	if (!strcmp(cmdtext, "/boom", true, 5))
	{
		new Float:x, Float:y, Float:z;
		GetPlayerPos(playerid, x, y, z);
		CreateExplosion(x, y, z, 2, 10.0);
		return 1;
	}
	if (!strcmp(cmdtext, "/actor", true, 6) && (!cmdtext[6] || cmdtext[6] == ' '))
	{
		if (!strcmp(cmdtext, "/actor off", true))
		{
			if (testActor != INVALID_ACTOR_ID)
				DestroyActor(testActor), testActor = INVALID_ACTOR_ID;
			return SendClientMessage(playerid, 0xFFFFFFFF, "Actor destroyed."), 1;
		}
		if (!strcmp(cmdtext, "/actor anim", true))
		{
			if (testActor != INVALID_ACTOR_ID)
				ApplyActorAnimation(testActor, "DANCING", "DAN_LOOP_A", 4.1, true, false, false, false, 0);
			return 1;
		}
		if (!strcmp(cmdtext, "/actor stop", true))
		{
			if (testActor != INVALID_ACTOR_ID)
				ClearActorAnimations(testActor);
			return 1;
		}
		if (!strcmp(cmdtext, "/actor pos", true))
		{
			if (testActor != INVALID_ACTOR_ID)
			{
				new Float:x, Float:y, Float:z, Float:a;
				GetPlayerPos(playerid, x, y, z);
				GetPlayerFacingAngle(playerid, a);
				SetActorPos(testActor, x - floatsin(a + 35.0, degrees) * 4.0, y + floatcos(a + 35.0, degrees) * 4.0, z);
			}
			return 1;
		}
		if (!strcmp(cmdtext, "/actor angle", true))
		{
			if (testActor != INVALID_ACTOR_ID)
				SetActorFacingAngle(testActor, 90.0);
			return 1;
		}
		if (!strcmp(cmdtext, "/actor hp ", true, 10))
		{
			if (testActor != INVALID_ACTOR_ID)
				SetActorHealth(testActor, floatstr(cmdtext[10]));
			return 1;
		}
		if (!strcmp(cmdtext, "/actor vuln", true))
		{
			if (testActor != INVALID_ACTOR_ID)
				SetActorInvulnerable(testActor, false);
			return SendClientMessage(playerid, 0xFFFFFFFF, "Actor vulnerable."), 1;
		}
		if (!strcmp(cmdtext, "/actor invuln", true))
		{
			if (testActor != INVALID_ACTOR_ID)
				SetActorInvulnerable(testActor, true);
			return SendClientMessage(playerid, 0xFFFFFFFF, "Actor invulnerable."), 1;
		}
		if (testActor != INVALID_ACTOR_ID)
			DestroyActor(testActor);
		new Float:x, Float:y, Float:z, Float:a;
		GetPlayerPos(playerid, x, y, z);
		GetPlayerFacingAngle(playerid, a);
		testActor = CreateActor(280, x - floatsin(a, degrees) * 4.0, y + floatcos(a, degrees) * 4.0, z, a + 180.0);
		return SendClientMessage(playerid, 0xFFFFFFFF, "Actor created (/actor anim|stop|pos|angle|hp|vuln|invuln|off)."), 1;
	}
	if (!strcmp(cmdtext, "/attach", true, 7) && (!cmdtext[7] || cmdtext[7] == ' '))
	{
		if (!strcmp(cmdtext, "/attach off", true))
		{
			for (new i = 0; i < 3; i++)
				RemovePlayerAttachedObject(playerid, i);
			for (new i = 0; i < sizeof(attachObjs); i++)
				if (attachObjs[i] != INVALID_OBJECT_ID) DestroyObject(attachObjs[i]), attachObjs[i] = INVALID_OBJECT_ID;
			if (attachVeh != INVALID_VEHICLE_ID)
				DestroyVehicle(attachVeh), attachVeh = INVALID_VEHICLE_ID;
			return SendClientMessage(playerid, 0xFFFFFFFF, "Attachments cleared."), 1;
		}
		for (new i = 0; i < sizeof(attachObjs); i++)
			if (attachObjs[i] != INVALID_OBJECT_ID) DestroyObject(attachObjs[i]), attachObjs[i] = INVALID_OBJECT_ID;
		if (attachVeh != INVALID_VEHICLE_ID)
			DestroyVehicle(attachVeh), attachVeh = INVALID_VEHICLE_ID;

		// Player bone attachments (RPC 113): cone on head, briefcase in right hand, money bag on spine.
		SetPlayerAttachedObject(playerid, 0, 1238, 2, 0.22, 0.0, 0.0, 0.0, 90.0, 0.0, 0.5, 0.5, 0.5);
		SetPlayerAttachedObject(playerid, 1, 1210, 6, 0.05, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 1.0);
		SetPlayerAttachedObject(playerid, 2, 1550, 1, 0.0, -0.18, 0.0, 0.0, 90.0, 0.0, 0.8, 0.8, 0.8);

		new Float:x, Float:y, Float:z, Float:a;
		GetPlayerPos(playerid, x, y, z);
		GetPlayerFacingAngle(playerid, a);
		new Float:fx = -floatsin(a, degrees), Float:fy = floatcos(a, degrees);

		// Vehicle attachment (CreateObject) + object-to-object + AttachObjectToPlayer (RPC 75).
		attachVeh = CreateVehicle(411, x + fx * 6.0, y + fy * 6.0, z, a + 90.0, 1, 1, -1);
		attachObjs[0] = CreateObject(1238, x, y, z, 0.0, 0.0, 0.0);
		AttachObjectToVehicle(attachObjs[0], attachVeh, 0.0, 0.0, 1.1, 0.0, 0.0, 0.0);
		attachObjs[1] = CreateObject(1271, x + fx * 3.5 + fy * 2.5, y + fy * 3.5 - fx * 2.5, z, 0.0, 0.0, a);
		attachObjs[2] = CreateObject(1238, x, y, z, 0.0, 0.0, 0.0);
		AttachObjectToObject(attachObjs[2], attachObjs[1], 0.0, 0.0, 0.85, 0.0, 0.0, 0.0, true);
		attachObjs[3] = CreateObject(1271, x, y, z, 0.0, 0.0, 0.0);
		AttachObjectToPlayer(attachObjs[3], playerid, 0.0, 1.1, 0.2, 0.0, 0.0, 0.0);
		return SendClientMessage(playerid, 0xFFFFFFFF, "Attached objects created (/attach off to clear)."), 1;
	}
	if (!strcmp(cmdtext, "/mat", true, 4) && (!cmdtext[4] || cmdtext[4] == ' '))
	{
		if (!strcmp(cmdtext, "/mat swap", true))
		{
			if (matObjs[0] == INVALID_OBJECT_ID)
				return SendClientMessage(playerid, 0xFFFFFFFF, "Run /mat first."), 1;
			// Exercises RPC 84 (SetObjectMaterial) on already-streamed objects and texture+color tinting.
			SetObjectMaterial(matObjs[0], 0, 1775, "cj_commercial", "cj_sprunk_front", 0xFFFF5555);
			SetObjectMaterialText(matObjs[2], "{00FF00}RPC 84\n{FFFFFF}Updated", 0, OBJECT_MATERIAL_SIZE_256x128, "Arial", 32, true, 0xFFFFFFFF, 0xFF301010, OBJECT_MATERIAL_TEXT_ALIGN_CENTER);
			return SendClientMessage(playerid, 0xFFFFFFFF, "Material objects updated via RPC 84."), 1;
		}
		for (new i = 0; i < sizeof(matObjs); i++)
			if (matObjs[i] != INVALID_OBJECT_ID) DestroyObject(matObjs[i]), matObjs[i] = INVALID_OBJECT_ID;
		if (!strcmp(cmdtext, "/mat off", true))
			return SendClientMessage(playerid, 0xFFFFFFFF, "Material objects cleared."), 1;

		new Float:x, Float:y, Float:z, Float:a;
		GetPlayerPos(playerid, x, y, z);
		GetPlayerFacingAngle(playerid, a);
		new Float:fx = -floatsin(a, degrees), Float:fy = floatcos(a, degrees);
		new Float:rx = fy, Float:ry = -fx;

		matObjs[0] = CreateObject(1271, x + fx * 4.5 - rx * 2.25, y + fy * 4.5 - ry * 2.25, z, 0.0, 0.0, a);
		SetObjectMaterial(matObjs[0], 0, 1775, "cj_commercial", "cj_sprunk_front", 0);

		matObjs[1] = CreateObject(1271, x + fx * 4.5 - rx * 0.75, y + fy * 4.5 - ry * 0.75, z, 0.0, 0.0, a);
		SetObjectMaterial(matObjs[1], 0, -1, "none", "none", 0xFF00AAFF);

		matObjs[2] = CreateObject(1271, x + fx * 4.5 + rx * 0.75, y + fy * 4.5 + ry * 0.75, z, 0.0, 0.0, a);
		SetObjectMaterialText(matObjs[2], "{FF4444}sampDE\n{FFFFFF}Opaque", 0, OBJECT_MATERIAL_SIZE_256x128, "Arial", 32, true, 0xFFFFFFFF, 0xFF102040, OBJECT_MATERIAL_TEXT_ALIGN_CENTER);

		matObjs[3] = CreateObject(1271, x + fx * 4.5 + rx * 2.25, y + fy * 4.5 + ry * 2.25, z, 0.0, 0.0, a);
		SetObjectMaterialText(matObjs[3], "TRANS", 0, OBJECT_MATERIAL_SIZE_256x128, "Arial", 36, true, 0xFF00FF00, 0x00000000, OBJECT_MATERIAL_TEXT_ALIGN_CENTER);
		return SendClientMessage(playerid, 0xFFFFFFFF, "Material objects created (/mat off to clear)."), 1;
	}
	if (!strcmp(cmdtext, "/obj ", true, 5))
	{
		new Float:x, Float:y, Float:z, Float:a;
		GetPlayerPos(playerid, x, y, z);
		GetPlayerFacingAngle(playerid, a);
		new m = arg ? arg : 1271;
		CreateObject(m, x - floatsin(a, degrees) * 4.0, y + floatcos(a, degrees) * 4.0, z, 0.0, 0.0, a);
		return SendClientMessage(playerid, 0xFFFFFFFF, "Object spawned."), 1;
	}
	if (!strcmp(cmdtext, "/selobj", true))
	{
		new Float:x, Float:y, Float:z, Float:a;
		GetPlayerPos(playerid, x, y, z);
		GetPlayerFacingAngle(playerid, a);
		new Float:fx = -floatsin(a, degrees), Float:fy = floatcos(a, degrees);
		if (selObjs[0] != INVALID_OBJECT_ID) DestroyObject(selObjs[0]);
		if (selObjs[1] != INVALID_OBJECT_ID) DestroyPlayerObject(playerid, selObjs[1]);
		selObjs[0] = CreateObject(1271, x + fx * 5.0 + fy * 1.5, y + fy * 5.0 - fx * 1.5, z - 0.5, 0.0, 0.0, a);
		selObjs[1] = CreatePlayerObject(playerid, 1238, x + fx * 5.0 - fy * 1.5, y + fy * 5.0 + fx * 1.5, z - 0.7, 0.0, 0.0, a);
		SelectObject(playerid);
		return SendClientMessage(playerid, 0xFFFFFFFF, "Select an object (Esc cancels)."), 1;
	}
	if (!strcmp(cmdtext, "/editobj", true) || !strcmp(cmdtext, "/editpobj", true))
	{
		new Float:x, Float:y, Float:z, Float:a;
		GetPlayerPos(playerid, x, y, z);
		GetPlayerFacingAngle(playerid, a);
		new Float:fx = -floatsin(a, degrees), Float:fy = floatcos(a, degrees);
		if (cmdtext[5] == 'p' || cmdtext[5] == 'P')
		{
			if (editPObj != INVALID_OBJECT_ID) DestroyPlayerObject(playerid, editPObj);
			editPObj = CreatePlayerObject(playerid, 1271, x + fx * 4.0, y + fy * 4.0, z - 0.5, 0.0, 0.0, a);
			EditPlayerObject(playerid, editPObj);
		}
		else
		{
			if (editObj != INVALID_OBJECT_ID) DestroyObject(editObj);
			editObj = CreateObject(1271, x + fx * 4.0, y + fy * 4.0, z - 0.5, 0.0, 0.0, a);
			EditObject(playerid, editObj);
		}
		return SendClientMessage(playerid, 0xFFFFFFFF, "Editing an object (Esc cancels)."), 1;
	}
	if (!strcmp(cmdtext, "/editatt", true))
	{
		if (!IsPlayerAttachedObjectSlotUsed(playerid, 0))
			SetPlayerAttachedObject(playerid, 0, 1238, 2, 0.22, 0.0, 0.0, 0.0, 90.0, 0.0, 0.5, 0.5, 0.5);
		EditAttachedObject(playerid, 0);
		return SendClientMessage(playerid, 0xFFFFFFFF, "Editing attached object 0 (Esc cancels)."), 1;
	}
	if (!strcmp(cmdtext, "/menu", true, 5) && (!cmdtext[5] || cmdtext[5] == ' '))
	{
		if (!strcmp(cmdtext, "/menu off", true))
		{
			if (testMenu != INVALID_MENU) HideMenuForPlayer(testMenu, playerid);
			return SendClientMessage(playerid, 0xFFFFFFFF, "Menu hidden."), 1;
		}
		if (testMenu != INVALID_MENU) DestroyMenu(testMenu), testMenu = INVALID_MENU;
		testMenu = CreateMenu("Ammu-Nation", 2, 160.0, 140.0, 160.0, 90.0);
		SetMenuColumnHeader(testMenu, 0, "Weapon");
		SetMenuColumnHeader(testMenu, 1, "Price");
		AddMenuItem(testMenu, 0, "Desert Eagle");
		AddMenuItem(testMenu, 1, "~g~$1200");
		AddMenuItem(testMenu, 0, "Shotgun");
		AddMenuItem(testMenu, 1, "~g~$600");
		AddMenuItem(testMenu, 0, "Minigun (Locked)");
		AddMenuItem(testMenu, 1, "$99999");
		DisableMenuRow(testMenu, 2);
		AddMenuItem(testMenu, 0, "SMG");
		AddMenuItem(testMenu, 1, "~g~$2000");
		ShowMenuForPlayer(testMenu, playerid);
		return 1;
	}
	if (!strcmp(cmdtext, "/rb", true, 3) && (!cmdtext[3] || cmdtext[3] == ' '))
	{
		if (!strcmp(cmdtext, "/rb prep", true))
		{
			SetPlayerPos(playerid, 2032.0, 1007.8, 10.82);
			SetPlayerFacingAngle(playerid, 90.0);
			SetCameraBehindPlayer(playerid);
			return SendClientMessage(playerid, 0xFFFFFFFF, "Moved outside Four Dragons (/rb to remove)."), 1;
		}
		new Float:r = cmdtext[3] && cmdtext[4] ? floatstr(cmdtext[4]) : 35.0;
		new Float:x, Float:y, Float:z, Float:a;
		GetPlayerPos(playerid, x, y, z);
		GetPlayerFacingAngle(playerid, a);
		new Float:fx = -floatsin(a, degrees), Float:fy = floatcos(a, degrees);
		RemoveBuildingForPlayer(playerid, -1, x + fx * 20.0, y + fy * 20.0, z + 2.0, r);
		new msg[64];
		format(msg, sizeof(msg), "Removed buildings within %.1fm ahead.", r);
		return SendClientMessage(playerid, 0xFFFFFFFF, msg), 1;
	}
	if (!strcmp(cmdtext, "/specoff", true))
	{
		TogglePlayerSpectating(playerid, false);
		return SendClientMessage(playerid, 0xFFFFFFFF, "Spectate off."), 1;
	}
	if (!strcmp(cmdtext, "/spec ", true, 6))
	{
		new p = 6, isVeh = 0;
		while (cmdtext[p] == ' ') p++;
		if (!strcmp(cmdtext[p], "vehicle ", true, 8))
			isVeh = 1, p += 8;
		else if (!strcmp(cmdtext[p], "player ", true, 7))
			p += 7;
		while (cmdtext[p] == ' ') p++;
		new specId = strval(cmdtext[p]), mode = 1;
		new sp = strfind(cmdtext, " ", false, p);
		if (sp != -1 && cmdtext[sp + 1]) mode = strval(cmdtext[sp + 1]);
		if (mode < 1 || mode > 3) mode = 1;
		if (isVeh)
		{
			if (!IsValidVehicle(specId))
				return SendClientMessage(playerid, 0xFF4444FF, "Invalid vehicle."), 1;
			if (mode == 2)
			{
				new Float:vx, Float:vy, Float:vz;
				GetVehiclePos(specId, vx, vy, vz);
				SetPlayerCameraPos(playerid, vx + 8.0, vy + 8.0, vz + 4.0);
			}
			TogglePlayerSpectating(playerid, true);
			PlayerSpectateVehicle(playerid, specId, SPECTATE_MODE:mode);
			new msg[64];
			format(msg, sizeof(msg), "Spectating vehicle %d (mode %d).", specId, mode);
			return SendClientMessage(playerid, 0xFFFFFFFF, msg), 1;
		}
		if (!IsPlayerConnected(specId))
			return SendClientMessage(playerid, 0xFF4444FF, "Player not connected."), 1;
		if (mode == 2)
		{
			new Float:tx, Float:ty, Float:tz;
			GetPlayerPos(specId, tx, ty, tz);
			SetPlayerCameraPos(playerid, tx + 8.0, ty + 8.0, tz + 4.0);
		}
		TogglePlayerSpectating(playerid, true);
		PlayerSpectatePlayer(playerid, specId, SPECTATE_MODE:mode);
		new msg[64];
		format(msg, sizeof(msg), "Spectating player %d (mode %d).", specId, mode);
		return SendClientMessage(playerid, 0xFFFFFFFF, msg), 1;
	}
	if (!strcmp(cmdtext, "/specveh ", true, 9))
	{
		new vid = strval(cmdtext[9]), mode = 1;
		new sp = strfind(cmdtext, " ", false, 9);
		if (sp != -1 && cmdtext[sp + 1]) mode = strval(cmdtext[sp + 1]);
		if (mode < 1 || mode > 3) mode = 1;
		if (!IsValidVehicle(vid))
			return SendClientMessage(playerid, 0xFF4444FF, "Invalid vehicle."), 1;
		if (mode == 2)
		{
			new Float:vx, Float:vy, Float:vz;
			GetVehiclePos(vid, vx, vy, vz);
			SetPlayerCameraPos(playerid, vx + 8.0, vy + 8.0, vz + 4.0);
		}
		TogglePlayerSpectating(playerid, true);
		PlayerSpectateVehicle(playerid, vid, SPECTATE_MODE:mode);
		new msg[64];
		format(msg, sizeof(msg), "Spectating vehicle %d (mode %d).", vid, mode);
		return SendClientMessage(playerid, 0xFFFFFFFF, msg), 1;
	}
	if (!strcmp(cmdtext, "/camobj", true, 7) && (!cmdtext[7] || cmdtext[7] == ' '))
	{
		if (camObj != INVALID_OBJECT_ID) DestroyObject(camObj), camObj = INVALID_OBJECT_ID;
		if (!strcmp(cmdtext, "/camobj off", true))
		{
			SetCameraBehindPlayer(playerid);
			return SendClientMessage(playerid, 0xFFFFFFFF, "Camera detached from object."), 1;
		}
		new Float:x, Float:y, Float:z, Float:a;
		GetPlayerPos(playerid, x, y, z);
		GetPlayerFacingAngle(playerid, a);
		new Float:fx = -floatsin(a, degrees), Float:fy = floatcos(a, degrees);
		camObj = CreateObject(1271, x + fx * 5.0, y + fy * 5.0, z + 3.0, 0.0, 0.0, a);
		MoveObject(camObj, x + fx * 20.0, y + fy * 20.0, z + 6.0, 2.5);
		AttachCameraToObject(playerid, camObj);
		return SendClientMessage(playerid, 0xFFFFFFFF, "Camera attached to moving object (/camobj off to reset)."), 1;
	}
	if (!strcmp(cmdtext, "/camtarget", true))
	{
		camTargetOn[playerid] = !camTargetOn[playerid];
		EnablePlayerCameraTarget(playerid, camTargetOn[playerid]);
		camLastObj[playerid] = INVALID_OBJECT_ID;
		camLastVeh[playerid] = INVALID_VEHICLE_ID;
		camLastPlayer[playerid] = INVALID_PLAYER_ID;
		camLastActor[playerid] = INVALID_ACTOR_ID;
		if (camTargetOn[playerid])
		{
			if (camTargetObj == INVALID_OBJECT_ID)
				camTargetObj = CreateObject(1271, 1474.0, 1236.0, 10.82, 0.0, 0.0, 0.0);
			if (camTargetVeh == INVALID_VEHICLE_ID)
				camTargetVeh = CreateVehicle(411, 1477.0, 1237.0, 10.82, 90.0, 1, 1, -1);
			if (camTargetActor == INVALID_ACTOR_ID)
				camTargetActor = CreateActor(280, 1480.0, 1236.0, 10.82, 180.0);
		}
		return SendClientMessage(playerid, 0xFFFFFFFF, camTargetOn[playerid] ? ("Camera target enabled.") : ("Camera target disabled.")), 1;
	}
	if (!strcmp(cmdtext, "/state ", true, 7))
	{
		new sp = strfind(cmdtext, " ", false, 7);
		if (sp == -1)
			return SendClientMessage(playerid, 0xFFAA00FF, "Usage: /state <drunk|wanted|style|skill|action> <value>"), 1;
		new kind[16], val = strval(cmdtext[sp + 1]);
		strmid(kind, cmdtext, 7, sp);
		new msg[64];
		if (!strcmp(kind, "drunk", true))
		{
			SetPlayerDrunkLevel(playerid, val);
			format(msg, sizeof(msg), "Drunk level set to %d", val);
		}
		else if (!strcmp(kind, "wanted", true))
		{
			SetPlayerWantedLevel(playerid, val);
			format(msg, sizeof(msg), "Wanted level set to %d", GetPlayerWantedLevel(playerid));
		}
		else if (!strcmp(kind, "style", true))
		{
			SetPlayerFightingStyle(playerid, FIGHT_STYLE:val);
			format(msg, sizeof(msg), "Fighting style set to %d", _:GetPlayerFightingStyle(playerid));
		}
		else if (!strcmp(kind, "skill", true))
		{
			new sp2 = strfind(cmdtext, " ", false, sp + 1);
			if (sp2 != -1)
				SetPlayerSkillLevel(playerid, WEAPONSKILL:val, strval(cmdtext[sp2 + 1]));
			else
				for (new s = 0; s < 11; s++)
					SetPlayerSkillLevel(playerid, WEAPONSKILL:s, val);
			format(msg, sizeof(msg), "Skill level set (%s)", cmdtext[sp + 1]);
		}
		else if (!strcmp(kind, "action", true))
		{
			SetPlayerSpecialAction(playerid, SPECIAL_ACTION:val);
			format(msg, sizeof(msg), "Special action set to %d", val);
		}
		else
			return SendClientMessage(playerid, 0xFFAA00FF, "Usage: /state <drunk|wanted|style|skill|action> <value>"), 1;
		printf("[state] %d %s %d", playerid, kind, val);
		return SendClientMessage(playerid, 0x00FF88FF, msg), 1;
	}
	if (!strcmp(cmdtext, "/misc ", true, 6))
	{
		new sp = strfind(cmdtext, " ", false, 6);
		if (sp == -1)
			return SendClientMessage(playerid, 0xFFAA00FF, "Usage: /misc <team|stunt|shop|nocol> <value>"), 1;
		new kind[16], val = strval(cmdtext[sp + 1]), msg[64];
		strmid(kind, cmdtext, 6, sp);
		if (!strcmp(kind, "team", true))
		{
			new sp2 = strfind(cmdtext, " ", false, sp + 1);
			new who = (sp2 != -1) ? strval(cmdtext[sp2 + 1]) : playerid;
			SetPlayerTeam(who, val);
			format(msg, sizeof(msg), "Player %d team set to %d", who, GetPlayerTeam(who));
		}
		else if (!strcmp(kind, "stunt", true))
		{
			EnableStuntBonusForPlayer(playerid, val != 0);
			format(msg, sizeof(msg), "Stunt bonus %s", (val != 0) ? ("enabled") : ("disabled"));
		}
		else if (!strcmp(kind, "shop", true))
		{
			new shop[32];
			strmid(shop, cmdtext, sp + 1, strlen(cmdtext));
			if (!strcmp(shop, "none", true) || !strcmp(shop, "-", true))
				shop[0] = '\0';
			SetPlayerShopName(playerid, shop);
			format(msg, sizeof(msg), "Shop name set to '%s'", shop);
		}
		else if (!strcmp(kind, "nocol", true))
		{
			DisableRemoteVehicleCollisions(playerid, val != 0);
			format(msg, sizeof(msg), "Vehicle collisions %s", (val != 0) ? ("disabled") : ("enabled"));
		}
		else
			return SendClientMessage(playerid, 0xFFAA00FF, "Usage: /misc <team|stunt|shop|nocol> <value>"), 1;
		printf("[misc] %d %s %s", playerid, kind, cmdtext[sp + 1]);
		return SendClientMessage(playerid, 0x00FF88FF, msg), 1;
	}
	if (!strcmp(cmdtext, "/gwd", true, 4) && (!cmdtext[4] || cmdtext[4] == ' '))
	{
		new who = (cmdtext[4] && cmdtext[5]) ? strval(cmdtext[5]) : playerid;
		new line[144], off = 0;
		for (new s = 0; s < 13; s++)
		{
			new WEAPON:wep, ammo;
			GetPlayerWeaponData(who, s, wep, ammo);
			printf("[gwd] player %d slot %d wep %d ammo %d", who, s, _:wep, ammo);
			if (_:wep != 0 || ammo != 0)
				off += format(line[off], sizeof(line) - off, "%d:%d/%d ", s, _:wep, ammo);
		}
		if (off == 0)
			format(line, sizeof(line), "gwd %d: empty", who);
		return SendClientMessage(playerid, 0x00FF88FF, line), 1;
	}
	if (!strcmp(cmdtext, "/aiminfo", true, 8) && (!cmdtext[8] || cmdtext[8] == ' '))
	{
		new who = (cmdtext[8] && cmdtext[9]) ? strval(cmdtext[9]) : playerid;
		new Float:fx, Float:fy, Float:fz, Float:cx, Float:cy, Float:cz;
		GetPlayerCameraFrontVector(who, fx, fy, fz);
		GetPlayerCameraPos(who, cx, cy, cz);
		new msg[144];
		format(msg, sizeof(msg), "aim %d mode %d ws %d zoom %.1f ar %.2f f(%.2f %.2f %.2f)",
			who, GetPlayerCameraMode(who), GetPlayerWeaponState(who), GetPlayerCameraZoom(who),
			GetPlayerCameraAspectRatio(who), fx, fy, fz);
		printf("[aim] %s pos %.2f %.2f %.2f tgt %d", msg, cx, cy, cz, GetPlayerTargetPlayer(who));
		return SendClientMessage(playerid, 0x00CCFFFF, msg), 1;
	}
	if (!strcmp(cmdtext, "/malpha ", true, 8))
	{
		new sp = strfind(cmdtext, " ", false, 8);
		if (sp == -1)
			return SendClientMessage(playerid, 0xFFAA00FF, "Usage: /malpha <id> <0|255>"), 1;
		new who = strval(cmdtext[8]), a = strval(cmdtext[sp + 1]);
		new col = a ? 0xFF2244FF : 0xFF224400;
		SetPlayerColor(who, col);
		printf("[marker] color %d -> %08x", who, col);
		return SendClientMessage(playerid, 0x00FF88FF, a ? "Marker visible (red)." : "Marker hidden (alpha 0)."), 1;
	}
	if (!strcmp(cmdtext, "/preview", true, 8) && (!cmdtext[8] || cmdtext[8] == ' '))
	{
		if (previewTD != INVALID_TEXT_DRAW)
			TextDrawDestroy(previewTD), previewTD = INVALID_TEXT_DRAW;
		if (!strcmp(cmdtext, "/preview off", true))
			return SendClientMessage(playerid, 0xFFFFFFFF, "Preview hidden."), 1;
		new sp = strfind(cmdtext, " ");
		new model = sp != -1 ? strval(cmdtext[sp + 1]) : 411;
		previewTD = TextDrawCreate(240.0, 140.0, "_");
		TextDrawFont(previewTD, TEXT_DRAW_FONT:5);
		TextDrawTextSize(previewTD, 160.0, 160.0);
		TextDrawUseBox(previewTD, true);
		TextDrawBoxColour(previewTD, 0x223344CC);
		TextDrawBackgroundColour(previewTD, 0x223344CC);
		TextDrawColour(previewTD, 0xFFFFFFFF);
		TextDrawSetPreviewModel(previewTD, model);
		TextDrawSetPreviewRot(previewTD, -15.0, 0.0, -35.0, 1.0);
		TextDrawSetPreviewVehCol(previewTD, 3, 1);
		TextDrawShowForAll(previewTD);
		new msg[64];
		format(msg, sizeof(msg), "Preview model %d shown (/preview off to hide).", model);
		return SendClientMessage(playerid, 0x00FF88FF, msg), 1;
	}
	if (!strcmp(cmdtext, "/slicetest", true))
	{
		static sliceObjs[4] = {INVALID_OBJECT_ID, ...};
		for (new i = 0; i < 4; i++)
		{
			if (sliceObjs[i] != INVALID_OBJECT_ID)
				DestroyObject(sliceObjs[i]);
			sliceObjs[i] = INVALID_OBJECT_ID;
		}
		new Float:x, Float:y, Float:z, Float:a;
		GetPlayerPos(playerid, x, y, z);
		GetPlayerFacingAngle(playerid, a);
		new Float:fx = -floatsin(a, degrees), Float:fy = floatcos(a, degrees);
		new Float:rx = fy, Float:ry = -fx;
		// 19377 wall025 (upright + flat platform), 18648 BlueNeonTube1, 19300 blankmodel
		sliceObjs[0] = CreateObject(19377, x + fx * 6.0 - rx * 4.0, y + fy * 6.0 - ry * 4.0, z + 2.5, 0.0, 0.0, a);
		sliceObjs[1] = CreateObject(18648, x + fx * 3.0,              y + fy * 3.0,              z + 0.2, 0.0, 0.0, a);
		sliceObjs[2] = CreateObject(19300, x + fx * 3.0 + rx * 2.0, y + fy * 3.0 + ry * 2.0, z,       0.0, 0.0, a);
		sliceObjs[3] = CreateObject(19377, x + fx * 6.0 + rx * 5.0, y + fy * 6.0 + ry * 5.0, z + 1.5, 0.0, 90.0, a);
		printf("[slicetest] spawned %d,%d,%d,%d around %.2f,%.2f,%.2f", sliceObjs[0], sliceObjs[1], sliceObjs[2], sliceObjs[3], x, y, z);
		return SendClientMessage(playerid, 0x00FF88FF, "Slice objects spawned (19377, 18648, 19300)."), 1;
	}
	if (!strcmp(cmdtext, "/slicecol", true))
	{
		new Float:x, Float:y, Float:z, Float:a;
		GetPlayerPos(playerid, x, y, z);
		GetPlayerFacingAngle(playerid, a);
		new Float:fx = -floatsin(a, degrees), Float:fy = floatcos(a, degrees);
		new Float:rx = fy, Float:ry = -fx;
		SetPlayerPos(playerid, x + fx * 6.0 + rx * 5.0, y + fy * 6.0 + ry * 5.0, z + 4.0);
		return SendClientMessage(playerid, 0x00FF88FF, "Teleported above 19377 platform."), 1;
	}
	if (!strcmp(cmdtext, "/m6full", true))
	{
		static m6Objs[8] = {INVALID_OBJECT_ID, ...};
		for (new i = 0; i < 8; i++)
		{
			if (m6Objs[i] != INVALID_OBJECT_ID) DestroyObject(m6Objs[i]);
			m6Objs[i] = INVALID_OBJECT_ID;
		}
		new Float:x, Float:y, Float:z, Float:a;
		GetPlayerPos(playerid, x, y, z);
		GetPlayerFacingAngle(playerid, a);
		new Float:fx = -floatsin(a, degrees), Float:fy = floatcos(a, degrees);
		new Float:rx = fy, Float:ry = -fx;
		// Samples from 11682..11753, 18631..19999, and 19901..19902 (anim)
		new models[8] = {11682, 11718, 11753, 19377, 19316, 19999, 19901, 19902};
		for (new i = 0; i < 8; i++)
		{
			new Float:lat = (i - 3.5) * 3.0;
			m6Objs[i] = CreateObject(models[i], x + fx * 9.0 + rx * lat, y + fy * 9.0 + ry * lat, z, 0.0, 0.0, a);
		}
		printf("[m6full] spawned 8 sample objects around %.2f,%.2f,%.2f", x, y, z);
		return SendClientMessage(playerid, 0x00FF88FF, "M6 full samples spawned (11682..11753, 18631..19999, 19901..19902)."), 1;
	}
	if (!strcmp(cmdtext, "/m6skins", true))
	{
		static m6Actors[12] = {INVALID_ACTOR_ID, ...};
		for (new i = 0; i < 12; i++)
		{
			if (m6Actors[i] != INVALID_ACTOR_ID) DestroyActor(m6Actors[i]);
			m6Actors[i] = INVALID_ACTOR_ID;
		}
		new Float:x, Float:y, Float:z, Float:a;
		GetPlayerPos(playerid, x, y, z);
		GetPlayerFacingAngle(playerid, a);
		new Float:fx = -floatsin(a, degrees), Float:fy = floatcos(a, degrees);
		new Float:rx = fy, Float:ry = -fx;
		for (new i = 0; i < 12; i++)
		{
			new Float:lat = (i - 5.5) * 1.4;
			m6Actors[i] = CreateActor(300 + i, x + fx * 6.5 + rx * lat, y + fy * 6.5 + ry * lat, z, a + 180.0);
		}
		printf("[m6skins] spawned 12 actors 300..311");
		return SendClientMessage(playerid, 0x00FF88FF, "M6 skins 300..311 spawned as actors."), 1;
	}
	if (!strcmp(cmdtext, "/bench500", true))
	{
		static bObjs[500] = {INVALID_OBJECT_ID, ...};
		static bActors[12] = {INVALID_ACTOR_ID, ...};
		for (new i = 0; i < 500; i++)
		{
			if (bObjs[i] != INVALID_OBJECT_ID) DestroyObject(bObjs[i]);
			bObjs[i] = INVALID_OBJECT_ID;
		}
		for (new i = 0; i < 12; i++)
		{
			if (bActors[i] != INVALID_ACTOR_ID) DestroyActor(bActors[i]);
			bActors[i] = INVALID_ACTOR_ID;
		}
		new Float:x, Float:y, Float:z, Float:a;
		GetPlayerPos(playerid, x, y, z);
		GetPlayerFacingAngle(playerid, a);
		new Float:fx = -floatsin(a, degrees), Float:fy = floatcos(a, degrees);
		new Float:rx = fy, Float:ry = -fx;
		for (new i = 0; i < 500; i++)
		{
			new row = i / 25, col = i % 25;
			new Float:fwd = 12.0 + row * 3.0;
			new Float:lat = (col - 12.0) * 10.5;
			bObjs[i] = CreateObject(19377, x + fx * fwd + rx * lat, y + fy * fwd + ry * lat, z + 2.0, 0.0, 0.0, a);
		}
		for (new i = 0; i < 12; i++)
		{
			new Float:lat = (i - 5.5) * 1.3;
			bActors[i] = CreateActor(300 + i, x + fx * 5.0 + rx * lat, y + fy * 5.0 + ry * lat, z, a + 180.0);
		}
		printf("[bench500] spawned 500x 19377 + 12 skins (300..311)");
		return SendClientMessage(playerid, 0x00FF88FF, "Benchmark spawned: 500x 19377 + 12 skins 300..311."), 1;
	}
	if (!strcmp(cmdtext, "/clientcheck", true, 12) && (!cmdtext[12] || cmdtext[12] == ' '))
	{
		SendClientCheck(playerid, 0x02, 0, 0, 2);
		SendClientCheck(playerid, 0x05, 0x5E8606, 0, 4);
		SendClientCheck(playerid, 0x45, 0x1000, 0, 16);
		SendClientCheck(playerid, 0x46, 1271, 0, 28);
		SendClientCheck(playerid, 0x47, 1271, 0, 42);
		SendClientCheck(playerid, 0x48, 0, 0, 2);
		printf("[clientcheck] sent 6 checks to player %d", playerid);
		return SendClientMessage(playerid, 0xFFFF00FF, "Sent ClientCheck 0x02/0x05/0x45/0x46/0x47/0x48."), 1;
	}
	return 0;
}

// Puts one of each world entity around the target, relative to where it faces.
WorldTest(playerid)
{
	new Float:x, Float:y, Float:z, Float:a;
	GetPlayerPos(playerid, x, y, z);
	GetPlayerFacingAngle(playerid, a);
	new Float:fx = -floatsin(a, degrees), Float:fy = floatcos(a, degrees);
	GivePlayerMoney(playerid, 5000);
	GivePlayerWeapon(playerid, WEAPON_DEAGLE, 50);
	worldObject = CreateObject(1655, x + fx * 8, y + fy * 8, z - 1.0, 0.0, 0.0, a);
	MoveObject(worldObject, x + fx * 8, y + fy * 8, z + 2.0, 1.0);
	worldPickups[0] = CreatePickup(1240, 2, x + fy * 3, y - fx * 3, z, 0);
	worldPickups[1] = CreatePickup(1318, 1, x - fy * 3, y + fx * 3, z, 0);
	SetPlayerMapIcon(playerid, 0, x + fx * 60, y + fy * 60, z, 52, 0, MAPICON_GLOBAL);
	SetPlayerCheckpoint(playerid, x + fx * 4, y + fy * 4, z, 2.0);
	SetPlayerRaceCheckpoint(playerid, CP_TYPE_GROUND_NORMAL, x + fx * 20, y + fy * 20, z, x + fx * 40, y + fy * 40, z, 4.0);
	SetPlayerTime(playerid, 21, 30);
	SetPlayerWeather(playerid, 8);
	CreateExplosion(x + fx * 40 + fy * 10, y + fy * 40 - fx * 10, z, 2, 5.0);
	PlayerPlaySound(playerid, 1057, 0.0, 0.0, 0.0);
}

public OnPlayerSelectObject(playerid, SELECT_OBJECT:type, objectid, modelid, Float:fX, Float:fY, Float:fZ)
{
	new msg[96];
	format(msg, sizeof(msg), "selected type %d object %d model %d at %.2f %.2f %.2f", _:type, objectid, modelid, fX, fY, fZ);
	SendClientMessage(playerid, 0xFFFF00FF, msg);
	CancelEdit(playerid);
	return 1;
}

public OnPlayerEditObject(playerid, playerobject, objectid, EDIT_RESPONSE:response, Float:fX, Float:fY, Float:fZ, Float:fRotX, Float:fRotY, Float:fRotZ)
{
	printf("[test] edit %d obj %d (player %d) %.2f %.2f %.2f rot %.1f %.1f %.1f", _:response, objectid, playerobject, fX, fY, fZ, fRotX, fRotY, fRotZ);
	if (response != EDIT_RESPONSE_FINAL)
		return 1;
	if (playerobject)
		SetPlayerObjectPos(playerid, objectid, fX, fY, fZ), SetPlayerObjectRot(playerid, objectid, fRotX, fRotY, fRotZ);
	else
		SetObjectPos(objectid, fX, fY, fZ), SetObjectRot(objectid, fRotX, fRotY, fRotZ);
	return SendClientMessage(playerid, 0xFFFF00FF, "edit saved"), 1;
}

public OnPlayerEditAttachedObject(playerid, EDIT_RESPONSE:response, index, modelid, boneid, Float:fOffsetX, Float:fOffsetY, Float:fOffsetZ, Float:fRotX, Float:fRotY, Float:fRotZ, Float:fScaleX, Float:fScaleY, Float:fScaleZ)
{
	printf("[test] editatt %d slot %d model %d bone %d off %.2f %.2f %.2f rot %.1f %.1f %.1f scale %.2f %.2f %.2f", _:response, index, modelid, boneid, fOffsetX, fOffsetY, fOffsetZ, fRotX, fRotY, fRotZ, fScaleX, fScaleY, fScaleZ);
	if (response == EDIT_RESPONSE_FINAL)
		SetPlayerAttachedObject(playerid, index, modelid, boneid, fOffsetX, fOffsetY, fOffsetZ, fRotX, fRotY, fRotZ, fScaleX, fScaleY, fScaleZ);
	return 1;
}

public OnPlayerPickUpPickup(playerid, pickupid)
{
	new msg[48];
	format(msg, sizeof(msg), "picked up pickup %d", pickupid);
	SendClientMessage(playerid, 0xFFFF00FF, msg);
	return 1;
}

public OnPlayerDeath(playerid, killerid, WEAPON:reason)
{
	printf("[test] death %d killer %d reason %d", playerid, killerid, _:reason);
	SendDeathMessage(killerid, playerid, reason);
	return 1;
}

public OnPlayerInteriorChange(playerid, newinteriorid, oldinteriorid)
{
	printf("[test] interior %d %d -> %d", playerid, oldinteriorid, newinteriorid);
	return 1;
}

public OnPlayerClickMap(playerid, Float:fX, Float:fY, Float:fZ)
{
	printf("[test] clickmap %d %.2f %.2f %.2f", playerid, fX, fY, fZ);
	return 1;
}

public OnDialogResponse(playerid, dialogid, response, listitem, inputtext[])
{
	new msg[144];
	format(msg, sizeof(msg), "dialog %d response %d item %d text '%s'", dialogid, response, listitem, inputtext);
	SendClientMessage(playerid, 0xFFFF00FF, msg);
	return 1;
}

public OnPlayerEnterCheckpoint(playerid)
{
	SendClientMessage(playerid, 0xFFFF00FF, "entered checkpoint");
	return 1;
}

public OnPlayerStateChange(playerid, PLAYER_STATE:newstate, PLAYER_STATE:oldstate)
{
	printf("[vtest] state %d %d -> %d veh %d seat %d", playerid, _:oldstate, _:newstate, GetPlayerVehicleID(playerid), GetPlayerVehicleSeat(playerid));
	return 1;
}

public OnVehicleDamageStatusUpdate(vehicleid, playerid)
{
	new VEHICLE_PANEL_STATUS:panels, VEHICLE_DOOR_STATUS:doors, VEHICLE_LIGHT_STATUS:lights, VEHICLE_TYRE_STATUS:tyres;
	GetVehicleDamageStatus(vehicleid, panels, doors, lights, tyres);
	printf("[vtest] damage veh %d by %d panels %x doors %x lights %x tyres %x", vehicleid, playerid, _:panels, _:doors, _:lights, _:tyres);
	return 1;
}

public OnUnoccupiedVehicleUpdate(vehicleid, playerid, passenger_seat, Float:new_x, Float:new_y, Float:new_z, Float:vel_x, Float:vel_y, Float:vel_z)
{
	if (unoccLogs < 8)
	{
		unoccLogs++;
		printf("[vtest] unoccupied veh %d by %d seat %d pos %.2f %.2f %.2f vel %.2f %.2f %.2f", vehicleid, playerid, passenger_seat, new_x, new_y, new_z, vel_x, vel_y, vel_z);
	}
	return 1;
}

public OnTrailerUpdate(playerid, vehicleid)
{
	if (trailerLogs < 8)
	{
		trailerLogs++;
		new Float:x, Float:y, Float:z;
		GetVehiclePos(vehicleid, x, y, z);
		printf("[vtest] trailer veh %d by %d pos %.2f %.2f %.2f", vehicleid, playerid, x, y, z);
	}
	return 1;
}

public OnVehicleSirenStateChange(playerid, vehicleid, newstate)
{
	printf("[vtest] siren veh %d by %d state %d", vehicleid, playerid, newstate);
	return 1;
}

public OnPlayerClickTextDraw(playerid, Text:clickedid)
{
	printf("[td] OnPlayerClickTextDraw player %d td %d", playerid, _:clickedid);
	new msg[64];
	if (clickedid == INVALID_TEXT_DRAW)
		SendClientMessage(playerid, 0xFFAA00FF, "Textdraw selection cancelled.");
	else
	{
		format(msg, sizeof(msg), "Clicked global textdraw %d", _:clickedid);
		SendClientMessage(playerid, 0x00FF88FF, msg);
		if (clickedid == testGlobalTD[7])
			CancelSelectTextDraw(playerid);
	}
	return 1;
}

public OnPlayerClickPlayerTextDraw(playerid, PlayerText:playertextid)
{
	printf("[td] OnPlayerClickPlayerTextDraw player %d ptd %d", playerid, _:playertextid);
	new msg[64];
	format(msg, sizeof(msg), "Clicked player textdraw %d", _:playertextid);
	SendClientMessage(playerid, 0x00CCFFFF, msg);
	return 1;
}

public OnPlayerSelectedMenuRow(playerid, row)
{
	printf("[menu] OnPlayerSelectedMenuRow player %d row %d", playerid, row);
	new msg[64];
	format(msg, sizeof(msg), "Selected menu row %d", row);
	SendClientMessage(playerid, 0x00FF88FF, msg);
	return 1;
}

public OnPlayerExitedMenu(playerid)
{
	printf("[menu] OnPlayerExitedMenu player %d", playerid);
	SendClientMessage(playerid, 0xFFAA00FF, "Exited menu.");
	return 1;
}

public OnPlayerUpdate(playerid)
{
	new drunk = GetPlayerDrunkLevel(playerid);
	if (drunk != stateLastDrunk[playerid])
	{
		stateLastDrunk[playerid] = drunk;
		printf("[state] drunk %d -> %d", playerid, drunk);
	}
	new SPECIAL_ACTION:act = GetPlayerSpecialAction(playerid);
	if (act != stateLastAction[playerid])
	{
		stateLastAction[playerid] = act;
		printf("[state] action %d -> %d", playerid, _:act);
	}
	if (!camTargetOn[playerid])
		return 1;
	new o = GetPlayerCameraTargetObject(playerid);
	new v = GetPlayerCameraTargetVehicle(playerid);
	new p = GetPlayerCameraTargetPlayer(playerid);
	new a = GetPlayerCameraTargetActor(playerid);
	if (o != camLastObj[playerid] || v != camLastVeh[playerid] || p != camLastPlayer[playerid] || a != camLastActor[playerid])
	{
		camLastObj[playerid] = o;
		camLastVeh[playerid] = v;
		camLastPlayer[playerid] = p;
		camLastActor[playerid] = a;
		printf("[test] camtarget %d %d %d %d", o, v, p, a);
	}
	return 1;
}

public OnPlayerGiveDamage(playerid, damagedid, Float:amount, WEAPON:weaponid, bodypart)
{
	printf("[test] give_damage %d -> %d amount %.2f weapon %d bodypart %d", playerid, damagedid, amount, _:weaponid, bodypart);
	return 1;
}

public OnPlayerTakeDamage(playerid, issuerid, Float:amount, WEAPON:weaponid, bodypart)
{
	printf("[test] take_damage %d <- %d amount %.2f weapon %d bodypart %d", playerid, issuerid, amount, _:weaponid, bodypart);
	return 1;
}

public OnPlayerGiveDamageActor(playerid, damaged_actorid, Float:amount, WEAPON:weaponid, bodypart)
{
	printf("[test] give_actor_damage %d -> actor %d amount %.2f weapon %d bodypart %d", playerid, damaged_actorid, amount, _:weaponid, bodypart);
	return 1;
}

public OnPlayerWeaponShot(playerid, WEAPON:weaponid, BULLET_HIT_TYPE:hittype, hitid, Float:fX, Float:fY, Float:fZ)
{
	printf("[test] weapon_shot %d weapon %d hittype %d hitid %d pos %.2f %.2f %.2f", playerid, _:weaponid, _:hittype, hitid, fX, fY, fZ);
	return 1;
}

public OnClientCheckResponse(playerid, actionid, memaddr, retndata)
{
	printf("[clientcheck] player=%d type=0x%02x addr=0x%08x res=0x%02x (%d)", playerid, actionid, memaddr, retndata, retndata);
	new msg[96];
	format(msg, sizeof(msg), "ClientCheck 0x%02x: addr=0x%08x res=0x%02x (%d)", actionid, memaddr, retndata, retndata);
	SendClientMessage(playerid, 0x00FF88FF, msg);
	return 1;
}
