// SPDX-License-Identifier: MPL-2.0
#include "slotmap.hpp"

#include <cstdint>
#include <cstdio>
#include <filesystem>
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

struct TestEntry
{
	uint16_t modelId;
	uint8_t ueNonImpCount;
	std::vector<uint16_t> masks;
};

void appendU16(std::vector<uint8_t>& out, uint16_t v)
{
	out.push_back(static_cast<uint8_t>(v & 0xFFu));
	out.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
}

void appendU32(std::vector<uint8_t>& out, uint32_t v)
{
	out.push_back(static_cast<uint8_t>(v & 0xFFu));
	out.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
	out.push_back(static_cast<uint8_t>((v >> 16u) & 0xFFu));
	out.push_back(static_cast<uint8_t>((v >> 24u) & 0xFFu));
}

std::vector<uint8_t> buildBlob(const std::vector<TestEntry>& entries)
{
	std::vector<uint8_t> headerPrefix;
	appendU32(headerPrefix, sampde::slotmap::kMagic);
	appendU16(headerPrefix, sampde::slotmap::kVersion);
	appendU16(headerPrefix, 0u); // flags
	appendU32(headerPrefix, static_cast<uint32_t>(entries.size()));

	std::vector<uint8_t> payload;
	uint32_t maskOffset = 0u;
	for (const auto& e : entries)
	{
		appendU16(payload, e.modelId);
		payload.push_back(static_cast<uint8_t>(e.masks.size()));
		payload.push_back(e.ueNonImpCount);
		appendU32(payload, maskOffset);
		maskOffset += static_cast<uint32_t>(e.masks.size());
	}
	for (const auto& e : entries)
	{
		for (uint16_t m : e.masks)
		{
			appendU16(payload, m);
		}
	}

	uint32_t crc = sampde::slotmap::computeCrc32(headerPrefix.data(), headerPrefix.size(), 0u);
	crc = sampde::slotmap::computeCrc32(payload.data(), payload.size(), crc);

	std::vector<uint8_t> blob = headerPrefix;
	appendU32(blob, crc);
	blob.insert(blob.end(), payload.begin(), payload.end());
	return blob;
}

void testCorruptAndValidationRejection()
{
	using namespace sampde::slotmap;
	clear();
	CHECK(!isLoaded());
	CHECK(entryCount() == 0u);

	// Null / truncated
	CHECK(!loadFromBuffer(nullptr, 0u));
	const uint8_t tiny[8] = { 'S', 'M', 'S', 'M', 1, 0, 0, 0 };
	CHECK(!loadFromBuffer(tiny, sizeof(tiny)));

	// Valid baseline
	const auto valid = buildBlob({
		{ 1294u, 2u, { 0x0002u, 0x0001u } },
		{ 9314u, 2u, { 0x0002u, 0x0001u } },
	});
	CHECK(loadFromBuffer(valid.data(), valid.size()));
	CHECK(isLoaded());
	CHECK(entryCount() == 2u);

	// Corrupt CRC (flip 1 bit in payload)
	auto badCrc = valid;
	badCrc.back() ^= 0x01u;
	CHECK(!loadFromBuffer(badCrc.data(), badCrc.size()));
	// Existing loaded state must remain intact on failed reload
	CHECK(isLoaded());
	CHECK(entryCount() == 2u);

	// Bad magic (even with recomputed CRC)
	auto badMagic = valid;
	badMagic[0] = 'X';
	const uint32_t crcM = computeCrc32(badMagic.data() + 16u, badMagic.size() - 16u, computeCrc32(badMagic.data(), 12u, 0u));
	badMagic[12] = static_cast<uint8_t>(crcM & 0xFFu);
	badMagic[13] = static_cast<uint8_t>((crcM >> 8u) & 0xFFu);
	badMagic[14] = static_cast<uint8_t>((crcM >> 16u) & 0xFFu);
	badMagic[15] = static_cast<uint8_t>((crcM >> 24u) & 0xFFu);
	CHECK(!loadFromBuffer(badMagic.data(), badMagic.size()));

	// Bad version
	auto badVer = valid;
	badVer[4] = 2u;
	const uint32_t crcV = computeCrc32(badVer.data() + 16u, badVer.size() - 16u, computeCrc32(badVer.data(), 12u, 0u));
	badVer[12] = static_cast<uint8_t>(crcV & 0xFFu);
	badVer[13] = static_cast<uint8_t>((crcV >> 8u) & 0xFFu);
	badVer[14] = static_cast<uint8_t>((crcV >> 16u) & 0xFFu);
	badVer[15] = static_cast<uint8_t>((crcV >> 24u) & 0xFFu);
	CHECK(!loadFromBuffer(badVer.data(), badVer.size()));

	// Unsorted modelIds
	const auto unsorted = buildBlob({
		{ 9314u, 2u, { 0x0002u, 0x0001u } },
		{ 1294u, 2u, { 0x0002u, 0x0001u } },
	});
	CHECK(!loadFromBuffer(unsorted.data(), unsorted.size()));

	// Odd trailing byte
	auto oddBytes = valid;
	oddBytes.push_back(0x00u);
	CHECK(!loadFromBuffer(oddBytes.data(), oddBytes.size()));

	// Non-existent file
	CHECK(!loadFromFile("/tmp/sampde_definitely_missing_slotmap_12345.dat"));

	clear();
	CHECK(!isLoaded());
	CHECK(entryCount() == 0u);
}

void testRoundTripBitmasksAndSampDeBypass()
{
	using namespace sampde::slotmap;
	const auto blob = buildBlob({
		// 1294 mlamppost: 2 classic slots -> reversed across 2 non-impostor slots (out of 4 total UE slots)
		{ 1294u, 2u, { 0x0002u, 0x0001u } },
		// 5000 synthetic: 1-to-many split (0x0005), dropped slot (0x0000), single slot (0x0002)
		{ 5000u, 3u, { 0x0005u, 0x0000u, 0x0002u } },
		// 9314 advert01_sfn: classic 0 -> UE4 1 (0x0002), classic 1 -> UE4 0 (0x0001)
		{ 9314u, 2u, { 0x0002u, 0x0001u } },
	});
	CHECK(loadFromBuffer(blob.data(), blob.size()));
	CHECK(entryCount() == 3u);

	// 9314 reversal
	CHECK(resolve(9314, 0, 2, 2, false) == 0x0002u);
	CHECK(resolve(9314, 1, 2, 2, false) == 0x0001u);
	CHECK(resolve(9314, 2, 2, 2, false) == 0x0000u); // classic OOB

	// 1294 trailing impostor/corona handling
	CHECK(resolve(1294, 0, 4, 2, false) == 0x0002u);
	CHECK(resolve(1294, 1, 4, 2, false) == 0x0001u);
	CHECK(resolve(1294, 2, 4, 2, false) == 0x0000u);

	// 1-to-many bitmask + dropped slot + ueNumMats clamping
	CHECK(resolve(5000, 0, 3, 3, false) == 0x0005u);
	CHECK(resolve(5000, 0, 2, 2, false) == 0x0001u); // bit 2 masked out because ueNumMats == 2
	CHECK(resolve(5000, 1, 3, 3, false) == 0x0000u); // dropped slot stays 0
	CHECK(resolve(5000, 2, 3, 3, false) == 0x0002u);

	// isSampDeMesh == true MUST stay identity even if modelId is in loaded table
	CHECK(resolve(9314, 0, 2, 2, true) == 0x0001u);
	CHECK(resolve(9314, 1, 2, 2, true) == 0x0002u);
	CHECK(resolve(9314, 2, 2, 2, true) == 0x0000u);

	// Custom SA-MP models (>= 18631) MUST stay identity regardless of isSampDeMesh
	CHECK(resolve(19482, 0, 3, 3, false) == 0x0001u);
	CHECK(resolve(19482, 1, 3, 3, false) == 0x0002u);
	CHECK(resolve(19482, 2, 3, 3, false) == 0x0004u);

	// Invalid inputs
	CHECK(resolve(9314, 16, 4, 4, false) == 0x0000u);
	CHECK(resolve(9314, 0, 0, 0, false) == 0x0000u);
	CHECK(resolve(9314, 0, -1, 0, false) == 0x0000u);

	clear();
}

void testUnloadedReverseHeuristicFallback()
{
	using namespace sampde::slotmap;
	clear();
	CHECK(!isLoaded());

	// 2-slot vanilla mesh -> reversed
	CHECK(resolve(9314, 0, 2, 2, false) == 0x0002u);
	CHECK(resolve(9314, 1, 2, 2, false) == 0x0001u);
	CHECK(resolve(9314, 2, 2, 2, false) == 0x0000u);

	// 4-slot vanilla mesh with 2 trailing impostor/corona slots -> reversed across non-impostor slots 0..1
	CHECK(resolve(1294, 0, 4, 2, false) == 0x0002u);
	CHECK(resolve(1294, 1, 4, 2, false) == 0x0001u);
	CHECK(resolve(1294, 2, 4, 2, false) == 0x0000u);

	// 1-slot vanilla mesh -> identity
	CHECK(resolve(995, 0, 1, 1, false) == 0x0001u);
	CHECK(resolve(995, 1, 1, 1, false) == 0x0000u);

	// 4-slot vanilla mesh (ueNonImpMats == 0 falls back to ueNumMats)
	CHECK(resolve(2183, 0, 4, 0, false) == 0x0008u);
	CHECK(resolve(2183, 1, 4, 0, false) == 0x0004u);
	CHECK(resolve(2183, 2, 4, 0, false) == 0x0002u);
	CHECK(resolve(2183, 3, 4, 0, false) == 0x0001u);

	// Custom / SampDE mesh stays identity when unloaded
	CHECK(resolve(9314, 0, 2, 2, true) == 0x0001u);
	CHECK(resolve(19992, 0, 2, 2, false) == 0x0001u);
}

void testLiveStageSlotmapIfPresent()
{
	using namespace sampde::slotmap;
	const std::filesystem::path stagePath = "/home/sway/Documents/sampde/.dev/stage/models/sampde_slotmap.dat";
	if (!std::filesystem::exists(stagePath))
	{
		std::printf("NOTE: skipping live stage slotmap check (%s not present)\n", stagePath.string().c_str());
		return;
	}

	clear();
	CHECK(loadFromFile(stagePath));
	CHECK(isLoaded());
	CHECK(entryCount() > 5000u);

	// 9314 advert01_sfn: classic 0 -> UE4 1 (0x0002), classic 1 -> UE4 0 (0x0001)
	CHECK(resolve(9314, 0, 2, 2, false) == 0x0002u);
	CHECK(resolve(9314, 1, 2, 2, false) == 0x0001u);

	// 9191 vgEastbillbrd03: reversed
	CHECK(resolve(9191, 0, 2, 2, false) == 0x0002u);
	CHECK(resolve(9191, 1, 2, 2, false) == 0x0001u);

	// 7313 vgsN_scrollsgn01: reversed
	CHECK(resolve(7313, 0, 2, 2, false) == 0x0002u);
	CHECK(resolve(7313, 1, 2, 2, false) == 0x0001u);

	// 3757 lamotsig2_LA: 3-slot reversed
	CHECK(resolve(3757, 0, 3, 3, false) == 0x0004u);
	CHECK(resolve(3757, 1, 3, 3, false) == 0x0002u);
	CHECK(resolve(3757, 2, 3, 3, false) == 0x0001u);

	// 1294 mlamppost: 2 real + 2 trailing impostor/corona slots
	CHECK(resolve(1294, 0, 4, 2, false) == 0x0002u);
	CHECK(resolve(1294, 1, 4, 2, false) == 0x0001u);
	CHECK(resolve(1294, 2, 4, 2, false) == 0x0000u);

	// 995 bar_barrier16: 1-slot identity
	CHECK(resolve(995, 0, 1, 1, false) == 0x0001u);
	CHECK(resolve(995, 1, 1, 1, false) == 0x0000u);

	// 2183 MED_OFFICE3_DESK_09: 4-slot reversed, slot 6 OOB -> 0
	CHECK(resolve(2183, 0, 4, 4, false) == 0x0008u);
	CHECK(resolve(2183, 1, 4, 4, false) == 0x0004u);
	CHECK(resolve(2183, 2, 4, 4, false) == 0x0002u);
	CHECK(resolve(2183, 3, 4, 4, false) == 0x0001u);
	CHECK(resolve(2183, 6, 4, 4, false) == 0x0000u);

	clear();
}
} // namespace

int main()
{
	testCorruptAndValidationRejection();
	testRoundTripBitmasksAndSampDeBypass();
	testUnloadedReverseHeuristicFallback();
	testLiveStageSlotmapIfPresent();

	if (failures != 0)
	{
		std::fprintf(stderr, "slotmap_test: %d failure(s)\n", failures);
		return 1;
	}
	std::printf("slotmap_test: all checks passed\n");
	return 0;
}
