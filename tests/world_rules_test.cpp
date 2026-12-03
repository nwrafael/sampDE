#include "world_rules.hpp"

#include <cmath>
#include <cstdio>
#include <limits>

namespace
{
int failures = 0;

#define CHECK(expr)                                                                                      \
	do                                                                                                   \
	{                                                                                                    \
		if (!(expr))                                                                                     \
		{                                                                                                \
			std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);                         \
			++failures;                                                                                  \
		}                                                                                                \
	} while (false)

void testRemoveRuleValidationAndDedup()
{
	sampde::world::RemoveRuleSet rules;
	CHECK(rules.empty());

	CHECK(!rules.add(-2, 0.0f, 0.0f, 0.0f, 10.0f));
	CHECK(!rules.add(70000, 0.0f, 0.0f, 0.0f, 10.0f));
	CHECK(!rules.add(1234, 0.0f, 0.0f, 0.0f, -1.0f));
	CHECK(!rules.add(1234, std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f, 5.0f));
	CHECK(rules.empty());

	CHECK(rules.add(1234, 10.0f, 20.0f, 30.0f, 5.0f));
	CHECK(!rules.add(1234, 10.0f, 20.0f, 30.0f, 5.0f));
	CHECK(rules.add(-1, 100.0f, 200.0f, 10.0f, 25.0f));
	CHECK(!rules.add(-1, 100.0f, 200.0f, 10.0f, 25.0f));
	CHECK(!rules.empty());

	rules.clear();
	CHECK(rules.empty());
}

void testRemoveRuleModelAndFoliageMatching()
{
	sampde::world::RemoveRuleSet rules;
	CHECK(rules.add(671, 1000.0f, 2000.0f, 10.0f, 0.25f));
	CHECK(rules.add(-1, -500.0f, 300.0f, 15.0f, 12.0f));

	// Model-specific matching uses exact radius.
	CHECK(rules.matchesModel(671, 1000.2f, 2000.0f, 10.0f));
	CHECK(!rules.matchesModel(671, 1001.0f, 2000.0f, 10.0f));
	CHECK(!rules.matchesModel(672, 1000.0f, 2000.0f, 10.0f));

	// Wildcard matching matches any model within exact radius.
	CHECK(rules.matchesModel(9999, -490.0f, 300.0f, 15.0f));
	CHECK(!rules.matchesModel(9999, -480.0f, 300.0f, 15.0f));

	// Foliage matching uses exact radius for wildcard rules and at least 2m for localized specific-model rules.
	CHECK(rules.matchesFoliage(-490.0f, 300.0f, 15.0f));
	CHECK(!rules.matchesFoliage(-487.0f, 300.0f, 15.0f));
	CHECK(rules.matchesFoliage(1001.5f, 2000.0f, 10.0f));
	CHECK(!rules.matchesFoliage(1002.5f, 2000.0f, 10.0f));

	// Large-radius specific-model sweeps (e.g. removing Sprunk vending machines map-wide with radius 6000)
	// must still match their target model, but must NOT strip unrelated InstancedFoliageActor bushes/trees.
	CHECK(rules.add(955, 0.0f, 0.0f, 0.0f, 6000.0f));
	CHECK(rules.matchesModel(955, 2500.0f, 2700.0f, 10.0f));
	CHECK(!rules.matchesModel(672, 2500.0f, 2700.0f, 10.0f));
	CHECK(!rules.matchesFoliage(2500.0f, 2700.0f, 10.0f));
	CHECK(!rules.matchesFoliage(0.0f, 0.0f, 0.0f));
	// Localized specific-model rule at the 5m boundary still clears foliage, while >5m does not.
	CHECK(rules.add(673, 100.0f, 100.0f, 10.0f, 5.0f));
	CHECK(rules.matchesFoliage(104.5f, 100.0f, 10.0f));
	CHECK(rules.add(674, 200.0f, 200.0f, 10.0f, 5.5f));
	CHECK(!rules.matchesFoliage(200.0f, 200.0f, 10.0f));
}

void testEffectiveDrawDistance()
{
	using sampde::world::effectiveDrawDistance;
	CHECK(effectiveDrawDistance(75.0f, 0.0f) == 75.0f);
	CHECK(effectiveDrawDistance(75.0f, -10.0f) == 75.0f);
	CHECK(effectiveDrawDistance(75.0f, std::numeric_limits<float>::quiet_NaN()) == 75.0f);
	CHECK(effectiveDrawDistance(75.0f, 50.0f) == 75.0f);
	CHECK(effectiveDrawDistance(75.0f, 200.0f) == 200.0f);
	CHECK(effectiveDrawDistance(75.0f, 500.0f) == 300.0f);
	CHECK(effectiveDrawDistance(350.0f, 200.0f) == 350.0f);
}

void testDrawDistanceOverrides()
{
	sampde::world::DrawDistanceOverrides overrides;
	CHECK(overrides.empty());

	// Non-positive or smaller requested draw distances do not record an override.
	CHECK(overrides.apply(1234, 75.0f, 0.0f) == 75.0f);
	CHECK(overrides.apply(1234, 75.0f, 50.0f) == 75.0f);
	CHECK(overrides.empty());

	// First increase records original value; subsequent increases preserve the first original.
	CHECK(overrides.apply(1234, 75.0f, 150.0f) == 150.0f);
	CHECK(overrides.apply(1234, 150.0f, 250.0f) == 250.0f);
	CHECK(overrides.apply(5678, 40.0f, 500.0f) == 300.0f);
	CHECK(overrides.size() == 2);

	std::unordered_map<int32_t, float> restored;
	overrides.restoreAll([&](int32_t model, float orig) { restored[model] = orig; });
	CHECK(overrides.empty());
	CHECK(restored.size() == 2);
	CHECK(restored[1234] == 75.0f);
	CHECK(restored[5678] == 40.0f);
}

void testEffectiveMaterialAbgr()
{
	using sampde::world::effectiveMaterialAbgr;
	CHECK(effectiveMaterialAbgr(0x00000000u) == 0x00000000u);
	CHECK(effectiveMaterialAbgr(0x00336633u) == 0xFF336633u);
	CHECK(effectiveMaterialAbgr(0x80336633u) == 0x80336633u);
	CHECK(effectiveMaterialAbgr(0xFF112233u) == 0xFF112233u);
}

void testRescanRemoveBuildingsTrigger()
{
	using sampde::world::shouldRescanRemoveBuildings;
	CHECK(!shouldRescanRemoveBuildings(false, false, 0, 0, 0, 0, 0, 0, 5000, 0));
	CHECK(shouldRescanRemoveBuildings(true, false, 10, 20, 30, 0, 0, 0, 100, 0));
	// Throttled inside minIntervalMs even if player moved far.
	CHECK(!shouldRescanRemoveBuildings(true, true, 500, 0, 0, 0, 0, 0, 1500, 1000));
	// Not triggered after interval if movement is below 40m threshold.
	CHECK(!shouldRescanRemoveBuildings(true, true, 30, 0, 0, 0, 0, 0, 2500, 1000));
	// Triggered once both interval and movement threshold are met.
	CHECK(shouldRescanRemoveBuildings(true, true, 40, 0, 0, 0, 0, 0, 2000, 1000));
}

void testShouldRetryMissingActor()
{
	using sampde::world::shouldRetryMissingActor;
	// First retry is allowed immediately when retries == 0.
	CHECK(shouldRetryMissingActor(0, 3, 100, 0, 500));
	// Subsequent retry is throttled inside minIntervalMs.
	CHECK(!shouldRetryMissingActor(1, 3, 400, 100, 500));
	// Allowed again once interval elapses.
	CHECK(shouldRetryMissingActor(1, 3, 600, 100, 500));
	// Stops once maxRetries is reached.
	CHECK(!shouldRetryMissingActor(3, 3, 5000, 100, 500));
}
}

int main()
{
	testRemoveRuleValidationAndDedup();
	testRemoveRuleModelAndFoliageMatching();
	testEffectiveDrawDistance();
	testDrawDistanceOverrides();
	testEffectiveMaterialAbgr();
	testRescanRemoveBuildingsTrigger();
	testShouldRetryMissingActor();
	return failures == 0 ? 0 : 1;
}
