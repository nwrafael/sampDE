// SPDX-License-Identifier: MPL-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>

// Classic GTA SA DFF material slot -> GTA SA DE UE4 StaticMaterials slot bitmask resolver.
// Binary format ("SMSM" v1, little-endian):
//   Header (16B):   magic(u32='SMSM'), version(u16=1), flags(u16=0), entryCount(u32), crc32(u32)
//   Directory (8B): modelId(u16), dffCount(u8), ueNonImpCount(u8), maskOffset(u32) [sorted by modelId]
//   Masks (2B*M):   uint16_t ueSlotMask[M]
//   CRC32 is IEEE 802.3 computed over header[0..12] followed by payload[16..size].
namespace sampde::slotmap
{
constexpr uint32_t kMagic = 0x4D534D53u; // "SMSM"
constexpr uint16_t kVersion = 1u;
constexpr int32_t kMaxVanillaModelId = 18630;
constexpr uint8_t kMaxSlots = 16u;

// Computes standard IEEE 802.3 CRC32 (matches Python zlib.crc32).
uint32_t computeCrc32(const uint8_t* data, size_t size, uint32_t seed = 0u);

// Validates magic, version, bounds, monotonicity, and CRC32. Commits only on success.
bool loadFromBuffer(const uint8_t* data, size_t size);

// Loads a slotmap binary from disk via loadFromBuffer.
bool loadFromFile(const std::filesystem::path& path);

// Resets the loaded slotmap table.
void clear();

// Returns true if a valid slotmap table is currently loaded.
bool isLoaded();

// Returns the number of model entries in the loaded table (0 if unloaded).
size_t entryCount();

// Resolves a classic SA-MP material slot index (0..15) to a bitmask of UE4 StaticMaterials indices.
// - Returns 0 for invalid/OOB classic slots or empty UE4 meshes.
// - Never reverses custom SA-MP meshes (isSampDeMesh == true or modelId > 18630).
// - Uses O(log N) binary search with zero heap allocations when loaded.
// - Falls back to reverse-order heuristic on non-impostor slots when unloaded or absent from table.
uint16_t resolve(int32_t modelId, uint8_t classicSlot, int32_t ueNumMats, int32_t ueNonImpMats, bool isSampDeMesh);
} // namespace sampde::slotmap
