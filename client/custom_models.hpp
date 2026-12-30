#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace sampde::custom_models
{
inline constexpr uint32_t SidecarMagic = 0x54444D53; // "SMDT"
inline constexpr uint32_t SidecarVersion = 1;
inline constexpr int32_t BaseSpecialStart = 18631;
inline constexpr uint8_t SidecarKindObjectShadow = 3;

#pragma pack(push, 1)
struct SidecarHeader
{
	uint32_t magic;
	uint32_t version;
	uint32_t modelCount;
	uint32_t animCount;
	uint64_t colOffset;
	uint64_t colSize;
};
static_assert(sizeof(SidecarHeader) == 32);

struct SidecarModel
{
	int32_t id;
	uint8_t kind; // 0=objs, 1=anim, 2=peds, 3=objectShadow (skeletal classic model -> shadow static slot)
	uint8_t pad[3];
	uint32_t ideFlags;
	float drawDist;
	char name[24];
	char animName[16];
	char ueAssetPath[96];
};
static_assert(sizeof(SidecarModel) == 152);

struct SidecarAnim
{
	char name[32];
	uint64_t offset;
	uint64_t size;
};
static_assert(sizeof(SidecarAnim) == 48);
#pragma pack(pop)

inline bool validateSidecarBuffer(const uint8_t* data, size_t fileSize, SidecarHeader* outHdr = nullptr) noexcept
{
	if (!data || fileSize < sizeof(SidecarHeader))
		return false;
	SidecarHeader hdr {};
	std::memcpy(&hdr, data, sizeof(hdr));
	if (hdr.magic != SidecarMagic || hdr.version != SidecarVersion)
		return false;
	const uint64_t modelsBytes = uint64_t(hdr.modelCount) * sizeof(SidecarModel);
	const uint64_t animsBytes = uint64_t(hdr.animCount) * sizeof(SidecarAnim);
	const uint64_t tableEnd = uint64_t(sizeof(SidecarHeader)) + modelsBytes + animsBytes;
	if (tableEnd > uint64_t(fileSize))
		return false;
	if (hdr.colOffset > uint64_t(fileSize) || hdr.colSize > uint64_t(fileSize) - hdr.colOffset)
		return false;
	if (outHdr)
		*outHdr = hdr;
	return true;
}

enum class VanillaPatchAction : uint8_t
{
	KeepOriginal = 0,
	ApplyNativeFix,
	ApplyVanillaFallback,
	UnlinkDangling,
};

// Pure-logic precedence rule for vanilla model patching (0..18630):
//   1. kVanillaAssetFixes (native DE remastered meshes)
//   2. vanillaFallbackModels (optional sampde_vanilla_fallback.dat)
//   3. kDanglingVanillaModels unlink (only if not patched above and not Blueprint-backed)
inline constexpr VanillaPatchAction resolveVanillaModelAction(
	bool hasNativeFix, bool hasVanillaFallback, bool isDangling, bool hasBlueprint) noexcept
{
	if (hasNativeFix)
		return VanillaPatchAction::ApplyNativeFix;
	if (hasVanillaFallback)
		return VanillaPatchAction::ApplyVanillaFallback;
	if (isDangling && !hasBlueprint)
		return VanillaPatchAction::UnlinkDangling;
	return VanillaPatchAction::KeepOriginal;
}

void init();
void ensureRegistered();
bool isValidModel(int32_t model);
bool hasModelAsset(int32_t model);
int32_t objectSpawnModel(int32_t model);
const uint8_t* modelInfo(uint32_t model, size_t* maxSize = nullptr);
const uint8_t* colModel(uint32_t model, size_t* maxSize = nullptr);
std::string modelName(int32_t model);
}
