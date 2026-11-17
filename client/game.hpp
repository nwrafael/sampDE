#pragma once

#include <cstdint>
#include <initializer_list>

namespace sampde::game
{
bool init();

// Runs once per frame on the game thread (CTheScripts::Process).
extern void (*onScriptsProcess)();
void* scriptsProcess();

// Script command argument: input int/float/string or output int/float.
struct Arg
{
	enum Kind : uint8_t
	{
		Int,
		Float,
		OutInt,
		OutFloat,
		String
	} kind;
	union
	{
		int32_t i;
		float f;
		int32_t* outI;
		float* outF;
		const char* s;
	};

	Arg(int32_t v) : kind(Int), i(v) { }
	Arg(float v) : kind(Float), f(v) { }
	Arg(int32_t* p) : kind(OutInt), outI(p) { }
	Arg(float* p) : kind(OutFloat), outF(p) { }
	Arg(const char* v) : kind(String), s(v) { }
};

// Executes one SCM opcode through the game's own command handlers (game thread only).
// Returns the condition result of conditional opcodes.
bool command(uint16_t opcode, std::initializer_list<Arg> args = {});

// The player's ped handle and blocking model load, the two things every feature needs.
int32_t localPed();
void loadModel(int32_t model);

// Starts a new game from the frontend once its UE bridge object is known.
void startNewGame();
}
