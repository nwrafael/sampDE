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
	AddPlayerClass(0, 1958.33, 1343.12, 15.36, 269.15, WEAPON_FIST, 0, WEAPON_FIST, 0, WEAPON_FIST, 0);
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
