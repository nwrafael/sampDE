#include "loadscreen.hpp"
#include "minimap_overlay.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace
{
using namespace sampde::minimap_overlay;

int failures = 0;

#define CHECK(expr)                                                              \
	do                                                                           \
	{                                                                            \
		if (!(expr))                                                             \
		{                                                                        \
			std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
			++failures;                                                          \
		}                                                                        \
	} while (false)

bool approx(float a, float b, float eps = 1e-4f)
{
	return std::fabs(a - b) <= eps;
}

float triSignedArea2D(const UeVec3& a, const UeVec3& b, const UeVec3& c)
{
	return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

void testThreeTierClassificationAndClutter()
{
	// 1. Tier 1: eSurfaceType lookup table (verified against surfinfo.dat).
	CHECK(classifySurfaceType(0) == SurfaceClass::Empty);
	CHECK(classifySurfaceType(1) == SurfaceClass::Road);   // TARMAC
	CHECK(classifySurfaceType(2) == SurfaceClass::Road);   // TARMAC_FUCKED
	CHECK(classifySurfaceType(3) == SurfaceClass::Road);   // TARMAC_REALLYFUCKED
	CHECK(classifySurfaceType(178) == SurfaceClass::Road); // RAILTRACK
	CHECK(classifySurfaceType(27) == SurfaceClass::DirtRoad);
	CHECK(classifySurfaceType(4) == SurfaceClass::Pavement);
	CHECK(classifySurfaceType(5) == SurfaceClass::Pavement);
	CHECK(classifySurfaceType(9) == SurfaceClass::Grass);  // GRASS_SHORT_LUSH
	CHECK(classifySurfaceType(22) == SurfaceClass::Forest);
	CHECK(classifySurfaceType(33) == SurfaceClass::Sand);  // SAND_BEACH
	CHECK(classifySurfaceType(26) == SurfaceClass::Dirt);
	CHECK(classifySurfaceType(37) == SurfaceClass::Rock);  // ROCK_CLIFF
	CHECK(classifySurfaceType(38) == SurfaceClass::Water);
	CHECK(classifySurfaceType(43) == SurfaceClass::Building);

	// Prop-surface reject set.
	CHECK(isPropRejectedSurface(42));  // WOOD_CRATES
	CHECK(isPropRejectedSurface(53));  // LAMP_POST
	CHECK(isPropRejectedSurface(55));  // METAL_CHAIN_FENCE
	CHECK(isPropRejectedSurface(57));  // FIRE_HYDRANT
	CHECK(!isPropRejectedSurface(1));  // TARMAC
	CHECK(!isPropRejectedSurface(9));  // GRASS

	// 2. Tier 2: SetObjectMaterial texture/TXD token classification & override precedence.
	CHECK(classifyMaterialTextureToken("vgse_road", "vegasdirtyroad1_256") == SurfaceClass::Road);
	CHECK(classifyMaterialTextureToken("des_ground", "desgreengrass") == SurfaceClass::Grass);
	CHECK(classifyMaterialTextureToken("country", "dirtroad_01") == SurfaceClass::DirtRoad);
	CHECK(classifyMaterialTextureToken("beach", "sand_wet") == SurfaceClass::Sand);
	CHECK(classifyMaterialTextureToken("sea", "waterclear256") == SurfaceClass::Water);
	CHECK(classifyMaterialTextureToken("urban", "concrete_slab") == SurfaceClass::Pavement);

	// Tier 2 overrides generic Empty / Pavement / Building when explicitly painted as Road/Grass/etc.
	CHECK(resolveSurfaceClass(SurfaceClass::Empty, SurfaceClass::Road, SurfaceClass::Building) == SurfaceClass::Road);
	CHECK(resolveSurfaceClass(SurfaceClass::Pavement, SurfaceClass::Road, SurfaceClass::Pavement) == SurfaceClass::Road);
	CHECK(resolveSurfaceClass(SurfaceClass::Building, SurfaceClass::Grass, SurfaceClass::Building) == SurfaceClass::Grass);
	// Tier 1 Road is NOT downgraded by Tier 2 Pavement.
	CHECK(resolveSurfaceClass(SurfaceClass::Road, SurfaceClass::Pavement, SurfaceClass::Building) == SurfaceClass::Road);
	// Tier 1 Building preserved when Tier 2 is Empty.
	CHECK(resolveSurfaceClass(SurfaceClass::Building, SurfaceClass::Empty, SurfaceClass::Pavement) == SurfaceClass::Building);

	// 3. Generic SA-MP wall010 (18762) with eSurfaceType = 0 + SetObjectMaterial override.
	{
		GtaColBox box {};
		box.min[0] = -5.0f; box.min[1] = -0.25f; box.min[2] = 0.0f;
		box.max[0] =  5.0f; box.max[1] =  0.25f; box.max[2] = 20.0f;
		box.material = 0; // DEFAULT

		GtaColData data {};
		data.numBoxes = 1;
		data.boxes = &box;

		GtaColModel col {};
		col.boundMin[0] = -5.0f; col.boundMin[1] = -0.25f; col.boundMin[2] = 0.0f;
		col.boundMax[0] =  5.0f; col.boundMax[1] =  0.25f; col.boundMax[2] = 20.0f;
		col.colData = reinterpret_cast<const uint8_t*>(&data);

		const ModelColFootprint fp = extractModelColFootprint(&col, "wall010");
		CHECK(fp.valid && !fp.ignored);
		CHECK(fp.allFacesStored);
		CHECK(fp.tris.size() == 12); // All 6 faces (12 tris) cached for small mesh!

		// Rotate vertical 10x0.5x20 wall by rx = 90 deg -> horizontal 10x20x0.5 slab in world space!
		RasterTransform xf {};
		xf.posX = 126.0f;
		xf.posY = 126.0f;
		xf.posZ = 10.0f;
		eulerToBasis3D(90.0f, 0.0f, 0.0f,
			xf.rightX, xf.rightY, xf.rightZ,
			xf.fwdX, xf.fwdY, xf.fwdZ,
			xf.upX, xf.upY, xf.upZ);

		// Without SetObjectMaterial override: flat rotated wall rasterizes as Pavement (never Building!).
		TileBuffer tilePave;
		tilePave.rasterizeFootprint(fp, xf, SurfaceClass::Empty, 0, 0, 0);
		int pavePixels = 0;
		for (uint8_t s : tilePave.surface)
			if (s == static_cast<uint8_t>(SurfaceClass::Pavement))
				++pavePixels;
		CHECK(pavePixels >= 40);

		// With SetObjectMaterial tex="vegasdirtyroad1_256": rasterizes as Road!
		const SurfaceClass roadOv = classifyMaterialTextureToken("vgse", "vegasdirtyroad1_256");
		CHECK(roadOv == SurfaceClass::Road);
		TileBuffer tileRoad;
		tileRoad.rasterizeFootprint(fp, xf, roadOv, 0, 0, 0);
		int roadPixels = 0;
		for (uint8_t s : tileRoad.surface)
			if (s == static_cast<uint8_t>(SurfaceClass::Road))
				++roadPixels;
		CHECK(roadPixels >= 40);

		// With SetObjectMaterial tex="desgreengrass": rasterizes as Grass!
		const SurfaceClass grassOv = classifyMaterialTextureToken("des", "desgreengrass");
		CHECK(grassOv == SurfaceClass::Grass);
		TileBuffer tileGrass;
		tileGrass.rasterizeFootprint(fp, xf, grassOv, 0, 0, 0);
		int grassPixels = 0;
		for (uint8_t s : tileGrass.surface)
			if (s == static_cast<uint8_t>(SurfaceClass::Grass))
				++grassPixels;
		CHECK(grassPixels >= 40);
	}

	// 4. Clutter rejection: trees, lampposts, fences, tiny props, huge corrupt bounds.
	{
		GtaColBox box {};
		box.min[0] = -2.0f; box.min[1] = -2.0f; box.min[2] = 0.0f;
		box.max[0] =  2.0f; box.max[1] =  2.0f; box.max[2] = 8.0f;
		GtaColData data {};
		data.numBoxes = 1;
		data.boxes = &box;
		GtaColModel col {};
		std::memcpy(col.boundMin, box.min, sizeof(box.min));
		std::memcpy(col.boundMax, box.max, sizeof(box.max));
		col.colData = reinterpret_cast<const uint8_t*>(&data);

		CHECK(extractModelColFootprint(&col, "veg_palm01").ignored);
		CHECK(extractModelColFootprint(&col, "lamppost_02").ignored);
		CHECK(extractModelColFootprint(&col, "chainlink_fence").ignored);
		CHECK(extractModelColFootprint(&col, "guardrail_01").ignored);
		// Foliage & scattered rock-group clusters must be rejected as clutter.
		CHECK(extractModelColFootprint(&col, "/game/sanandreas/environment/foliage/originals/sm_cunt_rockgp2_26.sm_cunt_rockgp2_26").ignored);
		CHECK(extractModelColFootprint(&col, "sm_des_rockgp2_13").ignored);
		CHECK(extractModelColFootprint(&col, "sm_des_rockfl1_").ignored);
		CHECK(extractModelColFootprint(&col, "sm_cunt_rocgxp2_04").ignored);
		// Railway / railtrack / railbridge / railroad / railtunnel / tubeflat must NOT be rejected by clutter rules.
		CHECK(!extractModelColFootprint(&col, "sf_railway_bridge").ignored);
		{
			const ModelColFootprint fpRailBr = extractModelColFootprint(&col, "des_railbr_twr10");
			CHECK(fpRailBr.valid && !fpRailBr.ignored);
			CHECK(fpRailBr.fallbackSurface == SurfaceClass::Road);
		}
		{
			const ModelColFootprint fpRailBr1 = extractModelColFootprint(&col, "des_railbr_twr1");
			CHECK(fpRailBr1.valid && !fpRailBr1.ignored);
			CHECK(fpRailBr1.fallbackSurface == SurfaceClass::Road);
		}
		{
			const ModelColFootprint fpSfRail = extractModelColFootprint(&col, "railbridge01_sfse");
			CHECK(fpSfRail.valid && !fpSfRail.ignored);
			CHECK(fpSfRail.fallbackSurface == SurfaceClass::Road);
		}
		{
			const ModelColFootprint fpLaeRail = extractModelColFootprint(&col, "laeRailBrijBlok");
			CHECK(fpLaeRail.valid && !fpLaeRail.ignored);
			CHECK(fpLaeRail.fallbackSurface == SurfaceClass::Road);
		}
		{
			const ModelColFootprint fpRailRoad = extractModelColFootprint(&col, "vgsNrailroad02");
			CHECK(fpRailRoad.valid && !fpRailRoad.ignored);
			CHECK(fpRailRoad.fallbackSurface == SurfaceClass::Road);
		}
		{
			const ModelColFootprint fpRailTunn = extractModelColFootprint(&col, "RailTunn01_LAwN");
			CHECK(fpRailTunn.valid && !fpRailTunn.ignored);
			CHECK(fpRailTunn.fallbackSurface == SurfaceClass::Road);
		}
		CHECK(!extractModelColFootprint(&col, "TubeFlat25x25m1").ignored);
		// Prop railings, clothes rails, and neon tubes MUST still be rejected as clutter.
		CHECK(extractModelColFootprint(&col, "CLOTHES_RAIL2").ignored);
		CHECK(extractModelColFootprint(&col, "CJ_DUDS_RAIL02").ignored);
		CHECK(extractModelColFootprint(&col, "RedNeonTube1").ignored);

		// Tiny prop (< 2.0 m).
		GtaColBox tinyBox {};
		tinyBox.min[0] = -0.4f; tinyBox.min[1] = -0.4f; tinyBox.min[2] = 0.0f;
		tinyBox.max[0] =  0.4f; tinyBox.max[1] =  0.4f; tinyBox.max[2] = 1.0f;
		GtaColData tinyData {};
		tinyData.numBoxes = 1;
		tinyData.boxes = &tinyBox;
		GtaColModel tinyCol {};
		std::memcpy(tinyCol.boundMin, tinyBox.min, sizeof(tinyBox.min));
		std::memcpy(tinyCol.boundMax, tinyBox.max, sizeof(tinyBox.max));
		tinyCol.colData = reinterpret_cast<const uint8_t*>(&tinyData);
		CHECK(extractModelColFootprint(&tinyCol, "generic_prop").ignored);
	}

	// 5. Invisible texture slot helper.
	CHECK(isInvisibleTextureSlot(true, "", "", 0));
	CHECK(isInvisibleTextureSlot(true, "none", "NONE", 0));
	CHECK(isInvisibleTextureSlot(true, "matlights", "invisible", 0));
	CHECK(isInvisibleTextureSlot(true, "matlights", "INVISIBLE", 0));
	CHECK(!isInvisibleTextureSlot(true, "matlights", "invisible", 0xFF00FF00u));
	CHECK(!isInvisibleTextureSlot(true, "none", "none", 0xFF00FF00u));
	CHECK(!isInvisibleTextureSlot(true, "road_txd", "asphalt", 0));

	// 6. Permanently empty CColData models must never fabricate solid AABB quads.
	{
		GtaColModel emptyCol {};
		emptyCol.boundMin[0] = -100.0f; emptyCol.boundMin[1] = -100.0f; emptyCol.boundMin[2] = -5.0f;
		emptyCol.boundMax[0] =  100.0f; emptyCol.boundMax[1] =  100.0f; emptyCol.boundMax[2] = 25.0f;
		emptyCol.colData = nullptr;

		const ModelColFootprint fpRock = classifyEmptyColFallback(&emptyCol, "sm_cunt_rockgp2_26");
		CHECK(fpRock.ignored && !fpRock.valid && fpRock.tris.empty());

		const ModelColFootprint fpTerrain = classifyEmptyColFallback(&emptyCol, "custom_rock_island");
		CHECK(fpTerrain.ignored && !fpTerrain.valid && fpTerrain.tris.empty());

		const ModelColFootprint fpRoad = classifyEmptyColFallback(&emptyCol, "custom_road_lod");
		CHECK(fpRoad.ignored && !fpRoad.valid && fpRoad.tris.empty());
	}
}

void testZBufferAndCoplanarTieBreak()
{
	const float tileMinX = 0.0f;
	const float tileMaxY = kTileWorldSize; // 252.0f

	auto fillSquare = [&](TileBuffer& tb, float x0, float y0, float x1, float y1, float z, SurfaceClass surf) {
		tb.rasterizeTriangle(x0, y0, z, x1, y0, z, x1, y1, z, tileMinX, tileMaxY, surf);
		tb.rasterizeTriangle(x0, y0, z, x1, y1, z, x0, y1, z, tileMinX, tileMaxY, surf);
	};

	// 1. Bridge (Road, Z = +15 m) over terrain (Grass, Z = +2 m): Road wins regardless of order!
	{
		TileBuffer tb;
		fillSquare(tb, 40.0f, 40.0f, 80.0f, 80.0f, 15.0f, SurfaceClass::Road);
		fillSquare(tb, 20.0f, 20.0f, 100.0f, 100.0f, 2.0f, SurfaceClass::Grass);

		// Sample inside bridge (60, 60) and outside bridge on grass (25, 25).
		const int pxBridge = static_cast<int>((60.0f - tileMinX) / kTileMetersPerPixel);
		const int pyBridge = static_cast<int>((tileMaxY - 60.0f) / kTileMetersPerPixel);
		const int idxBridge = pyBridge * kTileInnerSize + pxBridge;
		CHECK(tb.surface[static_cast<size_t>(idxBridge)] == static_cast<uint8_t>(SurfaceClass::Road));
		const int pxGrass = static_cast<int>((25.0f - tileMinX) / kTileMetersPerPixel);
		const int pyGrass = static_cast<int>((tileMaxY - 25.0f) / kTileMetersPerPixel);
		const int idxGrass = pyGrass * kTileInnerSize + pxGrass;
		CHECK(tb.surface[static_cast<size_t>(idxGrass)] == static_cast<uint8_t>(SurfaceClass::Grass));
	}

	// 2. Underground tunnel (Road, Z = -10 m) under surface park (Grass, Z = +5 m): Grass wins!
	{
		TileBuffer tb;
		fillSquare(tb, 20.0f, 20.0f, 100.0f, 100.0f, 5.0f, SurfaceClass::Grass);
		fillSquare(tb, 40.0f, 40.0f, 80.0f, 80.0f, -10.0f, SurfaceClass::Road);

		const int pxCenter = static_cast<int>((60.0f - tileMinX) / kTileMetersPerPixel);
		const int pyCenter = static_cast<int>((tileMaxY - 60.0f) / kTileMetersPerPixel);
		const int idxCenter = pyCenter * kTileInnerSize + pxCenter;
		CHECK(tb.surface[static_cast<size_t>(idxCenter)] == static_cast<uint8_t>(SurfaceClass::Grass));
	}

	// 3. Coplanar road (Z = 5.05 m) and terrain (Z = 5.00 m) within +-0.2 m: Road wins via priority!
	{
		TileBuffer tb;
		fillSquare(tb, 40.0f, 40.0f, 80.0f, 80.0f, 5.00f, SurfaceClass::Road);
		fillSquare(tb, 40.0f, 40.0f, 80.0f, 80.0f, 5.15f, SurfaceClass::Grass); // +0.15 m <= 0.2 m tolerance

		const int pxCenter = static_cast<int>((60.0f - tileMinX) / kTileMetersPerPixel);
		const int pyCenter = static_cast<int>((tileMaxY - 60.0f) / kTileMetersPerPixel);
		const int idxCenter = pyCenter * kTileInnerSize + pxCenter;
		CHECK(tb.surface[static_cast<size_t>(idxCenter)] == static_cast<uint8_t>(SurfaceClass::Road));
	}
}

void testOutlineGutterAndBgraByteOrder()
{
	// Verify exact PF_B8G8R8A8 little-endian memory layout [B, G, R, A].
	{
		const uint32_t roadPx = paletteFill(SurfaceClass::Road);
		uint8_t bytes[4] {};
		std::memcpy(bytes, &roadPx, 4);
		// #14161A -> R=0x14, G=0x16, B=0x1A, A=0xFF -> BGRA bytes [0x1A, 0x16, 0x14, 0xFF].
		CHECK(bytes[0] == 0x1Au && bytes[1] == 0x16u && bytes[2] == 0x14u && bytes[3] == 0xFFu);

		const uint32_t waterPx = paletteFill(SurfaceClass::Water);
		std::memcpy(bytes, &waterPx, 4);
		// #79C1F2 -> R=0x79, G=0xC1, B=0xF2, A=0xFF -> BGRA bytes [0xF2, 0xC1, 0x79, 0xFF].
		CHECK(bytes[0] == 0xF2u && bytes[1] == 0xC1u && bytes[2] == 0x79u && bytes[3] == 0xFFu);
	}

	TileBuffer tb;
	// Fill pavement in [10..30] x [10..30], building in [15..25] x [15..25], and road touching top edge y=0..4, x=0..4.
	for (int y = 10; y <= 30; ++y)
		for (int x = 10; x <= 30; ++x)
			tb.surface[static_cast<size_t>(y * kTileInnerSize + x)] = static_cast<uint8_t>(SurfaceClass::Pavement);
	for (int y = 15; y <= 25; ++y)
		for (int x = 15; x <= 25; ++x)
			tb.surface[static_cast<size_t>(y * kTileInnerSize + x)] = static_cast<uint8_t>(SurfaceClass::Building);
	for (int y = 0; y <= 4; ++y)
		for (int x = 0; x <= 4; ++x)
			tb.surface[static_cast<size_t>(y * kTileInnerSize + x)] = static_cast<uint8_t>(SurfaceClass::Road);

	std::vector<uint32_t> atlas(static_cast<size_t>(kAtlasTexSize) * static_cast<size_t>(kAtlasTexSize), 0xDEADBEEFu);
	tb.bakeToAtlasSlot(atlas.data(), kAtlasTexSize, 0, 0);

	auto at = [&](int ax, int ay) -> uint32_t {
		return atlas[static_cast<size_t>(ay * kAtlasTexSize + ax)];
	};

	// Building interior (20, 20) -> atlas (21, 21) = fill #B8B8BC.
	CHECK(at(21, 21) == 0xFFB8B8BCu);
	// Building 1 px border against opaque Pavement (15, 20) -> atlas (16, 21):
	// Opaque anti-aliased transition strictly darker than both Building fill (#B8) and Pavement fill (#96).
	{
		const uint32_t bldgEdge = at(16, 21);
		const uint32_t r = (bldgEdge >> 16) & 0xFFu;
		CHECK((bldgEdge & 0xFF000000u) == 0xFF000000u);
		CHECK(r > 0x52u && r < 0x96u);
	}
	// Pavement interior (12, 20) -> atlas (13, 21) = fill #969696.
	CHECK(at(13, 21) == 0xFF969696u);
	// Pavement coastline adjacent to Empty (10, 20) -> atlas (11, 21) = coast #686868.
	CHECK(at(11, 21) == 0xFF686868u);
	// Empty pixel (50, 50) -> atlas (51, 51) = 0x00000000.
	CHECK(at(51, 51) == 0x00000000u);
	// Road interior (1, 1) -> atlas (2, 2) = fill #14161A.
	CHECK(at(2, 2) == 0xFF14161Au);
	// Road border adjacent to Empty (4, 2) -> atlas (5, 3) = edge #040507.
	CHECK(at(5, 3) == 0xFF040507u);

	// 1 px replicated gutter checks: top row y=0 matches y=1, left col x=0 matches x=1, corner (0,0) matches (1,1).
	const int lastSlot = kTileSlotSize - 1;
	const int lastInner = kTileInnerSize;
	CHECK(at(0, 0) == at(1, 1));
	CHECK(at(2, 0) == at(2, 1));
	CHECK(at(0, 2) == at(1, 2));
	CHECK(at(lastSlot, lastSlot) == at(lastInner, lastInner));
	CHECK(at(50, lastSlot) == at(50, lastInner));
	CHECK(at(lastSlot, 50) == at(lastInner, 50));
}

void testRleRoundTripAndSize()
{
	// Typical custom map tile: grass island + highway road + 2 buildings + ocean.
	TileBuffer tb;
	for (int y = 20; y < 110; ++y)
		for (int x = 15; x < 115; ++x)
			tb.surface[static_cast<size_t>(y * kTileInnerSize + x)] = static_cast<uint8_t>(SurfaceClass::Grass);
	for (int y = 0; y < kTileInnerSize; ++y)
		for (int x = 58; x < 68; ++x)
			tb.surface[static_cast<size_t>(y * kTileInnerSize + x)] = static_cast<uint8_t>(SurfaceClass::Road);
	for (int y = 30; y < 50; ++y)
		for (int x = 25; x < 48; ++x)
			tb.surface[static_cast<size_t>(y * kTileInnerSize + x)] = static_cast<uint8_t>(SurfaceClass::Building);
	for (int y = 70; y < 95; ++y)
		for (int x = 78; x < 102; ++x)
			tb.surface[static_cast<size_t>(y * kTileInnerSize + x)] = static_cast<uint8_t>(SurfaceClass::Building);

	std::vector<uint8_t> encoded;
	encodeTileRle(tb.surface, encoded);
	CHECK(!encoded.empty());
	CHECK(encoded.size() < 2560u); // Spec §8.1: < 2.5 KB on typical road+terrain tile!

	std::array<uint8_t, kTilePixels> decoded {};
	CHECK(decodeTileRle(encoded.data(), encoded.size(), decoded));
	CHECK(decoded == tb.surface);

	// Worst-case noisy pattern round-trip.
	std::array<uint8_t, kTilePixels> noisy {};
	for (int i = 0; i < kTilePixels; ++i)
		noisy[static_cast<size_t>(i)] = static_cast<uint8_t>((i * 7 + (i / 13)) % static_cast<int>(SurfaceClass::Count));
	encodeTileRle(noisy, encoded);
	CHECK(decodeTileRle(encoded.data(), encoded.size(), decoded));
	CHECK(decoded == noisy);

	// Truncated / corrupt RLE data rejected cleanly.
	CHECK(!decodeTileRle(encoded.data(), encoded.size() / 2, decoded));
}

void testAtlasAllocatorAndQuadGeometryOrientation()
{
	// 1. 64-slot distance-aware LRU allocator.
	TileAtlasAllocator alloc;
	bool evicted = false;
	TileKey evictedKey {};

	// Insert 64 tiles: (0,0)..(62,0) plus a very far tile (500, 500).
	for (int16_t i = 0; i < 63; ++i)
	{
		const int slot = alloc.allocateOrGet(TileKey { i, 0, 0 }, static_cast<uint64_t>(i + 1), 0.0f, 0.0f, evicted, evictedKey);
		CHECK(slot == i);
		CHECK(!evicted);
	}
	const int farSlot = alloc.allocateOrGet(TileKey { 500, 500, 0 }, 64, 0.0f, 0.0f, evicted, evictedKey);
	CHECK(farSlot == 63);
	CHECK(!evicted);
	CHECK(alloc.activeCount() == 64);

	// Inserting 65th tile near player (0, 0) MUST evict farthest tile (500, 500)!
	const int newSlot = alloc.allocateOrGet(TileKey { -1, 0, 0 }, 65, 0.0f, 0.0f, evicted, evictedKey);
	CHECK(evicted);
	CHECK(evictedKey == (TileKey { 500, 500, 0 }));
	CHECK(newSlot == 63);
	CHECK(alloc.findSlot(TileKey { 500, 500, 0 }) == -1);
	CHECK(alloc.findSlot(TileKey { -1, 0, 0 }) == 63);

	// 2. Quad UVs, winding, Z-layer, North/East orientation & zero reallocations.
	RadarTransform xform;
	CHECK(RadarTransform::fromRadarFields(
		-300000.0f, -300000.0f, 600000.0f, 600000.0f,
		-500.0f, -500.0f, 500.0f, 500.0f, xform));

	std::vector<UeVec3> verts;
	std::vector<int32_t> tris;
	std::vector<UeVec2> uv0;
	std::vector<uint32_t> colors;
	verts.reserve(kAtlasMaxSlots * 4);
	tris.reserve(kAtlasMaxSlots * 6);
	uv0.reserve(kAtlasMaxSlots * 4);
	colors.reserve(kAtlasMaxSlots * 4);

	const void* ptrV = verts.data();
	const void* ptrT = tris.data();
	const void* ptrU = uv0.data();
	const void* ptrC = colors.data();

	const std::vector<AtlasQuadInput> tiles = { { 0, 0, 0 }, { 1, 0, 9 } };
	const float zonesBaseZ = 10.0f;
	buildAtlasQuadsMesh(tiles, xform, zonesBaseZ, verts, tris, uv0, colors);

	CHECK(verts.size() == 8);
	CHECK(tris.size() == 12);
	CHECK(uv0.size() == 8);
	CHECK(colors.size() == 8);

	// Slot 0 inner UVs: [1/kAtlasTexSize .. (kTileSlotSize-1)/kAtlasTexSize].
	const float invAtlas = 1.0f / static_cast<float>(kAtlasTexSize);
	const float innerEnd = static_cast<float>(kTileSlotSize - 1) * invAtlas;
	CHECK(approx(uv0[0].x, invAtlas) && approx(uv0[0].y, invAtlas));     // p0 = NW (u0, v0)
	CHECK(approx(uv0[1].x, innerEnd) && approx(uv0[1].y, invAtlas));     // p1 = NE (u1, v0)
	CHECK(approx(uv0[2].x, invAtlas) && approx(uv0[2].y, innerEnd));     // p2 = SW (u0, v1)
	CHECK(approx(uv0[3].x, innerEnd) && approx(uv0[3].y, innerEnd));     // p3 = SE (u1, v1)

	// Orientation sanity check:
	// - North (maxY = kTileWorldSize) maps to py = 0 (v0), and p0/p1 are at radar North (smaller Y than p2/p3).
	// - East (maxX = kTileWorldSize) maps to px = kTileInnerSize - 1 (u1), and p1/p3 are at radar East (larger X than p0/p2).
	CHECK(verts[0].y < verts[2].y); // NW is North of SW
	CHECK(verts[1].x > verts[0].x); // NE is East of NW
	CHECK(uv0[0].y < uv0[2].y);     // v0 (North) < v1 (South)
	CHECK(uv0[1].x > uv0[0].x);     // u1 (East) > u0 (West)

	// Verify pixel rasterization agrees: North-East corner lands at (px=kTileInnerSize-1, py=0).
	TileBuffer orientTile;
	const float neMin = kTileWorldSize - 4.0f;
	orientTile.rasterizeTriangle(neMin, neMin, 5.0f, kTileWorldSize, neMin, 5.0f, kTileWorldSize, kTileWorldSize, 5.0f,
		0.0f, kTileWorldSize, SurfaceClass::Road);
	orientTile.rasterizeTriangle(neMin, neMin, 5.0f, kTileWorldSize, kTileWorldSize, 5.0f, neMin, kTileWorldSize, 5.0f,
		0.0f, kTileWorldSize, SurfaceClass::Road);
	CHECK(orientTile.surface[static_cast<size_t>(0 * kTileInnerSize + (kTileInnerSize - 1))] == static_cast<uint8_t>(SurfaceClass::Road));
	CHECK(orientTile.surface[static_cast<size_t>((kTileInnerSize - 1) * kTileInnerSize + 0)] == static_cast<uint8_t>(SurfaceClass::Empty));

	// Verify FColor == 0xFFFFFFFF and Z strictly in [-0.5 * zonesBaseZ, 0).
	for (size_t i = 0; i < verts.size(); ++i)
	{
		CHECK(colors[i] == 0xFFFFFFFFu);
		CHECK(verts[i].z < 0.0f && verts[i].z >= -0.5f * zonesBaseZ);
	}

	// Verify front-face winding matches UGTARadar::AppendZoneQuad.
	const float expectedSign = -(xform.planeExtentX * xform.planeExtentY);
	CHECK(triSignedArea2D(verts[tris[0]], verts[tris[1]], verts[tris[2]]) * expectedSign > 0.0f);
	CHECK(triSignedArea2D(verts[tris[3]], verts[tris[4]], verts[tris[5]]) * expectedSign > 0.0f);

	// Zero buffer reallocations across repeated rebuilds.
	buildAtlasQuadsMesh(tiles, xform, zonesBaseZ, verts, tris, uv0, colors);
	CHECK(verts.data() == ptrV && tris.data() == ptrT && uv0.data() == ptrU && colors.data() == ptrC);
}

void testZBandAndDebounce()
{
	CHECK(computeTileZBand(10.0f) == 0);
	CHECK(computeTileZBand(150.0f) == 0);
	CHECK(computeTileZBand(500.0f) == 5);
	CHECK(isZIntervalInTileBand(-20.0f, 50.0f, 0));
	CHECK(!isZIntervalInTileBand(480.0f, 520.0f, 0));
	CHECK(isZIntervalInTileBand(480.0f, 520.0f, 5));

	CHECK(kObjectRebuildCooldownMs == 250);
	CHECK(!shouldRebuildForObjectRevision(5, 5, 1000, 0));
	CHECK(shouldRebuildForObjectRevision(2, 1, 1000, 0));
	CHECK(!shouldRebuildForObjectRevision(3, 2, 1100, 1000));
	CHECK(shouldRebuildForObjectRevision(3, 2, 1250, 1000));
}

void testTwoTierZBandEvictionAndNanRef()
{
	// H-4: Slots from a stale zBand MUST be evicted before any slot in the active zBand,
	// even when the stale-zBand slot is right next to the player and an active-zBand slot is far away.
	TileAtlasAllocator alloc;
	bool evicted = false;
	TileKey evictedKey {};

	// Insert 1 tile on stale zBand=5 right at player (0, 0) at tick 100,
	// and 63 tiles on active zBand=0 including a very distant tile (500, 500) at tick 1.
	const int staleSlot = alloc.allocateOrGet(TileKey { 0, 0, 5 }, 100, 0.0f, 0.0f, evicted, evictedKey);
	CHECK(staleSlot == 0 && !evicted);
	for (int16_t i = 0; i < 62; ++i)
	{
		const int s = alloc.allocateOrGet(TileKey { i, 1, 0 }, static_cast<uint64_t>(i + 2), 0.0f, 0.0f, evicted, evictedKey);
		CHECK(s >= 0 && !evicted);
	}
	const int farActiveSlot = alloc.allocateOrGet(TileKey { 500, 500, 0 }, 1, 0.0f, 0.0f, evicted, evictedKey);
	CHECK(farActiveSlot == 63 && !evicted);
	CHECK(alloc.activeCount() == 64);

	// Now allocate a new tile on active zBand=0: MUST evict the stale zBand=5 slot (0,0,5), NOT far (500,500,0)!
	const int reused = alloc.allocateOrGet(TileKey { -1, 0, 0 }, 101, 0.0f, 0.0f, evicted, evictedKey);
	CHECK(evicted);
	CHECK(evictedKey == (TileKey { 0, 0, 5 }));
	CHECK(reused == staleSlot);
	CHECK(alloc.findSlot(TileKey { 500, 500, 0 }) == farActiveSlot);

	// Next allocation on zBand=0 has all 64 slots in zBand=0 -> must fall back to farthest 2D distance (500,500,0).
	const int reused2 = alloc.allocateOrGet(TileKey { -2, 0, 0 }, 102, 0.0f, 0.0f, evicted, evictedKey);
	CHECK(evicted);
	CHECK(evictedKey == (TileKey { 500, 500, 0 }));
	CHECK(reused2 == farActiveSlot);

	// NaN refWorld must still pick a valid victim slot safely (LRU fallback, never -1).
	const float nanVal = std::numeric_limits<float>::quiet_NaN();
	const int nanReused = alloc.allocateOrGet(TileKey { -3, 0, 0 }, 103, nanVal, nanVal, evicted, evictedKey);
	CHECK(evicted);
	CHECK(nanReused >= 0 && nanReused < kAtlasMaxSlots);
}

void testMalformedRleAndNanRasterGuards()
{
	// 1. Deterministic RLE fuzzing & edge cases: truncated, overrun, empty, header=0x80.
	std::array<uint8_t, kTilePixels> decoded {};
	CHECK(!decodeTileRle(nullptr, 0, decoded));
	const uint8_t emptyHdr[1] = { 0x80 }; // repeat count 1, missing value byte
	CHECK(!decodeTileRle(emptyHdr, sizeof(emptyHdr), decoded));
	const uint8_t litOverrun[2] = { 0x05, 0x00 }; // literal count 6, only 1 byte available
	CHECK(!decodeTileRle(litOverrun, sizeof(litOverrun), decoded));

	// Overrun output buffer (more than kTilePackedBytes decoded).
	std::vector<uint8_t> tooLong;
	for (int i = 0; i < (kTilePackedBytes / 128) + 2; ++i)
	{
		tooLong.push_back(0xFFu); // repeat 128 bytes
		tooLong.push_back(0x11u);
	}
	CHECK(!decodeTileRle(tooLong.data(), tooLong.size(), decoded));

	// Deterministic pseudo-random mutated streams must never crash and must reject invalid lengths.
	uint32_t rng = 0x12345678u;
	auto nextByte = [&]() -> uint8_t {
		rng = rng * 1664525u + 1013904223u;
		return static_cast<uint8_t>((rng >> 16) & 0xFFu);
	};
	for (int iter = 0; iter < 128; ++iter)
	{
		const size_t len = static_cast<size_t>(nextByte() % 64u) + 1u;
		std::vector<uint8_t> junk(len);
		for (size_t i = 0; i < len; ++i)
			junk[i] = nextByte();
		(void)decodeTileRle(junk.data(), junk.size(), decoded);
	}

	// 2. rasterizeTriangle with NaN, Inf, and extreme coordinates (2e10f) must not crash or corrupt pixels.
	TileBuffer tb;
	const float nanVal = std::numeric_limits<float>::quiet_NaN();
	const float infVal = std::numeric_limits<float>::infinity();
	tb.rasterizeTriangle(nanVal, 10.0f, 5.0f, 20.0f, 10.0f, 5.0f, 15.0f, 20.0f, 5.0f, 0.0f, kTileWorldSize, SurfaceClass::Road);
	tb.rasterizeTriangle(0.0f, 0.0f, infVal, 50.0f, 0.0f, 5.0f, 25.0f, 50.0f, 5.0f, 0.0f, kTileWorldSize, SurfaceClass::Road);
	tb.rasterizeTriangle(0.0f, 0.0f, 5.0f, 50.0f, 0.0f, 5.0f, 25.0f, 50.0f, 5.0f, nanVal, kTileWorldSize, SurfaceClass::Road);
	bool anyNonEmpty = false;
	for (uint8_t s : tb.surface)
		if (s != 0)
			anyNonEmpty = true;
	CHECK(!anyNonEmpty);

	// Huge finite triangle spanning [-2e10, 2e10] should clamp cleanly to tile bounds and fill without UB.
	tb.rasterizeTriangle(-2e10f, -2e10f, 10.0f, 2e10f, -2e10f, 10.0f, 0.0f, 2e10f, 10.0f, 0.0f, kTileWorldSize, SurfaceClass::Grass);
	CHECK(tb.surface[static_cast<size_t>(64 * kTileInnerSize + 64)] == static_cast<uint8_t>(SurfaceClass::Grass));
}

void testTilePersistenceRoundTrip()
{
	// QA-4: Verify tile cache serialize -> deserialize round-trip and corruption rejection.
	std::vector<PersistedTileRecord> input(2);
	input[0].key = TileKey { -3, 7, 0 };
	input[0].objectSetHash = 0x1122334455667788ull;
	for (int y = 10; y < 50; ++y)
		for (int x = 20; x < 70; ++x)
			input[0].surface[static_cast<size_t>(y * kTileInnerSize + x)] = static_cast<uint8_t>(SurfaceClass::Road);

	input[1].key = TileKey { 12, -4, 2 };
	input[1].objectSetHash = 0xCAFEBABE00112233ull;
	for (int y = 0; y < 30; ++y)
		for (int x = 0; x < 30; ++x)
			input[1].surface[static_cast<size_t>(y * kTileInnerSize + x)] = static_cast<uint8_t>(SurfaceClass::Building);

	std::vector<uint8_t> blob;
	serializeTileCache(input, blob);
	CHECK(!blob.empty());

	std::vector<PersistedTileRecord> loaded;
	CHECK(deserializeTileCache(blob.data(), blob.size(), loaded));
	CHECK(loaded.size() == 2u);
	CHECK(loaded[0].key == input[0].key);
	CHECK(loaded[0].objectSetHash == input[0].objectSetHash);
	CHECK(loaded[0].surface == input[0].surface);
	CHECK(loaded[1].key == input[1].key);
	CHECK(loaded[1].objectSetHash == input[1].objectSetHash);
	CHECK(loaded[1].surface == input[1].surface);

	// Corrupt magic, version, or truncated blob must be rejected cleanly.
	std::vector<uint8_t> badMagic = blob;
	badMagic[0] ^= 0xFFu;
	CHECK(!deserializeTileCache(badMagic.data(), badMagic.size(), loaded));

	std::vector<uint8_t> badVer = blob;
	badVer[4] = 99u;
	CHECK(!deserializeTileCache(badVer.data(), badVer.size(), loaded));

	CHECK(!deserializeTileCache(blob.data(), 4u, loaded));
	// Truncating the final record's RLE payload must drop that record without OOB while preserving prior intact tiles.
	CHECK(deserializeTileCache(blob.data(), blob.size() - 1u, loaded) && loaded.size() == 1u && loaded[0].key == input[0].key);
}

void testRadarVisibilityGating()
{
	// Base live spawned multiplayer state: radar and overlay mesh are active.
	RadarVisibilityState base {};
	base.overlayEnabled = true;
	base.interior = 0;
	base.hasServer = true;
	base.netConnected = true;

	CHECK(!shouldSuppressHudRadar(base));
	CHECK(shouldForceHudRadarActive(base));
	CHECK(shouldRenderOverlayMesh(base));

	// Loading cover active: strictly suppressed.
	{
		RadarVisibilityState s = base;
		s.loadingCover = true;
		CHECK(shouldSuppressHudRadar(s));
		CHECK(!shouldForceHudRadarActive(s));
		CHECK(!shouldRenderOverlayMesh(s));
	}

	// Connecting screen right after loading cover closes: strictly suppressed.
	{
		RadarVisibilityState s = base;
		s.connecting = true;
		s.netConnected = false;
		CHECK(shouldSuppressHudRadar(s));
		CHECK(!shouldForceHudRadarActive(s));
		CHECK(!shouldRenderOverlayMesh(s));
	}

	// Connecting screen even once RakNet handshake completes (before InitGame): strictly suppressed.
	{
		RadarVisibilityState s = base;
		s.connecting = true;
		s.netConnected = true;
		CHECK(shouldSuppressHudRadar(s));
		CHECK(!shouldForceHudRadarActive(s));
		CHECK(!shouldRenderOverlayMesh(s));
	}

	// Class selection (spawnscreen): strictly suppressed.
	{
		RadarVisibilityState s = base;
		s.spawnScreenActive = true;
		CHECK(shouldSuppressHudRadar(s));
		CHECK(!shouldForceHudRadarActive(s));
		CHECK(!shouldRenderOverlayMesh(s));
	}

	// Disconnected / banned / bad password (hasServer && !netConnected): strictly suppressed.
	{
		RadarVisibilityState s = base;
		s.netConnected = false;
		CHECK(shouldSuppressHudRadar(s));
		CHECK(!shouldForceHudRadarActive(s));
		CHECK(!shouldRenderOverlayMesh(s));
	}

	// F10 / F5 / Tab / F7 HUD hidden while spawned: do not force HUD radar, but allow pause map.
	{
		RadarVisibilityState s = base;
		s.hideNativeHud = true;
		CHECK(!shouldSuppressHudRadar(s));
		CHECK(!shouldForceHudRadarActive(s));
		CHECK(!shouldRenderOverlayMesh(s));
		s.pauseMap = true;
		CHECK(shouldRenderOverlayMesh(s));
	}

	// Interior != 0 or overlay disabled (/minimap off): do not force HUD radar or render overlay.
	{
		RadarVisibilityState s = base;
		s.interior = 3;
		CHECK(!shouldForceHudRadarActive(s));
		CHECK(!shouldRenderOverlayMesh(s));
	}
	{
		RadarVisibilityState s = base;
		s.overlayEnabled = false;
		CHECK(!shouldForceHudRadarActive(s));
		CHECK(!shouldRenderOverlayMesh(s));
	}

	// Single-player debug mode (hasServer == false, netConnected == false): active once loading cover lifts.
	{
		RadarVisibilityState s = base;
		s.hasServer = false;
		s.netConnected = false;
		CHECK(!shouldSuppressHudRadar(s));
		CHECK(shouldForceHudRadarActive(s));
		CHECK(shouldRenderOverlayMesh(s));
	}
}

void testLoadscreenLogoCentering()
{
	struct Case
	{
		float dispW, dispH, fbX, fbY;
		int texW, texH;
	};
	const Case cases[] = {
		{ 1280.0f, 720.0f, 1.0f, 1.0f, 298, 88 },       // 720p 100%
		{ 1920.0f, 1080.0f, 1.0f, 1.0f, 447, 132 },     // 1080p 100%
		{ 2560.0f, 1440.0f, 1.0f, 1.0f, 595, 176 },     // 1440p 100%
		{ 3840.0f, 2160.0f, 1.0f, 1.0f, 893, 264 },     // 4K 100%
		{ 3440.0f, 1440.0f, 1.0f, 1.0f, 595, 176 },     // Ultrawide 21:9
		{ 1280.0f, 720.0f, 1.5f, 1.5f, 447, 132 },      // 1080p @ 150% DPI
		{ 1280.0f, 800.0f, 1.5f, 1.35f, 447, 132 },     // Anisotropic backbuffer scale
	};
	for (const Case& c : cases)
	{
		const auto r = sampde::loadscreen::computeModernLogoRect(c.dispW, c.dispH, c.fbX, c.fbY, c.texW, c.texH, 0.0f);
		const float bbW = c.dispW * c.fbX;
		const float physX0 = r.x * c.fbX;
		const float physW = r.w * c.fbX;
		const float physH = r.h * c.fbY;
		const float physCx = physX0 + physW * 0.5f;
		// Centered to <= 0.5 physical pixel on every resolution and DPI/framebuffer scale.
		CHECK(std::fabs(physCx - bbW * 0.5f) <= 0.51f);
		// Preserves texture aspect ratio on physical backbuffer to within 1 physical pixel.
		const float expectedAspect = float(c.texW) / float(c.texH);
		const float actualAspect = physW / physH;
		CHECK(std::fabs(actualAspect - expectedAspect) < 0.02f);
	}
}

void testWaterPlaneClipping()
{
	// 1. Exact Sutherland-Hodgman clipTriangleAboveZ against z = 0.0f.
	{
		ClipVert3D out[6] {};

		// Fully underwater -> 0 triangles.
		CHECK(clipTriangleAboveZ({ 0, 0, -10 }, { 20, 0, -5 }, { 0, 20, -1 }, 0.0f, out) == 0);

		// Fully above water -> 1 triangle preserved verbatim.
		CHECK(clipTriangleAboveZ({ 0, 0, 5 }, { 20, 0, 10 }, { 0, 20, 8 }, 0.0f, out) == 1);
		CHECK(approx(out[0].z, 5.0f) && approx(out[1].z, 10.0f) && approx(out[2].z, 8.0f));

		// 1 vertex above (+10) and 2 vertices below (-10): clips to 1 shoreline triangle at z = 0 (midpoint x=10, y=10).
		const int n1 = clipTriangleAboveZ({ 0, 0, 10 }, { 20, 0, -10 }, { 0, 20, -10 }, 0.0f, out);
		CHECK(n1 == 1);
		for (int i = 0; i < 3; ++i)
			CHECK(out[i].z >= -1e-5f);
		// Verify shoreline edge lies at x + y = 10 (halfway down the slope).
		float maxX = 0.0f, maxY = 0.0f;
		for (int i = 0; i < 3; ++i)
		{
			maxX = std::max(maxX, out[i].x);
			maxY = std::max(maxY, out[i].y);
		}
		CHECK(approx(maxX, 10.0f) && approx(maxY, 10.0f));

		// 2 vertices above (+10) and 1 vertex below (-10): clips to 2 triangles forming the above-water quad.
		const int n2 = clipTriangleAboveZ({ 0, 0, 10 }, { 20, 0, 10 }, { 0, 20, -10 }, 0.0f, out);
		CHECK(n2 == 2);
		for (int i = 0; i < 6; ++i)
			CHECK(out[i].z >= -1e-5f);
	}

	// 2. Z-band rejects completely submerged objects in zBand=0 while keeping straddling islands & sea-level docks.
	CHECK(!isZIntervalInTileBand(-20.0f, -1.0f, 0));
	CHECK(isZIntervalInTileBand(-20.0f, 15.0f, 0));
	CHECK(isZIntervalInTileBand(0.0f, 0.0f, 0));

	// 3. Island mesh spanning Z = -20..+15: above-water landmass is rasterized, underwater skirt is strictly Empty!
	{
		TileBuffer tb;
		// Sloping island skirt from (40, 100, +10) -> (120, 100, -10) -> (40, 180, -10).
		// Shoreline z = 0 runs along (x - 40) + (y - 100) = 40.
		tb.rasterizeTriangle(40.0f, 100.0f, 10.0f, 120.0f, 100.0f, -10.0f, 40.0f, 180.0f, -10.0f,
			0.0f, kTileWorldSize, SurfaceClass::Rock);

		auto surfAtWorld = [&](float wx, float wy) -> SurfaceClass {
			const int px = static_cast<int>((wx - 0.0f) / kTileMetersPerPixel);
			const int py = static_cast<int>((kTileWorldSize - wy) / kTileMetersPerPixel);
			return static_cast<SurfaceClass>(tb.surface[static_cast<size_t>(py * kTileInnerSize + px)]);
		};

		// Above-water point (50, 110): z = +5 m -> Rock.
		CHECK(surfAtWorld(50.0f, 110.0f) == SurfaceClass::Rock);
		// Underwater skirt points (100, 105) (z = -6.25 m) and (45, 165) (z = -7.5 m) -> strictly Empty!
		CHECK(surfAtWorld(100.0f, 105.0f) == SurfaceClass::Empty);
		CHECK(surfAtWorld(45.0f, 165.0f) == SurfaceClass::Empty);

		// Completely submerged rock at Z = -2 m -> zero pixels rasterized.
		tb.rasterizeTriangle(160.0f, 160.0f, -2.0f, 200.0f, 160.0f, -2.0f, 180.0f, 200.0f, -2.0f,
			0.0f, kTileWorldSize, SurfaceClass::Rock);
		CHECK(surfAtWorld(180.0f, 175.0f) == SurfaceClass::Empty);

		// Bridge deck at Z = +8 m over water -> crisp Road!
		tb.rasterizeTriangle(150.0f, 40.0f, 8.0f, 210.0f, 40.0f, 8.0f, 210.0f, 60.0f, 8.0f,
			0.0f, kTileWorldSize, SurfaceClass::Road);
		tb.rasterizeTriangle(150.0f, 40.0f, 8.0f, 210.0f, 60.0f, 8.0f, 150.0f, 60.0f, 8.0f,
			0.0f, kTileWorldSize, SurfaceClass::Road);
		CHECK(surfAtWorld(180.0f, 50.0f) == SurfaceClass::Road);

		// Flat sea-level dock at Z = 0.0f -> preserved!
		tb.rasterizeTriangle(10.0f, 10.0f, 0.0f, 30.0f, 10.0f, 0.0f, 30.0f, 30.0f, 0.0f,
			0.0f, kTileWorldSize, SurfaceClass::Pavement);
		CHECK(surfAtWorld(25.0f, 15.0f) == SurfaceClass::Pavement);
	}

	// 4. Bumpy terrain (+5.35 m) within 0.5 m of Road (+5.00 m): Road stays continuous!
	{
		TileBuffer tb;
		tb.rasterizeTriangle(40.0f, 40.0f, 5.00f, 80.0f, 40.0f, 5.00f, 80.0f, 80.0f, 5.00f,
			0.0f, kTileWorldSize, SurfaceClass::Road);
		tb.rasterizeTriangle(40.0f, 40.0f, 5.35f, 80.0f, 40.0f, 5.35f, 80.0f, 80.0f, 5.35f,
			0.0f, kTileWorldSize, SurfaceClass::Grass);
		const int px = static_cast<int>((70.0f - 0.0f) / kTileMetersPerPixel);
		const int py = static_cast<int>((kTileWorldSize - 50.0f) / kTileMetersPerPixel);
		CHECK(tb.surface[static_cast<size_t>(py * kTileInnerSize + px)] == static_cast<uint8_t>(SurfaceClass::Road));
	}

	// 5. Cache format version bumped (>= 4) to invalidate legacy v1/v2/v3 caches.
	CHECK(kTileCacheVersion >= 4u);
	{
		PersistedTileRecord rec {};
		rec.key = TileKey { 14, 10, 0 };
		rec.objectSetHash = 0x123456789ABCDEF0ull;
		rec.surface.fill(static_cast<uint8_t>(SurfaceClass::Road));
		std::vector<uint8_t> blob;
		CHECK(serializeTileCache({ rec }, blob) == 1u);
		// Simulate stale v3 tile cache blob -> must be rejected cleanly.
		TileCacheFileHeader hdr {};
		std::memcpy(&hdr, blob.data(), sizeof(hdr));
		hdr.version = 3u;
		std::memcpy(blob.data(), &hdr, sizeof(hdr));
		std::vector<PersistedTileRecord> decoded;
		CHECK(!deserializeTileCache(blob.data(), blob.size(), decoded));
		CHECK(decoded.empty());
	}
}

void testMorphologicalCleanAndHaloFreeDilation()
{
	TileBuffer tb;

	// Continuous Grass landmass [20..40] x [20..40] with a 1 px pinhole crack at (30, 30).
	for (int y = 20; y <= 40; ++y)
		for (int x = 20; x <= 40; ++x)
			tb.surface[static_cast<size_t>(y * kTileInnerSize + x)] = static_cast<uint8_t>(SurfaceClass::Grass);
	tb.surface[static_cast<size_t>(30 * kTileInnerSize + 30)] = static_cast<uint8_t>(SurfaceClass::Empty);

	// Isolated 1 px rock speckle in ocean at (80, 80) and 2 px rock debris at (90, 90)-(91, 90).
	tb.surface[static_cast<size_t>(80 * kTileInnerSize + 80)] = static_cast<uint8_t>(SurfaceClass::Rock);
	tb.surface[static_cast<size_t>(90 * kTileInnerSize + 90)] = static_cast<uint8_t>(SurfaceClass::Rock);
	tb.surface[static_cast<size_t>(90 * kTileInnerSize + 91)] = static_cast<uint8_t>(SurfaceClass::Rock);

	// Thin 1 px continuous bridge (Road) across ocean at y = 60, x = 50..70.
	for (int x = 50; x <= 70; ++x)
		tb.surface[static_cast<size_t>(60 * kTileInnerSize + x)] = static_cast<uint8_t>(SurfaceClass::Road);

	tb.cleanSurface();

	// 1 px pinhole filled cleanly -> continuous landmass!
	CHECK(tb.surface[static_cast<size_t>(30 * kTileInnerSize + 30)] == static_cast<uint8_t>(SurfaceClass::Grass));
	// Isolated 1 px and 2 px ocean debris speckles removed cleanly!
	CHECK(tb.surface[static_cast<size_t>(80 * kTileInnerSize + 80)] == static_cast<uint8_t>(SurfaceClass::Empty));
	CHECK(tb.surface[static_cast<size_t>(90 * kTileInnerSize + 90)] == static_cast<uint8_t>(SurfaceClass::Empty));
	CHECK(tb.surface[static_cast<size_t>(90 * kTileInnerSize + 91)] == static_cast<uint8_t>(SurfaceClass::Empty));
	// Continuous 1 px road bridge over ocean preserved!
	CHECK(tb.surface[static_cast<size_t>(60 * kTileInnerSize + 60)] == static_cast<uint8_t>(SurfaceClass::Road));

	// Bake to atlas and verify zero internal seams + A=0 RGB dilation around coastline (no black halo!).
	std::vector<uint32_t> atlas(static_cast<size_t>(kAtlasTexSize) * static_cast<size_t>(kAtlasTexSize), 0u);
	tb.bakeToAtlasSlot(atlas.data(), kAtlasTexSize, 0, 0);

	auto at = [&](int ax, int ay) -> uint32_t {
		return atlas[static_cast<size_t>(ay * kAtlasTexSize + ax)];
	};

	// Interior of Grass landmass (30, 30) -> atlas (31, 31) has pure Grass fill, no internal seam.
	CHECK(at(31, 31) == paletteFill(SurfaceClass::Grass));
	// Transparent pixel immediately bordering Grass at (19, 30) -> atlas (20, 31):
	// Alpha MUST be 0 (cutout) and RGB MUST be dilated (non-black) to prevent BLEND_Masked black halo!
	const uint32_t borderTransparent = at(20, 31);
	CHECK((borderTransparent & 0xFF000000u) == 0u);
	CHECK((borderTransparent & 0x00FFFFFFu) != 0u);
	// Distant Empty ocean pixel (100, 100) -> atlas (101, 101) remains 0x00000000u.
	CHECK(at(101, 101) == 0x00000000u);
}

void testDiagonalRoadInteriorAntiAliasing()
{
	TileBuffer tb;
	// Fill Grass across [20..120] x [20..120], then rasterize a 45-degree diagonal Road band across it.
	for (int y = 20; y <= 120; ++y)
	{
		for (int x = 20; x <= 120; ++x)
		{
			const int d = std::abs(x - y);
			const SurfaceClass s = (d <= 6) ? SurfaceClass::Road : SurfaceClass::Grass;
			tb.surface[static_cast<size_t>(y * kTileInnerSize + x)] = static_cast<uint8_t>(s);
		}
	}

	std::vector<uint32_t> atlas(static_cast<size_t>(kAtlasTexSize) * static_cast<size_t>(kAtlasTexSize), 0u);
	tb.bakeToAtlasSlot(atlas.data(), kAtlasTexSize, 0, 0);

	auto at = [&](int ax, int ay) -> uint32_t {
		return atlas[static_cast<size_t>(ay * kAtlasTexSize + ax)];
	};

	// Flat Road interior at (70, 70) -> atlas (71, 71): exact paletteFill(Road).
	CHECK(at(71, 71) == paletteFill(SurfaceClass::Road));
	// Flat Grass interior at (100, 40) -> atlas (101, 41): exact paletteFill(Grass).
	CHECK(at(101, 41) == paletteFill(SurfaceClass::Grass));

	// Diagonal Road boundary pixel at (76, 70) (d=6) -> atlas (77, 71):
	// Must be opaque (A=0xFF) and smoothly blended strictly between RoadEdge (#040507) and Grass (#58804F).
	const uint32_t roadBoundaryPx = at(77, 71);
	CHECK((roadBoundaryPx & 0xFF000000u) == 0xFF000000u);
	const uint32_t rbG = (roadBoundaryPx >> 8) & 0xFFu;
	CHECK(rbG > 0x16u && rbG < 0x80u);

	// Diagonal Grass pixel adjacent to Road at (77, 70) (d=7) -> atlas (78, 71):
	// Must also be smoothly anti-aliased between RoadEdge and Grass (darker green than pure Grass #80).
	const uint32_t grassBoundaryPx = at(78, 71);
	CHECK((grassBoundaryPx & 0xFF000000u) == 0xFF000000u);
	const uint32_t gbG = (grassBoundaryPx >> 8) & 0xFFu;
	CHECK(gbG > rbG && gbG < 0x80u);
}
} // namespace

int main()
{
	testThreeTierClassificationAndClutter();
	testZBufferAndCoplanarTieBreak();
	testOutlineGutterAndBgraByteOrder();
	testRleRoundTripAndSize();
	testAtlasAllocatorAndQuadGeometryOrientation();
	testZBandAndDebounce();
	testTwoTierZBandEvictionAndNanRef();
	testMalformedRleAndNanRasterGuards();
	testTilePersistenceRoundTrip();
	testRadarVisibilityGating();
	testLoadscreenLogoCentering();
	testWaterPlaneClipping();
	testMorphologicalCleanAndHaloFreeDilation();
	testDiagonalRoadInteriorAntiAliasing();

	if (failures != 0)
	{
		std::fprintf(stderr, "minimap_overlay_test: %d failure(s)\n", failures);
		return 1;
	}
	std::printf("minimap_overlay_test: all assertions passed\n");
	return 0;
}
