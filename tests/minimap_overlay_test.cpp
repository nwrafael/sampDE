#include "minimap_overlay.hpp"

#include <array>
#include <cmath>
#include <cstdio>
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

bool approx(float a, float b, float eps = 1e-3f)
{
	return std::fabs(a - b) <= eps;
}

float triSignedArea2D(const UeVec3& a, const UeVec3& b, const UeVec3& c)
{
	return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

void testClassification()
{
	// 1. Road by asset name token (case-insensitive).
	{
		const float mn[3] = { -5.0f, -5.0f, 0.0f };
		const float mx[3] = { 5.0f, 5.0f, 1.0f };
		const ModelFootprint fp = classifyModelGeometry(mn, mx, 100.0f, "VGSE_Hwy_01");
		CHECK(fp.category == Category::Road);
		CHECK(fp.fcolor == ColorRoad);
	}
	{
		const float mn[3] = { -4.0f, -4.0f, 0.0f };
		const float mx[3] = { 4.0f, 4.0f, 2.0f };
		const ModelFootprint fp = classifyModelGeometry(mn, mx, 64.0f, "sf_bridge_deck");
		CHECK(fp.category == Category::Road);
	}

	// 2. Road by elongated flat slab shape (no name token).
	{
		const float mn[3] = { -2.5f, -15.0f, 0.0f };
		const float mx[3] = { 2.5f, 15.0f, 1.5f }; // 5x30, aspect=6.0, height=1.5
		const ModelFootprint fp = classifyModelGeometry(mn, mx, 150.0f, "custom_mesh_42");
		CHECK(fp.category == Category::Road);
	}

	// 3. Terrain / island by large flat walkable area (higher height > 3.0 so it doesn't hit road slab rule).
	{
		const float mn[3] = { -20.0f, -20.0f, 0.0f };
		const float mx[3] = { 20.0f, 20.0f, 9.0f }; // 40x40=1600 area, aspect=1, height=9 <= max(12, 14)
		const ModelFootprint fp = classifyModelGeometry(mn, mx, 1200.0f, "custom_mesh_99");
		CHECK(fp.category == Category::Terrain);
		CHECK(fp.fcolor == ColorTerrain);
	}

	// 4. Terrain by asset name token (including tall mountains, rocks, cliffs, grass strips).
	{
		const float mn[3] = { -4.0f, -4.0f, 0.0f };
		const float mx[3] = { 4.0f, 4.0f, 10.0f }; // 8x8=64 area
		const ModelFootprint fp = classifyModelGeometry(mn, mx, 20.0f, "tropical_island_base");
		CHECK(fp.category == Category::Terrain);
	}
	{
		// Tall 35 m mountain / rock cliff: must stay Terrain, never demoted to Building.
		const float mn[3] = { -15.0f, -15.0f, 0.0f };
		const float mx[3] = { 15.0f, 15.0f, 35.0f };
		const ModelFootprint fp = classifyModelGeometry(mn, mx, 300.0f, "custom_mountain_peak");
		CHECK(fp.category == Category::Terrain);
		CHECK(fp.fcolor == ColorTerrain);
	}
	{
		// Compact tall rock/boulder (5x5=25 area, height=8 m): must stay Terrain, never Building.
		const float mn[3] = { -2.5f, -2.5f, 0.0f };
		const float mx[3] = { 2.5f, 2.5f, 8.0f };
		CHECK(classifyModelGeometry(mn, mx, 8.0f, "desert_rock_04").category == Category::Terrain);
		CHECK(classifyModelGeometry(mn, mx, 8.0f, "canyon_boulder_a").category == Category::Terrain);
		CHECK(classifyModelGeometry(mn, mx, 8.0f, "mtn_ridge_02").category == Category::Terrain);
		CHECK(classifyModelGeometry(mn, mx, 8.0f, "coastal_mesa_slope").category == Category::Terrain);
		CHECK(classifyModelGeometry(mn, mx, 8.0f, "dirt_mound_hillside").category == Category::Terrain);
	}
	{
		// Flat elongated grass/terrain verge beside a road: Terrain token beats geometric road slab.
		const float mn[3] = { -3.0f, -15.0f, 0.0f };
		const float mx[3] = { 3.0f, 15.0f, 1.0f };
		CHECK(classifyModelGeometry(mn, mx, 180.0f, "grass_verge_01").category == Category::Terrain);
		// Explicit road token still beats terrain token (e.g., mountain_road_01).
		CHECK(classifyModelGeometry(mn, mx, 180.0f, "mountain_road_01").category == Category::Road);
	}

	// 5. Building / structure (area >= 25 && height > 4).
	{
		const float mn[3] = { -4.0f, -5.0f, 0.0f };
		const float mx[3] = { 4.0f, 5.0f, 18.0f }; // 8x10=80 area, height=18
		const ModelFootprint fp = classifyModelGeometry(mn, mx, 80.0f, "office_tower_a");
		CHECK(fp.category == Category::Building);
		CHECK(fp.fcolor == ColorBuilding);
	}

	// 6. Noise rejection: small decorative props (lamppost, bench, tree), thin vertical fence, corrupt bounds.
	{
		// Lamppost: 0.4 x 0.4 x 7.0
		const float mn[3] = { -0.2f, -0.2f, 0.0f };
		const float mx[3] = { 0.2f, 0.2f, 7.0f };
		CHECK(classifyModelGeometry(mn, mx, 0.16f, "lamppost1").category == Category::Ignore);
	}
	{
		// Park bench: 2.0 x 0.8 x 1.0 (maxDim < 3.5, area < 12)
		const float mn[3] = { -1.0f, -0.4f, 0.0f };
		const float mx[3] = { 1.0f, 0.4f, 1.0f };
		CHECK(classifyModelGeometry(mn, mx, 1.6f, "park_bench").category == Category::Ignore);
	}
	{
		// Thin vertical fence: 15.0 x 0.3 x 3.5, walkableArea = 0
		const float mn[3] = { -7.5f, -0.15f, 0.0f };
		const float mx[3] = { 7.5f, 0.15f, 3.5f };
		CHECK(classifyModelGeometry(mn, mx, 0.0f, "chainlink_fence").category == Category::Ignore);
	}
	{
		// Corrupt huge bounds (> 1000 m)
		const float mn[3] = { -800.0f, -800.0f, 0.0f };
		const float mx[3] = { 800.0f, 800.0f, 10.0f };
		CHECK(classifyModelGeometry(mn, mx, 5000.0f, "corrupt_island").category == Category::Ignore);
	}

	// 7. Full CColModel + CColData extraction (decompressed float[3] vertices + 16-byte CColTriangle).
	{
		// Null colData / empty colData rejected by hasPopulatedColData and extractModelFootprint.
		GtaColModel emptyCol {};
		emptyCol.boundMin[0] = -10.0f;
		emptyCol.boundMax[0] = 10.0f;
		emptyCol.boundMin[1] = -10.0f;
		emptyCol.boundMax[1] = 10.0f;
		emptyCol.boundMin[2] = 0.0f;
		emptyCol.boundMax[2] = 2.0f;
		CHECK(!hasPopulatedColData(nullptr));
		CHECK(!hasPopulatedColData(&emptyCol));
		CHECK(extractModelFootprint(&emptyCol, "road_piece").category == Category::Ignore);

		GtaColData emptyData {};
		emptyCol.colData = reinterpret_cast<const uint8_t*>(&emptyData);
		CHECK(!hasPopulatedColData(&emptyCol));
		CHECK(extractModelFootprint(&emptyCol, "road_piece").category == Category::Ignore);

		// After streaming retries expire, empty-colData fallback classifies road/terrain-named models from boundBox,
		// while generic/non-road/non-terrain models remain Ignore.
		CHECK(classifyEmptyColFallback(&emptyCol, "vgs_road_01").category == Category::Road);
		CHECK(classifyEmptyColFallback(&emptyCol, "desert_rock_mesa").category == Category::Terrain);
		CHECK(classifyEmptyColFallback(&emptyCol, "generic_building_01").category == Category::Ignore);
		CHECK(classifyEmptyColFallback(nullptr, "vgs_road_01").category == Category::Ignore);

		// Upward-facing horizontal road deck (2 triangles = 4x20 = 80 m^2) + 1 vertical wall triangle (ignored).
		const std::array<GtaColVertex, 6> verts = {{
			{ -2.0f, -10.0f, 0.0f },
			{  2.0f, -10.0f, 0.0f },
			{  2.0f,  10.0f, 0.0f },
			{ -2.0f,  10.0f, 0.0f },
			{ -2.0f, -10.0f, 5.0f },
			{  2.0f, -10.0f, 5.0f },
		}};
		const std::array<GtaColTriangle, 3> tris = {{
			{ 0, 1, 2, 0, 0, 0 }, // horizontal (+Z normal), area = 40
			{ 0, 2, 3, 0, 0, 0 }, // horizontal (+Z normal), area = 40
			{ 0, 1, 4, 0, 0, 0 }, // vertical wall (nz = 0), skipped
		}};
		GtaColData data {};
		data.numTriangles = 3;
		data.vertices = verts.data();
		data.tris = tris.data();

		const float walkable = computeWalkableArea(&data);
		CHECK(approx(walkable, 80.0f, 0.05f));

		GtaColModel roadCol {};
		roadCol.boundMin[0] = -2.0f;
		roadCol.boundMax[0] = 2.0f;
		roadCol.boundMin[1] = -10.0f;
		roadCol.boundMax[1] = 10.0f;
		roadCol.boundMin[2] = 0.0f;
		roadCol.boundMax[2] = 2.0f;
		roadCol.colData = reinterpret_cast<const uint8_t*>(&data);

		const ModelFootprint fp = extractModelFootprint(&roadCol, "generic_slab");
		CHECK(fp.category == Category::Road);
		CHECK(approx(fp.minX, -2.0f) && approx(fp.maxX, 2.0f));
		CHECK(approx(fp.minY, -10.0f) && approx(fp.maxY, 10.0f));
	}

	// 8. Invisible/transparent SetObjectMaterial slot helper.
	CHECK(isInvisibleTextureSlot(true, "", "", 0));
	CHECK(isInvisibleTextureSlot(true, "none", "NONE", 0));
	CHECK(!isInvisibleTextureSlot(true, "none", "none", 0xFF00FF00u));
	CHECK(!isInvisibleTextureSlot(true, "road_txd", "asphalt", 0));
	CHECK(!isInvisibleTextureSlot(false, "", "", 0));

	// 9. FP16-safe SuppressBorderUvMin/Max (must stay well within FVector2DHalf +-65504.0f).
	CHECK(std::fabs(SuppressBorderUvMin) < 65504.0f);
	CHECK(std::fabs(SuppressBorderUvMax) < 65504.0f);
	CHECK(SuppressBorderUvMin < -1000.0f && SuppressBorderUvMax > 1000.0f);

	// 10. High-contrast opaque FColor palette against ocean RGB(121, 194, 243).
	auto oceanContrast = [](uint32_t fcolor) -> int {
		const int r = static_cast<int>((fcolor >> 16) & 0xFFu);
		const int g = static_cast<int>((fcolor >> 8) & 0xFFu);
		const int b = static_cast<int>(fcolor & 0xFFu);
		return std::abs(r - 121) + std::abs(g - 194) + std::abs(b - 243);
	};
	CHECK(((ColorRoad >> 24) & 0xFFu) == 0xFFu);
	CHECK(((ColorTerrain >> 24) & 0xFFu) == 0xFFu);
	CHECK(((ColorBuilding >> 24) & 0xFFu) == 0xFFu);
	CHECK(oceanContrast(ColorRoad) >= 150);
	CHECK(oceanContrast(ColorTerrain) >= 150);
	CHECK(oceanContrast(ColorBuilding) >= 150);
}

void testProjectionAndOutOfBounds()
{
	// Standard GTA SA world bounds in UE4 cm: [-300000, +300000] mapped to plane [-500, +500].
	RadarTransform xform;
	CHECK(RadarTransform::fromRadarFields(
		-300000.0f, -300000.0f, 600000.0f, 600000.0f,
		-500.0f, -500.0f, 500.0f, 500.0f, xform));

	// Origin (0, 0) -> (0, 0).
	const UeVec2 origin = xform.gtaToRadar(0.0f, 0.0f);
	CHECK(approx(origin.x, 0.0f) && approx(origin.y, 0.0f));

	// Y inversion: GTA (+3000, +3000) -> UE (+300000, -300000) -> plane (+500, -500).
	const UeVec2 ne = xform.gtaToRadar(3000.0f, 3000.0f);
	CHECK(approx(ne.x, 500.0f) && approx(ne.y, -500.0f));

	// Out-of-bounds (4222.30, 5228.02) beyond +-3000: MUST NOT clamp!
	const UeVec2 oob1 = xform.gtaToRadar(4222.30f, 5228.02f);
	CHECK(approx(oob1.x, 4222.30f / 6.0f, 0.02f));
	CHECK(approx(oob1.y, -5228.02f / 6.0f, 0.02f));
	CHECK(oob1.x > 500.0f && oob1.y < -500.0f);

	// Far out-of-bounds (-15000, 15000): linear, unclamped.
	const UeVec2 oob2 = xform.gtaToRadar(-15000.0f, 15000.0f);
	CHECK(approx(oob2.x, -2500.0f, 0.05f));
	CHECK(approx(oob2.y, -2500.0f, 0.05f));
}

void testOrientedQuadsAndWinding()
{
	RadarTransform xform;
	CHECK(RadarTransform::fromRadarFields(
		-300000.0f, -300000.0f, 600000.0f, 600000.0f,
		-500.0f, -500.0f, 500.0f, 500.0f, xform));

	// Expected 2D signed area sign for front-facing triangle (v0, v2, v1) with positive plane extents:
	// At yaw=0: p0=(minX, -maxY), p1=(maxX, -maxY), p2=(minX, -minY).
	// (p2 - p0) = (0, +dy), (p1 - p0) = (+dx, 0) => cross(p2-p0, p1-p0) = -dx*dy < 0.
	const float expectedSign = -(xform.planeExtentX * xform.planeExtentY);

	std::vector<UeVec3> verts;
	std::vector<int32_t> tris;
	std::vector<UeVec2> uv0, uv1;
	std::vector<uint32_t> colors;

	// Test 0, 45, 90, 180 degree rotations with asymmetric pivot [0, 20] x [-5, 5].
	for (float yaw : { 0.0f, 45.0f, 90.0f, 180.0f })
	{
		float rx = 0, ry = 0, fx = 0, fy = 0;
		eulerToBasis2D(0.0f, 0.0f, yaw, rx, ry, fx, fy);

		std::vector<OverlayQuadInput> quads = {{
			.minX = 0.0f, .maxX = 20.0f,
			.minY = -5.0f, .maxY = 5.0f,
			.worldMaxZ = 10.0f,
			.posX = 100.0f, .posY = 200.0f,
			.rightX = rx, .rightY = ry,
			.fwdX = fx, .fwdY = fy,
			.category = Category::Road,
			.fcolor = ColorRoad,
		}};

		buildOrientedOverlayMesh(quads, xform, 10.0f, 0.1f, verts, tris, uv0, uv1, colors);
		CHECK(verts.size() == 4);
		CHECK(tris.size() == 6);
		CHECK(uv0.size() == 4 && uv1.size() == 4 && colors.size() == 4);

		// Verify out-of-range border-suppression UVs on all 4 vertices.
		for (size_t i = 0; i < 4; ++i)
		{
			CHECK(uv0[i].x == SuppressBorderUvMin && uv0[i].y == SuppressBorderUvMin);
			CHECK(uv1[i].x == SuppressBorderUvMax && uv1[i].y == SuppressBorderUvMax);
			CHECK(colors[i] == ColorRoad);
		}

		// Verify exact AppendZoneQuad index order at yaw = 0.
		if (yaw == 0.0f)
		{
			CHECK(tris[0] == 0 && tris[1] == 2 && tris[2] == 1);
			CHECK(tris[3] == 1 && tris[4] == 2 && tris[5] == 3);
		}

		// Verify asymmetric pivot at yaw = 90: local +X maps to world +Y, local +Y maps to world -X.
		// c0 = (0, 5) -> world (95, 200), c1 = (20, 5) -> world (95, 220).
		if (yaw == 90.0f)
		{
			const UeVec2 exp0 = xform.gtaToRadar(95.0f, 200.0f);
			const UeVec2 exp1 = xform.gtaToRadar(95.0f, 220.0f);
			CHECK(approx(verts[0].x, exp0.x, 1e-2f) && approx(verts[0].y, exp0.y, 1e-2f));
			CHECK(approx(verts[1].x, exp1.x, 1e-2f) && approx(verts[1].y, exp1.y, 1e-2f));
		}

		// Both triangles must be front-facing (same sign as expectedSign).
		const float area1 = triSignedArea2D(verts[tris[0]], verts[tris[1]], verts[tris[2]]);
		const float area2 = triSignedArea2D(verts[tris[3]], verts[tris[4]], verts[tris[5]]);
		CHECK(area1 * expectedSign > 0.0f);
		CHECK(area2 * expectedSign > 0.0f);
	}

	// Test upside-down / mirrored basis (right = (-1, 0), forward = (0, 1)): auto-winding guard must flip indices!
	{
		std::vector<OverlayQuadInput> quads = {{
			.minX = -10.0f, .maxX = 10.0f,
			.minY = -5.0f, .maxY = 5.0f,
			.worldMaxZ = 10.0f,
			.posX = 0.0f, .posY = 0.0f,
			.rightX = -1.0f, .rightY = 0.0f,
			.fwdX = 0.0f, .fwdY = 1.0f,
			.category = Category::Road,
			.fcolor = ColorRoad,
		}};
		buildOrientedOverlayMesh(quads, xform, 10.0f, 0.1f, verts, tris, uv0, uv1, colors);
		CHECK(tris[0] == 0 && tris[1] == 1 && tris[2] == 2);
		CHECK(tris[3] == 1 && tris[4] == 3 && tris[5] == 2);
		const float area1 = triSignedArea2D(verts[tris[0]], verts[tris[1]], verts[tris[2]]);
		const float area2 = triSignedArea2D(verts[tris[3]], verts[tris[4]], verts[tris[5]]);
		CHECK(area1 * expectedSign > 0.0f);
		CHECK(area2 * expectedSign > 0.0f);
	}
}

void testZLayeringAndSorting()
{
	RadarTransform xform;
	CHECK(RadarTransform::fromRadarFields(
		-300000.0f, -300000.0f, 600000.0f, 600000.0f,
		-500.0f, -500.0f, 500.0f, 500.0f, xform));

	std::vector<OverlayQuadInput> quads = {
		{ -5, 5, -5, 5, 30.0f, 0, 0, 1, 0, 0, 1, Category::Building, ColorBuilding },
		{ -5, 5, -5, 5, 20.0f, 0, 0, 1, 0, 0, 1, Category::Road, ColorRoad },
		{ -5, 5, -5, 5, 10.0f, 0, 0, 1, 0, 0, 1, Category::Road, ColorRoad },
		{ -5, 5, -5, 5,  5.0f, 0, 0, 1, 0, 0, 1, Category::Terrain, ColorTerrain },
		{ -5, 5, -5, 5, 15.0f, 0, 0, 1, 0, 0, 1, Category::Building, ColorBuilding },
	};

	sortOverlayQuads(quads);
	CHECK(quads[0].category == Category::Terrain);
	CHECK(quads[1].category == Category::Road && approx(quads[1].worldMaxZ, 10.0f));
	CHECK(quads[2].category == Category::Road && approx(quads[2].worldMaxZ, 20.0f));
	CHECK(quads[3].category == Category::Building && approx(quads[3].worldMaxZ, 15.0f));
	CHECK(quads[4].category == Category::Building && approx(quads[4].worldMaxZ, 30.0f));

	std::vector<UeVec3> verts;
	std::vector<int32_t> tris;
	std::vector<UeVec2> uv0, uv1;
	std::vector<uint32_t> colors;
	const float zonesBaseZ = 10.0f;
	buildOrientedOverlayMesh(quads, xform, zonesBaseZ, 0.25f, verts, tris, uv0, uv1, colors);

	CHECK(verts.size() == 20);
	float prevZ = -1e9f;
	for (size_t q = 0; q < quads.size(); ++q)
	{
		const float z = verts[q * 4].z;
		CHECK(z < 0.0f);
		CHECK(z >= -0.5f * zonesBaseZ);
		CHECK(z > prevZ);
		prevZ = z;
	}

	// Stress: 500 quads must still stay within [-0.5 * zonesBaseZ, 0).
	std::vector<OverlayQuadInput> many(500, quads[0]);
	buildOrientedOverlayMesh(many, xform, zonesBaseZ, 0.5f, verts, tris, uv0, uv1, colors);
	CHECK(verts.size() == 2000);
	for (const UeVec3& v : verts)
	{
		CHECK(v.z < 0.0f);
		CHECK(v.z >= -0.5f * zonesBaseZ - 1e-4f);
	}
}

void testZBandFilteringAndQuantization()
{
	// Small 2 m Z movement stays in the same 10 m bucket (no dirty rebuild).
	CHECK(computeZBandBucket(12.0f) == 1);
	CHECK(computeZBandBucket(14.0f) == 1);
	CHECK(computeZBandBucket(19.9f) == 1);
	CHECK(computeZBandBucket(20.0f) == 2);
	CHECK(computeZBandBucket(-1.0f) == -1);

	// Sky map at z = 500: hidden at ground level (z = 12), visible when player teleports to z = 495.
	const int32_t groundBucket = computeZBandBucket(12.0f);
	const int32_t skyBucket = computeZBandBucket(495.0f);
	CHECK(!isObjectInZBand(500.0f, groundBucket, false));
	CHECK(!isObjectInZBand(500.0f, groundBucket, true));
	CHECK(isObjectInZBand(500.0f, skyBucket, false));
	CHECK(isObjectInZBand(500.0f, skyBucket, true));

	// Tall bridge/building at z = 100 when player is at ground level (z = 12):
	// hidden on HUD minimap (> 15 + 40), visible on pause map (<= 15 + 120).
	CHECK(!isObjectInZBand(100.0f, groundBucket, false));
	CHECK(isObjectInZBand(100.0f, groundBucket, true));

	// Tall mountain with base near road level (worldMinZ = 10, worldMaxZ = 130, midpoint = 70):
	// midpoint would fail HUD (+40), but Z-interval overlap keeps it visible when driving beside it!
	CHECK(isZIntervalInBand(10.0f, 130.0f, groundBucket, false));
	CHECK(isZIntervalInBand(10.0f, 130.0f, groundBucket, true));
	// Deep cliff extending below ground up to road level (worldMinZ = -80, worldMaxZ = 5): overlaps [-45, 55].
	CHECK(isZIntervalInBand(-80.0f, 5.0f, groundBucket, false));
	// Floating sky island (worldMinZ = 490, worldMaxZ = 510): no overlap with ground level.
	CHECK(!isZIntervalInBand(490.0f, 510.0f, groundBucket, false));
	CHECK(!isZIntervalInBand(490.0f, 510.0f, groundBucket, true));
	// Deep underground interior (worldMinZ = -200, worldMaxZ = -100): no overlap with ground level.
	CHECK(!isZIntervalInBand(-200.0f, -100.0f, groundBucket, false));
}

void testZeroReallocation()
{
	RadarTransform xform;
	CHECK(RadarTransform::fromRadarFields(
		-300000.0f, -300000.0f, 600000.0f, 600000.0f,
		-500.0f, -500.0f, 500.0f, 500.0f, xform));

	std::vector<UeVec3> verts;
	std::vector<int32_t> tris;
	std::vector<UeVec2> uv0, uv1;
	std::vector<uint32_t> colors;

	constexpr size_t kReserveQuads = 64;
	verts.reserve(kReserveQuads * 4);
	tris.reserve(kReserveQuads * 6);
	uv0.reserve(kReserveQuads * 4);
	uv1.reserve(kReserveQuads * 4);
	colors.reserve(kReserveQuads * 4);

	const size_t capV = verts.capacity();
	const size_t capT = tris.capacity();
	const size_t capU0 = uv0.capacity();
	const size_t capU1 = uv1.capacity();
	const size_t capC = colors.capacity();
	const void* ptrV = verts.data();
	const void* ptrT = tris.data();
	const void* ptrU0 = uv0.data();
	const void* ptrU1 = uv1.data();
	const void* ptrC = colors.data();

	OverlayQuadInput sample { -5, 5, -10, 10, 15.0f, 200, -300, 1, 0, 0, 1, Category::Road, ColorRoad };
	std::vector<OverlayQuadInput> batch1(16, sample);
	std::vector<OverlayQuadInput> batch2(10, sample);

	buildOrientedOverlayMesh(batch1, xform, 10.0f, 0.1f, verts, tris, uv0, uv1, colors);
	buildOrientedOverlayMesh(batch2, xform, 10.0f, 0.1f, verts, tris, uv0, uv1, colors);
	buildOrientedOverlayMesh(batch1, xform, 10.0f, 0.1f, verts, tris, uv0, uv1, colors);

	CHECK(verts.capacity() == capV && verts.data() == ptrV);
	CHECK(tris.capacity() == capT && tris.data() == ptrT);
	CHECK(uv0.capacity() == capU0 && uv0.data() == ptrU0);
	CHECK(uv1.capacity() == capU1 && uv1.data() == ptrU1);
	CHECK(colors.capacity() == capC && colors.data() == ptrC);
}

void testObjectRevisionDebounce()
{
	CHECK(kObjectRebuildCooldownMs == 250);
	// Same revision never triggers a rebuild.
	CHECK(!shouldRebuildForObjectRevision(5, 5, 1000, 0));
	CHECK(!shouldRebuildForObjectRevision(5, 5, 2000, 1000));
	// First dirty revision (lastObjectRebuildMs == 0) triggers immediately.
	CHECK(shouldRebuildForObjectRevision(2, 1, 1000, 0));
	// Within 250 ms cooldown: coalesced (suppressed).
	CHECK(!shouldRebuildForObjectRevision(3, 2, 1000, 1000));
	CHECK(!shouldRebuildForObjectRevision(3, 2, 1100, 1000));
	CHECK(!shouldRebuildForObjectRevision(3, 2, 1249, 1000));
	// At or past 250 ms cooldown: triggers rebuild.
	CHECK(shouldRebuildForObjectRevision(3, 2, 1250, 1000));
	CHECK(shouldRebuildForObjectRevision(3, 2, 1500, 1000));
	// Clock rollback safety: triggers rebuild rather than stalling.
	CHECK(shouldRebuildForObjectRevision(3, 2, 500, 1000));
}
}

int main()
{
	testClassification();
	testProjectionAndOutOfBounds();
	testOrientedQuadsAndWinding();
	testZLayeringAndSorting();
	testZBandFilteringAndQuantization();
	testZeroReallocation();
	testObjectRevisionDebounce();

	if (failures != 0)
	{
		std::fprintf(stderr, "minimap_overlay_test: %d failure(s)\n", failures);
		return 1;
	}
	std::printf("minimap_overlay_test: all assertions passed\n");
	return 0;
}
