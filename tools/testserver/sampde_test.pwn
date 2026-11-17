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
		printf("[test] pos %d %s %.2f %.2f %.2f hp %.1f state %d", i, name, x, y, z, hp, GetPlayerState(i));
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
	return 1;
}

public OnPlayerConnect(playerid)
{
	new name[MAX_PLAYER_NAME];
	GetPlayerName(playerid, name, sizeof(name));
	printf("[test] connect %d %s", playerid, name);
	SendClientMessage(playerid, 0xFFFFFFFF, "Welcome to the sampDE test server.");
	return 1;
}

public OnPlayerDisconnect(playerid, reason)
{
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

public OnPlayerCommandText(playerid, cmdtext[])
{
	if (!strcmp(cmdtext, "/rpctest", true, 8))
	{
		rpcTarget = cmdtext[8] ? strval(cmdtext[9]) : playerid;
		rpcStep = 0;
		rpcTimer = SetTimer("RpcStep", 1500, true);
		return 1;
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
	// No-argument commands: the optional id is the first word.
	if (strfind(cmdtext, " ") != -1) target = arg;
	if (!strcmp(cmdtext, "/freeze", true, 7)) return TogglePlayerControllable(target, false), 1;
	if (!strcmp(cmdtext, "/unfreeze", true, 9)) return TogglePlayerControllable(target, true), 1;
	if (!strcmp(cmdtext, "/camback", true, 8)) return SetCameraBehindPlayer(target), 1;
	return 0;
}
