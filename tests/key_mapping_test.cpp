#include "key_mapping.hpp"

#include <cstdio>
#include <cstdlib>
#include <limits>
#include <unordered_map>
#include <unordered_set>

namespace
{
int failures = 0;

void check(bool cond, const char* expr, int line)
{
	if (!cond)
	{
		std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
		++failures;
	}
}

#define CHECK(x) check((x), #x, __LINE__)
}

int main()
{
	using namespace sampde::keys;

	std::unordered_set<int> hidSet;
	std::unordered_set<int> vkSet;
	std::unordered_map<int, float> hidAnalogs;

	auto hid = [&](int action) { return hidSet.count(action) != 0; };
	auto vk = [&](int key) { return vkSet.count(key) != 0; };
	auto hidAnalog = [&](int action, float* out) {
		const auto it = hidAnalogs.find(action);
		if (it == hidAnalogs.end())
		{
			if (out)
				*out = 0.0f;
			return false;
		}
		if (out)
			*out = it->second;
		return true;
	};

	auto clearInputs = [&]() {
		hidSet.clear();
		vkSet.clear();
		hidAnalogs.clear();
	};

	// 1. On-foot: F / Enter / HidEnterCar -> KEY_SECONDARY_ATTACK (0x0010), suppressed only when entering car as driver.
	{
		clearInputs();
		KeyContext ctx {};
		hidSet.insert(HidEnterCar);
		CHECK(mapPadKeys(ctx, hid, vk) == KeySecondaryAttack);

		ctx.enteringCarAsDriver = true;
		CHECK(mapPadKeys(ctx, hid, vk) == 0);

		clearInputs();
		vkSet.insert(VkF);
		ctx.enteringCarAsDriver = false;
		CHECK(mapPadKeys(ctx, hid, vk) == KeySecondaryAttack);

		clearInputs();
		vkSet.insert(VkReturn);
		CHECK(mapPadKeys(ctx, hid, vk) == KeySecondaryAttack);
	}

	// 2. On-foot core mappings + LookLeft/LookRight never set on foot.
	{
		clearInputs();
		KeyContext ctx {};
		hidSet = { HidSwapWeaponsPurchaseAndPhone, HidCrouch, HidAttack, HidSprint, HidJump,
			HidEnterAndExitTargeting, HidPedLookBack, HidPedStealth,
			HidVehicleLookLeft, HidVehicleLookRight };
		const uint16_t got = mapPadKeys(ctx, hid, vk);
		const uint16_t expected = KeyAction | KeyCrouch | KeyFire | KeySprint | KeyJump
			| KeyHandbrake | KeySubmission | KeyWalk;
		CHECK(got == expected);
		CHECK((got & (KeyLookLeft | KeyLookRight)) == 0);
	}

	// 3. On-foot KeyFire suppression on empty firearm clip, but not melee (<=15) or parachute (46).
	{
		CHECK(!shouldSuppressFire(false, false, 24, 0));
		CHECK(!shouldSuppressFire(true, true, 24, 0));
		CHECK(!shouldSuppressFire(false, true, 0, 0));
		CHECK(!shouldSuppressFire(false, true, 15, 0));
		CHECK(!shouldSuppressFire(false, true, 46, 0));
		CHECK(shouldSuppressFire(false, true, 24, 0));
		CHECK(!shouldSuppressFire(false, true, 24, 7));

		clearInputs();
		hidSet.insert(HidAttack);
		KeyContext ctx {};
		ctx.suppressFire = true;
		CHECK(mapPadKeys(ctx, hid, vk) == 0);
	}

	// 4. On-foot KeyWalk Alt+Tab guard (VK_LMENU without VK_TAB).
	{
		clearInputs();
		KeyContext ctx {};
		vkSet.insert(VkLMenu);
		CHECK(mapPadKeys(ctx, hid, vk) == KeyWalk);
		vkSet.insert(VkTab);
		CHECK((mapPadKeys(ctx, hid, vk) & KeyWalk) == 0);
		CHECK((mapPadKeys(ctx, hid, vk) & KeyAction) != 0);
	}

	// 5. In-vehicle mappings: LookLeft/LookRight enabled, KeyWalk disabled, EnterCar never suppressed by enteringCarAsDriver.
	{
		clearInputs();
		KeyContext ctx {};
		ctx.inVehicle = true;
		ctx.enteringCarAsDriver = true;
		ctx.suppressFire = true;
		hidSet = { HidNitro, HidHorn, HidVehicleGuns, HidAccelerate, HidEnterCar, HidBrake,
			HidVehicleLookRight, HidHandbrake, HidVehicleLookLeft, HidVigilanteAndMiscVehicle, HidPedStealth };
		const uint16_t got = mapPadKeys(ctx, hid, vk);
		const uint16_t expected = KeyAction | KeyCrouch | KeyFire | KeySprint | KeySecondaryAttack
			| KeyJump | KeyLookRight | KeyHandbrake | KeyLookLeft | KeySubmission;
		CHECK(got == expected);
		CHECK((got & KeyWalk) == 0);
	}

	// 6. Analog keys via right stick thresholds, HID, and Numpad.
	{
		clearInputs();
		KeyContext ctx {};
		ctx.rightY = -65;
		ctx.rightX = 65;
		CHECK(mapPadKeys(ctx, hid, vk) == (KeyAnalogUp | KeyAnalogRight));

		ctx.rightY = 65;
		ctx.rightX = -65;
		CHECK(mapPadKeys(ctx, hid, vk) == (KeyAnalogDown | KeyAnalogLeft));

		ctx.rightX = 0;
		ctx.rightY = 0;
		vkSet = { VkNumpad8, VkNumpad2, VkNumpad4, VkNumpad6 };
		CHECK(mapPadKeys(ctx, hid, vk) == (KeyAnalogUp | KeyAnalogDown | KeyAnalogLeft | KeyAnalogRight));
	}

	// 7. Additional keys precedence: Y (1) > N (2) > H (3), plus gamepad HID.
	{
		clearInputs();
		CHECK(mapAdditionalKey(hid, vk) == 0);
		vkSet.insert(VkH);
		CHECK(mapAdditionalKey(hid, vk) == 3);
		hidSet.insert(HidGangIgnoreHoldPosition);
		CHECK(mapAdditionalKey(hid, vk) == 2);
		hidSet.insert(HidGangRecruitFollow);
		CHECK(mapAdditionalKey(hid, vk) == 1);
	}

	// 8. Vehicle steering: analog HID_MAPPING_VEHICLE_STEER_X/Y and digital fallback LEFT/RIGHT.
	{
		clearInputs();
		int32_t lx = 99, ly = 99;
		hidAnalogs[HidVehicleSteerX] = -0.5f;
		hidAnalogs[HidVehicleSteerY] = 1.0f;
		mapVehicleSteering(hidAnalog, hid, lx, ly);
		CHECK(lx == -64);
		CHECK(ly == 128);

		clearInputs();
		hidAnalogs[HidVehicleSteerX] = 0.0f;
		hidSet.insert(HidVehicleSteerLeft);
		mapVehicleSteering(hidAnalog, hid, lx, ly);
		CHECK(lx == -128);
		CHECK(ly == 0);

		hidSet.insert(HidVehicleSteerRight);
		mapVehicleSteering(hidAnalog, hid, lx, ly);
		CHECK(lx == 0);

		hidSet.erase(HidVehicleSteerLeft);
		mapVehicleSteering(hidAnalog, hid, lx, ly);
		CHECK(lx == 128);
	}

	// 9. Immediate sync triggers: wKeys, additionalKey, and on-foot leftX/leftY changes.
	{
		CHECK(!shouldImmediateSync(false, false, 0, 0, 0, 0, 0, 0, 0, 0));
		CHECK(shouldImmediateSync(false, false, KeySecondaryAttack, 0, 0, 0, 0, 0, 0, 0));
		CHECK(shouldImmediateSync(false, false, 0, 0, 1, 0, 0, 0, 0, 0));
		CHECK(shouldImmediateSync(false, false, 0, 0, 0, 0, 128, 0, 0, 0));
		CHECK(shouldImmediateSync(false, false, 0, 0, 0, 0, 0, 0, -128, 0));
		// In-vehicle and spectating do not trigger immediate sync on leftX/leftY alone.
		CHECK(!shouldImmediateSync(false, true, 0, 0, 0, 0, 128, 0, 0, 0));
		CHECK(!shouldImmediateSync(true, false, 0, 0, 1, 0, 128, 0, -128, 0));
	}

	// 10. Boundary: NaN / ±Inf / huge analog steering must clamp safely without overflow UB.
	{
		constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
		constexpr float kInf = std::numeric_limits<float>::infinity();
		int32_t lx = 99, ly = 99;

		clearInputs();
		hidAnalogs[HidVehicleSteerX] = kInf;
		hidAnalogs[HidVehicleSteerY] = kInf;
		mapVehicleSteering(hidAnalog, hid, lx, ly);
		CHECK(lx == 128);
		CHECK(ly == 128);

		clearInputs();
		hidAnalogs[HidVehicleSteerX] = -kInf;
		hidAnalogs[HidVehicleSteerY] = -kInf;
		mapVehicleSteering(hidAnalog, hid, lx, ly);
		CHECK(lx == -128);
		CHECK(ly == -128);

		clearInputs();
		hidAnalogs[HidVehicleSteerX] = 1e30f;
		hidAnalogs[HidVehicleSteerY] = -1e30f;
		mapVehicleSteering(hidAnalog, hid, lx, ly);
		CHECK(lx == 128);
		CHECK(ly == -128);

		// NaN analog steerX falls back to digital left/right; NaN steerY yields 0.
		clearInputs();
		hidAnalogs[HidVehicleSteerX] = kNaN;
		hidAnalogs[HidVehicleSteerY] = kNaN;
		mapVehicleSteering(hidAnalog, hid, lx, ly);
		CHECK(lx == 0);
		CHECK(ly == 0);

		hidSet.insert(HidVehicleSteerLeft);
		mapVehicleSteering(hidAnalog, hid, lx, ly);
		CHECK(lx == -128);
		CHECK(ly == 0);
	}

	// 11. Simultaneous conflicting keys: left+right steering, accelerate+brake, sprint+crouch, look left+right.
	{
		clearInputs();
		int32_t lx = 42, ly = 42;
		hidSet = { HidVehicleSteerLeft, HidVehicleSteerRight };
		mapVehicleSteering(hidAnalog, hid, lx, ly);
		CHECK(lx == 0);
		CHECK(ly == 0);

		clearInputs();
		KeyContext ctx {};
		ctx.inVehicle = true;
		hidSet = { HidAccelerate, HidBrake, HidVehicleLookLeft, HidVehicleLookRight };
		const uint16_t vehKeys = mapPadKeys(ctx, hid, vk);
		CHECK((vehKeys & KeySprint) != 0);
		CHECK((vehKeys & KeyJump) != 0);
		CHECK((vehKeys & KeyLookLeft) != 0);
		CHECK((vehKeys & KeyLookRight) != 0);

		clearInputs();
		ctx.inVehicle = false;
		hidSet = { HidSprint, HidCrouch };
		const uint16_t footKeys = mapPadKeys(ctx, hid, vk);
		CHECK(footKeys == (KeySprint | KeyCrouch));
	}

	if (failures)
		return EXIT_FAILURE;
	std::printf("key_mapping_test: all passed\n");
	return EXIT_SUCCESS;
}
