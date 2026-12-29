// SPDX-License-Identifier: MPL-2.0
#include "slotmap.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <mutex>
#include <shared_mutex>
#include <vector>

namespace sampde::slotmap
{
namespace
{
constexpr size_t kHeaderSize = 16u;
constexpr size_t kEntrySize = 8u;
constexpr uint32_t kMaxEntries = 65536u;
constexpr size_t kMaxFileBytes = 16u * 1024u * 1024u;

struct Entry
{
	uint16_t modelId = 0;
	uint8_t dffCount = 0;
	uint8_t ueNonImpCount = 0;
	uint32_t maskOffset = 0;
};

uint16_t readU16Le(const uint8_t* p)
{
	return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8u));
}

uint32_t readU32Le(const uint8_t* p)
{
	return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8u) |
		(static_cast<uint32_t>(p[2]) << 16u) | (static_cast<uint32_t>(p[3]) << 24u);
}

const std::array<uint32_t, 256>& crcTable()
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
std::vector<Entry> g_entries;
std::vector<uint16_t> g_masks;
} // namespace

uint32_t computeCrc32(const uint8_t* data, size_t size, uint32_t seed)
{
	if (!data || size == 0u)
	{
		return seed;
	}
	const auto& table = crcTable();
	uint32_t c = ~seed;
	for (size_t i = 0; i < size; ++i)
	{
		c = table[(c ^ data[i]) & 0xFFu] ^ (c >> 8u);
	}
	return ~c;
}

bool loadFromBuffer(const uint8_t* data, size_t size)
{
	if (!data || size < kHeaderSize)
	{
		return false;
	}

	const uint32_t magic = readU32Le(data + 0u);
	const uint16_t version = readU16Le(data + 4u);
	const uint16_t flags = readU16Le(data + 6u);
	const uint32_t count = readU32Le(data + 8u);
	const uint32_t expectedCrc = readU32Le(data + 12u);

	if (magic != kMagic || version != kVersion || flags != 0u || count > kMaxEntries)
	{
		return false;
	}

	const size_t dirBytes = static_cast<size_t>(count) * kEntrySize;
	if (dirBytes > size - kHeaderSize)
	{
		return false;
	}

	const size_t maskBytes = size - kHeaderSize - dirBytes;
	if ((maskBytes % 2u) != 0u)
	{
		return false;
	}
	const size_t totalMasks = maskBytes / 2u;

	uint32_t actualCrc = computeCrc32(data, 12u, 0u);
	actualCrc = computeCrc32(data + kHeaderSize, size - kHeaderSize, actualCrc);
	if (actualCrc != expectedCrc)
	{
		return false;
	}

	std::vector<Entry> parsedEntries;
	parsedEntries.reserve(count);
	const uint8_t* dirPtr = data + kHeaderSize;
	for (uint32_t i = 0; i < count; ++i)
	{
		const uint8_t* ep = dirPtr + static_cast<size_t>(i) * kEntrySize;
		Entry e;
		e.modelId = readU16Le(ep + 0u);
		e.dffCount = ep[2u];
		e.ueNonImpCount = ep[3u];
		e.maskOffset = readU32Le(ep + 4u);

		if (e.dffCount > kMaxSlots)
		{
			return false;
		}
		if (i > 0 && e.modelId <= parsedEntries.back().modelId)
		{
			return false;
		}
		if (e.maskOffset > totalMasks || static_cast<size_t>(e.dffCount) > totalMasks - e.maskOffset)
		{
			return false;
		}
		parsedEntries.push_back(e);
	}

	std::vector<uint16_t> parsedMasks;
	parsedMasks.resize(totalMasks);
	const uint8_t* maskPtr = dirPtr + dirBytes;
	for (size_t i = 0; i < totalMasks; ++i)
	{
		parsedMasks[i] = readU16Le(maskPtr + i * 2u);
	}

	std::unique_lock lock(g_mutex);
	g_entries = std::move(parsedEntries);
	g_masks = std::move(parsedMasks);
	g_loaded = true;
	return true;
}

bool loadFromFile(const std::filesystem::path& path)
{
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	if (!in)
	{
		return false;
	}
	const std::streamoff endPos = in.tellg();
	if (endPos < static_cast<std::streamoff>(kHeaderSize) ||
		static_cast<size_t>(endPos) > kMaxFileBytes)
	{
		return false;
	}

	std::vector<uint8_t> buf(static_cast<size_t>(endPos));
	in.seekg(0, std::ios::beg);
	if (!in.read(reinterpret_cast<char*>(buf.data()), endPos))
	{
		return false;
	}
	return loadFromBuffer(buf.data(), buf.size());
}

void clear()
{
	std::unique_lock lock(g_mutex);
	g_entries.clear();
	g_masks.clear();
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

uint16_t resolve(int32_t modelId, uint8_t classicSlot, int32_t ueNumMats, int32_t ueNonImpMats, bool isSampDeMesh)
{
	if (classicSlot >= kMaxSlots || ueNumMats <= 0)
	{
		return 0u;
	}

	const int32_t clampedUe = (ueNumMats > kMaxSlots) ? static_cast<int32_t>(kMaxSlots) : ueNumMats;
	const uint16_t validMask =
		(clampedUe == kMaxSlots) ? uint16_t { 0xFFFFu } : static_cast<uint16_t>((1u << clampedUe) - 1u);

	if (isSampDeMesh || modelId < 0 || modelId > kMaxVanillaModelId)
	{
		return (classicSlot < clampedUe) ? static_cast<uint16_t>(1u << classicSlot) : uint16_t { 0u };
	}

	{
		std::shared_lock lock(g_mutex);
		if (g_loaded)
		{
			const auto target = static_cast<uint16_t>(modelId);
			const auto it = std::lower_bound(
				g_entries.begin(),
				g_entries.end(),
				target,
				[](const Entry& e, uint16_t id) { return e.modelId < id; });
			if (it != g_entries.end() && it->modelId == target)
			{
				if (classicSlot < it->dffCount)
				{
					return static_cast<uint16_t>(g_masks[it->maskOffset + classicSlot] & validMask);
				}
				return 0u;
			}
		}
	}

	// Fallback when table is unloaded (or for single-material identity vanilla models omitted from table):
	// reverse-order heuristic across non-impostor UE4 slots (which also preserves identity for N == 1).
	int32_t n = (ueNonImpMats > 0 && ueNonImpMats <= ueNumMats) ? ueNonImpMats : ueNumMats;
	if (n > kMaxSlots)
	{
		n = kMaxSlots;
	}
	if (n > 1 && classicSlot < n)
	{
		return static_cast<uint16_t>((1u << ((n - 1) - classicSlot)) & validMask);
	}
	if (n == 1 && classicSlot == 0u)
	{
		return static_cast<uint16_t>(1u & validMask);
	}
	return 0u;
}
} // namespace sampde::slotmap
