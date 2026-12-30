#pragma once

#include <cstdint>
#include <initializer_list>

namespace sampde::game
{
bool init();

// Runs once on early engine init (outside DllMain loader lock) before the swap chain is created.
extern void (*onEarlyInit)();

// Runs once per frame on the game thread (CTheScripts::Process).
extern void (*onScriptsProcess)();

// Runs once per frame to render SA-MP HUD overlays (textdraws, menus, gametext) on top of DE's UMG radar.
extern void (*onHudDraw)();
// Runs inside CPedDamageResponseCalculator::ComputeDamageResponse.
// Returning false cancels local health/armour loss; post runs only when damage applies and is > 0.
extern bool (*onPedDamagePre)(uint8_t* victim, uint8_t* attacker, float rawDamage, uint32_t weapon, uint32_t bodypart);
extern void (*onPedDamagePost)(uint8_t* victim, uint8_t* attacker, float damage, uint32_t weapon, uint32_t bodypart);
extern bool (*isSameTeam)(uint8_t* pedA, uint8_t* pedB);
extern void (*onBulletImpact)(uint8_t* owner, uint32_t weapon, uint8_t* hitEntity, const struct Vec& origin, const struct Vec& end,
	const struct Vec* hitPos, int32_t incrementalDamage);
// Runs once per UE bridge tick, which keeps going while the game is paused.
extern void (*onBridgeTick)();
void screenSize(int& w, int& h);
float measureFontText(uint8_t style, float scaleX, const wchar_t* text, bool proportional = true);
void drawFontText(float x, float y, float scaleX, float scaleY, uint8_t style, uint8_t orient, uint32_t color, uint32_t dropColor,
	uint8_t edge, float wrap, const wchar_t* text, uint8_t shadow = 0, bool proportional = true);
void drawRect(float left, float top, float right, float bottom, uint32_t color);
void* loadSpriteTexture(const char* name);
void* createRwTexture(void* ueObj, const char* name);
void drawSprite(void* tex, float left, float top, float right, float bottom, uint32_t color);
void* uiWorld();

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
void ensureStorySkinsRegistered();
bool isValidSkin(int32_t skin);
void loadModel(int32_t model);
void requestModel(int32_t model);
void releaseModel(int32_t model);
bool isModelLoaded(int32_t model);

// Entity state behind script handles (nullptr when the handle is stale).
struct Vec
{
	float x, y, z;
};
struct Matrix
{
	Vec right;
	float pad0;
	Vec forward;
	float pad1;
	Vec up;
	float pad2;
	Vec pos;
	float pad3;
};
uint8_t* pedPtr(int32_t handle);
uint8_t* vehiclePtr(int32_t handle);
uint8_t* objectPtr(int32_t handle);
Matrix* matrixOf(uint8_t* entity);
const uint8_t* colModelOf(uint8_t* entity); // CColModel, nullptr when unknown
bool isFallbackColModel(const uint8_t* col);
uint32_t physicalFlags(const uint8_t* entity); // CPhysical::m_nPhysicalFlags
Vec* moveSpeed(uint8_t* entity); // CPhysical, per 20 ms step
Vec* turnSpeed(uint8_t* entity);
uint8_t* activeCam(); // CCam: Front at +0x110, Source at +0x11C
void playCrimeReport(int32_t crime, const Vec& pos, bool inVehicle, int32_t model, int32_t colour);
void setWantedLevel(uint8_t level);
void fireBulletVisual(uint8_t* ped, uint8_t weapon, const Vec& origin, const Vec& hitPos, uint8_t* forcedHitEntity = nullptr);

// Starts a new game from the frontend once its UE bridge object is known.
void startNewGame();
void resetCheats();
void sweepAmbientEntities();
void setZoneNames(bool enabled);
void setHiddenPed(int32_t ped);
void setClock(bool enabled);
float radioVolume(); // 0.0..1.0
bool hasTask(int32_t pedHandle, int32_t taskId);
bool waypoint(int32_t& handle, Vec& pos);
bool setBlipPos(int32_t handle, const Vec& pos);
uint8_t* vehicleOf(uint8_t* ped);
bool lastDamage(int32_t pedHandle, uint8_t& weapon, uint8_t*& killerEntity);
void clearLastDamage(int32_t pedHandle);
void setStuntBonus(bool enabled);
void setVehicleFriendlyFire(bool enabled);
void setVehicleCollisionsDisabled(bool disabled, uint8_t* localPed, uint8_t* localVeh);
bool weaponSlot(int32_t pedHandle, uint8_t slot, uint8_t& weapon, uint16_t& ammo);
bool localActiveWeapon(uint8_t& weapon, uint32_t& ammoInClip);
uint8_t localChosenWeapon();
bool setPedWeaponSlot(int32_t pedHandle, int32_t slot);
uint8_t localWeaponState();
bool hidDown(int action, float* out = nullptr);
bool hidPressed(int action);
void setGameTime(uint32_t ms);
bool pedAnimation(int32_t pedHandle, uint16_t& animId, uint16_t& animFlags);
bool playPedAnimById(int32_t pedHandle, uint16_t animId, uint16_t animFlags);
void applyPedAnimGroup(int32_t pedHandle, int32_t skin, bool usePlayerPedAnims);
void resurrectLocalPed(int32_t pedHandle, const Vec& pos, float headingDeg);

struct EnterExitTask
{
	enum class Kind : uint8_t { None, EnterDriver, EnterPassenger, Leave };
	Kind kind = Kind::None;
	int32_t vehicleHandle = -1;
};
EnterExitTask enterExitVehicleTask(int32_t pedHandle);

struct RemotePadState
{
	int16_t lr = 0, ud = 0;
	uint16_t keys = 0;
	float heading = 0.0f;    // movement heading in GTA radians (0 = +Y, +pi/2 = -X)
	float aimHeading = 0.0f; // facing/aim heading in GTA radians
	Vec targetPos {};
	Vec velocity {};
	Vec aimFront {}; // synced camera front (AimSync), carries pitch
	Vec aimPos {};
	float aimZ = 0.0f;
	uint8_t camMode = 0;
	bool hasAimFront = false;
	bool crouch = false;
	bool hasSync = false;
	bool active = false;
};

int32_t createRemotePlayerPed(int32_t skin, const Vec& pos, float headingDeg);
bool setRemotePedSkin(int32_t pedHandle, int32_t skin);
void destroyRemotePlayerPed(int32_t pedHandle);
void setRemotePad(int32_t pedHandle, const RemotePadState& state);
void setRemotePedSkillLevel(int32_t pedHandle, int skillType, uint16_t level);
void clearRemotePedSkills(int32_t pedHandle);

// Ped skin visual variations (0 = canonical default, 1..N-1 = ordered DE variants).
int32_t skinVariationCount(int32_t skinId);
int32_t pedSkinVariationCount(int32_t pedHandle);
bool applyConfiguredSkinVariation(int32_t pedHandle);
int32_t refreshSkinVariations(int32_t skinId = -1);
}
