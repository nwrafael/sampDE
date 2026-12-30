// SPDX-License-Identifier: MPL-2.0
#include "texmap.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <fstream>
#include <mutex>
#include <shared_mutex>
#include <vector>

namespace sampde::texmap
{
namespace
{
constexpr size_t kHeaderSize = 32u;
constexpr size_t kEntrySize = 16u;
constexpr uint32_t kMaxDirs = 65535u;
constexpr uint32_t kMaxEntries = 1000000u;
constexpr size_t kMaxFileBytes = 64u * 1024u * 1024u;

constexpr uint64_t kFnv1a64Offset = 0xCBF29CE484222325ull;
constexpr uint64_t kFnv1a64Prime = 0x00000100000001B3ull;

struct Entry
{
	uint64_t keyHash = 0;
	uint32_t nameOff = 0;
	uint16_t dirIdx = 0;
	uint8_t isMaterial = 0;
	uint8_t pad = 0;
};

uint16_t readU16Le(const uint8_t* p) noexcept
{
	return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8u));
}

uint32_t readU32Le(const uint8_t* p) noexcept
{
	return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8u) |
		(static_cast<uint32_t>(p[2]) << 16u) | (static_cast<uint32_t>(p[3]) << 24u);
}

uint64_t readU64Le(const uint8_t* p) noexcept
{
	return static_cast<uint64_t>(readU32Le(p)) | (static_cast<uint64_t>(readU32Le(p + 4u)) << 32u);
}

const std::array<uint32_t, 256>& crcTable() noexcept
{
	static const std::array<uint32_t, 256> table = [] {
		std::array<uint32_t, 256> t {};
		for (uint32_t i = 0; i < 256u; ++i)
		{
			uint32_t c = i;
			for (int k = 0; k < 8; ++k)
			{
				c = (c & 1u) ? (0xEDB88320u ^ (c >> 1u)) : (c >> 1u);
			}
			t[i] = c;
		}
		return t;
	}();
	return table;
}

std::shared_mutex g_mutex;
bool g_loaded = false;
std::vector<std::string> g_dirs;
std::vector<Entry> g_entries;
std::string g_names;

bool lookupExactLocked(std::string_view keyLower, Result& out)
{
	if (!g_loaded || keyLower.empty() || g_entries.empty())
		return false;

	const uint64_t h = fnv1a64(keyLower);
	const auto it = std::lower_bound(
		g_entries.begin(), g_entries.end(), h,
		[](const Entry& e, uint64_t target) noexcept { return e.keyHash < target; });
	if (it == g_entries.end() || it->keyHash != h)
		return false;

	const std::string& dir = g_dirs[it->dirIdx];
	const char* namePtr = g_names.c_str() + it->nameOff;
	const std::string_view name(namePtr);

	out.uePath.clear();
	out.uePath.reserve(dir.size() + name.size() * 2u + 1u);
	out.uePath.append(dir);
	out.uePath.append(name);
	out.uePath.push_back('.');
	out.uePath.append(name);
	out.isMaterial = (it->isMaterial != 0);
	return true;
}

bool endsWith(std::string_view s, std::string_view suffix) noexcept
{
	return s.size() > suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}
} // namespace

uint64_t fnv1a64(std::string_view key) noexcept
{
	uint64_t h = kFnv1a64Offset;
	for (unsigned char b : key)
	{
		h ^= static_cast<uint64_t>(b);
		h *= kFnv1a64Prime;
	}
	return h;
}

uint32_t computeCrc32(const uint8_t* data, size_t size, uint32_t seed) noexcept
{
	if (!data || size == 0u)
		return seed;
	const auto& table = crcTable();
	uint32_t c = ~seed;
	for (size_t i = 0; i < size; ++i)
	{
		c = table[(c ^ data[i]) & 0xFFu] ^ (c >> 8u);
	}
	return ~c;
}

std::string sanitizeToken(std::string_view name)
{
	// Trim leading/trailing ASCII whitespace first (matching Python name.strip().lower()).
	size_t start = 0;
	size_t end = name.size();
	while (start < end && std::isspace(static_cast<unsigned char>(name[start])))
		++start;
	while (end > start && std::isspace(static_cast<unsigned char>(name[end - 1])))
		--end;

	std::string out;
	out.reserve(end - start);
	for (size_t i = start; i < end; ++i)
	{
		const unsigned char c = static_cast<unsigned char>(name[i]);
		if (std::isalnum(c) || c == '_')
			out.push_back(static_cast<char>(std::tolower(c)));
		else
			out.push_back('_');
	}

	// Strip leading and trailing '_' (matching Python .strip("_")).
	size_t l = 0;
	while (l < out.size() && out[l] == '_')
		++l;
	size_t r = out.size();
	while (r > l && out[r - 1] == '_')
		--r;
	if (l == 0 && r == out.size())
		return out;
	return out.substr(l, r - l);
}

bool loadFromBuffer(const uint8_t* data, size_t size)
{
	if (!data || size < kHeaderSize || size > kMaxFileBytes)
		return false;

	const uint32_t magic = readU32Le(data + 0u);
	const uint32_t version = readU32Le(data + 4u);
	const uint32_t dirCount = readU32Le(data + 8u);
	const uint32_t entryCount = readU32Le(data + 12u);
	const uint32_t dirTableOff = readU32Le(data + 16u);
	const uint32_t entriesOff = readU32Le(data + 20u);
	const uint32_t namesOff = readU32Le(data + 24u);
	const uint32_t expectedCrc = readU32Le(data + 28u);

	if (magic != kMagic || version != kVersion)
		return false;
	if (dirCount > kMaxDirs || entryCount > kMaxEntries)
		return false;
	if (dirTableOff != kHeaderSize || (entriesOff & 7u) != 0u)
		return false;
	if (dirTableOff > entriesOff || entriesOff > namesOff || namesOff > size)
		return false;

	const size_t entriesAvail = static_cast<size_t>(namesOff - entriesOff);
	if (static_cast<uint64_t>(entryCount) * kEntrySize > static_cast<uint64_t>(entriesAvail))
		return false;

	const uint32_t actualCrc = computeCrc32(data + kHeaderSize, size - kHeaderSize, 0u);
	if (actualCrc != expectedCrc)
		return false;

	std::vector<std::string> parsedDirs;
	parsedDirs.reserve(dirCount);
	size_t pos = dirTableOff;
	for (uint32_t i = 0; i < dirCount; ++i)
	{
		if (pos >= entriesOff)
			return false;
		const void* nul = std::memchr(data + pos, '\0', entriesOff - pos);
		if (!nul)
			return false;
		const size_t len = static_cast<size_t>(static_cast<const uint8_t*>(nul) - (data + pos));
		parsedDirs.emplace_back(reinterpret_cast<const char*>(data + pos), len);
		pos += len + 1u;
	}

	const size_t namesSize = size - namesOff;
	std::string parsedNames(reinterpret_cast<const char*>(data + namesOff), namesSize);
	// Validate every referenced name is null-terminated within parsedNames.
	std::vector<Entry> parsedEntries;
	parsedEntries.reserve(entryCount);
	for (uint32_t i = 0; i < entryCount; ++i)
	{
		const uint8_t* ep = data + entriesOff + static_cast<size_t>(i) * kEntrySize;
		Entry e;
		e.keyHash = readU64Le(ep + 0u);
		e.nameOff = readU32Le(ep + 8u);
		e.dirIdx = readU16Le(ep + 12u);
		e.isMaterial = ep[14u];
		e.pad = ep[15u];

		if (i > 0 && e.keyHash <= parsedEntries.back().keyHash)
			return false;
		if (e.dirIdx >= dirCount || e.isMaterial > 1u)
			return false;
		if (e.nameOff >= namesSize)
			return false;
		if (!std::memchr(parsedNames.data() + e.nameOff, '\0', namesSize - e.nameOff))
			return false;
		parsedEntries.push_back(e);
	}

	std::unique_lock lock(g_mutex);
	g_dirs = std::move(parsedDirs);
	g_entries = std::move(parsedEntries);
	g_names = std::move(parsedNames);
	g_loaded = true;
	return true;
}

bool loadFromFile(const std::filesystem::path& path)
{
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	if (!in)
		return false;
	const std::streamoff endPos = in.tellg();
	if (endPos < static_cast<std::streamoff>(kHeaderSize) ||
		static_cast<size_t>(endPos) > kMaxFileBytes)
		return false;

	std::vector<uint8_t> buf(static_cast<size_t>(endPos));
	in.seekg(0, std::ios::beg);
	if (!in.read(reinterpret_cast<char*>(buf.data()), endPos))
		return false;
	return loadFromBuffer(buf.data(), buf.size());
}

void clear()
{
	std::unique_lock lock(g_mutex);
	g_dirs.clear();
	g_entries.clear();
	g_names.clear();
	g_loaded = false;
}

bool isLoaded()
{
	std::shared_lock lock(g_mutex);
	return g_loaded;
}

size_t entryCount()
{
	std::shared_lock lock(g_mutex);
	return g_entries.size();
}

size_t dirCount()
{
	std::shared_lock lock(g_mutex);
	return g_dirs.size();
}

bool lookupExact(std::string_view keyLower, Result& out)
{
	std::shared_lock lock(g_mutex);
	return lookupExactLocked(keyLower, out);
}

bool resolve(std::string_view txdRaw, std::string_view texRaw, Result& out)
{
	std::shared_lock lock(g_mutex);
	if (!g_loaded)
		return false;

	const std::string tex = sanitizeToken(texRaw);
	if (tex.empty())
		return false;
	const std::string txd = sanitizeToken(txdRaw);

	// Tier 1: Exact (txd, tex) lookup for custom SA-MP MIs (including _2s) and textures.
	if (!txd.empty() && txd != "none")
	{
		if (lookupExactLocked("custom/" + txd + "_" + tex, out))
			return true;
		if (lookupExactLocked(txd + "/" + tex, out))
			return true;
	}

	// Tier 2: Exact sanitized texture stem.
	if (lookupExactLocked(tex, out))
		return true;

	// Tier 3: Deterministic normalization fallbacks (all in-memory O(log N)).
	std::string_view stem = tex;
	if (endsWith(stem, "_copy"))
	{
		stem = stem.substr(0, stem.size() - 5u);
		if (lookupExactLocked(stem, out))
			return true;
	}

	static constexpr std::string_view kResSuffixes[] = {
		"_1024", "_512", "_256", "_128", "_64", "_32",
	};
	for (std::string_view sfx : kResSuffixes)
	{
		if (endsWith(stem, sfx))
		{
			if (lookupExactLocked(stem.substr(0, stem.size() - sfx.size()), out))
				return true;
		}
	}

	static constexpr std::string_view kRegSuffixes[] = {
		"_lae", "_law", "_lan", "_las", "_sfe", "_sfw", "_lve", "_lvw", "_la", "_sf", "_lv",
	};
	for (std::string_view sfx : kRegSuffixes)
	{
		if (endsWith(stem, sfx))
		{
			if (lookupExactLocked(stem.substr(0, stem.size() - sfx.size()), out))
				return true;
		}
	}

	static constexpr std::string_view kSplitSuffixes[] = {
		"wall1", "1", "door1", "win1", "a", "_a",
	};
	for (std::string_view sfx : kSplitSuffixes)
	{
		std::string probe(stem);
		probe.append(sfx);
		if (lookupExactLocked(probe, out))
			return true;
	}

	if (endsWith(stem, "_alpha"))
	{
		if (lookupExactLocked(stem.substr(0, stem.size() - 6u), out))
			return true;
	}

	// Curated alias table for well-known SA-MP textures missing from DE pakchunk0.
	if (stem == "goldplate")
	{
		if (lookupExactLocked("custom/xmastree1_goldplated1", out) || lookupExactLocked("xmastree1/goldplated1", out))
			return true;
		out.uePath = "/Game/SampDE/Textures/T_xmastree1_goldplated1.T_xmastree1_goldplated1";
		out.isMaterial = false;
		return true;
	}
	if (tex == "black32")
	{
		if (lookupExactLocked("custom/camera1_black32", out) || lookupExactLocked("camera1/black32", out))
			return true;
		out.uePath = "/Game/SampDE/Textures/T_camera1_black32.T_camera1_black32";
		out.isMaterial = false;
		return true;
	}
	if (tex == "black64")
	{
		if (lookupExactLocked("black64_ap_jumbos", out))
			return true;
		out.uePath = "/Game/SanAndreas/Environment/Props/MI_black64_ap_jumbos.MI_black64_ap_jumbos";
		out.isMaterial = true;
		return true;
	}

	return false;
}
} // namespace sampde::texmap
