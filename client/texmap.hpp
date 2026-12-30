// SPDX-License-Identifier: MPL-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

// Zero-pak-bloat classic GTA SA -> GTA SA DE UE4 texture/material index loader.
// Binary format ("TXMP" v1, little-endian, matching tools/m6/build_texmap.py):
//   Header (32B): magic(u32='TXMP'), version(u32=1), dirCount(u32), entryCount(u32),
//                 dirTableOff(u32=32), entriesOff(u32, 8B-aligned), namesOff(u32), crc32(u32)
//   DirTable:     dirCount null-terminated UTF-8 UE directory prefixes (padded to 8B)
//   Entries (16B): keyHash(u64 FNV-1a), nameOff(u32), dirIdx(u16), isMaterial(u8), pad(u8)
//                 sorted strictly ascending by keyHash
//   Names:        null-terminated UTF-8 asset names
//   CRC32 is IEEE 802.3 computed over bytes [32..fileSize).
namespace sampde::texmap
{
constexpr uint32_t kMagic = 0x504D5854u; // "TXMP"
constexpr uint32_t kVersion = 1u;

struct Result
{
	std::string uePath; // dirs[entry.dirIdx] + name + "." + name
	bool isMaterial = false;
};

// Computes 64-bit FNV-1a over raw UTF-8 bytes (matches build_texmap.py).
uint64_t fnv1a64(std::string_view key) noexcept;

// Computes standard IEEE 802.3 CRC32 (matches Python zlib.crc32).
uint32_t computeCrc32(const uint8_t* data, size_t size, uint32_t seed = 0u) noexcept;

// Sanitizes a texture or TXD token: lowercase ASCII, non-[a-z0-9_] -> '_', strip leading/trailing '_'.
std::string sanitizeToken(std::string_view name);

// Validates magic, version, alignment, bounds, strict keyHash monotonicity, and CRC32.
// Commits atomically only on success.
bool loadFromBuffer(const uint8_t* data, size_t size);

// Loads a texmap binary from disk via loadFromBuffer.
bool loadFromFile(const std::filesystem::path& path);

// Resets the loaded texmap table.
void clear();

// Returns true if a valid texmap table is currently loaded.
bool isLoaded();

// Returns the number of entries in the loaded table (0 if unloaded).
size_t entryCount();

// Returns the number of unique UE directory prefixes in the loaded table (0 if unloaded).
size_t dirCount();

// Exact O(log N) binary search for an already-lowercased key (e.g. "hedge2", "custom/xmastree1_goldplated1").
bool lookupExact(std::string_view keyLower, Result& out);

// Full runtime lookup pipeline:
//   1. Exact (txd, tex): "custom/<txd>_<tex>" then "<txd>/<tex>"
//   2. Exact "<tex>" stem
//   3. Deterministic normalization (_copy, resolution _32.._1024, regional _la/_sf/_lv/...,
//      DE split wall1/1/door1/win1/a/_a, _alpha, and curated aliases goldplate/black32/black64).
bool resolve(std::string_view txdRaw, std::string_view texRaw, Result& out);
} // namespace sampde::texmap
