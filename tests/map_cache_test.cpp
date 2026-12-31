#include "config.hpp"
#include "far_objects.hpp"
#include "map_cache.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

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

bool near(float a, float b, float eps = 1e-4f)
{
	return std::fabs(a - b) <= eps;
}

void quatToMat3(const float q[4], float m[9])
{
	const float x = q[0], y = q[1], z = q[2], w = q[3];
	m[0] = 1.0f - 2.0f * (y * y + z * z);
	m[1] = 2.0f * (x * y - z * w);
	m[2] = 2.0f * (x * z + y * w);
	m[3] = 2.0f * (x * y + z * w);
	m[4] = 1.0f - 2.0f * (x * x + z * z);
	m[5] = 2.0f * (y * z - x * w);
	m[6] = 2.0f * (x * z - y * w);
	m[7] = 2.0f * (y * z + x * w);
	m[8] = 1.0f - 2.0f * (x * x + y * y);
}

void testServerFilenameSanitization()
{
	using namespace sampde::map_cache;
	const std::string a = sanitizeServerFilename("Play.Example.COM", 7777);
	const std::string b = sanitizeServerFilename("play.example.com", 7777);
	const std::string c = sanitizeServerFilename("play.example.com", 7778);
	CHECK(a == b);
	CHECK(a != c);
	CHECK(a.starts_with("play.example.com_7777_"));
	CHECK(a.ends_with(".sdmc"));

	const std::string weird = sanitizeServerFilename("192.168.1.1:bad/\\*?<>|", 7777);
	CHECK(weird.find('/') == std::string::npos);
	CHECK(weird.find('\\') == std::string::npos);
	CHECK(weird.find(':') == std::string::npos);
	CHECK(weird.ends_with(".sdmc"));

	const std::string empty = sanitizeServerFilename("", 7777);
	CHECK(empty.starts_with("server_7777_"));
}

void testSpatialKeyAndAngles()
{
	using namespace sampde::map_cache;
	CHECK(near(normalizeDeg360(-90.0f), 270.0f));
	CHECK(near(normalizeDeg360(720.0f), 0.0f));
	CHECK(near(angleDiffDeg(359.0f, 1.0f), 2.0f));
	CHECK(near(angleDiffDeg(10.0f, 190.0f), 180.0f));

	const uint32_t k1 = computeSpatialKey(0, 18752, 100.01f, -200.01f, 12.50f, 0.0f, 0.0f, 359.9f);
	const uint32_t k2 = computeSpatialKey(0, 18752, 100.02f, -200.02f, 12.51f, 0.0f, 0.0f, 0.1f);
	const uint32_t kDiffModel = computeSpatialKey(0, 18753, 100.01f, -200.01f, 12.50f, 0.0f, 0.0f, 359.9f);
	const uint32_t kDiffInt = computeSpatialKey(1, 18752, 100.01f, -200.01f, 12.50f, 0.0f, 0.0f, 359.9f);
	CHECK(k1 == k2);
	CHECK(k1 != kDiffModel);
	CHECK(k1 != kDiffInt);
}

void testSdmcRoundTripCrcAndTtl()
{
	using namespace sampde::map_cache;

	const uint64_t nowSec = 1750000000ull;
	std::vector<SdmcRecordData> recs;

	SdmcRecordData fresh {};
	fresh.modelId = 18752;
	fresh.x = 1234.5f;
	fresh.y = -567.25f;
	fresh.z = 14.0f;
	fresh.rx = 0.0f;
	fresh.ry = 5.0f;
	fresh.rz = 180.0f;
	fresh.drawDist = 300.0f;
	fresh.lastConfirmedSec = static_cast<uint32_t>(nowSec - 3600);
	fresh.interior = 0;
	fresh.flags = 0;
	fresh.confirmCount = 4;
	fresh.missCount = 0;
	fresh.mats.push_back(PersistedMatOverride { 0, 1, 19377, "road_txd", "asphalt_tex", 0xFF112233u });
	fresh.mats.push_back(PersistedMatOverride { 1, 1, 19377, "road_txd", "asphalt_tex", 0xFF445566u }); // deduped strings
	recs.push_back(fresh);

	SdmcRecordData expired {};
	expired.modelId = 3279;
	expired.x = 200.0f;
	expired.y = 300.0f;
	expired.z = 10.0f;
	expired.lastConfirmedSec = static_cast<uint32_t>(nowSec - 30ull * 86400ull); // 30 days old
	expired.confirmCount = 2;
	recs.push_back(expired);

	const std::vector<uint8_t> blob = serializeSdmc("play.example.com:7777", nowSec - 86400, nowSec, 220.0f, recs);
	CHECK(blob.size() >= sizeof(SdmcHeader));

	// Round-trip with 21-day TTL: keeps fresh, drops 30-day-old record.
	SdmcFileData parsed {};
	CHECK(deserializeSdmc(blob.data(), blob.size(), nowSec, 21, parsed));
	CHECK(parsed.serverKey == "play.example.com:7777");
	CHECK(near(parsed.observedStreamRadius, 220.0f));
	CHECK(parsed.records.size() == 1);
	CHECK(parsed.records[0].modelId == 18752);
	CHECK(near(parsed.records[0].x, 1234.5f));
	CHECK(near(parsed.records[0].y, -567.25f));
	CHECK(parsed.records[0].mats.size() == 2);
	CHECK(parsed.records[0].mats[0].txd == "road_txd");
	CHECK(parsed.records[0].mats[0].tex == "asphalt_tex");
	CHECK(parsed.records[0].mats[1].abgr == 0xFF445566u);

	// Round-trip with 60-day TTL: keeps both records.
	SdmcFileData parsed60 {};
	CHECK(deserializeSdmc(blob.data(), blob.size(), nowSec, 60, parsed60));
	CHECK(parsed60.records.size() == 2);

	// Corrupted payload byte -> CRC mismatch must fail.
	std::vector<uint8_t> badCrc = blob;
	badCrc.back() ^= 0xFFu;
	SdmcFileData failOut {};
	CHECK(!deserializeSdmc(badCrc.data(), badCrc.size(), nowSec, 21, failOut));

	// Truncated buffer -> must fail.
	CHECK(!deserializeSdmc(blob.data(), blob.size() - 1, nowSec, 21, failOut));
	CHECK(!deserializeSdmc(blob.data(), sizeof(SdmcHeader) - 1, nowSec, 21, failOut));

	// Bad magic -> must fail.
	std::vector<uint8_t> badMagic = blob;
	badMagic[0] ^= 0x01u;
	CHECK(!deserializeSdmc(badMagic.data(), badMagic.size(), nowSec, 21, failOut));

	// Bad version -> must fail.
	std::vector<uint8_t> badVer = blob;
	SdmcHeader hdr {};
	std::memcpy(&hdr, badVer.data(), sizeof(hdr));
	hdr.version = 99;
	std::memcpy(badVer.data(), &hdr, sizeof(hdr));
	CHECK(!deserializeSdmc(badVer.data(), badVer.size(), nowSec, 21, failOut));

	// Overflow objectCount -> must fail cleanly.
	std::vector<uint8_t> badCount = blob;
	std::memcpy(&hdr, badCount.data(), sizeof(hdr));
	hdr.objectCount = kMaxCachedObjects + 1;
	std::memcpy(badCount.data(), &hdr, sizeof(hdr));
	CHECK(!deserializeSdmc(badCount.data(), badCount.size(), nowSec, 21, failOut));
}

void testDespawnVsDeletionAndRadiusEstimator()
{
	using namespace sampde::map_cache;

	AdaptiveRadiusEstimator est;
	est.reset();
	CHECK(near(est.observedRadius(), kDefaultStreamRadius));

	// Feed 16 streamer despawn samples around 250m (p25 should converge near 240-250m).
	for (int i = 0; i < 16; ++i)
		est.addDestroySample(240.0f + static_cast<float>(i) * 2.0f);
	CHECK(est.destroySampleCount() == 16);
	CHECK(est.observedRadius() >= 240.0f && est.observedRadius() <= 255.0f);
	CHECK(est.confirmRadius() <= 110.0f);

	const float R = 200.0f;
	// Close object destroyed while spawned, no grace, same interior, low dz -> scripted deletion.
	CHECK(isScriptedDeletion(true, false, false, 0, 0, 50.0f, 5.0f, R));
	CHECK(!isStreamerDespawn(false, false, 0, 0, 50.0f, R));

	// Hysteresis band [0.65*R, 0.70*R) = [130, 140): neither scripted deletion nor streamer despawn.
	CHECK(!isScriptedDeletion(true, false, false, 0, 0, 135.0f, 2.0f, R));
	CHECK(!isStreamerDespawn(false, false, 0, 0, 135.0f, R));

	// Far object >= 0.70*R -> streamer despawn (retained in cache).
	CHECK(!isScriptedDeletion(true, false, false, 0, 0, 150.0f, 2.0f, R));
	CHECK(isStreamerDespawn(false, false, 0, 0, 150.0f, R));

	// Teleport grace protects close destruction from being treated as deletion.
	CHECK(!isScriptedDeletion(true, true, false, 0, 0, 20.0f, 1.0f, R));
	CHECK(isStreamerDespawn(true, false, 0, 0, 20.0f, R));

	// Large vertical separation (> 50m) protects against interior/skybox deletion.
	CHECK(!isScriptedDeletion(true, false, false, 0, 0, 20.0f, 60.0f, R));
}

void testVwReconcilerStateMachine()
{
	using namespace sampde::map_cache;

	VwReconciler vw;
	vw.reset();
	CHECK(vw.state() == VwState::Unknown);

	// 1) Teleport into an event/race VW where 10 cached VW-0 objects exist but 0 stream in.
	vw.notifyTeleport(1000);
	CHECK(vw.inTeleportGrace(2000));
	// During grace, no suspension yet.
	CHECK(vw.evaluateDwell(true, 3500, 0.0f, 10, 0) == VwReconciler::ReconcileAction::None);

	// After grace ends (t=4100), start stable dwell.
	float speedMps = 0.0f;
	vw.updatePosition(100.0f, 100.0f, 10.0f, 4100, speedMps);
	CHECK(vw.evaluateDwell(true, 5000, 2.0f, 10, 0) == VwReconciler::ReconcileAction::None);
	// After 2.5s dwell (t=6700), suspends to SuspendedOtherVw with 0 evictions.
	CHECK(vw.evaluateDwell(true, 6700, 2.0f, 10, 0) == VwReconciler::ReconcileAction::SuspendOtherVw);
	CHECK(vw.state() == VwState::SuspendedOtherVw);

	// 2) Return to main VW: 2 live matches within 5s recover to ConfirmedMainVw.
	CHECK(!vw.onLiveMatch(10000));
	CHECK(vw.state() == VwState::SuspendedOtherVw);
	CHECK(vw.onLiveMatch(11000));
	CHECK(vw.state() == VwState::ConfirmedMainVw);

	// 3) Partial neighborhood edit while ConfirmedMainVw -> ReconcileMissing.
	CHECK(vw.evaluateDwell(true, 15000, 5.0f, 10, 6) == VwReconciler::ReconcileAction::ReconcileMissing);

	// 4) Whole-neighborhood deleted (matched == 0) while ConfirmedMainVw with recent confirm and no discontinuity -> ReconcileMissing.
	CHECK(vw.evaluateDwell(true, 20000, 5.0f, 5, 0) == VwReconciler::ReconcileAction::ReconcileMissing);

	// 5) Eviction miss hysteresis: confirmed objects need 2 misses; single-sighting objects evict on 1 miss.
	CHECK(!VwReconciler::shouldEvictOnMiss(1, 3));
	CHECK(VwReconciler::shouldEvictOnMiss(2, 3));
	CHECK(VwReconciler::shouldEvictOnMiss(1, 1));
}

void testGtaToUeTransformAndFilters()
{
	using namespace sampde::far_objects;

	// Identity
	const UeTransform id = gtaToUeTransform(12.5f, -34.0f, 5.25f, 0.0f, 0.0f, 0.0f);
	CHECK(near(id.trans[0], 1250.0f));
	CHECK(near(id.trans[1], 3400.0f)); // Y flipped!
	CHECK(near(id.trans[2], 525.0f));
	CHECK(near(id.scale[0], 1.0f) && near(id.scale[1], 1.0f) && near(id.scale[2], 1.0f));
	CHECK(near(id.rot[0], 0.0f) && near(id.rot[1], 0.0f) && near(id.rot[2], 0.0f) && near(std::fabs(id.rot[3]), 1.0f));

	// Verify S * R_gta * S for several Euler triples including 90/180 deg gimbal cases.
	const float cases[][3] = {
		{ 90.0f, 0.0f, 0.0f },
		{ 0.0f, 90.0f, 0.0f },
		{ 0.0f, 0.0f, 90.0f },
		{ 0.0f, 0.0f, 180.0f },
		{ 35.0f, -20.0f, 125.0f },
		{ 180.0f, 0.0f, 90.0f },
	};
	for (const auto& c : cases)
	{
		const UeTransform xf = gtaToUeTransform(0.0f, 0.0f, 0.0f, c[0], c[1], c[2]);
		const float qlen = std::sqrt(xf.rot[0] * xf.rot[0] + xf.rot[1] * xf.rot[1] + xf.rot[2] * xf.rot[2] + xf.rot[3] * xf.rot[3]);
		CHECK(near(qlen, 1.0f, 1e-4f));

		float rX, rY, rZ, fX, fY, fZ, uX, uY, uZ;
		sampde::map_cache::eulerToBasis3D(c[0], c[1], c[2], rX, rY, rZ, fX, fY, fZ, uX, uY, uZ);
		const float expected[9] = {
			rX, -fX, uX,
			-rY, fY, -uY,
			rZ, -fZ, uZ,
		};
		float actual[9] {};
		quatToMat3(xf.rot, actual);
		for (int i = 0; i < 9; ++i)
			CHECK(near(actual[i], expected[i], 1e-3f));
	}

	// Distance significance filter & priority
	CHECK(passesDistanceSignificanceFilter(250.0f, 0.5f, 900.0f));
	CHECK(!passesDistanceSignificanceFilter(450.0f, 1.0f, 900.0f));
	CHECK(passesDistanceSignificanceFilter(450.0f, 2.0f, 900.0f));
	CHECK(!passesDistanceSignificanceFilter(750.0f, 3.5f, 900.0f));
	CHECK(passesDistanceSignificanceFilter(750.0f, 5.0f, 900.0f));
	CHECK(!passesDistanceSignificanceFilter(950.0f, 20.0f, 900.0f));
	CHECK(farObjectPriority(200.0f, 10.0f) > farObjectPriority(400.0f, 10.0f));
}

void testHismSwapPopTracker()
{
	using namespace sampde::far_objects;

	// 1. Default policy: OrderPreservingShift (matches UE4 UInstancedStaticMeshComponent::RemoveInstance -> RemoveAt).
	{
		HismSwapPopTracker t;
		CHECK(t.removalPolicy() == RemovalPolicy::OrderPreservingShift);
		std::vector<uint32_t> uePerInstanceSMData;
		int32_t idx = -1;
		for (uint32_t h : { 10u, 20u, 30u, 40u, 50u })
		{
			CHECK(t.add(h, 1, idx));
			CHECK(idx == static_cast<int32_t>(uePerInstanceSMData.size()));
			uePerInstanceSMData.push_back(h);
		}
		CHECK(!t.add(20, 1, idx)); // duplicate rejected
		CHECK(t.verifyInvariants());

		auto removeAndVerifyAgainstUe = [&](uint32_t handle) {
			const auto* slot = t.find(handle);
			CHECK(slot != nullptr);
			const int32_t ueIdx = slot->instanceIndex;
			CHECK(ueIdx >= 0 && static_cast<size_t>(ueIdx) < uePerInstanceSMData.size());
			// Critical invariant: UE4's PerInstanceSMData[ueIdx] MUST be the exact object we intend to suppress,
			// never a neighbor (otherwise the live CObject overlaps an orphaned ISM instance -> 60Hz z-fighting).
			CHECK(uePerInstanceSMData[static_cast<size_t>(ueIdx)] == handle);
			uePerInstanceSMData.erase(uePerInstanceSMData.begin() + ueIdx); // TArray::RemoveAt
			const auto r = t.remove(handle);
			CHECK(r.removed && r.bucketId == 1 && r.removedIndex == ueIdx && !r.swapped);
			CHECK(t.find(handle) == nullptr);
			CHECK(t.verifyInvariants());
			for (size_t i = 0; i < uePerInstanceSMData.size(); ++i)
			{
				const auto* s = t.find(uePerInstanceSMData[i]);
				CHECK(s != nullptr && s->instanceIndex == static_cast<int32_t>(i));
			}
		};

		// Remove middle (20 at idx 1) -> 30, 40, 50 shift down to 1, 2, 3.
		removeAndVerifyAgainstUe(20);
		CHECK(t.find(30)->instanceIndex == 1);
		CHECK(t.find(40)->instanceIndex == 2);
		CHECK(t.find(50)->instanceIndex == 3);

		// Remove first (10 at idx 0) -> 30, 40, 50 shift down to 0, 1, 2.
		removeAndVerifyAgainstUe(10);
		CHECK(t.find(30)->instanceIndex == 0);
		CHECK(t.find(40)->instanceIndex == 1);
		CHECK(t.find(50)->instanceIndex == 2);

		// Re-add 20 (simulating stream-out), then remove 40 (middle) and 50 (last).
		CHECK(t.add(20, 1, idx) && idx == 3);
		uePerInstanceSMData.push_back(20);
		removeAndVerifyAgainstUe(40);
		removeAndVerifyAgainstUe(20);
		removeAndVerifyAgainstUe(30);
		removeAndVerifyAgainstUe(50);
		CHECK(t.activeCount() == 0 && uePerInstanceSMData.empty());
	}

	// 2. Explicit SwapPop policy (matches UE4 UHierarchicalInstancedStaticMeshComponent fallback -> RemoveAtSwap).
	{
		HismSwapPopTracker t(RemovalPolicy::SwapPop);
		CHECK(t.removalPolicy() == RemovalPolicy::SwapPop);
		int32_t idx = -1;
		CHECK(t.add(10, 1, idx) && idx == 0);
		CHECK(t.add(20, 1, idx) && idx == 1);
		CHECK(t.add(30, 1, idx) && idx == 2);
		CHECK(t.add(40, 1, idx) && idx == 3);
		CHECK(!t.add(20, 1, idx)); // duplicate rejected
		CHECK(t.verifyInvariants());

		// Remove middle (20 at idx 1) -> last (40 at idx 3) swaps into idx 1.
		const auto r1 = t.remove(20);
		CHECK(r1.removed && r1.bucketId == 1 && r1.removedIndex == 1 && r1.swapped && r1.movedHandle == 40);
		CHECK(t.find(20) == nullptr);
		CHECK(t.find(40) != nullptr && t.find(40)->instanceIndex == 1);
		CHECK(t.verifyInvariants());

		// Remove last (30 at idx 2) -> no swap.
		const auto r2 = t.remove(30);
		CHECK(r2.removed && r2.removedIndex == 2 && !r2.swapped);
		CHECK(t.verifyInvariants());

		// Remove first (10 at idx 0) -> 40 swaps into idx 0.
		const auto r3 = t.remove(10);
		CHECK(r3.removed && r3.removedIndex == 0 && r3.swapped && r3.movedHandle == 40);
		CHECK(t.find(40) != nullptr && t.find(40)->instanceIndex == 0);
		CHECK(t.verifyInvariants());

		t.clearBucket(1);
		CHECK(t.activeCount() == 0);
		CHECK(t.bucketSize(1) == 0);
		CHECK(t.verifyInvariants());
	}
}

void testConfigKeys()
{
	const auto empty = sampde::config::File::parse("");
	const auto def = empty.settings();
	CHECK(def.mapCache);
	CHECK(def.mapCacheTtlDays == 21);
	CHECK(def.farObjects);
	CHECK(def.farObjectsDist == 900);

	const auto custom = sampde::config::File::parse(
		"mapcache=0\n"
		"mapcache_ttl_days=120\n"
		"farobjects=0\n"
		"farobjects_dist=150\n");
	const auto cs = custom.settings();
	CHECK(!cs.mapCache);
	CHECK(cs.mapCacheTtlDays == 90);  // clamped to max 90
	CHECK(!cs.farObjects);
	CHECK(cs.farObjectsDist == 300);  // clamped to min 300

	const auto high = sampde::config::File::parse(
		"mapcache_ttl_days=0\n"
		"farobjects_dist=5000\n");
	const auto hs = high.settings();
	CHECK(hs.mapCacheTtlDays == 1);     // clamped to min 1
	CHECK(hs.farObjectsDist == 2000);   // clamped to max 2000
}

void testBackgroundWriterShutdownAndCancelRace()
{
	using namespace sampde::map_cache;
	// 1. Clean destructor shutdown (no std::terminate) and restart after explicit shutdown().
	{
		std::atomic<int> writes { 0 };
		BackgroundWriter writer([&](const std::filesystem::path&, const std::filesystem::path&,
			const std::vector<uint8_t>&) {
			++writes;
			return true;
		});
		const uint64_t g1 = writer.enqueue("/tmp", "/tmp/test_a.sdmc", { 1, 2, 3, 4 });
		writer.waitForGeneration(g1, 2000);
		CHECK(writes.load() == 1);
		CHECK(writer.lastWrittenBytes.load() == 4);
		writer.shutdown();

		// Re-enqueue after shutdown must restart the worker cleanly and destructor must join it.
		const uint64_t g2 = writer.enqueue("/tmp", "/tmp/test_a.sdmc", { 5, 6 });
		writer.waitForGeneration(g2, 2000);
		CHECK(writes.load() == 2);
		CHECK(writer.lastWrittenBytes.load() == 2);
	}

	// 2. cancelAndWaitForPath cancels pending job for active path and waits for in-flight write to finish.
	{
		std::mutex m;
		std::condition_variable cv;
		bool enteredFirst = false;
		bool releaseFirst = false;
		std::atomic<int> writesForTarget { 0 };
		std::atomic<bool> secondRan { false };

		BackgroundWriter writer([&](const std::filesystem::path&, const std::filesystem::path& dst,
			const std::vector<uint8_t>& bytes) {
			if (dst == "/tmp/target.sdmc")
			{
				if (bytes.size() == 1)
				{
					std::unique_lock lock(m);
					enteredFirst = true;
					cv.notify_all();
					cv.wait(lock, [&]() { return releaseFirst; });
				}
				else
				{
					secondRan.store(true);
				}
				++writesForTarget;
			}
			return true;
		});

		writer.enqueue("/tmp", "/tmp/target.sdmc", { 0x01 });
		{
			std::unique_lock lock(m);
			cv.wait(lock, [&]() { return enteredFirst; });
		}
		// Queue a second write for the same path while the first is in-flight.
		writer.enqueue("/tmp", "/tmp/target.sdmc", { 0x02, 0x03 });

		// Start cancelAndWaitForPath on a helper thread, then release the in-flight write.
		std::atomic<bool> cancelDone { false };
		std::thread canceller([&]() {
			writer.cancelAndWaitForPath("/tmp/target.sdmc");
			cancelDone.store(true);
		});
		std::this_thread::sleep_for(std::chrono::milliseconds(15));
		CHECK(!cancelDone.load()); // Must still be waiting for the in-flight write.
		{
			std::lock_guard lock(m);
			releaseFirst = true;
			cv.notify_all();
		}
		canceller.join();
		CHECK(cancelDone.load());
		writer.shutdown();
		CHECK(writesForTarget.load() == 1);
		CHECK(!secondRan.load()); // Queued pending write for target path was cancelled.
	}
}

void testVwReconcilerNanAndEpochZero()
{
	using namespace sampde::map_cache;
	VwReconciler rec;
	// notifyTeleport(0) must still activate teleport grace (B8.2).
	rec.notifyTeleport(0);
	CHECK(rec.inTeleportGrace(500));
	CHECK(rec.inDiscontinuityGrace(500));
	CHECK(!rec.inTeleportGrace(VwReconciler::kDiscontinuityGraceMs + 1));

	// NaN/Inf position must not poison lastPos_ or produce NaN speed.
	rec.reset();
	float speed = -1.0f;
	CHECK(!rec.updatePosition(100.0f, 200.0f, 10.0f, 1000, speed));
	CHECK(std::isfinite(speed));
	const float nanf = std::numeric_limits<float>::quiet_NaN();
	CHECK(!rec.updatePosition(nanf, 200.0f, 10.0f, 2000, speed));
	CHECK(std::isfinite(speed) && speed == 0.0f);
	// Next finite position 10m away after 2s -> 5 m/s (not NaN!).
	CHECK(!rec.updatePosition(110.0f, 200.0f, 10.0f, 3000, speed));
	CHECK(std::isfinite(speed) && std::abs(speed - 5.0f) < 0.1f);

	// Backwards clock must not underflow.
	CHECK(!rec.updatePosition(112.0f, 200.0f, 10.0f, 2500, speed));
	CHECK(std::isfinite(speed) && speed == 0.0f);
}

void testMalformedSdmcFuzz()
{
	using namespace sampde::map_cache;
	std::vector<SdmcRecordData> records;
	SdmcRecordData rec {};
	rec.modelId = 1234;
	rec.x = 10.0f, rec.y = 20.0f, rec.z = 5.0f;
	rec.drawDist = -50.0f; // negative drawDist must clamp to 0 on deserialize
	rec.lastConfirmedSec = 1000;
	PersistedMatOverride mo {};
	mo.slotIndex = 0;
	mo.type = 1;
	mo.donorModel = 19377;
	mo.txd = "all_walls";
	mo.tex = "wall01";
	rec.mats.push_back(mo);
	records.push_back(rec);

	const std::vector<uint8_t> valid = serializeSdmc("127.0.0.1:7777", 1000, 1000, 200.0f, records);
	SdmcFileData out {};
	CHECK(deserializeSdmc(valid.data(), valid.size(), 1000, 21, out));
	CHECK(out.records.size() == 1 && out.records[0].drawDist == 0.0f);

	// Helper to recompute payload CRC after mutating payload/header fields.
	auto withValidCrc = [](std::vector<uint8_t> buf) {
		if (buf.size() >= sizeof(SdmcHeader))
		{
			SdmcHeader hdr {};
			std::memcpy(&hdr, buf.data(), sizeof(hdr));
			hdr.payloadCrc32 = crc32(buf.data() + sizeof(SdmcHeader), buf.size() - sizeof(SdmcHeader));
			std::memcpy(buf.data(), &hdr, sizeof(hdr));
		}
		return buf;
	};

	// Corrupt magic & version.
	{
		auto bad = valid;
		bad[0] ^= 0xFF;
		CHECK(!deserializeSdmc(bad.data(), bad.size(), 1000, 21, out));
	}
	// Non-NUL-terminated string blob.
	{
		auto bad = valid;
		bad.back() = 'X';
		bad = withValidCrc(std::move(bad));
		CHECK(!deserializeSdmc(bad.data(), bad.size(), 1000, 21, out));
	}
	// NaN coordinates in record.
	{
		auto bad = valid;
		SdmcObjectRecord r {};
		std::memcpy(&r, bad.data() + sizeof(SdmcHeader), sizeof(r));
		r.x = std::numeric_limits<float>::quiet_NaN();
		std::memcpy(bad.data() + sizeof(SdmcHeader), &r, sizeof(r));
		bad = withValidCrc(std::move(bad));
		CHECK(!deserializeSdmc(bad.data(), bad.size(), 1000, 21, out));
	}
	// Invalid mat.type != 1.
	{
		auto bad = valid;
		const size_t matOff = sizeof(SdmcHeader) + sizeof(SdmcObjectRecord);
		SdmcMatOverride m {};
		std::memcpy(&m, bad.data() + matOff, sizeof(m));
		m.type = 2;
		std::memcpy(bad.data() + matOff, &m, sizeof(m));
		bad = withValidCrc(std::move(bad));
		CHECK(!deserializeSdmc(bad.data(), bad.size(), 1000, 21, out));
	}
	// Deterministic PRNG bit-flip fuzz (200 mutations, half with recomputed CRC).
	uint32_t rng = 0xC0FFEE11u;
	auto nextRng = [&]() {
		rng ^= rng << 13;
		rng ^= rng >> 17;
		rng ^= rng << 5;
		return rng;
	};
	for (int iter = 0; iter < 200; ++iter)
	{
		auto buf = valid;
		const size_t flips = 1 + (nextRng() % 4);
		for (size_t f = 0; f < flips; ++f)
			buf[nextRng() % buf.size()] ^= uint8_t(1u << (nextRng() % 8));
		if ((iter & 1) != 0)
			buf = withValidCrc(std::move(buf));
		SdmcFileData fuzzOut {};
		(void)deserializeSdmc(buf.data(), buf.size(), 1000, 21, fuzzOut);
	}
}

void testSelectCandidatesWithinBudgets()
{
	using namespace sampde::far_objects;

	struct TestCand
	{
		uint32_t handle = 0;
		BucketKey bucketKey {};
		float priority = 0.0f;
	};

	// Verify kMaxHismBuckets provides ample headroom for real modded servers (>317 combos).
	CHECK(kMaxHismBuckets >= 512);

	// 1. Over-bucketed input: 10 unique buckets, maxBuckets=3, maxInstances=6.
	//    Top 3 buckets by priority win; lower-priority instances sharing an admitted bucket
	//    are still admitted, while instances from un-admitted buckets are dropped.
	std::vector<TestCand> cands = {
		{ 1, { 100, 0 }, 10.0f }, // bucket A (admitted #1)
		{ 2, { 200, 0 }, 9.0f },  // bucket B (admitted #2)
		{ 3, { 300, 0 }, 8.0f },  // bucket C (admitted #3)
		{ 4, { 400, 0 }, 7.0f },  // bucket D (rejected - bucket cap reached)
		{ 5, { 500, 0 }, 6.0f },  // bucket E (rejected)
		{ 6, { 100, 0 }, 1.0f },  // bucket A (admitted - shares bucket A)
		{ 7, { 200, 0 }, 0.5f },  // bucket B (admitted - shares bucket B)
		{ 8, { 300, 1 }, 5.0f },  // different matSigHash -> distinct bucket (rejected)
	};
	std::unordered_set<BucketKey, BucketKeyHash> scratch;
	selectCandidatesWithinBudgets(cands, scratch, 6, 3);
	CHECK(cands.size() == 5);
	CHECK(scratch.size() == 3);
	CHECK(cands[0].handle == 1 && cands[1].handle == 2 && cands[2].handle == 3);
	CHECK(cands[3].handle == 6 && cands[4].handle == 7);

	// 2. Stress test: 700 distinct buckets (exceeds kMaxHismBuckets=512) with 1400 candidates.
	//    Distinct buckets in output must never exceed kMaxHismBuckets and total <= kMaxActiveFarInstances.
	std::vector<TestCand> stress;
	stress.reserve(1400);
	for (uint32_t i = 0; i < 700; ++i)
	{
		stress.push_back(TestCand { i * 2 + 1, { int32_t(i), 0 }, 1000.0f - float(i) });
		stress.push_back(TestCand { i * 2 + 2, { int32_t(i), 0 }, 10.0f - float(i) * 0.01f });
	}
	selectCandidatesWithinBudgets(stress, scratch, kMaxActiveFarInstances, kMaxHismBuckets);
	CHECK(scratch.size() == kMaxHismBuckets);
	CHECK(stress.size() == kMaxHismBuckets * 2); // both instances of each admitted bucket
	std::unordered_set<BucketKey, BucketKeyHash> verifyBuckets;
	for (const auto& c : stress)
		verifyBuckets.insert(c.bucketKey);
	CHECK(verifyBuckets.size() <= kMaxHismBuckets);

	// 3. Deterministic tie-break on equal priority (ascending handle).
	std::vector<TestCand> ties = {
		{ 42, { 1, 0 }, 5.0f },
		{ 7, { 2, 0 }, 5.0f },
		{ 19, { 3, 0 }, 5.0f },
	};
	selectCandidatesWithinBudgets(ties, scratch, 2, 2);
	CHECK(ties.size() == 2 && ties[0].handle == 7 && ties[1].handle == 19);
}

void testLiveVisualHandoffAndBucketVisibility()
{
	using namespace sampde::far_objects;
	static_assert(kLiveHandoffTimeoutMs < kHandoffTimeoutMs);

	// 1. Waits while mesh is not yet ready; resets readyFrames if mesh drops out.
	{
		LiveHandoffInput in {};
		in.hasValidMesh = false;
		in.readyFrames = 1;
		in.elapsedMs = 33;
		const auto d = evaluateLiveHandoff(in);
		CHECK(!d.complete && !d.timedOut && d.nextReadyFrames == 0);
	}

	// 2. Mesh ready, no materials -> requires kHandoffSettleTicks before atomic swap.
	{
		LiveHandoffInput in {};
		in.hasValidMesh = true;
		in.elapsedMs = 16;
		const auto d1 = evaluateLiveHandoff(in);
		CHECK(!d1.complete && !d1.timedOut && d1.nextReadyFrames == 1 && !d1.clearStaleCachedMaterials);
		in.readyFrames = d1.nextReadyFrames;
		in.elapsedMs = 33;
		const auto d2 = evaluateLiveHandoff(in);
		CHECK(d2.complete && !d2.timedOut && d2.nextReadyFrames == kHandoffSettleTicks && !d2.clearStaleCachedMaterials);
	}

	// 3. Holds handoff until all material slots apply, then settles; mid-settle RPC resets settle counter.
	{
		LiveHandoffInput in {};
		in.hasValidMesh = true;
		in.materialMask = 0x05;
		in.appliedMask = 0x01;
		in.elapsedMs = 40;
		const auto dWait = evaluateLiveHandoff(in);
		CHECK(!dWait.complete && dWait.nextReadyFrames == 0);

		in.appliedMask = 0x05;
		in.elapsedMs = 56;
		const auto dSettle1 = evaluateLiveHandoff(in);
		CHECK(!dSettle1.complete && dSettle1.nextReadyFrames == 1);

		// Late SetObjectMaterial adds slot 3 mid-settle -> must pause and reset settle counter.
		in.materialMask = 0x0D;
		in.readyFrames = dSettle1.nextReadyFrames;
		in.elapsedMs = 72;
		const auto dLate = evaluateLiveHandoff(in);
		CHECK(!dLate.complete && dLate.nextReadyFrames == 0);

		// Once slot 3 applies, settles and completes.
		in.appliedMask = 0x0D;
		in.readyFrames = 0;
		const auto dS1 = evaluateLiveHandoff(in);
		CHECK(!dS1.complete && dS1.nextReadyFrames == 1);
		in.readyFrames = dS1.nextReadyFrames;
		const auto dS2 = evaluateLiveHandoff(in);
		CHECK(dS2.complete && !dS2.timedOut && !dS2.clearStaleCachedMaterials);
	}

	// 4. Exhausted material retries allow handoff without waiting for timeout.
	{
		LiveHandoffInput in {};
		in.hasValidMesh = true;
		in.materialMask = 0x01;
		in.appliedMask = 0x00;
		in.materialsExhausted = true;
		in.readyFrames = kHandoffSettleTicks - 1;
		in.elapsedMs = 500;
		const auto d = evaluateLiveHandoff(in);
		CHECK(d.complete && !d.timedOut);
	}

	// 5. Expecting cached materials (CreateObject arrived with matMask == 0): holds during grace window,
	//    then completes with clearStaleCachedMaterials == true if no SetObjectMaterial arrived.
	{
		LiveHandoffInput in {};
		in.hasValidMesh = true;
		in.materialMask = 0;
		in.expectCachedMaterials = true;
		in.elapsedMs = kExpectedMaterialGraceMs - 1;
		const auto dGrace = evaluateLiveHandoff(in);
		CHECK(!dGrace.complete && dGrace.nextReadyFrames == 0);

		in.elapsedMs = kExpectedMaterialGraceMs;
		const auto dS1 = evaluateLiveHandoff(in);
		CHECK(!dS1.complete && dS1.nextReadyFrames == 1);
		in.readyFrames = dS1.nextReadyFrames;
		const auto dS2 = evaluateLiveHandoff(in);
		CHECK(dS2.complete && !dS2.timedOut && dS2.clearStaleCachedMaterials);
	}

	// 6. Safety timeout force-completes even when mesh/materials never settle.
	{
		LiveHandoffInput in {};
		in.hasValidMesh = false;
		in.materialMask = 0x01;
		in.appliedMask = 0x00;
		in.elapsedMs = kLiveHandoffTimeoutMs;
		const auto d = evaluateLiveHandoff(in);
		CHECK(d.complete && d.timedOut && !d.clearStaleCachedMaterials);
	}

	// 7. Far-object bucket visibility gating until custom materials apply or timeout.
	CHECK(!shouldUnhideBucketForMaterials(false, true, 0));
	CHECK(!shouldUnhideBucketForMaterials(true, false, 0));
	CHECK(!shouldUnhideBucketForMaterials(true, false, kBucketMaterialTimeoutMs - 1));
	CHECK(shouldUnhideBucketForMaterials(true, true, 0));
	CHECK(shouldUnhideBucketForMaterials(true, false, kBucketMaterialTimeoutMs));

	// 8. Reconcile retention: keep active ISM proxy alive while a live handoff is in flight
	//    even after map_cache::forEachFarCandidate() drops it from desiredSet (liveRefCount > 0),
	//    and immediately remove once suppressForLive() marks it suppressed.
	CHECK(shouldKeepActiveDuringReconcile(true, false, false));
	CHECK(!shouldKeepActiveDuringReconcile(false, false, false));
	CHECK(shouldKeepActiveDuringReconcile(false, false, true));
	CHECK(!shouldKeepActiveDuringReconcile(false, true, true));
	CHECK(!shouldKeepActiveDuringReconcile(true, true, false));
}
}

int main()
{
	testServerFilenameSanitization();
	testSpatialKeyAndAngles();
	testSdmcRoundTripCrcAndTtl();
	testDespawnVsDeletionAndRadiusEstimator();
	testVwReconcilerStateMachine();
	testGtaToUeTransformAndFilters();
	testHismSwapPopTracker();
	testConfigKeys();
	testBackgroundWriterShutdownAndCancelRace();
	testVwReconcilerNanAndEpochZero();
	testMalformedSdmcFuzz();
	testSelectCandidatesWithinBudgets();
	testLiveVisualHandoffAndBucketVisibility();

	if (failures != 0)
	{
		std::fprintf(stderr, "map_cache_test: %d failure(s)\n", failures);
		return 1;
	}
	std::printf("map_cache_test: all checks passed\n");
	return 0;
}
