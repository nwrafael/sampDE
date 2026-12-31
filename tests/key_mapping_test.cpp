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

	// 12. Task ID constants match GTA SA DE task enums (0x2BC passenger, 0x2BD driver).
	{
		CHECK(TaskComplexEnterCarAsPassenger == 0x2BC);
		CHECK(TaskComplexEnterCarAsDriver == 0x2BD);
	}

	// 13. VkBitMask bounds & intra-frame tap capture (key pressed and released before tick).
	{
		VkBitMask mask {};
		CHECK(!vkMaskTest(mask, -1));
		CHECK(!vkMaskTest(mask, 256));
		vkMaskSet(mask, -1);
		vkMaskSet(mask, 256);
		vkMaskSet(mask, VkF);
		vkMaskSet(mask, VkLMenu);
		CHECK(vkMaskTest(mask, VkF));
		CHECK(vkMaskTest(mask, VkLMenu));
		CHECK(!vkMaskTest(mask, VkY));

		// Simulate intra-frame tap: instantaneous vkSet/hidSet empty, but edge mask has VkF.
		clearInputs();
		KeyContext ctx {};
		auto vkWithEdge = [&](int key) { return vkMaskTest(mask, key) || vk(key); };
		CHECK((mapPadKeys(ctx, hid, vkWithEdge) & KeySecondaryAttack) != 0);

		vkMaskClear(mask, VkF);
		CHECK(!vkMaskTest(mask, VkF));
	}

	// 14. InputTransitionFilter: suppress keys held across UI close (Enter/F) until released or re-pressed.
	{
		InputTransitionFilter filter {};
		VkBitMask emptyEdges {};
		clearInputs();

		// Frame 0: dialog is open (inactive).
		filter.update(false, emptyEdges, vk, false);
		CHECK(!filter.isVkSuppressed(VkReturn));
		CHECK(!filter.isEnterCarHidSuppressed());

		// Frame 1: dialog just closed with Enter still held down (both VK_RETURN and HidEnterCar active, no fresh edge).
		vkSet.insert(VkReturn);
		hidSet.insert(HidEnterCar);
		filter.update(true, emptyEdges, vk, true);
		CHECK(filter.isVkSuppressed(VkReturn));
		CHECK(filter.isEnterCarHidSuppressed());
		auto filteredVk = [&](int key) { return !filter.isVkSuppressed(key) && vk(key); };
		auto filteredHid = [&](int action) {
			return !(action == HidEnterCar && filter.isEnterCarHidSuppressed()) && hid(action);
		};
		KeyContext ctx {};
		CHECK(mapPadKeys(ctx, filteredHid, filteredVk) == 0);

		// Frame 2: Enter still held -> still suppressed.
		filter.update(true, emptyEdges, vk, true);
		CHECK(filter.isVkSuppressed(VkReturn));
		CHECK(filter.isEnterCarHidSuppressed());
		CHECK(mapPadKeys(ctx, filteredHid, filteredVk) == 0);

		// Frame 3: Enter released -> suppression clears.
		clearInputs();
		filter.update(true, emptyEdges, vk, false);
		CHECK(!filter.isVkSuppressed(VkReturn));
		CHECK(!filter.isEnterCarHidSuppressed());

		// Frame 4: New F press fires KeySecondaryAttack cleanly.
		vkSet.insert(VkF);
		hidSet.insert(HidEnterCar);
		VkBitMask fEdge {};
		vkMaskSet(fEdge, VkF);
		filter.update(true, fEdge, vk, true);
		CHECK(!filter.isVkSuppressed(VkF));
		CHECK(!filter.isEnterCarHidSuppressed());
		CHECK(mapPadKeys(ctx, filteredHid, filteredVk) == KeySecondaryAttack);

		// Frame 5: Back to inactive -> resets cleanly.
		filter.update(false, emptyEdges, vk, false);
		CHECK(!filter.isVkSuppressed(VkF));
		CHECK(!filter.isEnterCarHidSuppressed());
	}

	// KeyReleaseHold: brief 1-frame high-FPS tap stays asserted for >= minHoldMs before releasing.
	{
		KeyReleaseHold hold {};
		uint16_t effKeys = KeySecondaryAttack;
		uint8_t effAdd = 0;

		// T=1000ms: press F -> immediate sync, hold asserted until 1050ms.
		hold.apply(1000, effKeys, effAdd);
		CHECK(effKeys == KeySecondaryAttack);
		CHECK(shouldImmediateSync(false, false, effKeys, 0, effAdd, 0, 0, 0, 0, 0));
		hold.onSent(1000, 50, effKeys, 0, effAdd, 0);

		// T=1004ms (next frame at 250+ FPS): F released -> hold keeps KeySecondaryAttack asserted (no premature 1->0 sync).
		effKeys = 0;
		effAdd = 0;
		hold.apply(1004, effKeys, effAdd);
		CHECK(effKeys == KeySecondaryAttack);
		CHECK(!shouldImmediateSync(false, false, effKeys, KeySecondaryAttack, effAdd, 0, 0, 0, 0, 0));

		// T=1030ms (periodic sync within window): still asserted.
		effKeys = 0;
		effAdd = 0;
		hold.apply(1030, effKeys, effAdd);
		CHECK(effKeys == KeySecondaryAttack);
		hold.onSent(1030, 50, effKeys, KeySecondaryAttack, effAdd, 0);

		// T=1050ms: hold window expired -> release emits 1->0 sync cleanly.
		effKeys = 0;
		effAdd = 0;
		hold.apply(1050, effKeys, effAdd);
		CHECK(effKeys == 0);
		CHECK(shouldImmediateSync(false, false, effKeys, KeySecondaryAttack, effAdd, 0, 0, 0, 0, 0));
		hold.onSent(1050, 50, effKeys, KeySecondaryAttack, effAdd, 0);

		// Concurrent new press during hold window preserves previous held bit and extends window.
		effKeys = KeySecondaryAttack;
		effAdd = 0;
		hold.apply(2000, effKeys, effAdd);
		hold.onSent(2000, 50, effKeys, 0, effAdd, 0);
		effKeys = KeyJump; // F released 10ms later while Jump pressed
		hold.apply(2010, effKeys, effAdd);
		CHECK(effKeys == (KeySecondaryAttack | KeyJump));
		hold.onSent(2010, 50, effKeys, KeySecondaryAttack, effAdd, 0);
		effKeys = 0;
		hold.apply(2055, effKeys, effAdd);
		CHECK(effKeys == (KeySecondaryAttack | KeyJump));
		effKeys = 0;
		hold.apply(2060, effKeys, effAdd);
		CHECK(effKeys == 0);

		// Additional key (Y=1) tap also respects minimum hold window and reset() clears immediately.
		effKeys = 0;
		effAdd = 1;
		hold.apply(3000, effKeys, effAdd);
		hold.onSent(3000, 50, effKeys, 0, effAdd, 0);
		effAdd = 0;
		hold.apply(3010, effKeys, effAdd);
		CHECK(effAdd == 1);
		hold.reset();
		effAdd = 0;
		hold.apply(3015, effKeys, effAdd);
		CHECK(effAdd == 0);
	}

	// resolveRawKeyDown: WndProc held mask + GetKeyboardState + GetAsyncKeyState fallback on zeroed snapshot.
	{
		VkBitMask held {};
		std::array<uint8_t, 256> ks {};
		int asyncCalls = 0;
		auto asyncDown = [&](int vk) {
			++asyncCalls;
			return vk == VkF;
		};

		// Zeroed GetKeyboardState (e.g. Proton/Wayland cross-thread) falls back to GetAsyncKeyState.
		CHECK(resolveRawKeyDown(VkF, held, true, false, ks, asyncDown));
		CHECK(asyncCalls == 1);
		CHECK(!resolveRawKeyDown(VkY, held, true, false, ks, asyncDown));
		CHECK(asyncCalls == 2);

		// WndProc held mask returns true immediately without calling GetAsyncKeyState.
		vkMaskSet(held, VkF);
		CHECK(resolveRawKeyDown(VkF, held, true, false, ks, asyncDown));
		CHECK(asyncCalls == 2);

		// Populated GetKeyboardState (keyStateAnyDown=true) avoids GetAsyncKeyState for unpressed keys.
		held = {};
		ks[VkY] = 0x80;
		CHECK(resolveRawKeyDown(VkY, held, true, true, ks, asyncDown));
		CHECK(!resolveRawKeyDown(VkF, held, true, true, ks, asyncDown));
		CHECK(asyncCalls == 2);

		// Failed GetKeyboardState (keyStateValid=false) falls back to GetAsyncKeyState.
		CHECK(resolveRawKeyDown(VkF, held, false, false, ks, asyncDown));
		CHECK(asyncCalls == 3);

		// Out-of-range VK returns false safely.
		CHECK(!resolveRawKeyDown(-1, held, true, false, ks, asyncDown));
		CHECK(!resolveRawKeyDown(256, held, true, false, ks, asyncDown));
	}

	// On-foot F with melee weapon (Nite Stick, weapon 3) and unarmed emits KeySecondaryAttack unless entering car as driver.
	{
		clearInputs();
		vkSet.insert(VkF);
		KeyContext ctx {};
		ctx.inVehicle = false;
		ctx.suppressFire = shouldSuppressFire(false, true, 3, 1); // Nite Stick
		ctx.enteringCarAsDriver = false;
		CHECK(!ctx.suppressFire);
		CHECK(mapPadKeys(ctx, hid, vk) == KeySecondaryAttack);

		ctx.enteringCarAsDriver = true;
		CHECK(mapPadKeys(ctx, hid, vk) == 0);
	}

	if (failures)
		return EXIT_FAILURE;
	std::printf("key_mapping_test: all passed\n");
	return EXIT_SUCCESS;
}
