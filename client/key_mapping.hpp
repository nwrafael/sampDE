#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace sampde::keys
{
// SA-MP 0.3.7-R5 wKeys bitmask (CPlayerPed::GetKeys).
enum : uint16_t
{
	KeyAction = 0x0001,
	KeyCrouch = 0x0002,
	KeyFire = 0x0004,
	KeySprint = 0x0008,
	KeySecondaryAttack = 0x0010,
	KeyJump = 0x0020,
	KeyLookRight = 0x0040,
	KeyHandbrake = 0x0080,
	KeyAim = KeyHandbrake,
	KeyLookLeft = 0x0100,
	KeySubmission = 0x0200,
	KeyWalk = 0x0400,
	KeyAnalogUp = 0x0800,
	KeyAnalogDown = 0x1000,
	KeyAnalogLeft = 0x2000,
	KeyAnalogRight = 0x4000,
};

// GTA: SA Definitive Edition UE4 HID_MAPPING_* enum IDs.
enum HidMapping : int
{
	HidAttack = 1,
	HidSprint = 2,
	HidJump = 3,
	HidCrouch = 4,
	HidEnterCar = 5,
	HidBrake = 6,
	HidHandbrake = 7,
	HidAccelerate = 8,
	HidHorn = 11,
	HidPedLookBack = 18,
	HidVehicleLookLeft = 19,
	HidVehicleLookRight = 20,
	HidMissionStartAndCancel = 22,
	HidVigilanteAndMiscVehicle = 23,
	HidVehicleSteerX = 24,
	HidVehicleSteerY = 25,
	HidVehicleSteerLeft = 26,
	HidVehicleSteerRight = 27,
	HidSwapWeaponsPurchaseAndPhone = 32,
	HidEnterAndExitTargeting = 35,
	HidVehicleBomb = 36,
	HidTurretLeft = 37,
	HidTurretRight = 38,
	HidGangRecruitFollow = 40,
	HidGangIgnoreHoldPosition = 41,
	HidNitro = 46,
	HidFlightAscend = 76,
	HidFlightDescend = 77,
	HidFlightPrimaryAttack = 78,
	HidFlightSecondaryAttack = 79,
	HidFlightAltLeft = 80,
	HidFlightAltRight = 81,
	HidFlightAltUp = 82,
	HidFlightAltDown = 83,
	HidVehicleGuns = 94,
	HidBmxAccelerate = 96,
	HidBmxBrake = 97,
	HidVehicleBmxLookLeft = 98,
	HidVehicleBmxLookRight = 99,
	HidBmxHandbrake = 100,
	HidBmxAttack = 101,
	HidPlaneRudderLeft = 102,
	HidPlaneRudderRight = 103,
	HidMeleeAttack = 104,
	HidJetpackFire = 107,
	HidPedStealth = 109,
};

// Win32 virtual key codes used for keyboard fallbacks / additional keys.
enum VirtualKey : int
{
	VkTab = 0x09,
	VkReturn = 0x0D,
	VkF = 'F',
	VkG = 'G',
	VkH = 'H',
	VkN = 'N',
	VkY = 'Y',
	VkNumpad2 = 0x62,
	VkNumpad4 = 0x64,
	VkNumpad6 = 0x66,
	VkNumpad8 = 0x68,
	VkLControl = 0xA2,
	VkLMenu = 0xA4,
};

// GTA SA task ID for CTaskComplexEnterCarAsDriver.
constexpr int32_t TaskComplexEnterCarAsDriver = 0x2BC;

struct KeyContext
{
	bool inVehicle = false;
	bool enteringCarAsDriver = false;
	bool suppressFire = false;
	int32_t rightX = 0;
	int32_t rightY = 0;
};

// Matches samp.dll CPlayerPed::GetKeys: suppress KEY_FIRE on foot when a firearm
// (weapon > 15 && weapon != 46 parachute) has an empty clip.
inline bool shouldSuppressFire(bool inVehicle, bool hasWeaponInfo, uint8_t weapon, uint32_t ammoInClip)
{
	return !inVehicle && hasWeaponInfo && weapon > 15 && weapon != 46 && ammoInClip == 0;
}

template <typename HidFn, typename VkFn>
uint16_t mapPadKeys(const KeyContext& ctx, HidFn&& hid, VkFn&& vk)
{
	uint16_t out = 0;
	if (ctx.inVehicle)
	{
		if (hid(HidFlightSecondaryAttack) || hid(HidVehicleBomb) || hid(HidNitro) || vk(VkLControl))
			out |= KeyAction;
		if (hid(HidHorn))
			out |= KeyCrouch;
		if (hid(HidVehicleGuns) || hid(HidFlightPrimaryAttack) || hid(HidBmxAttack) || hid(HidNitro))
			out |= KeyFire;
		if (hid(HidAccelerate) || hid(HidBmxAccelerate) || hid(HidFlightAscend))
			out |= KeySprint;
		if (hid(HidEnterCar) || vk(VkF) || vk(VkReturn))
			out |= KeySecondaryAttack;
		if (hid(HidBrake) || hid(HidBmxBrake) || hid(HidFlightDescend))
			out |= KeyJump;
		if (hid(HidVehicleLookRight) || hid(HidVehicleBmxLookRight) || hid(HidPlaneRudderRight))
			out |= KeyLookRight;
		if (hid(HidHandbrake) || hid(HidBmxHandbrake))
			out |= KeyHandbrake;
		if (hid(HidVehicleLookLeft) || hid(HidVehicleBmxLookLeft) || hid(HidPlaneRudderLeft))
			out |= KeyLookLeft;
		if (hid(HidVigilanteAndMiscVehicle) || hid(HidMissionStartAndCancel))
			out |= KeySubmission;
	}
	else
	{
		if (hid(HidSwapWeaponsPurchaseAndPhone) || vk(VkTab))
			out |= KeyAction;
		if (hid(HidCrouch))
			out |= KeyCrouch;
		if (!ctx.suppressFire && (hid(HidAttack) || hid(HidMeleeAttack) || hid(HidJetpackFire)))
			out |= KeyFire;
		if (hid(HidSprint))
			out |= KeySprint;
		if (!ctx.enteringCarAsDriver && (hid(HidEnterCar) || vk(VkF) || vk(VkReturn)))
			out |= KeySecondaryAttack;
		if (hid(HidJump))
			out |= KeyJump;
		if (hid(HidEnterAndExitTargeting))
			out |= KeyHandbrake;
		if (hid(HidPedLookBack))
			out |= KeySubmission;
		if (hid(HidPedStealth) || (vk(VkLMenu) && !vk(VkTab)))
			out |= KeyWalk;
	}

	if (ctx.rightY < -64 || hid(HidFlightAltUp) || vk(VkNumpad8))
		out |= KeyAnalogUp;
	if (ctx.rightY > 64 || hid(HidFlightAltDown) || vk(VkNumpad2))
		out |= KeyAnalogDown;
	if (ctx.rightX < -64 || hid(HidFlightAltLeft) || hid(HidTurretLeft) || vk(VkNumpad4))
		out |= KeyAnalogLeft;
	if (ctx.rightX > 64 || hid(HidFlightAltRight) || hid(HidTurretRight) || vk(VkNumpad6))
		out |= KeyAnalogRight;

	return out;
}

// Matches samp.dll CPlayerPed::GetAdditionalKeys precedence: Y=1, N=2, H=3.
template <typename HidFn, typename VkFn>
uint8_t mapAdditionalKey(HidFn&& hid, VkFn&& vk)
{
	if (vk(VkY) || hid(HidGangRecruitFollow))
		return 1;
	if (vk(VkN) || hid(HidGangIgnoreHoldPosition))
		return 2;
	if (vk(VkH))
		return 3;
	return 0;
}

template <typename HidAnalogFn, typename HidFn>
void mapVehicleSteering(HidAnalogFn&& hidAnalog, HidFn&& hid, int32_t& leftX, int32_t& leftY)
{
	float steerX = 0.0f;
	if (hidAnalog(HidVehicleSteerX, &steerX) && !std::isnan(steerX) && std::abs(steerX) > 1e-3f)
	{
		leftX = int32_t(std::lround(std::clamp(steerX, -1.0f, 1.0f) * 128.0f));
	}
	else
	{
		const bool left = hid(HidVehicleSteerLeft);
		const bool right = hid(HidVehicleSteerRight);
		leftX = (left == right) ? 0 : (left ? -128 : 128);
	}

	float steerY = 0.0f;
	if (hidAnalog(HidVehicleSteerY, &steerY) && !std::isnan(steerY))
		leftY = int32_t(std::lround(std::clamp(steerY, -1.0f, 1.0f) * 128.0f));
	else
		leftY = 0;
}

inline bool shouldImmediateSync(
	bool spectating,
	bool inVehicle,
	uint16_t effKeys,
	uint16_t lastSentKeys,
	uint8_t effAddKey,
	uint8_t lastSentAddKey,
	int16_t leftX,
	int16_t lastSentLeftX,
	int16_t leftY,
	int16_t lastSentLeftY)
{
	if (effKeys != lastSentKeys)
		return true;
	if (!spectating && effAddKey != lastSentAddKey)
		return true;
	if (!spectating && !inVehicle && (leftX != lastSentLeftX || leftY != lastSentLeftY))
		return true;
	return false;
}
}
