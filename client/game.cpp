#include "game.hpp"

#include "log.hpp"
#include "memory.hpp"

#include <safetyhook.hpp>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <utility>

namespace sampde::game
{
void (*onScriptsProcess)();

namespace
{
	using CommandHandler = bool (*)(void* script, int opcode);

	// CRunningScript (DE x64) offsets.
	constexpr size_t ScriptBaseIp = 0x18, ScriptIp = 0x20, ScriptLocals = 0x6C, ScriptCondResult = 0x115, ScriptNotFlag = 0x122;

	uint8_t* theScriptsProcess;
	CommandHandler* commandHandlers;
	SafetyHookInline scriptsProcessHook;
	SafetyHookInline runningScriptProcessHook;

	void* startNewGameThunk;
	void* bridge;
	ULONGLONG bridgeSeen;
	int startNewGameVtblOffset;
	bool startRequested;

	// Parameterless natives of the UE bridge class the frontend calls often; any of them reveals the object.
	constexpr const char* BridgeNatives[] = { "IsPlayingGame", "GetCurrentInputType", "DoesGameViewportHaveFocus", "GetPlatformType",
		"IsVeryWideScreen" };
	using Exec = void (*)(void* context, void* stack, void* result);
	Exec bridgeOriginals[std::size(BridgeNatives)];

	alignas(16) uint8_t fakeScript[0x400];
	bool scriptReady;
	uint8_t bytecode[256];

	void hookedScriptsProcess()
	{
		scriptsProcessHook.call();
		if (onScriptsProcess)
			onScriptsProcess();
	}

	// Story scripts (main.scm and missions) never run in multiplayer.
	uint64_t blockedRunningScriptProcess(void*)
	{
		return 0;
	}

	template <size_t I>
	void bridgeExec(void* context, void* stack, void* result)
	{
		bridgeOriginals[I](context, stack, result);
		if (!bridge)
			bridge = context, bridgeSeen = GetTickCount64(), log("UE bridge object %p (via %s)", context, BridgeNatives[I]);
		else if (GetTickCount64() - bridgeSeen > 3000)
			startNewGame();
	}

	template <size_t... I>
	void hookBridgeNatives(std::index_sequence<I...>)
	{
		constexpr Exec wrappers[] = { bridgeExec<I>... };
		for (size_t i = 0; i < sizeof...(I); ++i)
		{
			void** slot = mem::nativeSlot(BridgeNatives[i]);
			if (!slot)
			{
				log("native %s not found", BridgeNatives[i]);
				continue;
			}
			bridgeOriginals[i] = reinterpret_cast<Exec>(*slot);
			DWORD old;
			VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old);
			*slot = reinterpret_cast<void*>(wrappers[i]);
			VirtualProtect(slot, sizeof(void*), old, &old);
		}
	}
}

namespace
{
	// SA's CPool: entity array and a byte of handle generation per slot.
	struct Pool
	{
		uint8_t* objects;
		int8_t* flags;
	};
	Pool** pedPool;
	Pool** vehiclePool;
	Pool** objectPool;
	uint8_t* activeCamIndex;
	uint8_t* cams; // CCamera::Cams[3], 0x1B8 bytes each

	uint8_t* fromHandle(Pool** pool, size_t size, int32_t handle)
	{
		if (!pool || !*pool || handle < 0)
			return nullptr;
		const int32_t index = handle >> 8;
		return (*pool)->flags[index] == int8_t(handle & 0xFF) ? (*pool)->objects + size_t(index) * size : nullptr;
	}
}

uint8_t* pedPtr(int32_t handle)
{
	return fromHandle(pedPool, 0xB10, handle);
}

uint8_t* vehiclePtr(int32_t handle)
{
	return fromHandle(vehiclePool, 0xDB8, handle);
}

uint8_t* objectPtr(int32_t handle)
{
	return fromHandle(objectPool, 0x248, handle);
}

uint8_t* activeCam()
{
	return cams + size_t(*activeCamIndex) * 0x1B8;
}

Matrix* matrixOf(uint8_t* entity)
{
	return entity ? *reinterpret_cast<Matrix**>(entity + 0x18) : nullptr;
}

Vec* moveSpeed(uint8_t* entity)
{
	return reinterpret_cast<Vec*>(entity + 0x7C);
}

Vec* turnSpeed(uint8_t* entity)
{
	return reinterpret_cast<Vec*>(entity + 0x88);
}

void* scriptsProcess()
{
	return theScriptsProcess;
}

bool init()
{
	theScriptsProcess = mem::find("48 8B C4 48 89 58 08 48 89 68 10 48 89 70 18 48 89 78 20 41 56 48 81 EC 90 00 00 00 F3 0F 10 05 ? ? ? ?");
	auto* runningScriptProcess = mem::find("48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 41 56 48 83 EC 20 33 FF 48 8D 35 ? ? ? ?");
	auto* dispatch = mem::find("49 8B 84 D6 ? ? ? ? 41 8B D0 48 8B CB");
	// CRunningScript::Init: without it the fake script reads as a ped brain (external type 0, not -1) and
	// task commands treat local 0 as that ped's handle.
	if (auto* scriptInit = mem::find("8B 05 ? ? ? ? 0F 57 C0 89 41 10 45 33 C0 0F B7 05 ? ? ? ?"))
		reinterpret_cast<void (*)(void*)>(scriptInit)(fakeScript), scriptReady = true;
	if (dispatch)
		commandHandlers = reinterpret_cast<CommandHandler*>(reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr)) + *reinterpret_cast<uint32_t*>(dispatch + 4));

	// Script handle lookups (handle >> 8 = slot) all index the pools the same way.
	// Peds are 0xB10 bytes, vehicles 0xDB8.
	pedPool = reinterpret_cast<Pool**>(mem::global("4C 8B 05 ? ? ? ? 48 8B CA 48 C1 F9 08 49 8B 40 08 38 14 01 75 ? 48 69 D9 10 0B 00 00", 3));
	vehiclePool = reinterpret_cast<Pool**>(mem::global("4C 8B 05 ? ? ? ? 48 8B CA 48 C1 F9 08 49 8B 40 08 38 14 01 75 ? 48 69 D9 B8 0D 00 00", 3));
	objectPool = reinterpret_cast<Pool**>(mem::global("4C 8B 05 ? ? ? ? 48 8B CA 48 C1 F9 08 49 8B 40 08 38 14 01 75 ? 48 69 D9 48 02 00 00", 3));

	// CCamera: ActiveCam byte at +0x5B, Cams at +0x188.
	activeCamIndex = mem::global("0F B6 05 ? ? ? ? 48 69 C8 B8 01 00 00 48 8D 05", 3);
	cams = activeCamIndex ? activeCamIndex + (0x188 - 0x5B) : nullptr;

	if (void** slot = mem::nativeSlot("StartNewGameFromMenu"))
	{
		startNewGameThunk = *slot;
		// jmp qword ptr [rax + disp32] ends the thunk: the virtual's vtable offset.
		startNewGameVtblOffset = *reinterpret_cast<int32_t*>(static_cast<uint8_t*>(startNewGameThunk) + 27);
	}

	log("CTheScripts::Process %p, command handlers %p, StartNewGameFromMenu %p (vtbl +%X), pools %p %p %p, cams %p", theScriptsProcess,
		commandHandlers, startNewGameThunk, startNewGameVtblOffset, pedPool, vehiclePool, objectPool, cams);
	if (!pedPool || !vehiclePool || !objectPool || !activeCamIndex || !cams || !theScriptsProcess || !runningScriptProcess || !commandHandlers || !scriptReady || !startNewGameThunk)
		return false;

	hookBridgeNatives(std::make_index_sequence<std::size(BridgeNatives)>());
	scriptsProcessHook = safetyhook::create_inline(theScriptsProcess, hookedScriptsProcess);
	runningScriptProcessHook = safetyhook::create_inline(runningScriptProcess, blockedRunningScriptProcess);
	return scriptsProcessHook && runningScriptProcessHook;
}

bool command(uint16_t opcode, std::initializer_list<Arg> args)
{
	uint8_t* p = bytecode;
	uint16_t local = 0;
	for (const Arg& a : args)
	{
		switch (a.kind)
		{
		case Arg::Int: *p++ = 0x01, std::memcpy(p, &a.i, 4), p += 4; break;
		case Arg::Float: *p++ = 0x06, std::memcpy(p, &a.f, 4), p += 4; break;
		case Arg::String:
		{
			const size_t len = std::min<size_t>(std::strlen(a.s), 127);
			*p++ = 0x0E, *p++ = uint8_t(len), std::memcpy(p, a.s, len), p += len; // length-prefixed string
			break;
		}
		case Arg::OutInt:
		case Arg::OutFloat: *p++ = 0x03, std::memcpy(p, &local, 2), p += 2, ++local; break;
		}
	}
	*reinterpret_cast<uint8_t**>(fakeScript + ScriptBaseIp) = bytecode;
	*reinterpret_cast<uint8_t**>(fakeScript + ScriptIp) = bytecode;
	fakeScript[ScriptNotFlag] = 0;
	fakeScript[ScriptCondResult] = 0;
	commandHandlers[opcode / 100](fakeScript, opcode);

	local = 0;
	for (const Arg& a : args)
	{
		if (a.kind == Arg::OutInt)
			std::memcpy(a.outI, fakeScript + ScriptLocals + 4 * local++, 4);
		else if (a.kind == Arg::OutFloat)
			std::memcpy(a.outF, fakeScript + ScriptLocals + 4 * local++, 4);
	}
	return fakeScript[ScriptCondResult] != 0;
}

void startNewGame()
{
	if (startRequested || !bridge)
		return;
	startRequested = true;
	log("starting new game via bridge %p", bridge);
	auto* vtbl = *reinterpret_cast<uint8_t**>(bridge);
	reinterpret_cast<void (*)(void*)>(*reinterpret_cast<void**>(vtbl + startNewGameVtblOffset))(bridge);
}

int32_t localPed()
{
	int32_t ped = -1;
	command(0x01F5, { 0, &ped }); // GET_PLAYER_CHAR
	return ped;
}

void loadModel(int32_t model)
{
	command(0x0247, { model }); // REQUEST_MODEL
	command(0x038B);            // LOAD_ALL_MODELS_NOW
}
}
