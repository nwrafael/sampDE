// SPDX-License-Identifier: MPL-2.0
#include "texmap.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
int failures = 0;

void check(bool cond, const char* expr, int line)
{
	if (!cond)
	{
		std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, line, expr);
		++failures;
	}
}

#define CHECK(x) check((x), #x, __LINE__)

struct BuilderEntry
{
	std::string key;
	std::string name;
	uint16_t dirIdx = 0;
	uint8_t isMaterial = 0;
};

void appendU32(std::vector<uint8_t>& out, uint32_t v)
{
	const size_t off = out.size();
	out.resize(off + 4);
	std::memcpy(out.data() + off, &v, 4);
}

void appendU64(std::vector<uint8_t>& out, uint64_t v)
{
	const size_t off = out.size();
	out.resize(off + 8);
	std::memcpy(out.data() + off, &v, 8);
}

void appendU16(std::vector<uint8_t>& out, uint16_t v)
{
	const size_t off = out.size();
	out.resize(off + 2);
	std::memcpy(out.data() + off, &v, 2);
}

std::vector<uint8_t> buildTexmapBuffer(
	const std::vector<std::string>& dirs,
	std::vector<BuilderEntry> entries)
{
	struct Sortable
	{
		uint64_t hash;
		BuilderEntry entry;
	};
	std::vector<Sortable> sorted;
	sorted.reserve(entries.size());
	for (auto& e : entries)
		sorted.push_back({ sampde::texmap::fnv1a64(e.key), std::move(e) });
	std::sort(sorted.begin(), sorted.end(), [](const Sortable& a, const Sortable& b) {
		return a.hash < b.hash;
	});

	std::vector<uint8_t> body;
	// Dir table
	for (const std::string& d : dirs)
	{
		body.insert(body.end(), d.begin(), d.end());
		body.push_back(0);
	}
	while ((32 + body.size()) % 8 != 0)
		body.push_back(0);

	const uint32_t entriesOff = uint32_t(32 + body.size());
	// Build name blob first so we know offsets
	std::vector<uint8_t> names;
	std::vector<uint32_t> nameOffs;
	nameOffs.reserve(sorted.size());
	for (const auto& s : sorted)
	{
		nameOffs.push_back(uint32_t(names.size()));
		names.insert(names.end(), s.entry.name.begin(), s.entry.name.end());
		names.push_back(0);
	}

	for (size_t i = 0; i < sorted.size(); ++i)
	{
		appendU64(body, sorted[i].hash);
		appendU32(body, nameOffs[i]);
		appendU16(body, sorted[i].entry.dirIdx);
		body.push_back(sorted[i].entry.isMaterial);
		body.push_back(0);
	}

	const uint32_t namesOff = uint32_t(32 + body.size());
	body.insert(body.end(), names.begin(), names.end());

	const uint32_t crc = sampde::texmap::computeCrc32(body.data(), body.size());

	std::vector<uint8_t> out;
	out.reserve(32 + body.size());
	appendU32(out, sampde::texmap::kMagic);
	appendU32(out, sampde::texmap::kVersion);
	appendU32(out, uint32_t(dirs.size()));
	appendU32(out, uint32_t(sorted.size()));
	appendU32(out, 32u);
	appendU32(out, entriesOff);
	appendU32(out, namesOff);
	appendU32(out, crc);
	out.insert(out.end(), body.begin(), body.end());
	return out;
}

void patchCrc(std::vector<uint8_t>& buf)
{
	if (buf.size() < 32)
		return;
	const uint32_t crc = sampde::texmap::computeCrc32(buf.data() + 32, buf.size() - 32);
	std::memcpy(buf.data() + 28, &crc, 4);
}

void testFnv1aAndCrc32()
{
	CHECK(sampde::texmap::fnv1a64("") == 0xCBF29CE484222325ULL);
	CHECK(sampde::texmap::fnv1a64("hedge2") != sampde::texmap::fnv1a64("hedge3"));
	const char* testVec = "123456789";
	CHECK(sampde::texmap::computeCrc32(reinterpret_cast<const uint8_t*>(testVec), 9) == 0xCBF43926u);
}

void testSanitizeToken()
{
	CHECK(sampde::texmap::sanitizeToken("Hedge2_256") == "hedge2_256");
	CHECK(sampde::texmap::sanitizeToken("  __Wall-A.01__ ") == "wall_a_01");
	CHECK(sampde::texmap::sanitizeToken("___") == "");
	CHECK(sampde::texmap::sanitizeToken("") == "");
}

void testSyntheticLoadAndResolve()
{
	const std::vector<std::string> dirs = {
		"/Game/SanAndreas/Models/Textures/",
		"/Game/SanAndreas/Materials/Shared/",
		"/Game/SampDE/Textures/",
	};
	const std::vector<BuilderEntry> entries = {
		{ "hedge2", "T_Hedge2", 0, 0 },
		{ "barbersflr1", "T_BarbersFlr1", 0, 0 },
		{ "sl_dtbuild1wall1", "MI_SL_DtBuild1Wall1", 1, 1 },
		{ "custom/xmastree1_goldplated1", "T_GoldPlated1", 2, 0 },
		{ "xmastree1/goldplated1", "T_GoldPlated_Fallback", 0, 0 },
		{ "goldplated1", "T_GoldPlated_Stem", 0, 0 },
		{ "road/asphalt", "T_RoadAsphalt", 0, 0 },
		{ "asphalt", "T_GenericAsphalt", 0, 0 },
		{ "fence", "T_Fence", 0, 0 },
		{ "goldplate", "T_GoldPlate", 0, 0 },
		{ "black32", "T_Black32", 0, 0 },
		{ "black64", "T_Black64", 0, 0 },
	};

	const auto buf = buildTexmapBuffer(dirs, entries);
	CHECK(sampde::texmap::loadFromBuffer(buf.data(), buf.size()));
	CHECK(sampde::texmap::isLoaded());
	CHECK(sampde::texmap::dirCount() == 3);
	CHECK(sampde::texmap::entryCount() == entries.size());

	sampde::texmap::Result res;

	// Priority 1: custom/<txd>_<tex> wins over <txd>/<tex> and <tex>
	CHECK(sampde::texmap::resolve("XmasTree1", "GoldPlated1", res));
	CHECK(res.uePath == "/Game/SampDE/Textures/T_GoldPlated1.T_GoldPlated1");
	CHECK(!res.isMaterial);

	// Priority 2: <txd>/<tex> wins over <tex>
	CHECK(sampde::texmap::resolve("road", "asphalt", res));
	CHECK(res.uePath == "/Game/SanAndreas/Models/Textures/T_RoadAsphalt.T_RoadAsphalt");

	// Priority 3: exact stem
	CHECK(sampde::texmap::resolve("other_txd", "asphalt", res));
	CHECK(res.uePath == "/Game/SanAndreas/Models/Textures/T_GenericAsphalt.T_GenericAsphalt");

	// Normalization: resolution suffix strip
	CHECK(sampde::texmap::resolve("none", "hedge2_256", res));
	CHECK(res.uePath == "/Game/SanAndreas/Models/Textures/T_Hedge2.T_Hedge2");

	// Normalization: _copy strip + resolution strip
	CHECK(sampde::texmap::resolve("none", "hedge2_256_copy", res));
	CHECK(res.uePath == "/Game/SanAndreas/Models/Textures/T_Hedge2.T_Hedge2");

	// Normalization: regional suffix strip
	CHECK(sampde::texmap::resolve("none", "barbersflr1_LA", res));
	CHECK(res.uePath == "/Game/SanAndreas/Models/Textures/T_BarbersFlr1.T_BarbersFlr1");

	// Normalization: DE split suffix (wall1) and isMaterial flag
	CHECK(sampde::texmap::resolve("none", "sl_dtbuild1", res));
	CHECK(res.uePath == "/Game/SanAndreas/Materials/Shared/MI_SL_DtBuild1Wall1.MI_SL_DtBuild1Wall1");
	CHECK(res.isMaterial);

	// Normalization: _alpha strip
	CHECK(sampde::texmap::resolve("none", "fence_alpha", res));
	CHECK(res.uePath == "/Game/SanAndreas/Models/Textures/T_Fence.T_Fence");

	// Curated aliases
	CHECK(sampde::texmap::resolve("none", "goldplate", res));
	CHECK(res.uePath == "/Game/SanAndreas/Models/Textures/T_GoldPlate.T_GoldPlate");
	CHECK(sampde::texmap::resolve("none", "black32", res));
	CHECK(res.uePath == "/Game/SanAndreas/Models/Textures/T_Black32.T_Black32");
	CHECK(sampde::texmap::resolve("none", "black64", res));
	CHECK(res.uePath == "/Game/SanAndreas/Models/Textures/T_Black64.T_Black64");

	// True miss
	CHECK(!sampde::texmap::resolve("none", "totally_nonexistent_texture_xyz", res));
	CHECK(!sampde::texmap::resolve("", "", res));
}

void testMalformedBuffers()
{
	const std::vector<std::string> dirs = { "/Game/A/" };
	const std::vector<BuilderEntry> entries = {
		{ "alpha", "T_Alpha", 0, 0 },
		{ "beta", "T_Beta", 0, 1 },
	};
	const auto valid = buildTexmapBuffer(dirs, entries);
	CHECK(sampde::texmap::loadFromBuffer(valid.data(), valid.size()));
	const size_t prevEntries = sampde::texmap::entryCount();

	// Null / truncated
	CHECK(!sampde::texmap::loadFromBuffer(nullptr, 0));
	CHECK(!sampde::texmap::loadFromBuffer(valid.data(), 16));
	CHECK(!sampde::texmap::loadFromBuffer(valid.data(), valid.size() - 1));

	// Bad magic
	{
		auto bad = valid;
		bad[0] ^= 0xFF;
		CHECK(!sampde::texmap::loadFromBuffer(bad.data(), bad.size()));
	}
	// Bad version
	{
		auto bad = valid;
		const uint32_t v = 2;
		std::memcpy(bad.data() + 4, &v, 4);
		CHECK(!sampde::texmap::loadFromBuffer(bad.data(), bad.size()));
	}
	// Corrupted CRC32
	{
		auto bad = valid;
		bad.back() ^= 0x01;
		CHECK(!sampde::texmap::loadFromBuffer(bad.data(), bad.size()));
	}
	// Misaligned entriesOff
	{
		auto bad = valid;
		uint32_t entriesOff = 0;
		std::memcpy(&entriesOff, bad.data() + 20, 4);
		entriesOff += 1;
		std::memcpy(bad.data() + 20, &entriesOff, 4);
		patchCrc(bad);
		CHECK(!sampde::texmap::loadFromBuffer(bad.data(), bad.size()));
	}
	// Unsorted keyHash
	{
		auto bad = valid;
		uint32_t entriesOff = 0;
		std::memcpy(&entriesOff, bad.data() + 20, 4);
		for (size_t i = 0; i < 16; ++i)
			std::swap(bad[entriesOff + i], bad[entriesOff + 16 + i]);
		patchCrc(bad);
		CHECK(!sampde::texmap::loadFromBuffer(bad.data(), bad.size()));
	}
	// Out-of-bounds dirIdx
	{
		auto bad = valid;
		uint32_t entriesOff = 0;
		std::memcpy(&entriesOff, bad.data() + 20, 4);
		const uint16_t badDir = 99;
		std::memcpy(bad.data() + entriesOff + 12, &badDir, 2);
		patchCrc(bad);
		CHECK(!sampde::texmap::loadFromBuffer(bad.data(), bad.size()));
	}
	// Out-of-bounds nameOff
	{
		auto bad = valid;
		uint32_t entriesOff = 0;
		std::memcpy(&entriesOff, bad.data() + 20, 4);
		const uint32_t badName = 999999;
		std::memcpy(bad.data() + entriesOff + 8, &badName, 4);
		patchCrc(bad);
		CHECK(!sampde::texmap::loadFromBuffer(bad.data(), bad.size()));
	}
	// Unterminated name string (overwrite trailing NUL)
	{
		auto bad = valid;
		bad.back() = 'Z';
		patchCrc(bad);
		CHECK(!sampde::texmap::loadFromBuffer(bad.data(), bad.size()));
	}

	// Atomicity: previous valid table must remain intact after failed loads
	CHECK(sampde::texmap::isLoaded());
	CHECK(sampde::texmap::entryCount() == prevEntries);

	sampde::texmap::clear();
	CHECK(!sampde::texmap::isLoaded());
	CHECK(sampde::texmap::entryCount() == 0);
}

void testRealCookedTexmapIfPresent()
{
	const std::filesystem::path cookedPath =
		"/home/sway/Documents/sampde/.dev/scratch/iter2-cook-out/sampde_texmap.dat";
	std::error_code ec;
	if (!std::filesystem::exists(cookedPath, ec))
		return;

	CHECK(sampde::texmap::loadFromFile(cookedPath));
	CHECK(sampde::texmap::isLoaded());
	CHECK(sampde::texmap::entryCount() > 1000);
	CHECK(sampde::texmap::dirCount() > 10);

	sampde::texmap::Result res;
	CHECK(sampde::texmap::resolve("none", "hedge2", res));
	CHECK(!res.uePath.empty());
	CHECK(sampde::texmap::resolve("none", "hedge2_256", res));
	CHECK(!res.uePath.empty());
	CHECK(sampde::texmap::resolve("none", "black64", res));
	CHECK(!res.uePath.empty());
	CHECK(!sampde::texmap::resolve("none", "definitely_not_a_real_gta_tex_99999", res));

	sampde::texmap::clear();
}
} // namespace

int main()
{
	testFnv1aAndCrc32();
	testSanitizeToken();
	testSyntheticLoadAndResolve();
	testMalformedBuffers();
	testRealCookedTexmapIfPresent();

	if (failures != 0)
	{
		std::fprintf(stderr, "texmap_test: %d failure(s)\n", failures);
		return EXIT_FAILURE;
	}
	std::puts("texmap_test: ok");
	return EXIT_SUCCESS;
}
