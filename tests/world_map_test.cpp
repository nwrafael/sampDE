#include "world_map.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace sampde::world_map;

namespace
{
int gFailures = 0;

void check(bool cond, const char* expr, int line)
{
	if (!cond)
	{
		std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
		++gFailures;
	}
}

#define CHECK(expr) check((expr), #expr, __LINE__)

bool approx(float a, float b, float eps = 1e-2f)
{
	return std::fabs(a - b) <= eps;
}

void testCoordinateRoundTrip()
{
	const Vec3 gta { 3500.5f, 1200.25f, 15.0f };
	const Vec3 ue = gtaToUeCm(gta);
	CHECK(approx(ue.x, 350050.0f));
	CHECK(approx(ue.y, -120025.0f));
	CHECK(approx(ue.z, 1500.0f));
	const Vec3 back = ueCmToGta(ue);
	CHECK(approx(back.x, gta.x));
	CHECK(approx(back.y, gta.y));
	CHECK(approx(back.z, gta.z));
}

void testPanBoundsExpansion()
{
	// 1. Inside stock [-3000, +3000] -> unchanged.
	WorldBounds2D stockOnly;
	stockOnly.include(-2500.0f, -1000.0f);
	stockOnly.include(2800.0f, 2200.0f);
	CHECK(!stockOnly.extendsBeyondStock());

	const Vec4 stockUeA { -280000.0f, 280000.0f, -280000.0f, 280000.0f };
	const Vec4 unchanged = computeExpandedPanBounds(stockUeA, stockOnly, 600.0f);
	CHECK(approx(unchanged.x, stockUeA.x));
	CHECK(approx(unchanged.y, stockUeA.y));
	CHECK(approx(unchanged.z, stockUeA.z));
	CHECK(approx(unchanged.w, stockUeA.w));

	// 2. East island at X = 3200..4200, Y = 500..2000 (+600m margin => +X delta = 1800m).
	WorldBounds2D eastIsland;
	eastIsland.include(3200.0f, 500.0f);
	eastIsland.include(4200.0f, 2000.0f);
	// Bogus extreme outlier should be ignored.
	eastIsland.include(999999.0f, -999999.0f);
	CHECK(eastIsland.extendsBeyondStock());
	CHECK(approx(eastIsland.maxX, 4200.0f));

	// Layout A in UE cm: (MinX, MaxX, MinY, MaxY).
	const Vec4 expUeA = computeExpandedPanBounds(stockUeA, eastIsland, 600.0f);
	CHECK(approx(expUeA.x, -280000.0f));
	CHECK(approx(expUeA.y, 280000.0f + 180000.0f));
	CHECK(approx(expUeA.z, -280000.0f));
	CHECK(approx(expUeA.w, 280000.0f));

	// Layout B in UE cm: (MinX, MinY, MaxX, MaxY), with custom north island at Y = +3800 (+600 margin => +Y delta = 1400m -> -ueY).
	WorldBounds2D northEast = eastIsland;
	northEast.include(3500.0f, 3800.0f);
	const Vec4 stockUeB { -250000.0f, -250000.0f, 250000.0f, 250000.0f };
	const Vec4 expUeB = computeExpandedPanBounds(stockUeB, northEast, 600.0f);
	CHECK(approx(expUeB.x, -250000.0f));
	CHECK(approx(expUeB.y, -250000.0f - 140000.0f)); // GTA +Y maps to -ueY
	CHECK(approx(expUeB.z, 250000.0f + 180000.0f));
	CHECK(approx(expUeB.w, 250000.0f));

	// Layout A in GTA meters.
	const Vec4 stockMeters { -2800.0f, 2800.0f, -2800.0f, 2800.0f };
	const Vec4 expMeters = computeExpandedPanBounds(stockMeters, eastIsland, 600.0f);
	CHECK(approx(expMeters.x, -2800.0f));
	CHECK(approx(expMeters.y, 4600.0f));

	// Layout A in normalized map units [-1, +1].
	const Vec4 stockNorm { -1.0f, 1.0f, -1.0f, 1.0f };
	const Vec4 expNorm = computeExpandedPanBounds(stockNorm, eastIsland, 600.0f);
	CHECK(approx(expNorm.x, -1.0f));
	CHECK(approx(expNorm.y, 1.0f + (1800.0f / 3000.0f), 1e-3f));
}

void testRoadGraphAndAStar()
{
	// Build an L-shaped road east of Las Venturas:
	// Leg 1: X = 3000..3600 at Y = 1000, Z = 10 (long 40m road slabs along +X)
	// Leg 2: Y = 1000..1600 at X = 3600, Z = 10 (long 40m road slabs along +Y)
	// Plus an isolated overpass at Z = 35 directly above (3300, 1000) that must NOT merge.
	std::vector<RoadSample> samples;
	for (float x = 3020.0f; x <= 3580.0f; x += 40.0f)
		samples.push_back({ x, 1000.0f, 10.0f, 1.0f, 0.0f, 0.0f, 1.0f, 20.0f, 6.0f, 1.0f });
	for (float y = 1020.0f; y <= 1580.0f; y += 40.0f)
		samples.push_back({ 3600.0f, y, 10.0f, 1.0f, 0.0f, 0.0f, 1.0f, 6.0f, 20.0f, 1.0f });
	// Overpass 25m higher
	samples.push_back({ 3300.0f, 1000.0f, 35.0f, 1.0f, 0.0f, 0.0f, 1.0f, 15.0f, 6.0f, 1.0f });

	RoadGraph graph;
	graph.build(samples);
	CHECK(graph.nodeCount() >= 20);
	CHECK(graph.edgeCount() >= 40);

	// Verify overpass at Z=35 is separate from road at Z=10.
	const uint32_t lowNode = graph.findNearestNode(3300.0f, 1000.0f, 10.0f, 30.0f, true);
	const uint32_t highNode = graph.findNearestNode(3300.0f, 1000.0f, 35.0f, 30.0f, true);
	CHECK(lowNode != UINT32_MAX && highNode != UINT32_MAX && lowNode != highNode);

	GpsRouter router;
	std::vector<Vec3> path;
	const bool ok = router.route(graph, { 3005.0f, 1000.0f, 10.0f }, { 3600.0f, 1595.0f, 10.0f }, path);
	CHECK(ok);
	CHECK(path.size() >= 3);
	CHECK(approx(path.front().x, 3005.0f, 2.0f));
	CHECK(approx(path.back().y, 1595.0f, 2.0f));

	// Must pass near the corner (3600, 1000) rather than cutting diagonally across water at (3300, 1300).
	bool nearCorner = false;
	for (const Vec3& p : path)
	{
		if (dist2D(p.x, p.y, 3600.0f, 1000.0f) < 35.0f)
			nearCorner = true;
		CHECK(dist2D(p.x, p.y, 3300.0f, 1300.0f) > 100.0f);
	}
	CHECK(nearCorner);

	// Direct fallback when destination is far from any road (>220m).
	std::vector<Vec3> fallback;
	const bool okFallback = router.route(graph, { 3005.0f, 1000.0f, 10.0f }, { 5500.0f, 5500.0f, 10.0f }, fallback);
	CHECK(!okFallback);
	CHECK(fallback.size() == 2);
	CHECK(approx(fallback[0].x, 3005.0f));
	CHECK(approx(fallback[1].x, 5500.0f));
}

void testCrossBridgeStitching()
{
	// Custom bridge/road from stock border X=2980 to island X=3800 at Y=1200.
	std::vector<RoadSample> samples;
	for (float x = 3000.0f; x <= 3800.0f; x += 40.0f)
		samples.push_back({ x, 1200.0f, 12.0f, 1.0f, 0.0f, 0.0f, 1.0f, 20.0f, 6.0f, 1.0f });
	RoadGraph graph;
	graph.build(samples);

	GpsRouter router;
	// Stock path (ordered TARGET/bridge -> PLAYER): (2980, 1200) -> (2750, 1200) -> (2500, 1200).
	const Vec3 stockToBridge[] = {
		{ 2980.0f, 1200.0f, 12.0f },
		{ 2750.0f, 1200.0f, 12.0f },
		{ 2500.0f, 1200.0f, 12.0f },
	};
	const Vec3 playerStock { 2500.0f, 1200.0f, 12.0f };
	const Vec3 targetCustom { 3790.0f, 1200.0f, 12.0f };

	CHECK(GpsRouter::shouldUseCustomRoute(graph, playerStock, targetCustom, stockToBridge, 3));

	std::vector<Vec3> stitched;
	router.buildNativeGpsPath(graph, playerStock, targetCustom, stockToBridge, 3, stitched);
	CHECK(stitched.size() >= 4);
	// Native AGTARadar::SetGPSPath ordering: index 0 = target, index N-1 = player.
	CHECK(approx(stitched.front().x, 3790.0f, 2.0f));
	CHECK(approx(stitched.back().x, 2500.0f, 2.0f));
	// Monotonically decreasing X from target (3790) back to player (2500).
	for (size_t i = 1; i < stitched.size(); ++i)
		CHECK(stitched[i].x < stitched[i - 1].x);

	// Reverse direction: Custom -> Stock.
	const Vec3 stockFromBridge[] = {
		{ 2500.0f, 1200.0f, 12.0f },
		{ 2750.0f, 1200.0f, 12.0f },
		{ 2980.0f, 1200.0f, 12.0f },
	};
	std::vector<Vec3> revStitched;
	router.buildNativeGpsPath(graph, targetCustom, playerStock, stockFromBridge, 3, revStitched);
	CHECK(revStitched.size() >= 4);
	CHECK(approx(revStitched.front().x, 2500.0f, 2.0f));
	CHECK(approx(revStitched.back().x, 3790.0f, 2.0f));
}

void testOutOfBoundsWaypointAndMinSplinePoints()
{
	CHECK(!shouldBypassStockWaypointBounds(0.0f, 0.0f));
	CHECK(!shouldBypassStockWaypointBounds(2900.0f, -2900.0f));
	CHECK(shouldBypassStockWaypointBounds(4120.0f, 2100.0f));
	CHECK(shouldBypassStockWaypointBounds(-3500.0f, 100.0f));
	CHECK(!shouldBypassStockWaypointBounds(20000.0f, 0.0f));
	CHECK(!shouldBypassStockWaypointBounds(std::numeric_limits<float>::quiet_NaN(), 0.0f));

	std::vector<RoadSample> samples;
	samples.push_back({ 4120.0f, 2100.0f, 10.5f, 1.0f, 0.0f, 0.0f, 1.0f, 20.0f, 6.0f, 1.0f });
	RoadGraph graph;
	graph.build(samples);

	CHECK(approx(resolveCustomWaypointZ(graph, 4125.0f, 2105.0f, 0.0f), 10.5f, 0.01f));
	CHECK(approx(resolveCustomWaypointZ(graph, 8000.0f, 8000.0f, 4.25f), 4.25f, 0.01f));

	// Even when no road graph exists (straight-line fallback), buildNativeGpsPath emits >= 3 points
	// so AGTARadar::SetGPSPath (which requires ArrayNum > 2) renders the line.
	RoadGraph emptyGraph;
	GpsRouter router;
	std::vector<Vec3> straight;
	router.buildNativeGpsPath(emptyGraph, { 3100.0f, 1200.0f, 10.0f }, { 4120.0f, 2100.0f, 10.0f }, nullptr, 0, straight);
	CHECK(straight.size() >= 3);
	CHECK(approx(straight.front().x, 4120.0f, 1.0f));
	CHECK(approx(straight.back().x, 3100.0f, 1.0f));
}

struct MockStockQueryCtx
{
	int calls = 0;
	Vec3 lastStart {};
	Vec3 lastEnd {};
};

// Simulates GTA's native stock road network (Manhattan L-path along stock LV avenue X=2600).
bool mockStockGpsQuery(const Vec3& startGta, const Vec3& endGta, std::vector<Vec3>& outEndToStart, void* rawCtx)
{
	auto* ctx = static_cast<MockStockQueryCtx*>(rawCtx);
	++ctx->calls;
	ctx->lastStart = startGta;
	ctx->lastEnd = endGta;
	outEndToStart.clear();
	// Ordered END (index 0) -> START (index N-1), routing along X=2600 avenue inside stock LV.
	outEndToStart.push_back(endGta);
	outEndToStart.push_back({ 2600.0f, endGta.y, 10.0f });
	outEndToStart.push_back({ 2600.0f, 0.5f * (startGta.y + endGta.y), 10.0f });
	outEndToStart.push_back({ 2600.0f, startGta.y, 10.0f });
	outEndToStart.push_back(startGta);
	return true;
}

void testMultiBridgePortalSelectionAndSlopedBridge()
{
	// Build two bridges connecting stock LV to an eastern custom island (X=3800, Y=1200..2600):
	// 1. South sloped bridge at Y=1200 rising from (2750,1200,10) up to (2980,1200,44) and back down to (3220,1200,10),
	//    then flat to (3800,1200,10).
	// 2. North flat bridge at Y=2600 from (2760,2600,10) to (3800,2600,10).
	// 3. Island north-south highway at X=3800 from Y=1200..2600.
	std::vector<RoadSample> samples;

	// Sloped south bridge ramps (90m slabs with steep rightZ so flat Z would have a >20m gap!).
	// Up-ramp centered at X=2840, Z=25 rising +15m over half=45m => rightZ = 15/45 = 0.3333.
	samples.push_back({ 2770.0f, 1200.0f, 10.0f, 1.0f, 0.0f, 0.0f, 1.0f, 25.0f, 6.0f, 1.0f, 0.0f, 0.0f });
	samples.push_back({ 2840.0f, 1200.0f, 25.0f, 0.9487f, 0.0f, 0.0f, 1.0f, 46.0f, 6.0f, 1.0f, 0.3162f, 0.0f });
	samples.push_back({ 2930.0f, 1200.0f, 42.0f, 0.996f, 0.0f, 0.0f, 1.0f, 46.0f, 6.0f, 1.0f, 0.087f, 0.0f });
	// Down-ramp descending from Z=42 to Z=10 over two 90m slabs.
	samples.push_back({ 3020.0f, 1200.0f, 36.0f, 0.978f, 0.0f, 0.0f, 1.0f, 46.0f, 6.0f, 1.0f, -0.208f, 0.0f });
	samples.push_back({ 3110.0f, 1200.0f, 18.0f, 0.974f, 0.0f, 0.0f, 1.0f, 46.0f, 6.0f, 1.0f, -0.225f, 0.0f });
	for (float x = 3200.0f; x <= 3800.0f; x += 60.0f)
		samples.push_back({ x, 1200.0f, 10.0f, 1.0f, 0.0f, 0.0f, 1.0f, 30.0f, 6.0f, 1.0f, 0.0f, 0.0f });

	// North flat bridge at Y=2600 (with a 50m gap at X=3100..3150 to verify gap tolerance).
	for (float x = 2780.0f; x <= 3060.0f; x += 40.0f)
		samples.push_back({ x, 2600.0f, 10.0f, 1.0f, 0.0f, 0.0f, 1.0f, 20.0f, 6.0f, 1.0f, 0.0f, 0.0f });
	for (float x = 3150.0f; x <= 3800.0f; x += 40.0f)
		samples.push_back({ x, 2600.0f, 10.0f, 1.0f, 0.0f, 0.0f, 1.0f, 20.0f, 6.0f, 1.0f, 0.0f, 0.0f });

	// Island N-S highway at X=3800, Y=1200..2600.
	for (float y = 1220.0f; y <= 2580.0f; y += 40.0f)
		samples.push_back({ 3800.0f, y, 10.0f, 1.0f, 0.0f, 0.0f, 1.0f, 6.0f, 20.0f, 1.0f, 0.0f, 0.0f });

	RoadGraph graph;
	graph.build(samples);

	GpsRouter router;
	MockStockQueryCtx mock {};

	// 1. Stock -> Custom (player in south-east LV, target on south island): must pick SOUTH sloped bridge, NOT ocean shortcut.
	const Vec3 playerSouthLv { 2550.0f, 1400.0f, 10.0f };
	const Vec3 targetSouthIsland { 3800.0f, 1550.0f, 10.0f };
	std::vector<Vec3> pathSouth;
	router.buildNativeGpsPath(graph, playerSouthLv, targetSouthIsland, nullptr, 0, pathSouth, &mockStockGpsQuery, &mock);
	CHECK(mock.calls == 1);
	CHECK(mock.lastEnd.x <= kStockWorldHalfExtent && mock.lastEnd.y < 1400.0f); // picked south bridgehead
	CHECK(pathSouth.size() >= 6);
	CHECK(approx(pathSouth.front().x, targetSouthIsland.x, 5.0f));
	CHECK(approx(pathSouth.back().x, playerSouthLv.x, 5.0f));
	// Verify route goes from island corner (3800, 1200) across the south bridge to stock bridgehead (~2750, 1200),
	// never straight over water at (3300, 1500).
	bool hitSouthCorner = false;
	bool hitSouthPortal = false;
	for (const Vec3& p : pathSouth)
	{
		if (dist2D(p.x, p.y, 3800.0f, 1200.0f) < 40.0f)
			hitSouthCorner = true;
		if (p.x <= kStockWorldHalfExtent && p.x >= 2700.0f && std::fabs(p.y - 1200.0f) < 35.0f)
			hitSouthPortal = true;
		CHECK(dist2D(p.x, p.y, 3300.0f, 1500.0f) > 150.0f);
	}
	CHECK(hitSouthCorner);
	CHECK(hitSouthPortal);

	// 2. Stock -> Custom (player in north-east LV, target on north island): must pick NORTH bridge!
	const Vec3 playerNorthLv { 2550.0f, 2400.0f, 10.0f };
	const Vec3 targetNorthIsland { 3800.0f, 2350.0f, 10.0f };
	std::vector<Vec3> pathNorth;
	router.buildNativeGpsPath(graph, playerNorthLv, targetNorthIsland, nullptr, 0, pathNorth, &mockStockGpsQuery, &mock);
	CHECK(mock.calls == 2);
	CHECK(mock.lastEnd.x <= kStockWorldHalfExtent && mock.lastEnd.y > 2400.0f); // picked north bridgehead
	bool hitNorthCorner = false;
	bool hitNorthPortal = false;
	for (const Vec3& p : pathNorth)
	{
		if (dist2D(p.x, p.y, 3800.0f, 2600.0f) < 40.0f)
			hitNorthCorner = true;
		if (p.x <= kStockWorldHalfExtent && p.x >= 2700.0f && std::fabs(p.y - 2600.0f) < 35.0f)
			hitNorthPortal = true;
	}
	CHECK(hitNorthCorner);
	CHECK(hitNorthPortal);

	// 3. Custom -> Stock (reverse direction: player on island -> waypoint in south LV): must cross south bridge + query stock!
	std::vector<Vec3> pathReverse;
	router.buildNativeGpsPath(graph, targetSouthIsland, playerSouthLv, nullptr, 0, pathReverse, &mockStockGpsQuery, &mock);
	CHECK(mock.calls == 3);
	CHECK(mock.lastStart.x <= kStockWorldHalfExtent && mock.lastStart.y < 1400.0f);
	CHECK(approx(pathReverse.front().x, playerSouthLv.x, 5.0f));
	CHECK(approx(pathReverse.back().x, targetSouthIsland.x, 5.0f));
	bool revHitSouthCorner = false;
	bool revHitSouthPortal = false;
	for (const Vec3& p : pathReverse)
	{
		if (dist2D(p.x, p.y, 3800.0f, 1200.0f) < 40.0f)
			revHitSouthCorner = true;
		if (p.x <= kStockWorldHalfExtent && p.x >= 2700.0f && std::fabs(p.y - 1200.0f) < 35.0f)
			revHitSouthPortal = true;
	}
	CHECK(revHitSouthCorner);
	CHECK(revHitSouthPortal);
}
} // namespace

int main()
{
	testCoordinateRoundTrip();
	testPanBoundsExpansion();
	testRoadGraphAndAStar();
	testCrossBridgeStitching();
	testOutOfBoundsWaypointAndMinSplinePoints();
	testMultiBridgePortalSelectionAndSlopedBridge();

	if (gFailures != 0)
	{
		std::fprintf(stderr, "world_map_test: %d failure(s)\n", gFailures);
		return 1;
	}
	std::printf("world_map_test: all checks passed\n");
	return 0;
}
