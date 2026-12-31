#include "custom_models.hpp"
#include "materials.hpp"
#include "preview.hpp"
#include "world.hpp"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

int main()
{
	using namespace sampde::materials;
	using namespace sampde::world;

	// 1. effectiveMaterialAbgr: alpha-0 non-zero RGB renders opaque, 0 stays 0, non-zero alpha preserved.
	assert(effectiveMaterialAbgr(0x00000000u) == 0x00000000u);
	assert(effectiveMaterialAbgr(0x00FF8040u) == 0xFFFF8040u);
	assert(effectiveMaterialAbgr(0x80FF8040u) == 0x80FF8040u);
	assert(effectiveMaterialAbgr(0xFFFF8040u) == 0xFFFF8040u);

	// 2. sanitizeAssetToken: '-' and ' ' -> '_', lowercase ASCII, strips invalid punctuation.
	assert(sanitizeAssetToken("green-2") == "green_2");
	assert(sanitizeAssetToken("Grey-80-Percent") == "grey_80_percent");
	assert(sanitizeAssetToken("Map Markers!") == "map_markers");
	assert(sanitizeAssetToken("") == "");

	// 3. fnv1a64Norm: allocation-free case/punctuation-insensitive equivalence.
	assert(fnv1a64Norm("green-2") == fnv1a64Norm("GREEN_2"));
	assert(fnv1a64Norm("green-2") == fnv1a64Norm("green2"));
	assert(fnv1a64Norm("grey-80-percent") != fnv1a64Norm("grey-70-percent"));

	// 4. MidCacheKey + LruCache: bounded capacity, LRU eviction, promote-on-find.
	LruCache<MidCacheKey, int, MidCacheKeyHash> midCache(2);
	const MidCacheKey k1 { 10, 20, 0xFF112233u, 0 };
	const MidCacheKey k2 { 10, 21, 0xFF112233u, 0 };
	const MidCacheKey k3 { 10, 20, 0xFF112233u, 1 };
	midCache.put(k1, 100);
	midCache.put(k2, 200);
	assert(midCache.size() == 2);
	// Touch k1 so k2 becomes LRU.
	assert(midCache.find(k1) && *midCache.find(k1) == 100);
	midCache.put(k3, 300);
	assert(midCache.size() == 2);
	assert(midCache.find(k1) && *midCache.find(k1) == 100);
	assert(midCache.find(k3) && *midCache.find(k3) == 300);
	assert(midCache.find(k2) == nullptr);
	midCache.clear();
	assert(midCache.size() == 0);

	// 5. PendingModelRefCounter: O(1) refcounting for async model streaming.
	PendingModelRefCounter refs;
	assert(refs.count(1234) == 0);
	refs.add(1234);
	refs.add(1234);
	assert(refs.count(1234) == 2);
	assert(!refs.release(1234));
	assert(refs.count(1234) == 1);
	assert(refs.release(1234));
	assert(refs.count(1234) == 0);
	assert(refs.release(1234)); // idempotent when absent

	// 6. RemoveBounds2D: fast 2D AABB reject for RemoveBuilding(model == -1).
	RemoveBounds2D bounds;
	assert(!bounds.contains(0.0f, 0.0f));
	bounds.expand(100.0f, 200.0f, 25.0f);
	assert(bounds.contains(100.0f, 200.0f));
	assert(bounds.contains(125.0f, 175.0f));
	assert(!bounds.contains(126.0f, 200.0f));
	assert(!bounds.contains(100.0f, 226.0f));
	bounds.expand(-50.0f, 400.0f, 10.0f);
	assert(bounds.contains(-60.0f, 410.0f));
	assert(!bounds.contains(-61.0f, 400.0f));
	bounds.reset();
	assert(!bounds.contains(100.0f, 200.0f));

	// 7. COccluder layout (18-byte stride), 0.25x coordinate scale, 500-unit range check & geometry zeroing.
	static_assert(sizeof(COccluder) == 18);
	COccluder occ {};
	occ.midX = 400; // 100.0
	occ.midY = -800; // -200.0
	occ.midZ = 80; // 20.0
	occ.widthY = 120;
	occ.widthX = 160;
	occ.height = 200;
	occ.rotZ = 11;
	occ.rotY = 22;
	occ.rotX = 33;
	occ.flagsAndNext = 0x8123;
	assert(isOccluderInRange(occ, { 100.0f, -200.0f, 20.0f }));
	assert(isOccluderInRange(occ, { 599.0f, -200.0f, 20.0f }));
	assert(!isOccluderInRange(occ, { 600.0f, -200.0f, 20.0f })); // strictly < 500.0 (samp.dll sub_1009D0C0)
	assert(!isOccluderInRange(occ, { 100.0f, -200.0f, 520.0f }));
	zeroOccluderGeometry(occ);
	assert(occ.midX == 0 && occ.midY == 0 && occ.midZ == 0 && occ.widthY == 0 && occ.widthX == 0 && occ.height == 0);
	assert(occ.rotZ == 11 && occ.rotY == 22 && occ.rotX == 33 && occ.flagsAndNext == 0x8123);

	// 8. shouldRefreshLos: first check, fresh cache, stale cache, clock wrap.
	assert(shouldRefreshLos(1000, 0));
	assert(!shouldRefreshLos(1050, 1000, 80));
	assert(!shouldRefreshLos(1079, 1000, 80));
	assert(shouldRefreshLos(1080, 1000, 80));
	assert(shouldRefreshLos(1200, 1000, 80));
	assert(shouldRefreshLos(500, 1000, 80)); // monotonic rollback safety

	// 9. WeaponPickupSlots: slot tracking for DestroyWeaponPickup (RPC 151) & PickedUpWeapon (RPC 97).
	WeaponPickupSlots<int32_t> weaponSlots;
	assert(weaponSlots.empty());
	weaponSlots.emplace(3, 1001);
	weaponSlots.emplace(7, 1002);
	assert(weaponSlots.size() == 2);
	assert(weaponSlots.find(3) && *weaponSlots.find(3) == 1001);
	assert(weaponSlots.find(4) == nullptr);
	int32_t removed = -1;
	assert(weaponSlots.erase(3, &removed) && removed == 1001);
	assert(!weaponSlots.erase(3)); // idempotent
	assert(weaponSlots.size() == 1);
	weaponSlots.clear();
	assert(weaponSlots.empty());

	// 10. SetObjectMaterialText parity helpers (samp.dll CMaterialText::Create @ 0x100708B0):
	assert(materialTextFontHeight(0) == 1);
	assert(materialTextFontHeight(24) == 24); // positive cell height, NOT -24

	assert(effectiveMaterialTextBgArgb(0x00000000u) == 0x00000000u); // transparent (A8R8G8B8)
	assert(effectiveMaterialTextBgArgb(0x000044FFu) == 0xFF0044FFu); // non-zero RGB -> opaque (X8R8G8B8)
	assert(effectiveMaterialTextBgArgb(0x80112233u) == 0xFF112233u); // non-zero -> opaque (X8R8G8B8)
	assert(effectiveMaterialTextBgArgb(0xFF000000u) == 0xFF000000u); // opaque black

	assert(materialTextStartY(128, 48, 0) == 0);  // LEFT: top-aligned (DT_LEFT | DT_NOCLIP)
	assert(materialTextStartY(128, 48, 1) == 40); // CENTER: vertically centered (DT_CENTER | DT_VCENTER | DT_NOCLIP)
	assert(materialTextStartY(128, 48, 2) == 0);  // RIGHT: top-aligned (DT_RIGHT | DT_NOCLIP)

	// 11. isValidPhysicalWorldCoord: SA-MP OOB map coordinates (up to +-25000.0) allowed, huge/NaN/Inf rejected.
	assert(isValidPhysicalWorldCoord(0.0f, 0.0f));
	assert(isValidPhysicalWorldCoord(4222.30f, 5228.02f));
	assert(isValidPhysicalWorldCoord(-20000.0f, 20000.0f));
	assert(isValidPhysicalWorldCoord(25000.0f, -25000.0f));
	assert(!isValidPhysicalWorldCoord(25000.1f, 0.0f));
	assert(!isValidPhysicalWorldCoord(0.0f, -25001.0f));
	assert(!isValidPhysicalWorldCoord(NAN, 0.0f));
	assert(!isValidPhysicalWorldCoord(0.0f, INFINITY));
	assert(!isValidPhysicalWorldCoord(-INFINITY, 0.0f));

	// 12. effectiveObjectCullDistanceCm: <= 0 / non-finite -> 300 m default, clamped to [10, 350] m,
	//     scaled by 250 cm/m (compensates Low r.ViewDistanceScale = 0.4, caps at 87500 cm).
	assert(std::fabs(effectiveObjectCullDistanceCm(0.0f) - 75000.0f) < 1e-3f);
	assert(std::fabs(effectiveObjectCullDistanceCm(-10.0f) - 75000.0f) < 1e-3f);
	assert(std::fabs(effectiveObjectCullDistanceCm(NAN) - 75000.0f) < 1e-3f);
	assert(std::fabs(effectiveObjectCullDistanceCm(INFINITY) - 75000.0f) < 1e-3f);
	assert(std::fabs(effectiveObjectCullDistanceCm(5.0f) - 2500.0f) < 1e-3f);
	assert(std::fabs(effectiveObjectCullDistanceCm(10.0f) - 2500.0f) < 1e-3f);
	assert(std::fabs(effectiveObjectCullDistanceCm(50.0f) - 12500.0f) < 1e-3f);
	assert(std::fabs(effectiveObjectCullDistanceCm(100.0f) - 25000.0f) < 1e-3f);
	assert(std::fabs(effectiveObjectCullDistanceCm(200.0f) - 50000.0f) < 1e-3f);
	assert(std::fabs(effectiveObjectCullDistanceCm(300.0f) - 75000.0f) < 1e-3f);
	assert(std::fabs(effectiveObjectCullDistanceCm(350.0f) - 87500.0f) < 1e-3f);
	assert(std::fabs(effectiveObjectCullDistanceCm(600.0f) - 87500.0f) < 1e-3f);

	// 13. ModelPinLru: bounded capacity, MRU promotion, LRU eviction, clear-with-release callback.
	{
		ModelPinLru pinLru(3);
		assert(pinLru.empty() && pinLru.capacity() == 3);
		auto r1 = pinLru.touch(101);
		assert(r1.inserted && !r1.evicted.has_value());
		auto r2 = pinLru.touch(102);
		assert(r2.inserted && !r2.evicted.has_value());
		auto r3 = pinLru.touch(103);
		assert(r3.inserted && !r3.evicted.has_value());
		assert(pinLru.size() == 3 && pinLru.contains(101) && pinLru.contains(102) && pinLru.contains(103));

		// Re-touch 101: promotes to MRU, no new insert, no eviction; 102 is now LRU tail.
		auto r1Again = pinLru.touch(101);
		assert(!r1Again.inserted && !r1Again.evicted.has_value());
		assert(pinLru.size() == 3);

		// Insert 104: evicts 102 (LRU tail).
		auto r4 = pinLru.touch(104);
		assert(r4.inserted && r4.evicted.has_value() && *r4.evicted == 102);
		assert(pinLru.size() == 3 && !pinLru.contains(102) && pinLru.contains(101) && pinLru.contains(103) && pinLru.contains(104));

		// Clear invokes release callback once per pinned unique model.
		int releaseCount = 0;
		int32_t releaseSum = 0;
		pinLru.clear([&](int32_t m) {
			++releaseCount;
			releaseSum += m;
		});
		assert(releaseCount == 3 && releaseSum == (101 + 103 + 104));
		assert(pinLru.empty() && !pinLru.contains(101));
	}

	// 14. classifyMaterialApply: samp.dll model == 0 (blanktex) and model == -1 (0xFFFF) parity.
	{
		// model == 0, none, abgr == 0 -> SolidBlank white (NEVER RevertToOriginal!)
		const auto p1 = classifyMaterialApply(0, "none", "none", 0);
		assert(p1.mode == MaterialApplyMode::SolidBlank && p1.abgr == 0xFFFFFFFFu);

		// model == 0 with non-"none" txd/tex -> still SolidBlank (samp.dll ignores txd/tex for model == 0)
		const auto p2 = classifyMaterialApply(0, "a", "a", 0xFF008000u);
		assert(p2.mode == MaterialApplyMode::SolidBlank && p2.abgr == 0xFF008000u);

		const auto p3 = classifyMaterialApply(0, "dummy", "dummy", 0);
		assert(p3.mode == MaterialApplyMode::SolidBlank && p3.abgr == 0xFFFFFFFFu);

		// model > 0 && <= 20000 with none/none -> SolidBlank (white when abgr == 0, opaque-promoted when RGB)
		const auto p4 = classifyMaterialApply(19466, "none", "none", 0);
		assert(p4.mode == MaterialApplyMode::SolidBlank && p4.abgr == 0xFFFFFFFFu);

		const auto p5 = classifyMaterialApply(19466, "", "NONE", 0x00112233u);
		assert(p5.mode == MaterialApplyMode::SolidBlank && p5.abgr == 0xFF112233u);

		// model == 0xFFFF (-1) or > 20000:
		const auto p6 = classifyMaterialApply(0xFFFFu, "none", "none", 0);
		assert(p6.mode == MaterialApplyMode::RevertToOriginal && p6.abgr == 0u);

		const auto p7 = classifyMaterialApply(0xFFFFu, "none", "none", 0xFF00FF00u);
		assert(p7.mode == MaterialApplyMode::SolidBlank && p7.abgr == 0xFF00FF00u);

		const auto p8 = classifyMaterialApply(0xFFFFu, "txd", "tex", 0x00224466u);
		assert(p8.mode == MaterialApplyMode::TintExisting && p8.abgr == 0xFF224466u);

		const auto p9 = classifyMaterialApply(20001u, "txd", "tex", 0);
		assert(p9.mode == MaterialApplyMode::RevertToOriginal && p9.abgr == 0u);

		// Standard texture/material resolution:
		const auto p10 = classifyMaterialApply(16640, "a51", "concreteyellow256 copy", 0);
		assert(p10.mode == MaterialApplyMode::ResolveTexture && p10.abgr == 0u);

		const auto p11 = classifyMaterialApply(16640, "a51", "concreteyellow256 copy", 0x00ABCDEFu);
		assert(p11.mode == MaterialApplyMode::ResolveTexture && p11.abgr == 0xFFABCDEFu);
	}

	// 15. abgrToBgra: SA-MP ABGR (0xAABBGGRR) -> UE4 PF_B8G8R8A8 little-endian uint32 (0xAARRGGBB).
	{
		assert(abgrToBgra(0xFF0000FFu) == 0xFFFF0000u); // opaque red
		assert(abgrToBgra(0xFF00AA00u) == 0xFF00AA00u); // opaque green
		assert(abgrToBgra(0xFFFF0000u) == 0xFF0000FFu); // opaque blue
		assert(abgrToBgra(0x80112233u) == 0x80332211u); // translucent
		assert(abgrToBgra(0xFFFFFFFFu) == 0xFFFFFFFFu); // white
	}

	// 16. shouldSuppressNullActorCollision: 1500ms grace period avoids frame-0 false positives.
	{
		assert(!shouldSuppressNullActorCollision(1000, 1000, false, false)); // frame 0 -> never disable
		assert(!shouldSuppressNullActorCollision(2499, 1000, false, false)); // 1499ms -> still in grace
		assert(shouldSuppressNullActorCollision(2500, 1000, false, false));  // 1500ms -> suppress
		assert(!shouldSuppressNullActorCollision(2500, 1000, true, false));  // actor exists -> never suppress
		assert(!shouldSuppressNullActorCollision(2500, 1000, false, true));  // already suppressed -> no-op
		assert(!shouldSuppressNullActorCollision(500, 1000, false, false));  // clock rollback safety
		assert(!shouldSuppressNullActorCollision(5000, 0, false, false));    // unspawned sentinel
	}

	// 17. SMDT v1 sidecar header validation & vanilla fallback patch precedence.
	{
		using namespace sampde::custom_models;

		// Header validation: valid models-only and models+anims+COL3 buffers.
		auto makeBuf = [](const SidecarHeader& h, size_t totalBytes) {
			std::vector<uint8_t> buf(totalBytes, 0);
			if (totalBytes >= sizeof(SidecarHeader))
				std::memcpy(buf.data(), &h, sizeof(SidecarHeader));
			return buf;
		};

		SidecarHeader out {};
		const SidecarHeader validEmpty { SidecarMagic, SidecarVersion, 0, 0, 32, 0 };
		auto bEmpty = makeBuf(validEmpty, sizeof(SidecarHeader));
		assert(validateSidecarBuffer(bEmpty.data(), bEmpty.size(), &out));
		assert(out.magic == SidecarMagic && out.version == SidecarVersion && out.modelCount == 0);

		const size_t fullSize = sizeof(SidecarHeader) + 2 * sizeof(SidecarModel) + 1 * sizeof(SidecarAnim) + 64;
		const SidecarHeader validFull {
			SidecarMagic,
			SidecarVersion,
			2,
			1,
			sizeof(SidecarHeader) + 2 * sizeof(SidecarModel) + 1 * sizeof(SidecarAnim),
			64,
		};
		auto bFull = makeBuf(validFull, fullSize);
		assert(validateSidecarBuffer(bFull.data(), bFull.size(), &out));
		assert(out.modelCount == 2 && out.animCount == 1 && out.colSize == 64);

		// Invalid cases: null, truncated header, bad magic, bad version, truncated tables, OOB/overflow COL3.
		assert(!validateSidecarBuffer(nullptr, 64));
		assert(!validateSidecarBuffer(bEmpty.data(), sizeof(SidecarHeader) - 1));

		auto badMagic = validEmpty;
		badMagic.magic = 0x12345678u;
		auto bBadMagic = makeBuf(badMagic, sizeof(SidecarHeader));
		assert(!validateSidecarBuffer(bBadMagic.data(), bBadMagic.size()));

		auto badVer = validEmpty;
		badVer.version = 2;
		auto bBadVer = makeBuf(badVer, sizeof(SidecarHeader));
		assert(!validateSidecarBuffer(bBadVer.data(), bBadVer.size()));

		assert(!validateSidecarBuffer(bFull.data(), fullSize - 1)); // COL3 truncated by 1 byte
		assert(!validateSidecarBuffer(bFull.data(), sizeof(SidecarHeader) + sizeof(SidecarModel))); // models truncated

		auto overflowCol = validEmpty;
		overflowCol.colOffset = UINT64_MAX - 8;
		overflowCol.colSize = 16;
		auto bOverflow = makeBuf(overflowCol, sizeof(SidecarHeader));
		assert(!validateSidecarBuffer(bOverflow.data(), bOverflow.size()));

		// Precedence: kVanillaAssetFixes > vanillaFallbackModels > kDanglingVanillaModels unlink.
		assert(resolveVanillaModelAction(true, true, true, false) == VanillaPatchAction::ApplyNativeFix);
		assert(resolveVanillaModelAction(true, true, false, false) == VanillaPatchAction::ApplyNativeFix);
		assert(resolveVanillaModelAction(true, false, true, false) == VanillaPatchAction::ApplyNativeFix);
		assert(resolveVanillaModelAction(false, true, true, false) == VanillaPatchAction::ApplyVanillaFallback);
		assert(resolveVanillaModelAction(false, true, false, false) == VanillaPatchAction::ApplyVanillaFallback);
		assert(resolveVanillaModelAction(false, false, true, false) == VanillaPatchAction::UnlinkDangling);
		assert(resolveVanillaModelAction(false, false, true, true) == VanillaPatchAction::KeepOriginal);
		assert(resolveVanillaModelAction(false, false, false, false) == VanillaPatchAction::KeepOriginal);
	}

	// 16. materialTextEmbedColor & parseMaterialTextLines: {RRGGBB} forces alpha 0xFF (samp.dll 0x10073AE0)
	//     while initial uncolored prefix preserves baseArgb (0x10073BFD); splits on '\n' only.
	{
		assert(materialTextEmbedColor(0x00FFFFFFu) == 0xFFFFFFFFu);
		assert(materialTextEmbedColor(0x00123456u) == 0xFF123456u);
		assert(materialTextEmbedColor(0x80ABCDEFu) == 0xFFABCDEFu);

		const auto lines = parseMaterialTextLines("PRE{FFFFFF}EXIT\r\n{00FF00}LONG LINE WITHOUT WRAP", 0x00FFFFFFu);
		assert(lines.size() == 2);
		assert(lines[0].size() == 2);
		assert(lines[0][0].text == "PRE" && lines[0][0].argb == 0x00FFFFFFu);
		assert(lines[0][1].text == "EXIT" && lines[0][1].argb == 0xFFFFFFFFu);
		assert(lines[1].size() == 1);
		assert(lines[1][0].text == "LONG LINE WITHOUT WRAP" && lines[1][0].argb == 0xFF00FF00u);

		const auto zeroBase = parseMaterialTextLines("{FFFFFF}EXIT", 0x00000000u);
		assert(zeroBase.size() == 1 && zeroBase[0].size() == 1);
		assert(zeroBase[0][0].text == "EXIT" && zeroBase[0][0].argb == 0xFFFFFFFFu);
	}

	// 17. Cross-platform font fallback & icon-font rejection.
	{
		assert(isIconOnlyFontFace("FontAwesome"));
		assert(isIconOnlyFontFace("Font Awesome 6 Free"));
		assert(isIconOnlyFontFace("icomoon"));
		assert(isIconOnlyFontFace("Marlett"));
		assert(!isIconOnlyFontFace("Arial"));
		assert(isExplicitSymbolFontRequest("Wingdings"));
		assert(isExplicitSymbolFontRequest("GTAWeapon3"));
		assert(!isExplicitSymbolFontRequest("Impact"));

		// Real Windows: native Impact & Times New Roman Bold pass straight through untouched.
		auto winFonts = [](std::string_view face, bool /*needBold*/) {
			return iequalsAscii(face, "Impact") || iequalsAscii(face, "Times New Roman")
				|| iequalsAscii(face, "Arial Black") || iequalsAscii(face, "Arial");
		};
		const auto wImpact = resolveMaterialFontPlan("Impact", false, winFonts);
		assert(wImpact.face == "Impact" && wImpact.weight == 400 && !wImpact.substituted);
		const auto wTimesB = resolveMaterialFontPlan("Times New Roman", true, winFonts);
		assert(wTimesB.face == "Times New Roman" && wTimesB.weight == 700 && !wTimesB.substituted);
		const auto wArialBlk = resolveMaterialFontPlan("Arial Black", false, winFonts);
		assert(wArialBlk.face == "Arial Black" && wArialBlk.weight == 400 && !wArialBlk.substituted);

		// Proton/Linux: Impact missing -> Nimbus Sans Narrow FW_HEAVY; Times New Roman lacks Bold -> Liberation Serif Bold.
		auto protonFonts = [](std::string_view face, bool needBold) {
			if (iequalsAscii(face, "Times New Roman") || iequalsAscii(face, "Georgia"))
				return !needBold; // Regular only in Proton prefix
			return iequalsAscii(face, "Nimbus Sans Narrow") || iequalsAscii(face, "Liberation Serif")
				|| iequalsAscii(face, "DejaVu Sans") || iequalsAscii(face, "Arial");
		};
		const auto pImpact = resolveMaterialFontPlan("Impact", false, protonFonts);
		assert(pImpact.face == "Nimbus Sans Narrow" && pImpact.weight == 900 && pImpact.substituted);
		const auto pTimesReg = resolveMaterialFontPlan("Times New Roman", false, protonFonts);
		assert(pTimesReg.face == "Times New Roman" && pTimesReg.weight == 400 && !pTimesReg.substituted);
		const auto pTimesBold = resolveMaterialFontPlan("Times New Roman", true, protonFonts);
		assert(pTimesBold.face == "Liberation Serif" && pTimesBold.weight == 700 && pTimesBold.substituted);
		const auto pArialBlk = resolveMaterialFontPlan("Arial Black", false, protonFonts);
		assert(pArialBlk.face == "Arial" && pArialBlk.weight == 900 && pArialBlk.substituted);
		const auto pIconReq = resolveMaterialFontPlan("FontAwesome", false, protonFonts);
		assert(pIconReq.face == "Arial" && pIconReq.substituted);
	}

	// 18. Vanilla slot reversal fallback (including trailing _Imp/Corona exclusion & /Game/SampDE/ identity).
	{
		// Vanilla 9314 (advert01_sfn): 2 slots reversed (classic 0 -> UE4 slot 1, classic 1 -> UE4 slot 0).
		const std::vector<std::string_view> advSlots { "MI_wallbluetinge256", "MI_cm_clothing_ad1" };
		assert(resolveFallbackMaterialSlotMask(9314, 0, advSlots, false) == (1u << 1));
		assert(resolveFallbackMaterialSlotMask(9314, 1, advSlots, false) == (1u << 0));
		assert(resolveFallbackMaterialSlotMask(9314, 2, advSlots, false) == 0u);

		// Vanilla 1294 (mlamppost) with trailing _Imp and Corona slots excluded from reversal core count (N=2).
		const std::vector<std::string_view> lampSlots {
			"MI_Lamphead_unlit", "MI_lamppost", "MI_mlamppost_Imp", "MI_FarCorona_Base"
		};
		assert(resolveFallbackMaterialSlotMask(1294, 0, lampSlots, false) == (1u << 1));
		assert(resolveFallbackMaterialSlotMask(1294, 1, lampSlots, false) == (1u << 0));

		// /Game/SampDE/ cooked vanilla fallback or custom model >= 18631: forward identity preserved.
		assert(resolveFallbackMaterialSlotMask(9314, 0, advSlots, true) == (1u << 0));
		assert(resolveFallbackMaterialSlotMask(19482, 0, advSlots, false) == (1u << 0));
		assert(resolveFallbackMaterialSlotMask(19482, 1, advSlots, false) == (1u << 1));
	}

	// 19. GSG TXD-suffixed donor texture prefix matching.
	{
		assert(matchesDonorPrefixSuffix("ws_carpark2_imrancomp_las2", "ws_carpark2"));
		assert(!matchesDonorPrefixSuffix("ws_carpark20", "ws_carpark2")); // no '_' boundary
		assert(!matchesDonorPrefixSuffix("abc_extra", "abc")); // target < 4 chars rejected
	}

	// 20. Planar bounds detection & buried text clearance math.
	{
		// SM_Plane008 bounds: X in [0, 0], Y in [-279.91, 279.91], Z in [-135.25, 135.25] -> thin axis 0 (X).
		assert(detectPlanarThinAxis(0.0f, -279.91f, -135.25f, 0.0f, 279.91f, 135.25f) == 0);
		// Solid 3D box (e.g. gantry / billboard): not planar.
		assert(detectPlanarThinAxis(-38.0f, -600.0f, 180.0f, -16.0f, 600.0f, 457.0f) == -1);
		// Buried 4.1 cm (hitDist = 7.9 cm on 12 cm trace) -> shift 5.6 cm (4.1 + 1.5 cm margin).
		assert(std::fabs(computePlanarClearanceShiftCm(7.9f, 12.0f, 1.5f, 10.0f) - 5.6f) < 1e-3f);
		// Clear air (no hit / hitDist >= 12 cm) -> 0.0 cm.
		assert(computePlanarClearanceShiftCm(12.0f, 12.0f, 1.5f, 10.0f) == 0.0f);
		// Deep burial clamped at 10.0 cm.
		assert(std::fabs(computePlanarClearanceShiftCm(2.5f, 12.0f, 1.5f, 10.0f) - 10.0f) < 1e-3f);
	}

	// 21. Masked shadow textures (blackshadow3/blackshadow4) render as opaque solid black instead of BLEND_Masked invisible.
	{
		const auto p1 = classifyMaterialApply(7979, "vegasairprtland", "blackshadow3", 0);
		assert(p1.mode == MaterialApplyMode::SolidBlank && p1.abgr == 0xFF000000u);

		const auto p2 = classifyMaterialApply(7979, "vegasairprtland", "BLACKSHADOW4", 0);
		assert(p2.mode == MaterialApplyMode::SolidBlank && p2.abgr == 0xFF000000u);

		const auto p3 = classifyMaterialApply(7979, "vegasairprtland", "blackshadow3", 0x00112233u);
		assert(p3.mode == MaterialApplyMode::SolidBlank && p3.abgr == 0xFF112233u);

		// Unrelated textures remain ResolveTexture.
		const auto p4 = classifyMaterialApply(7979, "vegasairprtland", "blackshadow2", 0);
		assert(p4.mode == MaterialApplyMode::ResolveTexture && p4.abgr == 0u);
		const auto p5 = classifyMaterialApply(19297, "matlights", "invisible", 0);
		assert(p5.mode == MaterialApplyMode::ResolveTexture && p5.abgr == 0u);
	}

	// 22. Vehicle preview bone hiding (*_dam + extra1..extra9) and _RRGGBBAA material tint parsing.
	{
		using namespace sampde::preview;
		assert(shouldHidePreviewVehicleBone("bonnet_dam"));
		assert(shouldHidePreviewVehicleBone("door_lf_Dam"));
		assert(shouldHidePreviewVehicleBone("extra1"));
		assert(shouldHidePreviewVehicleBone("EXTRA3"));
		assert(!shouldHidePreviewVehicleBone("bonnet_ok"));
		assert(!shouldHidePreviewVehicleBone("door_lf_ok"));
		assert(!shouldHidePreviewVehicleBone("chassis"));
		assert(!shouldHidePreviewVehicleBone("extra")); // no digit suffix

		float rgba[4] {};
		assert(parseMaterialHexSuffixLinear("MI_vehiclegrunge256_827364FF", rgba));
		assert(std::fabs(rgba[0] - 0.2232f) < 0.005f);
		assert(std::fabs(rgba[1] - 0.1714f) < 0.005f);
		assert(std::fabs(rgba[2] - 0.1274f) < 0.005f);
		assert(std::fabs(rgba[3] - 1.0f) < 1e-4f);

		assert(!parseMaterialHexSuffixLinear("MI_VehicleGrunge1", rgba));
		assert(!parseMaterialHexSuffixLinear("MI_VehicleColor1", rgba));
		assert(!parseMaterialHexSuffixLinear("MI_bad_1234567G", rgba));
	}

	std::puts("objects_cpu_test: all assertions passed");
	return 0;
}
