#include "materials.hpp"
#include "world.hpp"

#include <cassert>
#include <cstdio>
#include <string>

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

	std::puts("objects_cpu_test: all assertions passed");
	return 0;
}
