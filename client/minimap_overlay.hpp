#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <numbers>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sampde::minimap_overlay
{
// UE4 procedural mesh ABI types (exact Win64 layout verified in UProceduralMeshComponent::CreateMeshSection).
template <typename T>
struct UeTArrayView
{
	const T* data = nullptr;
	int32_t num = 0;
	int32_t max = 0;
};
static_assert(sizeof(UeTArrayView<int32_t>) == 16);

struct UeVec3
{
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;
};
static_assert(sizeof(UeVec3) == 12);

struct UeVec2
{
	float x = 0.0f;
	float y = 0.0f;
};
static_assert(sizeof(UeVec2) == 8);

struct UeTangent
{
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;
	uint8_t flipY = 0;
	uint8_t pad[3] = { 0, 0, 0 };
};
static_assert(sizeof(UeTangent) == 16);

// GTA SA DE x64 CColModel / CColData layouts (decompressed float[3] vertices, 16-byte CColTriangle).
struct GtaColModel
{
	float boundMin[3];
	float boundMax[3];
	float sphereCenter[3];
	float sphereRadius;
	uint8_t colSlot;
	uint8_t flags;
	uint8_t pad[6];
	const uint8_t* colData;
};
static_assert(sizeof(GtaColModel) == 0x38);

struct GtaColBox
{
	float min[3];
	float max[3];
	uint8_t material;
	uint8_t flags;
	uint8_t brightness;
	uint8_t light;
};
static_assert(sizeof(GtaColBox) == 0x1C);

struct GtaColVertex
{
	float x, y, z;
};
static_assert(sizeof(GtaColVertex) == 12);

struct GtaColTriangle
{
	uint32_t a, b, c;
	uint8_t material;
	uint8_t light;
	uint16_t pad;
};
static_assert(sizeof(GtaColTriangle) == 16);

struct GtaColData
{
	uint16_t numSpheres;
	uint16_t numBoxes;
	uint16_t numTriangles;
	uint8_t numLines;
	uint8_t flags;
	const void* spheres;
	const GtaColBox* boxes;
	const void* lines;
	const GtaColVertex* vertices;
	const GtaColTriangle* tris;
	const void* triPlanes;
	uint32_t numShadowTris;
	uint32_t pad3C;
	const GtaColVertex* shadowVerts;
	const GtaColTriangle* shadowTris;
};
static_assert(sizeof(GtaColData) == 0x50);

// Sparse 2D Tile Atlas constants (2048x2048 PF_B8G8R8A8 = 8x8 grid of 256x256 slots, 1.0 m/px).
inline constexpr int kTileInnerSize = 254;
inline constexpr int kTileSlotSize = 256;
inline constexpr int kTilePixels = kTileInnerSize * kTileInnerSize; // 64,516
inline constexpr int kTilePackedBytes = kTilePixels / 2;            // 32,258 (2 nibbles/byte)
inline constexpr float kTileMetersPerPixel = 1.0f;
inline constexpr float kTileWorldSize = static_cast<float>(kTileInnerSize) * kTileMetersPerPixel; // 254.0 m
inline constexpr int kAtlasGridDim = 8;
inline constexpr int kAtlasMaxSlots = kAtlasGridDim * kAtlasGridDim; // 64
inline constexpr int kAtlasTexSize = kAtlasGridDim * kTileSlotSize; // 2048
inline constexpr size_t kMaxTrisPerModel = 512;
inline constexpr size_t kSmallMeshFaceThreshold = 64;
inline constexpr int kMaxDirtyTilesPerTick = 4;
inline constexpr uint64_t kObjectRebuildCooldownMs = 250;
inline constexpr uint64_t kTileDiskFlushIntervalMs = 30000;
inline constexpr float kFullRebakeRadiusMeters = 200.0f;
inline constexpr float kWaterLevelZ = 0.0f;
inline constexpr float kWaterClipEpsilon = -0.05f; // Keeps sea-level Z=0 docks/roads while clipping submerged geometry

// 3-Tier Surface Classification & exact vanilla GTA SA DE sRGB palette (PF_B8G8R8A8 = 0xAARRGGBB).
enum class SurfaceClass : uint8_t
{
	Empty = 0,
	Water = 1,
	Grass = 2,
	Forest = 3,
	Sand = 4,
	Dirt = 5,
	Rock = 6,
	Pavement = 7,
	Building = 8,
	DirtRoad = 9,
	Road = 10,
	Count = 11,
};

inline constexpr uint8_t surfacePriority(SurfaceClass s) noexcept
{
	const uint8_t v = static_cast<uint8_t>(s);
	return v < static_cast<uint8_t>(SurfaceClass::Count) ? v : 0u;
}

// PF_B8G8R8A8 little-endian uint32 (0xAARRGGBB -> memory bytes [B, G, R, A]).
inline constexpr std::array<uint32_t, static_cast<size_t>(SurfaceClass::Count)> kPaletteFill = {
	0x00000000u, // Empty (transparent cutout)
	0xFF79C1F2u, // Water (#79C1F2)
	0xFF58804Fu, // Grass (#58804F)
	0xFF2B5942u, // Forest (#2B5942)
	0xFF8B7A51u, // Sand (#8B7A51)
	0xFF6B5B3Eu, // Dirt (#6B5B3E)
	0xFF746B5Cu, // Rock (#746B5C)
	0xFF969696u, // Pavement (#969696)
	0xFFB8B8BCu, // Building (#B8B8BC)
	0xFF564931u, // DirtRoad (#564931)
	0xFF14161Au, // Road (#14161A)
};

inline constexpr std::array<uint32_t, static_cast<size_t>(SurfaceClass::Count)> kPaletteEdge = {
	0x00000000u, // Empty
	0xFF79C1F2u, // Water (no edge darkening)
	0xFF3E5C38u, // Grass coast (#3E5C38)
	0xFF1E402Fu, // Forest coast (#1E402F)
	0xFF66593Au, // Sand coast (#66593A)
	0xFF4D412Cu, // Dirt coast (#4D412C)
	0xFF524B40u, // Rock coast (#524B40)
	0xFF686868u, // Pavement coast (#686868)
	0xFF52545Au, // Building 1 px border (#52545A)
	0xFF3A3020u, // DirtRoad edge (#3A3020)
	0xFF040507u, // Road 1 px border (#040507)
};

inline constexpr uint32_t paletteFill(SurfaceClass s) noexcept
{
	const size_t idx = static_cast<size_t>(s);
	return idx < kPaletteFill.size() ? kPaletteFill[idx] : 0u;
}

inline constexpr uint32_t paletteEdge(SurfaceClass s) noexcept
{
	const size_t idx = static_cast<size_t>(s);
	return idx < kPaletteEdge.size() ? kPaletteEdge[idx] : 0u;
}

namespace detail
{
	consteval std::array<SurfaceClass, 179> makeSurfaceTypeTable()
	{
		std::array<SurfaceClass, 179> t {};
		auto setRange = [&](size_t first, size_t last, SurfaceClass s) {
			for (size_t i = first; i <= last; ++i)
				t[i] = s;
		};

		// Road: TARMAC(1..3), RAILTRACK(178)
		setRange(1, 3, SurfaceClass::Road);
		t[178] = SurfaceClass::Road;

		// DirtRoad: DIRTTRACK(27)
		t[27] = SurfaceClass::DirtRoad;

		// Pavement: 4..5, 7..8, 34, 85, 89, 127, 134..139, 144, 161, 165
		setRange(4, 5, SurfaceClass::Pavement);
		setRange(7, 8, SurfaceClass::Pavement);
		t[34] = SurfaceClass::Pavement;
		t[85] = SurfaceClass::Pavement;
		t[89] = SurfaceClass::Pavement;
		t[127] = SurfaceClass::Pavement;
		setRange(134, 139, SurfaceClass::Pavement);
		t[144] = SurfaceClass::Pavement;
		t[161] = SurfaceClass::Pavement;
		t[165] = SurfaceClass::Pavement;

		// Grass: 9..17, 19..21, 23, 40, 80..82, 87..88, 110..122, 125, 133, 145..152, 160
		setRange(9, 17, SurfaceClass::Grass);
		setRange(19, 21, SurfaceClass::Grass);
		t[23] = SurfaceClass::Grass;
		t[40] = SurfaceClass::Grass;
		setRange(80, 82, SurfaceClass::Grass);
		setRange(87, 88, SurfaceClass::Grass);
		setRange(110, 122, SurfaceClass::Grass);
		t[125] = SurfaceClass::Grass;
		t[133] = SurfaceClass::Grass;
		setRange(145, 152, SurfaceClass::Grass);
		t[160] = SurfaceClass::Grass;

		// Forest: 22, 83..84, 128..130, 132
		t[22] = SurfaceClass::Forest;
		setRange(83, 84, SurfaceClass::Forest);
		setRange(128, 130, SurfaceClass::Forest);
		t[132] = SurfaceClass::Forest;

		// Sand: 28..33, 74..79, 86, 131, 143
		setRange(28, 33, SurfaceClass::Sand);
		setRange(74, 79, SurfaceClass::Sand);
		t[86] = SurfaceClass::Sand;
		t[131] = SurfaceClass::Sand;
		t[143] = SurfaceClass::Sand;

		// Dirt: 6, 24..26, 123..124, 153
		t[6] = SurfaceClass::Dirt;
		setRange(24, 26, SurfaceClass::Dirt);
		setRange(123, 124, SurfaceClass::Dirt);
		t[153] = SurfaceClass::Dirt;

		// Rock: 18, 35..37, 101, 109, 140..142
		t[18] = SurfaceClass::Rock;
		setRange(35, 37, SurfaceClass::Rock);
		t[101] = SurfaceClass::Rock;
		t[109] = SurfaceClass::Rock;
		setRange(140, 142, SurfaceClass::Rock);

		// Water: 38..39, 96..100, 126, 154..157
		setRange(38, 39, SurfaceClass::Water);
		setRange(96, 100, SurfaceClass::Water);
		t[126] = SurfaceClass::Water;
		setRange(154, 157, SurfaceClass::Water);

		// Building: 43..47, 50..51, 56, 58, 69, 71..73, 102..108, 162..164, 167, 175
		setRange(43, 47, SurfaceClass::Building);
		setRange(50, 51, SurfaceClass::Building);
		t[56] = SurfaceClass::Building;
		t[58] = SurfaceClass::Building;
		t[69] = SurfaceClass::Building;
		setRange(71, 73, SurfaceClass::Building);
		setRange(102, 108, SurfaceClass::Building);
		setRange(162, 164, SurfaceClass::Building);
		t[167] = SurfaceClass::Building;
		t[175] = SurfaceClass::Building;

		return t;
	}

	consteval std::array<bool, 179> makePropRejectTable()
	{
		std::array<bool, 179> r {};
		auto setRange = [&](size_t first, size_t last) {
			for (size_t i = first; i <= last; ++i)
				r[i] = true;
		};
		// Explicit prop-surface reject set from surfinfo.dat
		r[42] = true; // WOOD_CRATES
		r[52] = true; // SCAFFOLD_POLE
		r[53] = true; // LAMP_POST
		r[54] = true; // METAL_GATE
		r[55] = true; // METAL_CHAIN_FENCE
		r[57] = true; // FIRE_HYDRANT
		setRange(59, 68);
		r[70] = true;
		setRange(90, 95);
		setRange(158, 159);
		r[166] = true;
		setRange(168, 174);
		setRange(176, 177);
		return r;
	}

	inline bool containsTokenCI(std::string_view haystack, std::string_view needle) noexcept
	{
		if (needle.empty() || haystack.size() < needle.size())
			return false;
		for (size_t i = 0; i + needle.size() <= haystack.size(); ++i)
		{
			size_t j = 0;
			while (j < needle.size()
				&& std::tolower(static_cast<unsigned char>(haystack[i + j]))
					== std::tolower(static_cast<unsigned char>(needle[j])))
				++j;
			if (j == needle.size())
				return true;
		}
		return false;
	}

	template <size_t N>
	inline bool containsAnyTokenCI(std::string_view haystack, const std::array<std::string_view, N>& tokens) noexcept
	{
		for (std::string_view tok : tokens)
			if (containsTokenCI(haystack, tok))
				return true;
		return false;
	}

	inline bool hasClutterExclusionToken(std::string_view name) noexcept
	{
		if (name.empty())
			return false;
		static constexpr std::array<std::string_view, 50> Tokens = {
			"tree", "palm", "bush", "fern", "veg_", "plant", "shrub", "hedge",
			"lamp", "light", "pole", "post", "sign", "fence", "barrier", "guard",
			"cone", "barrel", "crate", "box", "bench", "trash", "bin", "hydrant",
			"marker", "arrow", "cp_", "billb", "flag", "wire", "cable", "rope",
			"pipe", "gate", "door",
			"coral", "kelp", "seaweed", "buoy", "debris", "umbrella", "sunlounger",
			"parasol", "flower", "cactus", "stump",
			"foliage", "rockgp", "rockfl", "rocgxp",
		};
		if (containsAnyTokenCI(name, Tokens))
			return true;
		// "tube" is rejected for neon/prop tubes, but not flat drivable road/stunt decks ("tubeflat").
		if (containsTokenCI(name, "tube") && !containsTokenCI(name, "tubeflat"))
			return true;
		// "rail" is rejected for railings/clothes-rails, but not rail bridges, railroads, tracks, or tunnels
		// (e.g. des_railbr_twr10, railbridge01_sfse, laeRailBrijBlok, vgsNrailroad02, RailTunn01_LAwN).
		if (containsTokenCI(name, "rail")
			&& !containsTokenCI(name, "railtrack")
			&& !containsTokenCI(name, "railway")
			&& !containsTokenCI(name, "railroad")
			&& !containsTokenCI(name, "railbr")
			&& !containsTokenCI(name, "railbrij")
			&& !containsTokenCI(name, "railtunn")
			&& !containsTokenCI(name, "tunnelrail"))
			return true;
		return false;
	}

	inline bool hasRoadToken(std::string_view name) noexcept
	{
		static constexpr std::array<std::string_view, 35> Tokens = {
			"road", "bridge", "railbr", "railbrij", "railtunn", "hwy", "fwy", "freeway", "street", "asphalt", "runway",
			"pier", "dock", "ramp", "track", "railway", "highway", "overpass", "viaduct",
			"tarmac", "junc", "intersec", "roundabout", "turn", "bend", "curve", "tunnel",
			"carpark", "parking", "driveway", "avenue", "blvd", "_rd", "rd_", "_st_",
		};
		return containsAnyTokenCI(name, Tokens);
	}

	inline bool hasTerrainToken(std::string_view name) noexcept
	{
		static constexpr std::array<std::string_view, 21> Tokens = {
			"island", "terrain", "ground", "grass", "sand", "beach", "plaza", "land",
			"cliff", "hill", "park", "rock", "mount", "mtn", "canyon", "desert",
			"dirt", "coast", "mesa", "ridge", "slope",
		};
		return containsAnyTokenCI(name, Tokens);
	}

	inline SurfaceClass classifySingleMaterialToken(std::string_view s) noexcept
	{
		if (s.empty())
			return SurfaceClass::Empty;
		// Check DirtRoad before Road and Dirt so "dirtroad" / "dirttrack" match DirtRoad.
		static constexpr std::array<std::string_view, 5> DirtRoadTokens = {
			"dirtroad", "dirttrack", "mudroad", "gravelroad", "trail",
		};
		if (containsAnyTokenCI(s, DirtRoadTokens))
			return SurfaceClass::DirtRoad;

		static constexpr std::array<std::string_view, 20> RoadTokens = {
			"road", "asphalt", "tarmac", "tar_", "freeway", "fwy", "hwy", "highway",
			"street", "runway", "crossing", "crosswalk", "lane", "motorway", "bitumen",
			"roadnew", "snpedtest", "des_road", "cw_road", "vegasdirtyroad",
		};
		if (containsAnyTokenCI(s, RoadTokens))
			return SurfaceClass::Road;

		static constexpr std::array<std::string_view, 4> WaterTokens = {
			"water", "ocean", "sea", "pool",
		};
		if (containsAnyTokenCI(s, WaterTokens))
			return SurfaceClass::Water;

		static constexpr std::array<std::string_view, 7> GrassTokens = {
			"grass", "lawn", "turf", "meadow", "parkgrass", "desgreengrass", "weeds",
		};
		if (containsAnyTokenCI(s, GrassTokens))
			return SurfaceClass::Grass;

		static constexpr std::array<std::string_view, 4> SandTokens = {
			"sand", "beach", "desert", "dune",
		};
		if (containsAnyTokenCI(s, SandTokens))
			return SurfaceClass::Sand;

		static constexpr std::array<std::string_view, 5> DirtTokens = {
			"dirt", "mud", "soil", "earth", "gravel",
		};
		if (containsAnyTokenCI(s, DirtTokens))
			return SurfaceClass::Dirt;

		static constexpr std::array<std::string_view, 6> RockTokens = {
			"rock", "cliff", "stone", "mountain", "boulder", "canyon",
		};
		if (containsAnyTokenCI(s, RockTokens))
			return SurfaceClass::Rock;

		static constexpr std::array<std::string_view, 10> PavementTokens = {
			"pave", "sidewalk", "concrete", "cement", "plaza", "tile", "slab",
			"brick_flr", "carpark", "parking",
		};
		if (containsAnyTokenCI(s, PavementTokens))
			return SurfaceClass::Pavement;

		return SurfaceClass::Empty;
	}
} // namespace detail

inline constexpr std::array<SurfaceClass, 179> kSurfaceTypeTable = detail::makeSurfaceTypeTable();
inline constexpr std::array<bool, 179> kPropRejectTable = detail::makePropRejectTable();

inline constexpr SurfaceClass classifySurfaceType(uint8_t surfaceId) noexcept
{
	return surfaceId < kSurfaceTypeTable.size() ? kSurfaceTypeTable[surfaceId] : SurfaceClass::Empty;
}

inline constexpr bool isPropRejectedSurface(uint8_t surfaceId) noexcept
{
	return surfaceId < kPropRejectTable.size() ? kPropRejectTable[surfaceId] : false;
}

// Tier 2: Classify SetObjectMaterial texture/TXD names (tex checked first as more specific).
inline SurfaceClass classifyMaterialTextureToken(std::string_view txd, std::string_view tex) noexcept
{
	if (const SurfaceClass s = detail::classifySingleMaterialToken(tex); s != SurfaceClass::Empty)
		return s;
	return detail::classifySingleMaterialToken(txd);
}

inline constexpr bool isTier2OverrideClass(SurfaceClass s) noexcept
{
	return s == SurfaceClass::Road || s == SurfaceClass::DirtRoad
		|| s == SurfaceClass::Grass || s == SurfaceClass::Forest
		|| s == SurfaceClass::Sand || s == SurfaceClass::Dirt
		|| s == SurfaceClass::Rock || s == SurfaceClass::Water;
}

// Deterministic 3-tier surface resolution (Tier 1 eSurfaceType, Tier 2 SetObjectMaterial, Tier 3 Model/Geom).
inline constexpr SurfaceClass resolveSurfaceClass(
	SurfaceClass tier1, SurfaceClass tier2, SurfaceClass tier3) noexcept
{
	if (tier2 != SurfaceClass::Empty)
	{
		if (tier1 == SurfaceClass::Empty
			|| ((tier1 == SurfaceClass::Pavement || tier1 == SurfaceClass::Building)
				&& isTier2OverrideClass(tier2)))
			return tier2;
	}
	if (tier1 != SurfaceClass::Empty)
		return tier1;
	return tier3;
}

// Returns true when a SA-MP SetObjectMaterial slot is an invisible/transparent idiom
// (Texture slot with abgr == 0 and either empty/"none" txd/tex or tex == "invisible").
inline bool isInvisibleTextureSlot(bool isTexture, std::string_view txd, std::string_view tex, uint32_t abgr) noexcept
{
	if (!isTexture || abgr != 0)
		return false;
	auto eqCI = [](std::string_view a, std::string_view b) noexcept {
		if (a.size() != b.size())
			return false;
		for (size_t i = 0; i < a.size(); ++i)
			if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
				return false;
		return true;
	};
	auto isNoneOrEmpty = [&](std::string_view s) noexcept {
		return s.empty() || eqCI(s, "none");
	};
	return (isNoneOrEmpty(txd) && isNoneOrEmpty(tex)) || eqCI(tex, "invisible");
}

// Radar world-to-plane linear transform (no +-3000 clamp).
struct RadarTransform
{
	float worldMinX = 0.0f, worldMinY = 0.0f;
	float invWorldExtentX = 0.0f, invWorldExtentY = 0.0f;
	float planeMinX = 0.0f, planeMinY = 0.0f;
	float planeExtentX = 0.0f, planeExtentY = 0.0f;

	static bool fromRadarFields(float wMinX, float wMinY, float wExtX, float wExtY,
		float pMinX, float pMinY, float pMaxX, float pMaxY, RadarTransform& out) noexcept
	{
		if (!std::isfinite(wMinX) || !std::isfinite(wMinY) || !std::isfinite(wExtX) || !std::isfinite(wExtY)
			|| !std::isfinite(pMinX) || !std::isfinite(pMinY) || !std::isfinite(pMaxX) || !std::isfinite(pMaxY))
			return false;
		if (std::fabs(wExtX) < 1e-4f || std::fabs(wExtY) < 1e-4f)
			return false;
		const float pExtX = pMaxX - pMinX;
		const float pExtY = pMaxY - pMinY;
		if (std::fabs(pExtX) < 1e-4f || std::fabs(pExtY) < 1e-4f)
			return false;
		out.worldMinX = wMinX;
		out.worldMinY = wMinY;
		out.invWorldExtentX = 1.0f / wExtX;
		out.invWorldExtentY = 1.0f / wExtY;
		out.planeMinX = pMinX;
		out.planeMinY = pMinY;
		out.planeExtentX = pExtX;
		out.planeExtentY = pExtY;
		return true;
	}

	UeVec2 gtaToRadar(float gtaX, float gtaY) const noexcept
	{
		const float ueX = gtaX * 100.0f;
		const float ueY = gtaY * -100.0f;
		return {
			((ueX - worldMinX) * invWorldExtentX) * planeExtentX + planeMinX,
			((ueY - worldMinY) * invWorldExtentY) * planeExtentY + planeMinY,
		};
	}
};

// Computes full 3D orthonormal basis vectors from SA-MP Euler degrees (R = Rz * Ry * Rx, matching CMatrix::SetRotate).
inline void eulerToBasis3D(float rxDeg, float ryDeg, float rzDeg,
	float& outRightX, float& outRightY, float& outRightZ,
	float& outFwdX, float& outFwdY, float& outFwdZ,
	float& outUpX, float& outUpY, float& outUpZ) noexcept
{
	constexpr float DegToRad = std::numbers::pi_v<float> / 180.0f;
	const float rx = rxDeg * DegToRad;
	const float ry = ryDeg * DegToRad;
	const float rz = rzDeg * DegToRad;
	const float cx = std::cos(rx), sx = std::sin(rx);
	const float cy = std::cos(ry), sy = std::sin(ry);
	const float cz = std::cos(rz), sz = std::sin(rz);
	// Col 0 (right):   (cz * cy, sz * cy, -sy)
	// Col 1 (forward): (cz * sy * sx - sz * cx, sz * sy * sx + cz * cx, cy * sx)
	// Col 2 (up):      (cz * sy * cx + sz * sx, sz * sy * cx - cz * sx, cy * cx)
	outRightX = cz * cy;
	outRightY = sz * cy;
	outRightZ = -sy;
	outFwdX = cz * sy * sx - sz * cx;
	outFwdY = sz * sy * sx + cz * cx;
	outFwdZ = cy * sx;
	outUpX = cz * sy * cx + sz * sx;
	outUpY = sz * sy * cx - cz * sx;
	outUpZ = cy * cx;
}

// Deterministic FNV-1a 64-bit hash for OverlayCandidate change detection.
inline uint64_t computeCandidateHash(
	int32_t model, float posX, float posY, float posZ,
	float rightX, float rightY, float rightZ,
	float fwdX, float fwdY, float fwdZ,
	uint8_t materialOverride) noexcept
{
	uint64_t h = 14695981039346656037ull;
	auto mix = [&](uint64_t v) noexcept {
		h ^= v;
		h *= 1099511628211ull;
	};
	auto qPos = [](float v) noexcept -> uint64_t {
		return std::isfinite(v) ? static_cast<uint64_t>(static_cast<int32_t>(std::llround(v * 20.0f))) : 0ull;
	};
	auto qDir = [](float v) noexcept -> uint64_t {
		return std::isfinite(v) ? static_cast<uint64_t>(static_cast<int32_t>(std::llround(v * 100.0f))) : 0ull;
	};
	mix(static_cast<uint32_t>(model));
	mix(qPos(posX));
	mix(qPos(posY));
	mix(qPos(posZ));
	mix(qDir(rightX));
	mix(qDir(rightY));
	mix(qDir(rightZ));
	mix(qDir(fwdX));
	mix(qDir(fwdY));
	mix(qDir(fwdZ));
	mix(materialOverride);
	return h;
}

// Per-model compact 2.5D collision footprint (extracted once per modelId).
struct LocalTri25D
{
	float x0 = 0.0f, y0 = 0.0f, z0 = 0.0f;
	float x1 = 0.0f, y1 = 0.0f, z1 = 0.0f;
	float x2 = 0.0f, y2 = 0.0f, z2 = 0.0f;
	SurfaceClass surface = SurfaceClass::Empty; // Tier 1 (Empty -> defer to Tier 2/3)
	bool isBoxFace = false;                     // Outward-oriented box face: test worldNz > 0.45
};

struct ModelColFootprint
{
	bool valid = false;
	bool ignored = false;
	bool hasExplicitNameSurface = false;
	bool allFacesStored = false;
	SurfaceClass fallbackSurface = SurfaceClass::Empty; // Tier 3 result
	float minX = 0.0f, maxX = 0.0f;
	float minY = 0.0f, maxY = 0.0f;
	float minZ = 0.0f, maxZ = 0.0f;
	float localUpwardArea = 0.0f;
	std::vector<LocalTri25D> tris;
};

// Returns true when colModel has populated collision geometry (boxes or triangles).
inline bool hasPopulatedColData(const GtaColModel* col) noexcept
{
	if (!col || !col->colData)
		return false;
	const auto* data = reinterpret_cast<const GtaColData*>(col->colData);
	return data->numBoxes > 0 || data->numTriangles > 0;
}

// Tier 3 classification from model name & local bounds/upwardArea.
inline SurfaceClass classifyModelNameAndGeom(
	const float boundMin[3], const float boundMax[3], float upwardArea, std::string_view assetNameLower,
	bool* outExplicitName = nullptr) noexcept
{
	if (outExplicitName)
		*outExplicitName = false;
	if (!boundMin || !boundMax)
		return SurfaceClass::Empty;
	for (int i = 0; i < 3; ++i)
		if (!std::isfinite(boundMin[i]) || !std::isfinite(boundMax[i]) || boundMax[i] < boundMin[i])
			return SurfaceClass::Empty;

	if (detail::hasClutterExclusionToken(assetNameLower))
		return SurfaceClass::Empty;

	const float width = boundMax[0] - boundMin[0];
	const float length = boundMax[1] - boundMin[1];
	const float height = boundMax[2] - boundMin[2];
	const float area = width * length;
	const float maxDim = std::max(width, length);
	const float minDim = std::max(0.01f, std::min(width, length));

	if (maxDim > 1000.0f || height > 1000.0f)
		return SurfaceClass::Empty;

	if (detail::hasRoadToken(assetNameLower))
	{
		if (outExplicitName)
			*outExplicitName = true;
		return SurfaceClass::Road;
	}
	if (detail::hasTerrainToken(assetNameLower))
	{
		if (outExplicitName)
			*outExplicitName = true;
		if (detail::containsTokenCI(assetNameLower, "sand")
			|| detail::containsTokenCI(assetNameLower, "beach")
			|| detail::containsTokenCI(assetNameLower, "desert"))
			return SurfaceClass::Sand;
		if (detail::containsTokenCI(assetNameLower, "rock")
			|| detail::containsTokenCI(assetNameLower, "cliff")
			|| detail::containsTokenCI(assetNameLower, "mount")
			|| detail::containsTokenCI(assetNameLower, "mtn")
			|| detail::containsTokenCI(assetNameLower, "canyon")
			|| detail::containsTokenCI(assetNameLower, "mesa")
			|| detail::containsTokenCI(assetNameLower, "ridge"))
			return SurfaceClass::Rock;
		if (detail::containsTokenCI(assetNameLower, "dirt"))
			return SurfaceClass::Dirt;
		if (detail::containsTokenCI(assetNameLower, "plaza"))
			return SurfaceClass::Pavement;
		return SurfaceClass::Grass;
	}

	// Geometry fallback: flat walkable slabs become Pavement, NEVER Building.
	if (height <= 4.0f && upwardArea >= 12.0f && area < 200.0f)
		return SurfaceClass::Pavement;
	if (area >= 200.0f && upwardArea >= 80.0f && height <= std::max(12.0f, 0.35f * minDim))
		return SurfaceClass::Grass;
	if (height > 4.0f && area >= 20.0f)
		return SurfaceClass::Building;

	return SurfaceClass::Empty;
}

namespace detail
{
	inline void appendBoxFace(std::vector<LocalTri25D>& out,
		float ax, float ay, float az, float bx, float by, float bz,
		float cx, float cy, float cz, float dx, float dy, float dz,
		SurfaceClass surf)
	{
		out.push_back(LocalTri25D { ax, ay, az, bx, by, bz, cx, cy, cz, surf, true });
		out.push_back(LocalTri25D { ax, ay, az, cx, cy, cz, dx, dy, dz, surf, true });
	}
} // namespace detail

// Extracts cached 2.5D collision triangles & Tier 3 fallback surface from a GtaColModel.
inline ModelColFootprint extractModelColFootprint(
	const GtaColModel* col, std::string_view assetNameLower)
{
	ModelColFootprint fp;
	if (!hasPopulatedColData(col))
	{
		fp.ignored = true;
		return fp;
	}

	for (int i = 0; i < 3; ++i)
	{
		if (!std::isfinite(col->boundMin[i]) || !std::isfinite(col->boundMax[i])
			|| col->boundMax[i] < col->boundMin[i])
		{
			fp.ignored = true;
			return fp;
		}
	}

	if (detail::hasClutterExclusionToken(assetNameLower))
	{
		fp.ignored = true;
		return fp;
	}

	const float width = col->boundMax[0] - col->boundMin[0];
	const float length = col->boundMax[1] - col->boundMin[1];
	const float height = col->boundMax[2] - col->boundMin[2];
	const float maxXY = std::max(width, length);
	const float minXY = std::min(width, length);
	const float areaXY = width * length;
	const float max3D = std::max({ width, length, height });
	const float maxFaceArea = std::max({ areaXY, width * height, length * height });

	if (max3D > 1000.0f || max3D < 2.0f || maxFaceArea < 3.5f)
	{
		fp.ignored = true;
		return fp;
	}

	const auto* data = reinterpret_cast<const GtaColData*>(col->colData);
	const size_t totalFaces = static_cast<size_t>(data->numBoxes) * 6u + static_cast<size_t>(data->numTriangles);
	const bool keepAllFaces = (totalFaces <= kSmallMeshFaceThreshold);

	// For large meshes that cannot be rotated-flat SA-MP wall slabs, enforce local XY bounds early.
	if (!keepAllFaces && (maxXY < 2.0f || areaXY < 3.5f))
	{
		fp.ignored = true;
		return fp;
	}

	fp.minX = col->boundMin[0];
	fp.maxX = col->boundMax[0];
	fp.minY = col->boundMin[1];
	fp.maxY = col->boundMax[1];
	fp.minZ = col->boundMin[2];
	fp.maxZ = col->boundMax[2];
	fp.allFacesStored = keepAllFaces;

	float upwardArea = 0.0f;

	if (data->boxes && data->numBoxes > 0)
	{
		for (uint16_t i = 0; i < data->numBoxes; ++i)
		{
			const GtaColBox& b = data->boxes[i];
			if (isPropRejectedSurface(b.material))
				continue;
			const float dx = b.max[0] - b.min[0];
			const float dy = b.max[1] - b.min[1];
			const float dz = b.max[2] - b.min[2];
			if (!std::isfinite(dx) || !std::isfinite(dy) || !std::isfinite(dz)
				|| dx < 0.0f || dy < 0.0f || dz < 0.0f)
				continue;

			const SurfaceClass s = classifySurfaceType(b.material);
			const float x0 = b.min[0], x1 = b.max[0];
			const float y0 = b.min[1], y1 = b.max[1];
			const float z0 = b.min[2], z1 = b.max[2];

			if (dx * dy >= 0.25f)
			{
				upwardArea += dx * dy;
				// +Z top face
				detail::appendBoxFace(fp.tris, x0, y0, z1, x1, y0, z1, x1, y1, z1, x0, y1, z1, s);
			}

			if (keepAllFaces)
			{
				// -Z bottom face
				if (dx * dy >= 0.25f)
					detail::appendBoxFace(fp.tris, x0, y0, z0, x0, y1, z0, x1, y1, z0, x1, y0, z0, s);
				// +Y north face
				if (dx * dz >= 0.25f)
					detail::appendBoxFace(fp.tris, x0, y1, z0, x0, y1, z1, x1, y1, z1, x1, y1, z0, s);
				// -Y south face
				if (dx * dz >= 0.25f)
					detail::appendBoxFace(fp.tris, x0, y0, z0, x1, y0, z0, x1, y0, z1, x0, y0, z1, s);
				// +X east face
				if (dy * dz >= 0.25f)
					detail::appendBoxFace(fp.tris, x1, y0, z0, x1, y1, z0, x1, y1, z1, x1, y0, z1, s);
				// -X west face
				if (dy * dz >= 0.25f)
					detail::appendBoxFace(fp.tris, x0, y0, z0, x0, y0, z1, x0, y1, z1, x0, y1, z0, s);
			}
		}
	}

	struct RankedTri
	{
		LocalTri25D tri;
		float area2D = 0.0f;
	};
	std::vector<RankedTri> meshTris;

	if (data->tris && data->vertices && data->numTriangles > 0)
	{
		const size_t triCount = std::min<size_t>(data->numTriangles, 16384u);
		meshTris.reserve(std::min<size_t>(triCount, kMaxTrisPerModel));

		for (size_t i = 0; i < triCount; ++i)
		{
			const GtaColTriangle& t = data->tris[i];
			if (t.a >= 65536u || t.b >= 65536u || t.c >= 65536u)
				continue;
			if (isPropRejectedSurface(t.material))
				continue;

			const GtaColVertex& va = data->vertices[t.a];
			const GtaColVertex& vb = data->vertices[t.b];
			const GtaColVertex& vc = data->vertices[t.c];
			const float e1x = vb.x - va.x;
			const float e1y = vb.y - va.y;
			const float e1z = vb.z - va.z;
			const float e2x = vc.x - va.x;
			const float e2y = vc.y - va.y;
			const float e2z = vc.z - va.z;
			const float nx = e1y * e2z - e1z * e2y;
			const float ny = e1z * e2x - e1x * e2z;
			const float nz = e1x * e2y - e1y * e2x;
			const float lenSq = nx * nx + ny * ny + nz * nz;
			if (!std::isfinite(lenSq) || lenSq <= 1e-8f)
				continue;
			const float len = std::sqrt(lenSq);
			const float area3D = 0.5f * len;
			const float area2D = 0.5f * std::fabs(nz);
			const bool isUpward = (std::fabs(nz) / len > 0.45f);

			if (isUpward)
				upwardArea += area3D;

			if (!keepAllFaces)
			{
				if (!isUpward || area2D < 0.20f)
					continue;
			}
			else if (area3D < 0.20f)
			{
				continue;
			}

			meshTris.push_back(RankedTri {
				LocalTri25D {
					va.x, va.y, va.z,
					vb.x, vb.y, vb.z,
					vc.x, vc.y, vc.z,
					classifySurfaceType(t.material),
					false,
				},
				keepAllFaces ? area3D : area2D,
			});
		}
	}

	if (meshTris.size() > kMaxTrisPerModel)
	{
		// Prefer triangles >= 1.0 m^2 when capping huge meshes, then keep top 512 by area.
		std::vector<RankedTri> filtered;
		filtered.reserve(meshTris.size());
		for (const RankedTri& rt : meshTris)
			if (rt.area2D >= 1.0f)
				filtered.push_back(rt);
		if (filtered.size() >= kMaxTrisPerModel)
			meshTris = std::move(filtered);

		if (meshTris.size() > kMaxTrisPerModel)
		{
			std::nth_element(meshTris.begin(), meshTris.begin() + kMaxTrisPerModel, meshTris.end(),
				[](const RankedTri& a, const RankedTri& b) { return a.area2D > b.area2D; });
			meshTris.resize(kMaxTrisPerModel);
		}
	}

	for (const RankedTri& rt : meshTris)
		fp.tris.push_back(rt.tri);

	if (fp.tris.empty())
	{
		fp.ignored = true;
		return fp;
	}

	// Reject thin vertical-only large meshes (small meshes <= 64 faces defer to world-space check
	// so vertical walls rotated rx=90 deg into horizontal roads are preserved).
	if (!keepAllFaces && upwardArea < 4.0f && height > 2.0f && minXY < 1.5f)
	{
		fp.ignored = true;
		fp.tris.clear();
		return fp;
	}

	fp.localUpwardArea = upwardArea;
	fp.fallbackSurface = classifyModelNameAndGeom(
		col->boundMin, col->boundMax, upwardArea, assetNameLower, &fp.hasExplicitNameSurface);
	fp.valid = true;
	return fp;
}

// Permanently empty CColData models (numBoxes == 0 && numTriangles == 0) are non-collidable
// decorative scatter/foliage clusters (e.g. rock groups), LOD shells, or visual-only props.
// Never synthesize an opaque AABB top-face quad from their bounds — doing so fabricates giant
// solid blocks at Z = boundMax.z that bury real collidable roads and terrain underneath.
inline ModelColFootprint classifyEmptyColFallback(const GtaColModel*, std::string_view) noexcept
{
	ModelColFootprint fp;
	fp.ignored = true;
	return fp;
}

// Sparse tile coordinates & Z-band bucketing.
struct TileKey
{
	int16_t tx = 0;
	int16_t ty = 0;
	int16_t zBand = 0;

	bool operator==(const TileKey& o) const noexcept = default;
};

struct TileKeyHash
{
	size_t operator()(const TileKey& k) const noexcept
	{
		uint64_t h = 14695981039346656037ull;
		auto mix = [&](uint64_t v) noexcept {
			h ^= v;
			h *= 1099511628211ull;
		};
		mix(static_cast<uint16_t>(k.tx));
		mix(static_cast<uint16_t>(k.ty));
		mix(static_cast<uint16_t>(k.zBand));
		return static_cast<size_t>(h);
	}
};

inline int16_t worldToTileCoord(float worldCoord) noexcept
{
	if (!std::isfinite(worldCoord))
		return 0;
	const double v = std::floor(static_cast<double>(worldCoord) / static_cast<double>(kTileWorldSize));
	return static_cast<int16_t>(std::clamp(v, -32000.0, 32000.0));
}

inline int16_t computeTileZBand(float playerZ) noexcept
{
	if (!std::isfinite(playerZ) || playerZ <= 150.0f)
		return 0;
	const double b = std::floor(static_cast<double>(playerZ) / 100.0);
	return static_cast<int16_t>(std::clamp(b, 1.0, 300.0));
}

inline bool isZIntervalInTileBand(float worldMinZ, float worldMaxZ, int16_t zBand) noexcept
{
	if (!std::isfinite(worldMinZ) || !std::isfinite(worldMaxZ))
		return false;
	if (worldMinZ > worldMaxZ)
		std::swap(worldMinZ, worldMaxZ);
	if (zBand == 0)
		return worldMinZ <= 120.0f && worldMaxZ >= kWaterClipEpsilon;
	const float center = static_cast<float>(zBand) * 100.0f;
	return worldMinZ <= (center + 60.0f) && worldMaxZ >= (center - 60.0f);
}

struct ClipVert3D
{
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;
};

// Exact Sutherland-Hodgman triangle clipping against half-space z >= planeZ.
// Writes 0, 1, or 2 triangles (0, 3, or 6 vertices) into outTris and returns triangle count.
inline int clipTriangleAboveZ(
	const ClipVert3D& v0, const ClipVert3D& v1, const ClipVert3D& v2,
	float planeZ, ClipVert3D outTris[6]) noexcept
{
	const bool in0 = (v0.z >= planeZ);
	const bool in1 = (v1.z >= planeZ);
	const bool in2 = (v2.z >= planeZ);
	if (in0 && in1 && in2)
	{
		outTris[0] = v0;
		outTris[1] = v1;
		outTris[2] = v2;
		return 1;
	}
	if (!in0 && !in1 && !in2)
		return 0;

	const ClipVert3D inPoly[3] = { v0, v1, v2 };
	ClipVert3D outPoly[4] {};
	int outCount = 0;

	auto lerpToPlane = [planeZ](const ClipVert3D& a, const ClipVert3D& b) noexcept -> ClipVert3D {
		const float dz = b.z - a.z;
		const float t = (std::fabs(dz) > 1e-7f) ? std::clamp((planeZ - a.z) / dz, 0.0f, 1.0f) : 0.0f;
		return ClipVert3D {
			a.x + t * (b.x - a.x),
			a.y + t * (b.y - a.y),
			planeZ,
		};
	};

	for (int i = 0; i < 3; ++i)
	{
		const ClipVert3D& cur = inPoly[i];
		const ClipVert3D& nxt = inPoly[(i + 1) % 3];
		const bool curIn = (cur.z >= planeZ);
		const bool nxtIn = (nxt.z >= planeZ);

		if (curIn && nxtIn)
		{
			outPoly[outCount++] = nxt;
		}
		else if (curIn && !nxtIn)
		{
			outPoly[outCount++] = lerpToPlane(cur, nxt);
		}
		else if (!curIn && nxtIn)
		{
			outPoly[outCount++] = lerpToPlane(cur, nxt);
			outPoly[outCount++] = nxt;
		}
	}

	if (outCount == 3)
	{
		outTris[0] = outPoly[0];
		outTris[1] = outPoly[1];
		outTris[2] = outPoly[2];
		return 1;
	}
	if (outCount == 4)
	{
		outTris[0] = outPoly[0];
		outTris[1] = outPoly[1];
		outTris[2] = outPoly[2];
		outTris[3] = outPoly[0];
		outTris[4] = outPoly[2];
		outTris[5] = outPoly[3];
		return 2;
	}
	return 0;
}

// World-space transform parameters for rasterizing one object into a TileBuffer.
struct RasterTransform
{
	float posX = 0.0f, posY = 0.0f, posZ = 0.0f;
	float rightX = 1.0f, rightY = 0.0f, rightZ = 0.0f;
	float fwdX = 0.0f, fwdY = 1.0f, fwdZ = 0.0f;
	float upX = 0.0f, upY = 0.0f, upZ = 1.0f;
};

inline void computeWorldBounds(const ModelColFootprint& fp, const RasterTransform& xf,
	float& outMinX, float& outMaxX, float& outMinY, float& outMaxY, float& outMinZ, float& outMaxZ) noexcept
{
	const float cx = 0.5f * (fp.minX + fp.maxX);
	const float cy = 0.5f * (fp.minY + fp.maxY);
	const float cz = 0.5f * (fp.minZ + fp.maxZ);
	const float ex = 0.5f * (fp.maxX - fp.minX);
	const float ey = 0.5f * (fp.maxY - fp.minY);
	const float ez = 0.5f * (fp.maxZ - fp.minZ);

	const float wcx = xf.posX + xf.rightX * cx + xf.fwdX * cy + xf.upX * cz;
	const float wcy = xf.posY + xf.rightY * cx + xf.fwdY * cy + xf.upY * cz;
	const float wcz = xf.posZ + xf.rightZ * cx + xf.fwdZ * cy + xf.upZ * cz;

	const float wex = std::fabs(xf.rightX) * ex + std::fabs(xf.fwdX) * ey + std::fabs(xf.upX) * ez;
	const float wey = std::fabs(xf.rightY) * ex + std::fabs(xf.fwdY) * ey + std::fabs(xf.upY) * ez;
	const float wez = std::fabs(xf.rightZ) * ex + std::fabs(xf.fwdZ) * ey + std::fabs(xf.upZ) * ez;

	outMinX = wcx - wex;
	outMaxX = wcx + wex;
	outMinY = wcy - wey;
	outMaxY = wcy + wey;
	outMinZ = wcz - wez;
	outMaxZ = wcz + wez;
}

// 126x126 per-tile Z-buffered surface rasterizer + 4-neighbor crisp outline + 1 px gutter baker.
struct TileBuffer
{
	std::array<uint8_t, kTilePixels> surface {};
	std::array<int16_t, kTilePixels> maxZ {};

	TileBuffer() noexcept { clear(); }

	void clear() noexcept
	{
		surface.fill(static_cast<uint8_t>(SurfaceClass::Empty));
		maxZ.fill(INT16_MIN);
	}

	bool hasAnyNonEmpty() const noexcept
	{
		for (uint8_t s : surface)
			if (s != static_cast<uint8_t>(SurfaceClass::Empty))
				return true;
		return false;
	}

	// Half-space scanline triangle rasterizer with 0.1 m quantized Z-buffer,
	// optional exact water-plane clipping (Sutherland-Hodgman z >= minClipZ),
	// and coplanar surface-priority tie-breaking.
	void rasterizeTriangleRaw(
		float wx0, float wy0, float wz0,
		float wx1, float wy1, float wz1,
		float wx2, float wy2, float wz2,
		float tileMinX, float tileMaxY,
		SurfaceClass surf,
		float minClipZ) noexcept
	{
		constexpr float InvMpp = 1.0f / kTileMetersPerPixel; // 0.5 px/m
		float x0 = (wx0 - tileMinX) * InvMpp;
		float y0 = (tileMaxY - wy0) * InvMpp;
		float x1 = (wx1 - tileMinX) * InvMpp;
		float y1 = (tileMaxY - wy1) * InvMpp;
		float x2 = (wx2 - tileMinX) * InvMpp;
		float y2 = (tileMaxY - wy2) * InvMpp;

		auto edgeFn = [](float ax, float ay, float bx, float by, float cx, float cy) noexcept {
			return (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
		};

		float area = edgeFn(x0, y0, x1, y1, x2, y2);
		if (!std::isfinite(area) || std::fabs(area) < 1e-6f)
			return;
		if (area < 0.0f)
		{
			std::swap(x1, x2);
			std::swap(y1, y2);
			std::swap(wz1, wz2);
			area = -area;
		}
		const float invArea = 1.0f / area;

		// Clamp in floating-point before int conversion to avoid UB on huge coordinates.
		const float fMinPx = std::floor(std::min({ x0, x1, x2 }));
		const float fMaxPx = std::ceil(std::max({ x0, x1, x2 }));
		const float fMinPy = std::floor(std::min({ y0, y1, y2 }));
		const float fMaxPy = std::ceil(std::max({ y0, y1, y2 }));
		constexpr float kMaxPxF = static_cast<float>(kTileInnerSize - 1);
		if (!std::isfinite(fMinPx) || !std::isfinite(fMaxPx) || !std::isfinite(fMinPy) || !std::isfinite(fMaxPy)
			|| fMaxPx < 0.0f || fMinPx > kMaxPxF || fMaxPy < 0.0f || fMinPy > kMaxPxF)
			return;

		const int minPx = static_cast<int>(std::clamp(fMinPx, 0.0f, kMaxPxF));
		const int maxPx = static_cast<int>(std::clamp(fMaxPx, 0.0f, kMaxPxF));
		const int minPy = static_cast<int>(std::clamp(fMinPy, 0.0f, kMaxPxF));
		const int maxPy = static_cast<int>(std::clamp(fMaxPy, 0.0f, kMaxPxF));
		if (minPx > maxPx || minPy > maxPy)
			return;

		const uint8_t newSurf = static_cast<uint8_t>(surf);
		const uint8_t newPrio = surfacePriority(surf);
		const bool newIsRoad = (surf == SurfaceClass::Road || surf == SurfaceClass::DirtRoad);
		const bool enforceMinZ = (minClipZ > -1e20f);

		auto isTerrainLike = [](SurfaceClass s) noexcept {
			return s == SurfaceClass::Grass || s == SurfaceClass::Forest || s == SurfaceClass::Sand
				|| s == SurfaceClass::Dirt || s == SurfaceClass::Rock || s == SurfaceClass::Pavement;
		};

		for (int py = minPy; py <= maxPy; ++py)
		{
			const float sampleY = static_cast<float>(py) + 0.5f;
			const int rowOff = py * kTileInnerSize;
			for (int px = minPx; px <= maxPx; ++px)
			{
				const float sampleX = static_cast<float>(px) + 0.5f;
				const float w0 = edgeFn(x1, y1, x2, y2, sampleX, sampleY);
				if (w0 < -1e-4f)
					continue;
				const float w1 = edgeFn(x2, y2, x0, y0, sampleX, sampleY);
				if (w1 < -1e-4f)
					continue;
				const float w2 = edgeFn(x0, y0, x1, y1, sampleX, sampleY);
				if (w2 < -1e-4f)
					continue;

				const float b0 = w0 * invArea;
				const float b1 = w1 * invArea;
				const float b2 = 1.0f - b0 - b1;
				const float wz = b0 * wz0 + b1 * wz1 + b2 * wz2;
				if (!std::isfinite(wz))
					continue;
				if (enforceMinZ && wz < minClipZ)
					continue;
				const double zClamped = std::clamp(static_cast<double>(wz) * 10.0, -32767.0, 32767.0);
				const int16_t zq = static_cast<int16_t>(std::lround(zClamped));

				const int idx = rowOff + px;
				const int16_t curZ = maxZ[static_cast<size_t>(idx)];
				if (curZ == INT16_MIN)
				{
					maxZ[static_cast<size_t>(idx)] = zq;
					surface[static_cast<size_t>(idx)] = newSurf;
					continue;
				}
				const SurfaceClass curSurf = static_cast<SurfaceClass>(surface[static_cast<size_t>(idx)]);
				const bool curIsRoad = (curSurf == SurfaceClass::Road || curSurf == SurfaceClass::DirtRoad);
				// Widen coplanar tie-break to +-0.5 m when a road meets terrain so uneven custom
				// terrain meshes do not chew bites out of roads, while keeping +-0.2 m elsewhere.
				const int32_t tol = ((newIsRoad && isTerrainLike(curSurf)) || (curIsRoad && isTerrainLike(surf))) ? 5 : 2;
				const int32_t dz = static_cast<int32_t>(zq) - static_cast<int32_t>(curZ);
				if (dz > tol)
				{
					maxZ[static_cast<size_t>(idx)] = zq;
					surface[static_cast<size_t>(idx)] = newSurf;
				}
				else if (std::abs(dz) <= tol)
				{
					const uint8_t curPrio = surfacePriority(curSurf);
					if (newPrio > curPrio)
					{
						surface[static_cast<size_t>(idx)] = newSurf;
						if (zq > curZ)
							maxZ[static_cast<size_t>(idx)] = zq;
					}
				}
			}
		}
	}

	void rasterizeTriangle(
		float wx0, float wy0, float wz0,
		float wx1, float wy1, float wz1,
		float wx2, float wy2, float wz2,
		float tileMinX, float tileMaxY,
		SurfaceClass surf,
		float minClipZ = kWaterClipEpsilon) noexcept
	{
		if (surf == SurfaceClass::Empty)
			return;
		if (!std::isfinite(wx0) || !std::isfinite(wy0) || !std::isfinite(wz0)
			|| !std::isfinite(wx1) || !std::isfinite(wy1) || !std::isfinite(wz1)
			|| !std::isfinite(wx2) || !std::isfinite(wy2) || !std::isfinite(wz2)
			|| !std::isfinite(tileMinX) || !std::isfinite(tileMaxY))
			return;

		if (minClipZ > -1e20f)
		{
			ClipVert3D clipped[6] {};
			const int triCount = clipTriangleAboveZ(
				ClipVert3D { wx0, wy0, wz0 },
				ClipVert3D { wx1, wy1, wz1 },
				ClipVert3D { wx2, wy2, wz2 },
				minClipZ, clipped);
			for (int i = 0; i < triCount; ++i)
			{
				const ClipVert3D& a = clipped[i * 3 + 0];
				const ClipVert3D& b = clipped[i * 3 + 1];
				const ClipVert3D& c = clipped[i * 3 + 2];
				rasterizeTriangleRaw(a.x, a.y, a.z, b.x, b.y, b.z, c.x, c.y, c.z,
					tileMinX, tileMaxY, surf, minClipZ);
			}
			return;
		}

		rasterizeTriangleRaw(wx0, wy0, wz0, wx1, wy1, wz1, wx2, wy2, wz2,
			tileMinX, tileMaxY, surf, minClipZ);
	}

	// Rasterizes a full cached ModelColFootprint into this tile using full 3D basis + 3-tier classification.
	void rasterizeFootprint(
		const ModelColFootprint& fp, const RasterTransform& xf,
		SurfaceClass materialOverride, int16_t tx, int16_t ty, int16_t zBand) noexcept
	{
		if (!fp.valid || fp.ignored || fp.tris.empty())
			return;

		float wMinX = 0.0f, wMaxX = 0.0f, wMinY = 0.0f, wMaxY = 0.0f, wMinZ = 0.0f, wMaxZ = 0.0f;
		computeWorldBounds(fp, xf, wMinX, wMaxX, wMinY, wMaxY, wMinZ, wMaxZ);

		const float tileMinX = static_cast<float>(tx) * kTileWorldSize;
		const float tileMaxX = tileMinX + kTileWorldSize;
		const float tileMinY = static_cast<float>(ty) * kTileWorldSize;
		const float tileMaxY = tileMinY + kTileWorldSize;

		if (wMaxX < tileMinX || wMinX > tileMaxX || wMaxY < tileMinY || wMinY > tileMaxY)
			return;
		if (!isZIntervalInTileBand(wMinZ, wMaxZ, zBand))
			return;

		const float wWidth = wMaxX - wMinX;
		const float wLength = wMaxY - wMinY;
		const float wHeight = wMaxZ - wMinZ;
		const float wArea = wWidth * wLength;
		const float wMinDim = std::min(wWidth, wLength);

		// World-space thin vertical clutter rejection (kills upright thin walls/fences while allowing flat-rotated slabs).
		if (!fp.hasExplicitNameSurface && materialOverride == SurfaceClass::Empty
			&& wHeight > 2.0f && wMinDim < 1.5f && wArea < 4.0f)
			return;

		// Re-evaluate Tier 3 geometry fallback in world space for tilted/flat-rotated models (e.g. wall rotated rx=90).
		SurfaceClass tier3 = fp.fallbackSurface;
		if (!fp.hasExplicitNameSurface && std::fabs(xf.upZ) < 0.7f)
		{
			if (wHeight <= 4.0f && wArea >= 12.0f && wArea <= 400.0f)
				tier3 = SurfaceClass::Pavement;
			else if (wArea > 400.0f && wHeight <= std::max(12.0f, 0.35f * std::max(0.01f, wMinDim)))
				tier3 = SurfaceClass::Grass;
			else if (wHeight > 4.0f && wArea >= 20.0f)
				tier3 = SurfaceClass::Building;
			else
				tier3 = SurfaceClass::Empty;
		}

		for (const LocalTri25D& t : fp.tris)
		{
			const float wx0 = xf.posX + xf.rightX * t.x0 + xf.fwdX * t.y0 + xf.upX * t.z0;
			const float wy0 = xf.posY + xf.rightY * t.x0 + xf.fwdY * t.y0 + xf.upY * t.z0;
			const float wz0 = xf.posZ + xf.rightZ * t.x0 + xf.fwdZ * t.y0 + xf.upZ * t.z0;

			const float wx1 = xf.posX + xf.rightX * t.x1 + xf.fwdX * t.y1 + xf.upX * t.z1;
			const float wy1 = xf.posY + xf.rightY * t.x1 + xf.fwdY * t.y1 + xf.upY * t.z1;
			const float wz1 = xf.posZ + xf.rightZ * t.x1 + xf.fwdZ * t.y1 + xf.upZ * t.z1;

			const float wx2 = xf.posX + xf.rightX * t.x2 + xf.fwdX * t.y2 + xf.upX * t.z2;
			const float wy2 = xf.posY + xf.rightY * t.x2 + xf.fwdY * t.y2 + xf.upY * t.z2;
			const float wz2 = xf.posZ + xf.rightZ * t.x2 + xf.fwdZ * t.y2 + xf.upZ * t.z2;

			const float e1x = wx1 - wx0, e1y = wy1 - wy0, e1z = wz1 - wz0;
			const float e2x = wx2 - wx0, e2y = wy2 - wy0, e2z = wz2 - wz0;
			const float nx = e1y * e2z - e1z * e2y;
			const float ny = e1z * e2x - e1x * e2z;
			const float nz = e1x * e2y - e1y * e2x;
			const float lenSq = nx * nx + ny * ny + nz * nz;
			if (!std::isfinite(lenSq) || lenSq <= 1e-8f)
				continue;
			const float invLen = 1.0f / std::sqrt(lenSq);
			const float nzNorm = nz * invLen;
			if (t.isBoxFace)
			{
				if (nzNorm <= 0.45f)
					continue;
			}
			else if (std::fabs(nzNorm) <= 0.45f)
			{
				continue;
			}

			const SurfaceClass surf = resolveSurfaceClass(t.surface, materialOverride, tier3);
			if (surf == SurfaceClass::Empty)
				continue;

			const float minClipZ = (zBand == 0) ? kWaterClipEpsilon : -std::numeric_limits<float>::infinity();
			rasterizeTriangle(wx0, wy0, wz0, wx1, wy1, wz1, wx2, wy2, wz2, tileMinX, tileMaxY, surf, minClipZ);
		}
	}

	// Fast O(pixels) morphological cleanup run once per dirty tile bake:
	// 1. Fills 1 px Empty pinholes surrounded by >= 3 land/road cardinal neighbors (eliminates tile/mesh cracks).
	// 2. Removes isolated 1 px speckles (and tiny 2 px debris clusters floating in Empty ocean) while
	//    preserving linear roads/bridges and tile-boundary pixels for seamless cross-tile continuity.
	void cleanSurface()
	{
		thread_local std::vector<uint8_t> tmp;
		tmp.assign(surface.begin(), surface.end());

		auto at = [](const uint8_t* buf, int x, int y) noexcept -> uint8_t {
			return buf[static_cast<size_t>(y * kTileInnerSize + x)];
		};

		// Pass 1: Close 1 px Empty pinholes surrounded by >= 3 non-Empty cardinal neighbors.
		for (int y = 1; y < kTileInnerSize - 1; ++y)
		{
			for (int x = 1; x < kTileInnerSize - 1; ++x)
			{
				const size_t idx = static_cast<size_t>(y * kTileInnerSize + x);
				if (surface[idx] != static_cast<uint8_t>(SurfaceClass::Empty))
					continue;
				const uint8_t n[4] = {
					at(surface.data(), x - 1, y),
					at(surface.data(), x + 1, y),
					at(surface.data(), x, y - 1),
					at(surface.data(), x, y + 1),
				};
				int nonEmpty = 0;
				uint8_t bestSurf = 0;
				int bestCount = 0;
				for (int i = 0; i < 4; ++i)
				{
					if (n[i] == static_cast<uint8_t>(SurfaceClass::Empty))
						continue;
					++nonEmpty;
					int cnt = 0;
					for (int j = 0; j < 4; ++j)
						if (n[j] == n[i])
							++cnt;
					if (cnt > bestCount
						|| (cnt == bestCount
							&& surfacePriority(static_cast<SurfaceClass>(n[i]))
								> surfacePriority(static_cast<SurfaceClass>(bestSurf))))
					{
						bestCount = cnt;
						bestSurf = n[i];
					}
				}
				if (nonEmpty >= 3 && bestSurf != 0)
					tmp[idx] = bestSurf;
			}
		}

		// Pass 2: Despeckle isolated 1 px dots (and tiny 2 px non-road debris floating in Empty ocean).
		std::memcpy(surface.data(), tmp.data(), static_cast<size_t>(kTilePixels));
		for (int y = 1; y < kTileInnerSize - 1; ++y)
		{
			for (int x = 1; x < kTileInnerSize - 1; ++x)
			{
				const size_t idx = static_cast<size_t>(y * kTileInnerSize + x);
				const uint8_t s = tmp[idx];
				if (s == static_cast<uint8_t>(SurfaceClass::Empty))
					continue;
				const SurfaceClass sc = static_cast<SurfaceClass>(s);
				const bool isRoad = (sc == SurfaceClass::Road || sc == SurfaceClass::DirtRoad);

				const uint8_t n[4] = {
					at(tmp.data(), x - 1, y),
					at(tmp.data(), x + 1, y),
					at(tmp.data(), x, y - 1),
					at(tmp.data(), x, y + 1),
				};
				int sameCard = 0;
				int nonEmptyCard = 0;
				for (int i = 0; i < 4; ++i)
				{
					if (n[i] == s)
						++sameCard;
					if (n[i] != static_cast<uint8_t>(SurfaceClass::Empty))
						++nonEmptyCard;
				}

				if (sameCard == 0)
				{
					// Isolated 1 px dot: replace with majority of 4 cardinal neighbors (Empty if in ocean).
					uint8_t bestSurf = static_cast<uint8_t>(SurfaceClass::Empty);
					int bestCount = 0;
					for (int i = 0; i < 4; ++i)
					{
						int cnt = 0;
						for (int j = 0; j < 4; ++j)
							if (n[j] == n[i])
								++cnt;
						if (cnt > bestCount)
						{
							bestCount = cnt;
							bestSurf = n[i];
						}
					}
					surface[idx] = bestSurf;
				}
				else if (!isRoad && nonEmptyCard <= 1)
				{
					// Tiny 2 px non-road debris speckle floating isolated in Empty ocean -> clear.
					int nonEmpty8 = 0;
					for (int dy = -1; dy <= 1; ++dy)
						for (int dx = -1; dx <= 1; ++dx)
							if ((dx != 0 || dy != 0) && at(tmp.data(), x + dx, y + dy) != static_cast<uint8_t>(SurfaceClass::Empty))
								++nonEmpty8;
					if (nonEmpty8 <= 1)
						surface[idx] = static_cast<uint8_t>(SurfaceClass::Empty);
				}
			}
		}
	}

	// 4-neighbor GTA SA outline pass + opaque interior boundary 3x3 Gaussian AA +
	// zero-black-halo A=0 RGB dilation + 1 px replicated gutter.
	void bakeToAtlasSlot(uint32_t* atlasBgra, int atlasStride, int slotX, int slotY) const
	{
		if (!atlasBgra || atlasStride < kTileSlotSize)
			return;
		const int ox = slotX * kTileSlotSize;
		const int oy = slotY * kTileSlotSize;

		auto surfAt = [&](int x, int y) noexcept -> SurfaceClass {
			const int cx = std::clamp(x, 0, kTileInnerSize - 1);
			const int cy = std::clamp(y, 0, kTileInnerSize - 1);
			return static_cast<SurfaceClass>(surface[static_cast<size_t>(cy * kTileInnerSize + cx)]);
		};

		// Pass 1: Shade each inner pixel with exact GTA SA palette fill or 1 px outline into scratch buffer.
		thread_local std::vector<uint32_t> shaded;
		shaded.resize(static_cast<size_t>(kTilePixels));

		for (int y = 0; y < kTileInnerSize; ++y)
		{
			uint32_t* rowOut = shaded.data() + static_cast<size_t>(y * kTileInnerSize);
			for (int x = 0; x < kTileInnerSize; ++x)
			{
				const SurfaceClass s = surfAt(x, y);
				if (s == SurfaceClass::Empty)
				{
					rowOut[x] = 0x00000000u;
					continue;
				}

				const SurfaceClass n0 = surfAt(x - 1, y);
				const SurfaceClass n1 = surfAt(x + 1, y);
				const SurfaceClass n2 = surfAt(x, y - 1);
				const SurfaceClass n3 = surfAt(x, y + 1);

				bool useEdge = false;
				if (s == SurfaceClass::Building)
				{
					const int bldgN = (n0 == SurfaceClass::Building ? 1 : 0)
						+ (n1 == SurfaceClass::Building ? 1 : 0)
						+ (n2 == SurfaceClass::Building ? 1 : 0)
						+ (n3 == SurfaceClass::Building ? 1 : 0);
					// Outline multi-pixel buildings cleanly without turning 1 px structures into dark smudges.
					useEdge = (bldgN >= 1 && bldgN < 4);
				}
				else if (s == SurfaceClass::Road || s == SurfaceClass::DirtRoad)
				{
					auto isRoadLike = [](SurfaceClass n) noexcept {
						return n == SurfaceClass::Road || n == SurfaceClass::DirtRoad;
					};
					useEdge = (!isRoadLike(n0) || !isRoadLike(n1) || !isRoadLike(n2) || !isRoadLike(n3));
				}
				else if (s != SurfaceClass::Water)
				{
					// Terrain / pavement shoreline edge against Empty (ocean BaseMap) only — never internal seams.
					useEdge = (n0 == SurfaceClass::Empty || n1 == SurfaceClass::Empty
						|| n2 == SurfaceClass::Empty || n3 == SurfaceClass::Empty);
				}

				rowOut[x] = useEdge ? paletteEdge(s) : paletteFill(s);
			}
		}

		// Pass 2: Smooth anti-aliasing along opaque interior surface boundaries (e.g. diagonal roads on
		// grass/dirt/pavement, or buildings on pavement). Only opaque neighbors contribute so Empty ocean
		// alpha cutouts (BLEND_Masked) remain razor-crisp, and flat interiors keep exact palette RGB.
		for (int y = 0; y < kTileInnerSize; ++y)
		{
			uint32_t* dstRow = atlasBgra + static_cast<size_t>(oy + 1 + y) * static_cast<size_t>(atlasStride) + (ox + 1);
			const uint32_t* srcRow = shaded.data() + static_cast<size_t>(y * kTileInnerSize);
			for (int x = 0; x < kTileInnerSize; ++x)
			{
				const uint32_t centerPx = srcRow[x];
				if ((centerPx & 0xFF000000u) == 0u)
				{
					dstRow[x] = 0x00000000u;
					continue;
				}

				const uint8_t centerSurf = surface[static_cast<size_t>(y * kTileInnerSize + x)];
				const int dyMin = (y > 0) ? -1 : 0;
				const int dyMax = (y + 1 < kTileInnerSize) ? 1 : 0;
				const int dxMin = (x > 0) ? -1 : 0;
				const int dxMax = (x + 1 < kTileInnerSize) ? 1 : 0;

				bool hasOpaqueInteriorBoundary = false;
				for (int dy = dyMin; dy <= dyMax && !hasOpaqueInteriorBoundary; ++dy)
				{
					const size_t nRowOff = static_cast<size_t>((y + dy) * kTileInnerSize);
					for (int dx = dxMin; dx <= dxMax; ++dx)
					{
						if (dx == 0 && dy == 0)
							continue;
						const uint8_t ns = surface[nRowOff + static_cast<size_t>(x + dx)];
						if (ns != static_cast<uint8_t>(SurfaceClass::Empty) && ns != centerSurf)
						{
							hasOpaqueInteriorBoundary = true;
							break;
						}
					}
				}

				if (!hasOpaqueInteriorBoundary)
				{
					dstRow[x] = centerPx;
					continue;
				}

				// 3x3 Gaussian kernel [1 2 1; 2 4 2; 1 2 1] over opaque neighbors only.
				uint32_t sumB = 0, sumG = 0, sumR = 0, sumW = 0;
				for (int dy = dyMin; dy <= dyMax; ++dy)
				{
					const uint32_t* nRow = shaded.data() + static_cast<size_t>((y + dy) * kTileInnerSize);
					for (int dx = dxMin; dx <= dxMax; ++dx)
					{
						const uint32_t px = nRow[x + dx];
						if ((px & 0xFF000000u) == 0u)
							continue;
						const uint32_t w = (dx == 0 && dy == 0) ? 4u : ((dx == 0 || dy == 0) ? 2u : 1u);
						sumB += (px & 0xFFu) * w;
						sumG += ((px >> 8) & 0xFFu) * w;
						sumR += ((px >> 16) & 0xFFu) * w;
						sumW += w;
					}
				}
				const uint32_t avgB = (sumB + (sumW >> 1)) / sumW;
				const uint32_t avgG = (sumG + (sumW >> 1)) / sumW;
				const uint32_t avgR = (sumR + (sumW >> 1)) / sumW;
				dstRow[x] = 0xFF000000u | (avgR << 16) | (avgG << 8) | avgB;
			}
		}

		// Pass 3: Dilate RGB into transparent (A=0) Empty pixels immediately bordering opaque land/road pixels.
		// UE4 BLEND_Masked samples bilinearly before alpha-test clip: without RGB dilation, transparent
		// black (0x00000000) bleeds a dark staircase halo around every coastline and bridge.
		for (int y = 0; y < kTileInnerSize; ++y)
		{
			uint32_t* dstRow = atlasBgra + static_cast<size_t>(oy + 1 + y) * static_cast<size_t>(atlasStride) + (ox + 1);
			for (int x = 0; x < kTileInnerSize; ++x)
			{
				if ((dstRow[x] & 0xFF000000u) != 0u)
					continue;
				uint32_t sumB = 0, sumG = 0, sumR = 0, count = 0;
				const int dyMin = (y > 0) ? -1 : 0;
				const int dyMax = (y + 1 < kTileInnerSize) ? 1 : 0;
				const int dxMin = (x > 0) ? -1 : 0;
				const int dxMax = (x + 1 < kTileInnerSize) ? 1 : 0;
				for (int dy = dyMin; dy <= dyMax; ++dy)
				{
					const uint32_t* nRow = atlasBgra + static_cast<size_t>(oy + 1 + y + dy) * static_cast<size_t>(atlasStride) + (ox + 1);
					for (int dx = dxMin; dx <= dxMax; ++dx)
					{
						if (dx == 0 && dy == 0)
							continue;
						const uint32_t px = nRow[x + dx];
						if ((px & 0xFF000000u) == 0u)
							continue;
						sumB += (px & 0xFFu);
						sumG += ((px >> 8) & 0xFFu);
						sumR += ((px >> 16) & 0xFFu);
						++count;
					}
				}
				if (count > 0)
				{
					const uint32_t avgB = sumB / count;
					const uint32_t avgG = sumG / count;
					const uint32_t avgR = sumR / count;
					dstRow[x] = (avgR << 16) | (avgG << 8) | avgB; // Alpha remains 0x00!
				}
			}
		}

		// Pass 4: Replicate 1 px top and bottom gutter rows across inner columns [ox+1 .. ox+kTileInnerSize].
		uint32_t* topGutter = atlasBgra + static_cast<size_t>(oy) * static_cast<size_t>(atlasStride) + (ox + 1);
		const uint32_t* firstInner = atlasBgra + static_cast<size_t>(oy + 1) * static_cast<size_t>(atlasStride) + (ox + 1);
		std::memcpy(topGutter, firstInner, static_cast<size_t>(kTileInnerSize) * sizeof(uint32_t));

		uint32_t* botGutter = atlasBgra + static_cast<size_t>(oy + kTileSlotSize - 1) * static_cast<size_t>(atlasStride) + (ox + 1);
		const uint32_t* lastInner = atlasBgra + static_cast<size_t>(oy + kTileInnerSize) * static_cast<size_t>(atlasStride) + (ox + 1);
		std::memcpy(botGutter, lastInner, static_cast<size_t>(kTileInnerSize) * sizeof(uint32_t));

		// Replicate 1 px left and right gutter columns across all kTileSlotSize rows (also fills corners).
		for (int y = 0; y < kTileSlotSize; ++y)
		{
			uint32_t* row = atlasBgra + static_cast<size_t>(oy + y) * static_cast<size_t>(atlasStride) + ox;
			row[0] = row[1];
			row[kTileSlotSize - 1] = row[kTileSlotSize - 2];
		}
	}
};

// Clears a single 128x128 slot in the atlas shadow buffer to transparent (0x00000000).
inline void clearAtlasSlot(uint32_t* atlasBgra, int atlasStride, int slotX, int slotY) noexcept
{
	if (!atlasBgra || atlasStride < kTileSlotSize)
		return;
	const int ox = slotX * kTileSlotSize;
	const int oy = slotY * kTileSlotSize;
	for (int y = 0; y < kTileSlotSize; ++y)
	{
		uint32_t* row = atlasBgra + static_cast<size_t>(oy + y) * static_cast<size_t>(atlasStride) + ox;
		std::memset(row, 0, static_cast<size_t>(kTileSlotSize) * sizeof(uint32_t));
	}
}

// PackBits RLE over 4-bit nibble-packed SurfaceClass array (254*254 = 64516 pixels -> 32258 raw bytes).
inline void encodeTileRle(const std::array<uint8_t, kTilePixels>& surface, std::vector<uint8_t>& out)
{
	thread_local std::vector<uint8_t> packed;
	packed.resize(static_cast<size_t>(kTilePackedBytes));
	for (int i = 0; i < kTilePackedBytes; ++i)
	{
		const uint8_t lo = surface[static_cast<size_t>(i * 2)] & 0x0Fu;
		const uint8_t hi = surface[static_cast<size_t>(i * 2 + 1)] & 0x0Fu;
		packed[static_cast<size_t>(i)] = static_cast<uint8_t>(lo | (hi << 4));
	}

	out.clear();
	out.reserve(4096);

	size_t pos = 0;
	while (pos < kTilePackedBytes)
	{
		// Check for a run of >= 3 identical bytes.
		size_t runLen = 1;
		while (pos + runLen < kTilePackedBytes && runLen < 128 && packed[pos + runLen] == packed[pos])
			++runLen;

		if (runLen >= 3)
		{
			out.push_back(static_cast<uint8_t>(257u - runLen));
			out.push_back(packed[pos]);
			pos += runLen;
		}
		else
		{
			const size_t litStart = pos;
			size_t litLen = 0;
			while (pos + litLen < kTilePackedBytes && litLen < 128)
			{
				if (pos + litLen + 2 < kTilePackedBytes
					&& packed[pos + litLen] == packed[pos + litLen + 1]
					&& packed[pos + litLen] == packed[pos + litLen + 2])
					break;
				++litLen;
			}
			if (litLen == 0)
				litLen = 1;
			out.push_back(static_cast<uint8_t>(litLen - 1));
			out.insert(out.end(), packed.begin() + static_cast<ptrdiff_t>(litStart),
				packed.begin() + static_cast<ptrdiff_t>(litStart + litLen));
			pos += litLen;
		}
	}
}

inline bool decodeTileRle(const uint8_t* data, size_t size, std::array<uint8_t, kTilePixels>& outSurface)
{
	if (!data && size > 0)
		return false;

	thread_local std::vector<uint8_t> packed;
	packed.assign(static_cast<size_t>(kTilePackedBytes), 0u);
	size_t inPos = 0;
	size_t outPos = 0;

	while (inPos < size && outPos < kTilePackedBytes)
	{
		const uint8_t header = data[inPos++];
		if (header <= 127u)
		{
			const size_t count = static_cast<size_t>(header) + 1u;
			if (count > size - inPos || count > kTilePackedBytes - outPos)
				return false;
			std::memcpy(packed.data() + outPos, data + inPos, count);
			inPos += count;
			outPos += count;
		}
		else if (header >= 129u)
		{
			const size_t count = 257u - static_cast<size_t>(header);
			if (inPos >= size || count > kTilePackedBytes - outPos)
				return false;
			const uint8_t val = data[inPos++];
			std::memset(packed.data() + outPos, val, count);
			outPos += count;
		}
		// header == 128 is a no-op in PackBits.
	}

	if (outPos != kTilePackedBytes || inPos != size)
		return false;

	constexpr uint8_t kMaxSurf = static_cast<uint8_t>(SurfaceClass::Count);
	for (int i = 0; i < kTilePackedBytes; ++i)
	{
		const uint8_t b = packed[static_cast<size_t>(i)];
		const uint8_t lo = b & 0x0Fu;
		const uint8_t hi = (b >> 4) & 0x0Fu;
		outSurface[static_cast<size_t>(i * 2)] = (lo < kMaxSurf) ? lo : 0u;
		outSurface[static_cast<size_t>(i * 2 + 1)] = (hi < kMaxSurf) ? hi : 0u;
	}
	return true;
}

// Per-server binary tile cache format ("SMMT" v4 — 1.0 m/px 254x254 tiles, rail-bridge fix & interior AA).
inline constexpr uint32_t kTileCacheMagic = 0x544D4D53u; // "SMMT"
inline constexpr uint32_t kTileCacheVersion = 4u;
inline constexpr uint32_t kMaxPersistedTiles = 4096u;

#pragma pack(push, 1)
struct TileCacheFileHeader
{
	uint32_t magic = kTileCacheMagic;
	uint32_t version = kTileCacheVersion;
	uint32_t tileCount = 0;
	uint32_t reserved = 0;
};
static_assert(sizeof(TileCacheFileHeader) == 16);

struct TileCacheRecordHeader
{
	int16_t tx = 0;
	int16_t ty = 0;
	int16_t zBand = 0;
	uint16_t pad = 0;
	uint64_t objectSetHash = 0;
	uint32_t rleSize = 0;
};
static_assert(sizeof(TileCacheRecordHeader) == 20);
#pragma pack(pop)

struct PersistedTileRecord
{
	TileKey key {};
	uint64_t objectSetHash = 0;
	std::array<uint8_t, kTilePixels> surface {};
};

inline uint32_t serializeTileCache(const std::vector<PersistedTileRecord>& tiles, std::vector<uint8_t>& outBlob)
{
	outBlob.clear();
	outBlob.reserve(65536);

	TileCacheFileHeader hdr {};
	hdr.magic = kTileCacheMagic;
	hdr.version = kTileCacheVersion;
	hdr.tileCount = 0;
	hdr.reserved = 0;
	outBlob.resize(sizeof(TileCacheFileHeader));

	std::vector<uint8_t> rleBuf;
	uint32_t writtenTiles = 0;
	for (const PersistedTileRecord& t : tiles)
	{
		if (writtenTiles >= kMaxPersistedTiles)
			break;
		encodeTileRle(t.surface, rleBuf);
		if (rleBuf.empty())
			continue;

		TileCacheRecordHeader rec {};
		rec.tx = t.key.tx;
		rec.ty = t.key.ty;
		rec.zBand = t.key.zBand;
		rec.pad = 0;
		rec.objectSetHash = t.objectSetHash;
		rec.rleSize = static_cast<uint32_t>(rleBuf.size());

		const size_t off = outBlob.size();
		outBlob.resize(off + sizeof(TileCacheRecordHeader) + rleBuf.size());
		std::memcpy(outBlob.data() + off, &rec, sizeof(TileCacheRecordHeader));
		std::memcpy(outBlob.data() + off + sizeof(TileCacheRecordHeader), rleBuf.data(), rleBuf.size());
		++writtenTiles;
	}

	hdr.tileCount = writtenTiles;
	std::memcpy(outBlob.data(), &hdr, sizeof(TileCacheFileHeader));
	return writtenTiles;
}

inline bool deserializeTileCache(const uint8_t* data, size_t size, std::vector<PersistedTileRecord>& outTiles)
{
	outTiles.clear();
	if (!data || size < sizeof(TileCacheFileHeader))
		return false;

	TileCacheFileHeader hdr {};
	std::memcpy(&hdr, data, sizeof(TileCacheFileHeader));
	if (hdr.magic != kTileCacheMagic || hdr.version != kTileCacheVersion || hdr.tileCount > kMaxPersistedTiles)
		return false;

	outTiles.reserve(hdr.tileCount);
	size_t pos = sizeof(TileCacheFileHeader);
	for (uint32_t i = 0; i < hdr.tileCount; ++i)
	{
		if (sizeof(TileCacheRecordHeader) > size - pos)
			break;
		TileCacheRecordHeader rec {};
		std::memcpy(&rec, data + pos, sizeof(TileCacheRecordHeader));
		pos += sizeof(TileCacheRecordHeader);
		if (rec.rleSize == 0 || rec.rleSize > size - pos)
			break;

		PersistedTileRecord parsed {};
		if (decodeTileRle(data + pos, rec.rleSize, parsed.surface))
		{
			bool hasAny = false;
			for (uint8_t s : parsed.surface)
			{
				if (s != 0)
				{
					hasAny = true;
					break;
				}
			}
			if (hasAny)
			{
				parsed.key = TileKey { rec.tx, rec.ty, rec.zBand };
				parsed.objectSetHash = rec.objectSetHash;
				outTiles.push_back(std::move(parsed));
			}
		}
		pos += rec.rleSize;
	}
	return true;
}

// 64-slot distance-aware LRU GPU atlas allocator.
class TileAtlasAllocator
{
public:
	struct SlotEntry
	{
		bool occupied = false;
		TileKey key {};
		uint64_t lastUsedTick = 0;
	};

	void clear() noexcept
	{
		for (SlotEntry& s : slots_)
			s = {};
		keyToSlot_.clear();
	}

	int findSlot(TileKey key) const noexcept
	{
		const auto it = keyToSlot_.find(key);
		return it != keyToSlot_.end() ? it->second : -1;
	}

	// Returns slot index [0..63]. Evicts farthest tile from (refWorldX, refWorldY) if full.
	int allocateOrGet(TileKey key, uint64_t tick, float refWorldX, float refWorldY,
		bool& outEvicted, TileKey& outEvictedKey)
	{
		outEvicted = false;
		outEvictedKey = {};

		if (const auto it = keyToSlot_.find(key); it != keyToSlot_.end())
		{
			slots_[static_cast<size_t>(it->second)].lastUsedTick = tick;
			return it->second;
		}

		for (int i = 0; i < kAtlasMaxSlots; ++i)
		{
			if (!slots_[static_cast<size_t>(i)].occupied)
			{
				slots_[static_cast<size_t>(i)] = SlotEntry { true, key, tick };
				keyToSlot_.emplace(key, i);
				return i;
			}
		}

		// Two-tier eviction: ALWAYS evict slots from a different zBand first (Tier 0),
		// then slots in the current zBand from an earlier tick (Tier 1), and only as a last
		// resort slots allocated on the current tick (Tier 2). Within a tier, evict farthest
		// 2D distance (tie-break by oldest lastUsedTick). Non-finite refWorld falls back to LRU.
		const bool validRef = std::isfinite(refWorldX) && std::isfinite(refWorldY);
		int victim = 0;
		int bestTier = -1;
		float worstDistSq = -1.0f;
		uint64_t oldestTick = UINT64_MAX;
		for (int i = 0; i < kAtlasMaxSlots; ++i)
		{
			const SlotEntry& entry = slots_[static_cast<size_t>(i)];
			const TileKey& k = entry.key;
			const int tier = (k.zBand != key.zBand) ? 2 : ((entry.lastUsedTick != tick) ? 1 : 0);
			float distSq = 0.0f;
			if (validRef)
			{
				const float cx = (static_cast<float>(k.tx) + 0.5f) * kTileWorldSize;
				const float cy = (static_cast<float>(k.ty) + 0.5f) * kTileWorldSize;
				const float dx = cx - refWorldX;
				const float dy = cy - refWorldY;
				distSq = dx * dx + dy * dy;
				if (!std::isfinite(distSq))
					distSq = 0.0f;
			}
			const uint64_t t = entry.lastUsedTick;
			const bool better = (tier > bestTier)
				|| (tier == bestTier && (distSq > worstDistSq + 1.0f
					|| (std::fabs(distSq - worstDistSq) <= 1.0f && t < oldestTick)));
			if (better)
			{
				bestTier = tier;
				worstDistSq = distSq;
				oldestTick = t;
				victim = i;
			}
		}

		outEvicted = true;
		outEvictedKey = slots_[static_cast<size_t>(victim)].key;
		keyToSlot_.erase(outEvictedKey);
		slots_[static_cast<size_t>(victim)] = SlotEntry { true, key, tick };
		keyToSlot_.emplace(key, victim);
		return victim;
	}

	bool release(TileKey key)
	{
		const auto it = keyToSlot_.find(key);
		if (it == keyToSlot_.end())
			return false;
		const int idx = it->second;
		slots_[static_cast<size_t>(idx)] = {};
		keyToSlot_.erase(it);
		return true;
	}

	size_t activeCount() const noexcept { return keyToSlot_.size(); }
	const std::array<SlotEntry, kAtlasMaxSlots>& slots() const noexcept { return slots_; }

private:
	std::array<SlotEntry, kAtlasMaxSlots> slots_ {};
	std::unordered_map<TileKey, int, TileKeyHash> keyToSlot_;
};

// Builds 1 quad per active atlas tile in ZonesMesh local space with exact inner UVs (zero reallocations).
struct AtlasQuadInput
{
	int16_t tx = 0;
	int16_t ty = 0;
	int slotIdx = 0;
};

inline void buildAtlasQuadsMesh(
	const std::vector<AtlasQuadInput>& activeTiles,
	const RadarTransform& xform,
	float zonesBaseZ,
	std::vector<UeVec3>& outVerts,
	std::vector<int32_t>& outTris,
	std::vector<UeVec2>& outUv0,
	std::vector<uint32_t>& outColors)
{
	outVerts.clear();
	outTris.clear();
	outUv0.clear();
	outColors.clear();

	if (activeTiles.empty())
		return;

	const float safeBaseZ = std::max(0.01f, zonesBaseZ);
	const float z = -0.25f * safeBaseZ;
	const float expectedSign = -(xform.planeExtentX * xform.planeExtentY);
	constexpr float InvAtlas = 1.0f / static_cast<float>(kAtlasTexSize);

	for (const AtlasQuadInput& q : activeTiles)
	{
		if (q.slotIdx < 0 || q.slotIdx >= kAtlasMaxSlots)
			continue;

		const int slotX = q.slotIdx % kAtlasGridDim;
		const int slotY = q.slotIdx / kAtlasGridDim;
		const float u0 = (static_cast<float>(slotX * kTileSlotSize) + 1.0f) * InvAtlas;
		const float u1 = (static_cast<float>(slotX * kTileSlotSize) + static_cast<float>(kTileSlotSize - 1)) * InvAtlas;
		const float v0 = (static_cast<float>(slotY * kTileSlotSize) + 1.0f) * InvAtlas;
		const float v1 = (static_cast<float>(slotY * kTileSlotSize) + static_cast<float>(kTileSlotSize - 1)) * InvAtlas;

		const float minX = static_cast<float>(q.tx) * kTileWorldSize;
		const float maxX = minX + kTileWorldSize;
		const float minY = static_cast<float>(q.ty) * kTileWorldSize;
		const float maxY = minY + kTileWorldSize;

		// Corners: p0 = NW (minX, maxY), p1 = NE (maxX, maxY), p2 = SW (minX, minY), p3 = SE (maxX, minY)
		const UeVec2 p0 = xform.gtaToRadar(minX, maxY);
		const UeVec2 p1 = xform.gtaToRadar(maxX, maxY);
		const UeVec2 p2 = xform.gtaToRadar(minX, minY);
		const UeVec2 p3 = xform.gtaToRadar(maxX, minY);

		const int32_t v = static_cast<int32_t>(outVerts.size());
		outVerts.push_back({ p0.x, p0.y, z });
		outVerts.push_back({ p1.x, p1.y, z });
		outVerts.push_back({ p2.x, p2.y, z });
		outVerts.push_back({ p3.x, p3.y, z });

		outUv0.push_back({ u0, v0 });
		outUv0.push_back({ u1, v0 });
		outUv0.push_back({ u0, v1 });
		outUv0.push_back({ u1, v1 });

		outColors.push_back(0xFFFFFFFFu);
		outColors.push_back(0xFFFFFFFFu);
		outColors.push_back(0xFFFFFFFFu);
		outColors.push_back(0xFFFFFFFFu);

		// Automatic front-face winding guard (matches UGTARadar::AppendZoneQuad).
		const float crossZ = (p2.x - p0.x) * (p1.y - p0.y) - (p2.y - p0.y) * (p1.x - p0.x);
		if (crossZ * expectedSign < 0.0f)
		{
			outTris.push_back(v + 0);
			outTris.push_back(v + 1);
			outTris.push_back(v + 2);
			outTris.push_back(v + 1);
			outTris.push_back(v + 3);
			outTris.push_back(v + 2);
		}
		else
		{
			outTris.push_back(v + 0);
			outTris.push_back(v + 2);
			outTris.push_back(v + 1);
			outTris.push_back(v + 1);
			outTris.push_back(v + 2);
			outTris.push_back(v + 3);
		}
	}
}

// Debounces/coalesces object-revision overlay rebuilds to avoid per-frame mesh uploads while streaming.
inline bool shouldRebuildForObjectRevision(
	uint64_t currentRevision, uint64_t lastRevision, uint64_t nowMs, uint64_t lastObjectRebuildMs,
	uint64_t cooldownMs = kObjectRebuildCooldownMs) noexcept
{
	if (currentRevision == lastRevision)
		return false;
	if (lastObjectRebuildMs == 0 || nowMs < lastObjectRebuildMs)
		return true;
	return (nowMs - lastObjectRebuildMs) >= cooldownMs;
}

// Pure visibility gating state for UGTARadar (+0x5E1) and custom minimap mesh injection.
struct RadarVisibilityState
{
	bool overlayEnabled = false;
	uint8_t interior = 0;
	bool loadingCover = false;
	bool connecting = false;
	bool spawnScreenActive = false;
	bool hideNativeHud = false;
	bool hasServer = false;
	bool netConnected = false;
	bool pauseMap = false;
};

// True when the HUD minimap must stay hidden regardless of UGTARadar state
// (loading screen, connecting screen, disconnected/banned, or class selection).
inline constexpr bool shouldSuppressHudRadar(const RadarVisibilityState& s) noexcept
{
	return s.loadingCover
		|| s.connecting
		|| s.spawnScreenActive
		|| (s.hasServer && !s.netConnected);
}

// True when minimap_overlay may force UGTARadar's HUD minimap flag (+0x5E1) active
// so servers with 0 gangzones still update custom tiles during live gameplay.
inline constexpr bool shouldForceHudRadarActive(const RadarVisibilityState& s) noexcept
{
	return s.overlayEnabled
		&& s.interior == 0
		&& !shouldSuppressHudRadar(s)
		&& !s.hideNativeHud;
}

// True when minimap_overlay should build and upload custom tile geometry into UGTARadar's PMC.
inline constexpr bool shouldRenderOverlayMesh(const RadarVisibilityState& s) noexcept
{
	if (!s.overlayEnabled || s.interior != 0 || shouldSuppressHudRadar(s))
		return false;
	return s.pauseMap || !s.hideNativeHud;
}

// Runtime Win64/UE4 API (implemented in minimap_overlay.cpp).
void init();
void shutdown();
void reset();
void markObjectsDirty();
void initForServer(std::string_view serverKey, std::string_view cacheDir);
void shutdownServer();
void invalidateTileAt(float worldX, float worldY);
void clearServerTileCache();
bool enabled();
void setEnabled(bool on);
bool toggleEnabled();
void setLoadingCover(bool covered);
void setConnecting(bool active);
void updatePlayerState(float playerZ, uint8_t interior);
} // namespace sampde::minimap_overlay
