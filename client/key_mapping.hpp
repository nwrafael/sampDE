#pragma once

#include <algorithm>
#include <array>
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

// GTA SA task IDs for vehicle entry tasks.
constexpr int32_t TaskComplexEnterCarAsPassenger = 0x2BC;
constexpr int32_t TaskComplexEnterCarAsDriver = 0x2BD;

using VkBitMask = std::array<uint64_t, 4>;

inline bool vkMaskTest(const VkBitMask& mask, int vk)
{
	return vk >= 0 && vk < 256 && ((mask[size_t(vk >> 6)] & (uint64_t(1) << (vk & 63))) != 0);
}

inline void vkMaskSet(VkBitMask& mask, int vk)
{
	if (vk >= 0 && vk < 256)
		mask[size_t(vk >> 6)] |= (uint64_t(1) << (vk & 63));
}

inline void vkMaskClear(VkBitMask& mask, int vk)
{
	if (vk >= 0 && vk < 256)
		mask[size_t(vk >> 6)] &= ~(uint64_t(1) << (vk & 63));
}

// Suppresses keys that were already physically held when gameplay input resumed (e.g. Enter closing
// chat/dialog or F closing a menu) until released or freshly re-pressed, preventing spurious sync leaks.
struct InputTransitionFilter
{
	bool prevActive = false;
	VkBitMask suppressedVk {};
	bool suppressEnterCarHid = false;

	template <typename VkDownFn>
	void update(bool active, const VkBitMask& edgePressed, VkDownFn&& isDown, bool enterCarHidDown)
	{
		if (!active)
		{
			prevActive = false;
			suppressedVk = {};
			suppressEnterCarHid = false;
			return;
		}
		if (!prevActive)
		{
			prevActive = true;
			suppressedVk = {};
			for (int vk = 0; vk < 256; ++vk)
			{
				if (!vkMaskTest(edgePressed, vk) && isDown(vk))
					vkMaskSet(suppressedVk, vk);
			}
			const bool freshEnterEdge = vkMaskTest(edgePressed, VkF) || vkMaskTest(edgePressed, VkReturn);
			suppressEnterCarHid = !freshEnterEdge && (enterCarHidDown || vkMaskTest(suppressedVk, VkF) || vkMaskTest(suppressedVk, VkReturn));
			return;
		}
		for (size_t w = 0; w < 4; ++w)
		{
			uint64_t bits = suppressedVk[w];
			if (!bits)
				continue;
			bits &= ~edgePressed[w];
			uint64_t remaining = bits;
			while (remaining)
			{
				const uint64_t lsb = remaining & (~remaining + 1);
				unsigned bit = 0;
				uint64_t tmp = lsb;
				while (tmp >>= 1)
					++bit;
				const int vk = int((w << 6) | bit);
				if (!isDown(vk))
					bits &= ~lsb;
				remaining &= ~lsb;
			}
			suppressedVk[w] = bits;
		}
		if (suppressEnterCarHid)
		{
			const bool freshEnterEdge = vkMaskTest(edgePressed, VkF) || vkMaskTest(edgePressed, VkReturn);
			if (freshEnterEdge || (!enterCarHidDown && !vkMaskTest(suppressedVk, VkF) && !vkMaskTest(suppressedVk, VkReturn)))
				suppressEnterCarHid = false;
		}
	}

	bool isVkSuppressed(int vk) const { return vkMaskTest(suppressedVk, vk); }
	bool isEnterCarHidSuppressed() const { return suppressEnterCarHid; }
};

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

// Keeps newly pressed key bits asserted for at least a minimum sync window (~50 ms) before emitting a 1->0
// release sync. At uncapped high FPS (e.g. 278 FPS = 3.6 ms/frame), a 1-frame tap would otherwise send press
// and release UNRELIABLE_SEQUENCED packets 3.6 ms apart, allowing the release packet to supersede the press
// over real network RTT before the server processes OnPlayerKeyStateChange.
struct KeyReleaseHold
{
	uint16_t heldKeys = 0;
	uint8_t heldAddKey = 0;
	uint64_t holdUntilMs = 0;

	void reset() noexcept
	{
		heldKeys = 0;
		heldAddKey = 0;
		holdUntilMs = 0;
	}

	void apply(uint64_t nowMs, uint16_t& effKeys, uint8_t& effAddKey) noexcept
	{
		if (nowMs < holdUntilMs)
		{
			effKeys |= heldKeys;
			if (effAddKey == 0 && heldAddKey != 0)
				effAddKey = heldAddKey;
		}
		else
		{
			heldKeys = 0;
			heldAddKey = 0;
		}
	}

	void onSent(
		uint64_t nowMs,
		uint64_t minHoldMs,
		uint16_t sentKeys,
		uint16_t prevKeys,
		uint8_t sentAddKey,
		uint8_t prevAddKey) noexcept
	{
		const uint16_t newlyPressed = uint16_t(sentKeys & ~prevKeys);
		const bool newAdd = sentAddKey != 0 && sentAddKey != prevAddKey;
		if (newlyPressed != 0 || newAdd)
		{
			if (nowMs >= holdUntilMs)
			{
				heldKeys = newlyPressed;
				heldAddKey = newAdd ? sentAddKey : 0;
			}
			else
			{
				heldKeys |= newlyPressed;
				if (newAdd)
					heldAddKey = sentAddKey;
			}
			holdUntilMs = nowMs + minHoldMs;
		}
		else if (nowMs >= holdUntilMs)
		{
			heldKeys = 0;
			heldAddKey = 0;
		}
	}
};

// Pure helper for rawKeyDown resolution: combines WndProc held state, GetKeyboardState snapshot,
// and GetAsyncKeyState fallback when GetKeyboardState fails or returns an all-zero snapshot
// (e.g. cross-thread polling or Proton/Wayland input state lag).
template <typename AsyncKeyFn>
bool resolveRawKeyDown(
	int vk,
	const VkBitMask& heldMask,
	bool keyStateValid,
	bool keyStateAnyDown,
	const std::array<uint8_t, 256>& keyState,
	AsyncKeyFn&& asyncKeyDown)
{
	if (vk < 0 || vk >= 256)
		return false;
	if (vkMaskTest(heldMask, vk))
		return true;
	if (keyStateValid && (keyState[size_t(vk)] & 0x80) != 0)
		return true;
	if (!keyStateValid || !keyStateAnyDown)
		return asyncKeyDown(vk);
	return false;
}
}
