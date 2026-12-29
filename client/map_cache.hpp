#pragma once

#include "materials.hpp"
#include "minimap_overlay.hpp"
#include "world.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <limits>
#include <mutex>
#include <numbers>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

// Per-server persistent static map cache (.sdmc v1) with VW-safe staleness invalidation.
namespace sampde::map_cache
{
inline constexpr uint32_t SdmcMagic = 0x434D4453u; // "SDMC"
inline constexpr uint16_t SdmcVersion = 1;
inline constexpr uint32_t kInvalidHandle = 0xFFFFFFFFu;
inline constexpr uint32_t kMaxCachedObjects = 65536;
inline constexpr uint32_t kMaxMatOverrides = 262144;
inline constexpr uint32_t kMaxStringBlobBytes = 4 * 1024 * 1024; // 4 MiB
inline constexpr uint64_t kMaxTotalCacheBytes = 32ull * 1024ull * 1024ull; // 32 MiB
inline constexpr float kCellSize = 128.0f;
inline constexpr float kDefaultStreamRadius = 150.0f;
inline constexpr float kMinStreamRadius = 120.0f;
inline constexpr float kMaxStreamRadius = 450.0f;
inline constexpr int kMinTtlDays = 1;
inline constexpr int kMaxTtlDays = 90;
inline constexpr int kDefaultTtlDays = 21;

// Object record flags (uint8_t)
inline constexpr uint8_t kObjFlagHasTextMat = 1u << 0;   // Has SetObjectMaterialText (not persisted; live-only)
inline constexpr uint8_t kObjFlagMinimapInvis = 1u << 1; // All material slots are transparent/invisible
inline constexpr uint8_t kObjFlagNoCamCol = 1u << 2;     // Informational

#pragma pack(push, 1)
struct SdmcHeader
{
	uint32_t magic;                // SdmcMagic ("SDMC")
	uint16_t version;              // SdmcVersion (1)
	uint16_t flags;                // Reserved (0)
	uint64_t createdUnixSec;       // First creation UTC timestamp
	uint64_t updatedUnixSec;       // Last save UTC timestamp
	uint32_t objectCount;          // <= kMaxCachedObjects
	uint32_t matOverrideCount;     // <= kMaxMatOverrides
	uint32_t stringBlobBytes;      // <= kMaxStringBlobBytes
	float observedStreamRadius;    // Persisted adaptive radius [120, 450]
	uint32_t payloadCrc32;         // IEEE 802.3 CRC32 over bytes [96 .. EOF)
	char serverKey[52];            // Null-terminated canonical "host:port"
};
static_assert(sizeof(SdmcHeader) == 96);

struct SdmcObjectRecord
{
	uint32_t spatialKey;       // FNV-1a 32-bit over (interior, modelId, qx,qy,qz, qrx,qry,qrz)
	int32_t modelId;           // SA-MP / GTA model ID
	float x, y, z;             // Exact SA-MP world position (meters)
	float rx, ry, rz;          // Exact SA-MP Euler rotation (degrees)
	float drawDist;            // Server-supplied drawDistance (meters)
	uint32_t matRangeStart;    // Start index into SdmcMatOverride[]
	uint32_t lastConfirmedSec; // UTC unix seconds (fits until year 2106)
	uint8_t interior;          // CEntity::m_nAreaCode (0 = exterior)
	uint8_t flags;             // kObjFlag*
	uint8_t matCount;          // Number of SdmcMatOverride entries (0..16)
	uint8_t confirmCount;      // Saturating [0..255] live sightings
	uint8_t missCount;         // Consecutive dwell misses [0..255]
	uint8_t reserved[3];       // Zeroed for v1 alignment
};
static_assert(sizeof(SdmcObjectRecord) == 52);

struct SdmcMatOverride
{
	uint8_t slotIndex;   // 0..15 (materials::MaxSlots)
	uint8_t type;        // 1 = Texture (Type 2 Text is NOT persisted)
	uint16_t donorModel; // SA-MP SetObjectMaterial modelId
	uint32_t txdStrOff;  // Byte offset into string blob (0xFFFFFFFF = empty)
	uint32_t texStrOff;  // Byte offset into string blob (0xFFFFFFFF = empty)
	uint32_t abgr;       // SA-MP ABGR tint color
};
static_assert(sizeof(SdmcMatOverride) == 16);
#pragma pack(pop)

enum class VwState : uint8_t
{
	Unknown,
	ConfirmedMainVw,
	SuspendedOtherVw,
};

enum class DestroyReason : uint8_t
{
	ServerRpc,
	ReplacedByCreate,
	ClientReset,
};

struct Status
{
	bool enabled = true;
	bool loadedFromDisk = false;
	VwState vwState = VwState::Unknown;
	uint32_t totalCached = 0;
	uint32_t activeLiveMatched = 0;
	uint32_t evictedThisSession = 0;
	float observedStreamRadius = kDefaultStreamRadius;
	size_t diskBytes = 0;
};

struct FarCandidate
{
	uint32_t handle = kInvalidHandle;
	int32_t modelId = 0;
	float x = 0.0f, y = 0.0f, z = 0.0f;
	float rx = 0.0f, ry = 0.0f, rz = 0.0f;
	float drawDist = 0.0f;
	uint64_t matSigHash = 0; // 0 = unmodified base mesh
	bool hasTextMat = false;
	bool minimapInvisible = false;
};

// Pure-logic helpers (directly unit-testable on Linux/Win32 without UE4).

inline uint32_t crc32(const uint8_t* data, size_t len) noexcept
{
	uint32_t crc = 0xFFFFFFFFu;
	if (!data)
		return 0u;
	for (size_t i = 0; i < len; ++i)
	{
		crc ^= static_cast<uint32_t>(data[i]);
		for (int bit = 0; bit < 8; ++bit)
			crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
	}
	return ~crc;
}

inline uint32_t fnv1a32(std::string_view s) noexcept
{
	uint32_t h = 2166136261u;
	for (char c : s)
	{
		h ^= static_cast<uint8_t>(c);
		h *= 16777619u;
	}
	return h;
}

inline std::string canonicalServerKey(std::string_view host, uint16_t port)
{
	std::string out;
	out.reserve(host.size() + 6);
	for (char c : host)
		out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
	out.push_back(':');
	out.append(std::to_string(port));
	return out;
}

inline std::string sanitizeServerFilename(std::string_view host, uint16_t port)
{
	const std::string key = canonicalServerKey(host, port);
	const uint32_t hash = fnv1a32(key);

	std::string cleanHost;
	cleanHost.reserve(std::min<size_t>(host.size(), 48));
	for (char c : host)
	{
		if (cleanHost.size() >= 48)
			break;
		const unsigned char uc = static_cast<unsigned char>(c);
		const char lc = static_cast<char>(std::tolower(uc));
		if ((lc >= 'a' && lc <= 'z') || (lc >= '0' && lc <= '9') || lc == '.' || lc == '-')
			cleanHost.push_back(lc);
		else
			cleanHost.push_back('_');
	}
	if (cleanHost.empty())
		cleanHost = "server";

	static constexpr char kHex[] = "0123456789abcdef";
	char hexBuf[9];
	for (int i = 0; i < 8; ++i)
		hexBuf[i] = kHex[(hash >> ((7 - i) * 4)) & 0xFu];
	hexBuf[8] = '\0';

	return cleanHost + "_" + std::to_string(port) + "_" + hexBuf + ".sdmc";
}

inline float normalizeDeg360(float deg) noexcept
{
	if (!std::isfinite(deg))
		return 0.0f;
	float r = std::fmod(deg, 360.0f);
	if (r < 0.0f)
		r += 360.0f;
	if (r >= 360.0f)
		r = 0.0f;
	return r;
}

inline float angleDiffDeg(float a, float b) noexcept
{
	float d = std::fabs(normalizeDeg360(a) - normalizeDeg360(b));
	if (d > 180.0f)
		d = 360.0f - d;
	return d;
}

inline uint32_t computeSpatialKey(
	uint8_t interior, int32_t modelId, float x, float y, float z, float rx, float ry, float rz) noexcept
{
	const int32_t qx = static_cast<int32_t>(std::llround(x * 20.0f)); // 0.05 m
	const int32_t qy = static_cast<int32_t>(std::llround(y * 20.0f));
	const int32_t qz = static_cast<int32_t>(std::llround(z * 20.0f));
	const uint16_t qrx = static_cast<uint16_t>(std::lround(normalizeDeg360(rx) * 2.0f) % 720); // 0.5 deg
	const uint16_t qry = static_cast<uint16_t>(std::lround(normalizeDeg360(ry) * 2.0f) % 720);
	const uint16_t qrz = static_cast<uint16_t>(std::lround(normalizeDeg360(rz) * 2.0f) % 720);

	uint32_t h = 2166136261u;
	auto mixU32 = [&](uint32_t v) noexcept {
		for (int i = 0; i < 4; ++i)
		{
			h ^= (v >> (i * 8)) & 0xFFu;
			h *= 16777619u;
		}
	};
	h ^= interior;
	h *= 16777619u;
	mixU32(static_cast<uint32_t>(modelId));
	mixU32(static_cast<uint32_t>(qx));
	mixU32(static_cast<uint32_t>(qy));
	mixU32(static_cast<uint32_t>(qz));
	mixU32(static_cast<uint32_t>(qrx) | (static_cast<uint32_t>(qry) << 16));
	mixU32(static_cast<uint32_t>(qrz));
	return h;
}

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
	// R = Rz * Ry * Rx (matching GTA CMatrix::SetRotate):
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

// Pre-classifies a SetObjectMaterial texture/txd token into SurfaceClass (matching spec-minimap-v2.md §4.1 & §4.3):
// 0=Empty, 1=Water, 2=Grass, 4=Sand, 5=Dirt, 6=Rock, 7=Pavement, 9=DirtRoad, 10=Road.
inline uint8_t classifyMaterialTokenSurface(std::string_view token) noexcept
{
	if (token.empty())
		return 0;
	auto has = [&](std::string_view needle) noexcept {
		if (needle.empty() || token.size() < needle.size())
			return false;
		for (size_t i = 0; i + needle.size() <= token.size(); ++i)
		{
			size_t j = 0;
			while (j < needle.size()
				&& std::tolower(static_cast<unsigned char>(token[i + j]))
					== std::tolower(static_cast<unsigned char>(needle[j])))
				++j;
			if (j == needle.size())
				return true;
		}
		return false;
	};
	static constexpr std::array<std::string_view, 5> kDirtRoad = {
		"dirtroad", "dirttrack", "mudroad", "gravelroad", "trail"
	};
	for (auto t : kDirtRoad)
		if (has(t))
			return 9; // DirtRoad
	static constexpr std::array<std::string_view, 20> kRoad = {
		"road", "asphalt", "tarmac", "tar_", "freeway", "fwy", "hwy", "highway", "street", "runway",
		"crossing", "crosswalk", "lane", "motorway", "bitumen", "roadnew", "snpedtest", "des_road", "cw_road",
		"vegasdirtyroad"
	};
	for (auto t : kRoad)
		if (has(t))
			return 10; // Road
	static constexpr std::array<std::string_view, 7> kGrass = {
		"grass", "lawn", "turf", "meadow", "parkgrass", "desgreengrass", "weeds"
	};
	for (auto t : kGrass)
		if (has(t))
			return 2; // Grass
	static constexpr std::array<std::string_view, 4> kSand = { "sand", "beach", "desert", "dune" };
	for (auto t : kSand)
		if (has(t))
			return 4; // Sand
	static constexpr std::array<std::string_view, 5> kDirt = { "dirt", "mud", "soil", "earth", "gravel" };
	for (auto t : kDirt)
		if (has(t))
			return 5; // Dirt
	static constexpr std::array<std::string_view, 6> kRock = { "rock", "cliff", "stone", "mountain", "boulder", "canyon" };
	for (auto t : kRock)
		if (has(t))
			return 6; // Rock
	static constexpr std::array<std::string_view, 10> kPavement = {
		"pave", "sidewalk", "concrete", "cement", "plaza", "tile", "slab", "brick_flr", "carpark", "parking"
	};
	for (auto t : kPavement)
		if (has(t))
			return 7; // Pavement
	static constexpr std::array<std::string_view, 4> kWater = { "water", "ocean", "sea", "pool" };
	for (auto t : kWater)
		if (has(t))
			return 1; // Water
	return 0;
}

inline uint8_t classifyMaterialOverride(
	const std::array<materials::Slot, materials::MaxSlots>& mats, uint16_t matMask) noexcept
{
	if (matMask == 0)
		return 0;
	uint8_t counts[static_cast<size_t>(minimap_overlay::SurfaceClass::Count)] {};
	uint8_t slot0Class = 0;
	for (uint8_t i = 0; i < materials::MaxSlots; ++i)
	{
		if ((matMask & uint16_t(1u << i)) == 0)
			continue;
		const materials::Slot& s = mats[i];
		if (s.type != materials::Slot::Type::Texture)
			continue;
		if (minimap_overlay::isInvisibleTextureSlot(true, s.txd, s.tex, s.abgr))
			continue;
		const uint8_t cls = static_cast<uint8_t>(minimap_overlay::classifyMaterialTextureToken(s.txd, s.tex));
		if (cls != 0 && cls < static_cast<uint8_t>(minimap_overlay::SurfaceClass::Count))
		{
			if (i == 0)
				slot0Class = cls;
			++counts[cls];
		}
	}
	if (slot0Class != 0)
		return slot0Class;
	uint8_t bestCls = 0;
	uint8_t bestCount = 0;
	for (uint8_t c = 1; c < static_cast<uint8_t>(minimap_overlay::SurfaceClass::Count); ++c)
	{
		if (counts[c] > bestCount || (counts[c] == bestCount && counts[c] > 0 && c > bestCls))
		{
			bestCount = counts[c];
			bestCls = c;
		}
	}
	return bestCls;
}

inline uint64_t computeStableOverlayHash(
	int32_t modelId, float x, float y, float z, float rx, float ry, float rz, uint8_t materialOverride) noexcept
{
	uint64_t h = 14695981039346656037ull;
	auto mix = [&](uint64_t v) noexcept {
		h ^= v;
		h *= 1099511628211ull;
	};
	mix(static_cast<uint32_t>(modelId));
	mix(static_cast<uint32_t>(static_cast<int32_t>(std::llround(x * 20.0f))));
	mix(static_cast<uint32_t>(static_cast<int32_t>(std::llround(y * 20.0f))));
	mix(static_cast<uint32_t>(static_cast<int32_t>(std::llround(z * 20.0f))));
	mix(static_cast<uint32_t>(std::lround(normalizeDeg360(rx) * 2.0f) % 720));
	mix(static_cast<uint32_t>(std::lround(normalizeDeg360(ry) * 2.0f) % 720));
	mix(static_cast<uint32_t>(std::lround(normalizeDeg360(rz) * 2.0f) % 720));
	mix(materialOverride);
	return h;
}

struct PersistedMatOverride
{
	uint8_t slotIndex = 0;
	uint8_t type = 1; // 1 = Texture
	uint16_t donorModel = 0;
	std::string txd;
	std::string tex;
	uint32_t abgr = 0;
};

inline uint64_t computeMatSigHash(const std::vector<PersistedMatOverride>& mats) noexcept
{
	if (mats.empty())
		return 0;
	uint64_t h = 14695981039346656037ull;
	auto mix = [&](uint64_t v) noexcept {
		h ^= v;
		h *= 1099511628211ull;
	};
	for (const PersistedMatOverride& m : mats)
	{
		mix(m.slotIndex);
		mix(m.type);
		mix(m.donorModel);
		mix(m.abgr);
		mix(materials::fnv1a64Norm(m.txd));
		mix(materials::fnv1a64Norm(m.tex));
	}
	return h == 0 ? 1ull : h;
}

inline uint8_t classifyPersistedMaterialOverride(const std::vector<PersistedMatOverride>& mats) noexcept
{
	if (mats.empty())
		return 0;
	uint8_t counts[static_cast<size_t>(minimap_overlay::SurfaceClass::Count)] {};
	uint8_t slot0Class = 0;
	for (const PersistedMatOverride& m : mats)
	{
		if (m.type != 1)
			continue;
		if (minimap_overlay::isInvisibleTextureSlot(true, m.txd, m.tex, m.abgr))
			continue;
		const uint8_t cls = static_cast<uint8_t>(minimap_overlay::classifyMaterialTextureToken(m.txd, m.tex));
		if (cls != 0 && cls < static_cast<uint8_t>(minimap_overlay::SurfaceClass::Count))
		{
			if (m.slotIndex == 0)
				slot0Class = cls;
			++counts[cls];
		}
	}
	if (slot0Class != 0)
		return slot0Class;
	uint8_t bestCls = 0;
	uint8_t bestCount = 0;
	for (uint8_t c = 1; c < static_cast<uint8_t>(minimap_overlay::SurfaceClass::Count); ++c)
	{
		if (counts[c] > bestCount || (counts[c] == bestCount && counts[c] > 0 && c > bestCls))
		{
			bestCount = counts[c];
			bestCls = c;
		}
	}
	return bestCls;
}

struct SdmcRecordData
{
	int32_t modelId = 0;
	float x = 0.0f, y = 0.0f, z = 0.0f;
	float rx = 0.0f, ry = 0.0f, rz = 0.0f;
	float drawDist = 0.0f;
	uint32_t lastConfirmedSec = 0;
	uint8_t interior = 0;
	uint8_t flags = 0;
	uint8_t confirmCount = 1;
	uint8_t missCount = 0;
	std::vector<PersistedMatOverride> mats;
};

struct SdmcFileData
{
	std::string serverKey;
	uint64_t createdUnixSec = 0;
	uint64_t updatedUnixSec = 0;
	float observedStreamRadius = kDefaultStreamRadius;
	std::vector<SdmcRecordData> records;
};

inline std::vector<uint8_t> serializeSdmc(
	std::string_view serverKey,
	uint64_t createdUnixSec,
	uint64_t updatedUnixSec,
	float observedStreamRadius,
	const std::vector<SdmcRecordData>& records)
{
	std::vector<SdmcObjectRecord> objRecs;
	std::vector<SdmcMatOverride> matRecs;
	std::vector<char> stringBlob;
	std::unordered_map<std::string, uint32_t> strDedupe;

	auto internString = [&](const std::string& s) -> uint32_t {
		if (s.empty())
			return 0xFFFFFFFFu;
		if (const auto it = strDedupe.find(s); it != strDedupe.end())
			return it->second;
		if (stringBlob.size() + s.size() + 1 > kMaxStringBlobBytes)
			return 0xFFFFFFFFu;
		const uint32_t off = static_cast<uint32_t>(stringBlob.size());
		stringBlob.insert(stringBlob.end(), s.begin(), s.end());
		stringBlob.push_back('\0');
		strDedupe.emplace(s, off);
		return off;
	};

	const size_t maxObjs = std::min<size_t>(records.size(), kMaxCachedObjects);
	objRecs.reserve(maxObjs);

	for (size_t i = 0; i < maxObjs; ++i)
	{
		const SdmcRecordData& r = records[i];
		if (!world::isValidPhysicalWorldCoord(r.x, r.y) || !std::isfinite(r.z))
			continue;

		const uint32_t matStart = static_cast<uint32_t>(matRecs.size());
		uint8_t matCount = 0;
		for (const PersistedMatOverride& m : r.mats)
		{
			if (m.type != 1 || m.slotIndex >= materials::MaxSlots)
				continue;
			if (matCount >= materials::MaxSlots || matRecs.size() >= kMaxMatOverrides)
				break;
			SdmcMatOverride mo {};
			mo.slotIndex = m.slotIndex;
			mo.type = 1;
			mo.donorModel = m.donorModel;
			mo.txdStrOff = internString(m.txd);
			mo.texStrOff = internString(m.tex);
			mo.abgr = m.abgr;
			matRecs.push_back(mo);
			++matCount;
		}

		SdmcObjectRecord rec {};
		rec.spatialKey = computeSpatialKey(r.interior, r.modelId, r.x, r.y, r.z, r.rx, r.ry, r.rz);
		rec.modelId = r.modelId;
		rec.x = r.x;
		rec.y = r.y;
		rec.z = r.z;
		rec.rx = r.rx;
		rec.ry = r.ry;
		rec.rz = r.rz;
		rec.drawDist = std::isfinite(r.drawDist) ? r.drawDist : 0.0f;
		rec.matRangeStart = matCount > 0 ? matStart : 0u;
		rec.lastConfirmedSec = r.lastConfirmedSec;
		rec.interior = r.interior;
		rec.flags = r.flags;
		rec.matCount = matCount;
		rec.confirmCount = r.confirmCount;
		rec.missCount = r.missCount;
		objRecs.push_back(rec);
	}

	SdmcHeader hdr {};
	hdr.magic = SdmcMagic;
	hdr.version = SdmcVersion;
	hdr.flags = 0;
	hdr.createdUnixSec = createdUnixSec;
	hdr.updatedUnixSec = updatedUnixSec;
	hdr.objectCount = static_cast<uint32_t>(objRecs.size());
	hdr.matOverrideCount = static_cast<uint32_t>(matRecs.size());
	hdr.stringBlobBytes = static_cast<uint32_t>(stringBlob.size());
	hdr.observedStreamRadius = std::clamp(
		std::isfinite(observedStreamRadius) ? observedStreamRadius : kDefaultStreamRadius,
		kMinStreamRadius, kMaxStreamRadius);
	hdr.payloadCrc32 = 0;
	const size_t copyLen = std::min<size_t>(serverKey.size(), sizeof(hdr.serverKey) - 1);
	if (copyLen > 0)
		std::memcpy(hdr.serverKey, serverKey.data(), copyLen);
	hdr.serverKey[copyLen] = '\0';

	const size_t objBytes = objRecs.size() * sizeof(SdmcObjectRecord);
	const size_t matBytes = matRecs.size() * sizeof(SdmcMatOverride);
	const size_t totalBytes = sizeof(SdmcHeader) + objBytes + matBytes + stringBlob.size();

	std::vector<uint8_t> out(totalBytes);
	size_t off = sizeof(SdmcHeader);
	if (objBytes > 0)
	{
		std::memcpy(out.data() + off, objRecs.data(), objBytes);
		off += objBytes;
	}
	if (matBytes > 0)
	{
		std::memcpy(out.data() + off, matRecs.data(), matBytes);
		off += matBytes;
	}
	if (!stringBlob.empty())
		std::memcpy(out.data() + off, stringBlob.data(), stringBlob.size());

	hdr.payloadCrc32 = crc32(out.data() + sizeof(SdmcHeader), totalBytes - sizeof(SdmcHeader));
	std::memcpy(out.data(), &hdr, sizeof(SdmcHeader));
	return out;
}

inline bool deserializeSdmc(
	const uint8_t* data, size_t size, uint64_t nowUnixSec, int ttlDays, SdmcFileData& out)
{
	out = {};
	if (!data || size < sizeof(SdmcHeader))
		return false;

	SdmcHeader hdr {};
	std::memcpy(&hdr, data, sizeof(SdmcHeader));
	if (hdr.magic != SdmcMagic || hdr.version != SdmcVersion)
		return false;
	if (hdr.objectCount > kMaxCachedObjects || hdr.matOverrideCount > kMaxMatOverrides
		|| hdr.stringBlobBytes > kMaxStringBlobBytes)
		return false;

	const uint64_t objBytes = uint64_t(hdr.objectCount) * sizeof(SdmcObjectRecord);
	const uint64_t matBytes = uint64_t(hdr.matOverrideCount) * sizeof(SdmcMatOverride);
	const uint64_t expectedSize = uint64_t(sizeof(SdmcHeader)) + objBytes + matBytes + uint64_t(hdr.stringBlobBytes);
	if (expectedSize != uint64_t(size))
		return false;

	const uint32_t actualCrc = crc32(data + sizeof(SdmcHeader), size - sizeof(SdmcHeader));
	if (actualCrc != hdr.payloadCrc32)
		return false;

	const uint8_t* objPtr = data + sizeof(SdmcHeader);
	const uint8_t* matPtr = objPtr + objBytes;
	const char* strPtr = reinterpret_cast<const char*>(matPtr + matBytes);
	const uint32_t strSize = hdr.stringBlobBytes;

	auto readString = [&](uint32_t offset, std::string& dst) -> bool {
		if (offset == 0xFFFFFFFFu)
		{
			dst.clear();
			return true;
		}
		if (offset >= strSize)
			return false;
		const char* start = strPtr + offset;
		const void* nul = std::memchr(start, '\0', strSize - offset);
		if (!nul)
			return false;
		dst.assign(start, static_cast<const char*>(nul) - start);
		return true;
	};

	const int clampedTtl = std::clamp(ttlDays, kMinTtlDays, kMaxTtlDays);
	const uint64_t ttlSeconds = uint64_t(clampedTtl) * 86400ull;

	const size_t keyLen = strnlen(hdr.serverKey, sizeof(hdr.serverKey));
	out.serverKey.assign(hdr.serverKey, keyLen);
	out.createdUnixSec = hdr.createdUnixSec;
	out.updatedUnixSec = hdr.updatedUnixSec;
	out.observedStreamRadius = std::clamp(
		std::isfinite(hdr.observedStreamRadius) ? hdr.observedStreamRadius : kDefaultStreamRadius,
		kMinStreamRadius, kMaxStreamRadius);
	out.records.reserve(hdr.objectCount);

	for (uint32_t i = 0; i < hdr.objectCount; ++i)
	{
		SdmcObjectRecord rec {};
		std::memcpy(&rec, objPtr + size_t(i) * sizeof(SdmcObjectRecord), sizeof(SdmcObjectRecord));

		if (rec.matCount > materials::MaxSlots)
			return false;
		if (uint64_t(rec.matRangeStart) + uint64_t(rec.matCount) > uint64_t(hdr.matOverrideCount))
			return false;
		if (!world::isValidPhysicalWorldCoord(rec.x, rec.y) || !std::isfinite(rec.z)
			|| !std::isfinite(rec.rx) || !std::isfinite(rec.ry) || !std::isfinite(rec.rz))
			return false;

		// Validate all material overrides even if this record will be TTL-expired.
		std::vector<PersistedMatOverride> mats;
		mats.reserve(rec.matCount);
		for (uint8_t m = 0; m < rec.matCount; ++m)
		{
			SdmcMatOverride mo {};
			std::memcpy(&mo, matPtr + size_t(rec.matRangeStart + m) * sizeof(SdmcMatOverride), sizeof(SdmcMatOverride));
			if (mo.slotIndex >= materials::MaxSlots || mo.type != 1)
				return false;
			PersistedMatOverride pm {};
			pm.slotIndex = mo.slotIndex;
			pm.type = mo.type;
			pm.donorModel = mo.donorModel;
			pm.abgr = mo.abgr;
			if (!readString(mo.txdStrOff, pm.txd) || !readString(mo.texStrOff, pm.tex))
				return false;
			mats.push_back(std::move(pm));
		}

		if (nowUnixSec > uint64_t(rec.lastConfirmedSec)
			&& (nowUnixSec - uint64_t(rec.lastConfirmedSec)) > ttlSeconds)
			continue;

		SdmcRecordData rd {};
		rd.modelId = rec.modelId;
		rd.x = rec.x;
		rd.y = rec.y;
		rd.z = rec.z;
		rd.rx = rec.rx;
		rd.ry = rec.ry;
		rd.rz = rec.rz;
		rd.drawDist = (std::isfinite(rec.drawDist) && rec.drawDist >= 0.0f) ? rec.drawDist : 0.0f;
		rd.lastConfirmedSec = rec.lastConfirmedSec;
		rd.interior = rec.interior;
		rd.flags = rec.flags;
		rd.confirmCount = rec.confirmCount;
		rd.missCount = rec.missCount;
		rd.mats = std::move(mats);
		out.records.push_back(std::move(rd));
	}
	return true;
}

inline bool isScriptedDeletion(bool spawned, bool inTeleportGrace, bool inInteriorGrace,
	uint8_t objInterior, uint8_t currentInterior, float distXY, float dz, float observedStreamRadius) noexcept
{
	return spawned && !inTeleportGrace && !inInteriorGrace
		&& objInterior == currentInterior
		&& distXY < observedStreamRadius * 0.65f
		&& dz < 50.0f;
}

inline bool isStreamerDespawn(bool inTeleportGrace, bool inInteriorGrace,
	uint8_t objInterior, uint8_t currentInterior, float distXY, float observedStreamRadius) noexcept
{
	return inTeleportGrace || inInteriorGrace
		|| objInterior != currentInterior
		|| distXY >= observedStreamRadius * 0.70f;
}

class AdaptiveRadiusEstimator
{
public:
	static constexpr size_t kWindowSize = 64;
	static constexpr size_t kMinDestroySamples = 12;

	void reset(float initialRadius = kDefaultStreamRadius) noexcept
	{
		destroyCount_ = 0;
		destroyHead_ = 0;
		createCount_ = 0;
		createHead_ = 0;
		observed_ = std::clamp(
			std::isfinite(initialRadius) ? initialRadius : kDefaultStreamRadius,
			kMinStreamRadius, kMaxStreamRadius);
	}

	void addDestroySample(float distXY) noexcept
	{
		if (!std::isfinite(distXY) || distXY < 80.0f || distXY > 600.0f)
			return;
		destroySamples_[destroyHead_] = distXY;
		destroyHead_ = (destroyHead_ + 1) % kWindowSize;
		if (destroyCount_ < kWindowSize)
			++destroyCount_;
		if (destroyCount_ >= kMinDestroySamples)
		{
			std::array<float, kWindowSize> sorted {};
			for (size_t i = 0; i < destroyCount_; ++i)
				sorted[i] = destroySamples_[i];
			const size_t p25Idx = destroyCount_ / 4;
			std::nth_element(sorted.begin(), sorted.begin() + ptrdiff_t(p25Idx), sorted.begin() + ptrdiff_t(destroyCount_));
			observed_ = std::clamp(sorted[p25Idx], kMinStreamRadius, kMaxStreamRadius);
		}
	}

	void addCreateSample(float distXY) noexcept
	{
		if (!std::isfinite(distXY) || distXY < 80.0f || distXY > 600.0f)
			return;
		createSamples_[createHead_] = distXY;
		createHead_ = (createHead_ + 1) % kWindowSize;
		if (createCount_ < kWindowSize)
			++createCount_;
	}

	float observedRadius() const noexcept { return observed_; }

	float confirmRadius() const noexcept
	{
		return std::min(observed_ * 0.60f, 110.0f);
	}

	size_t destroySampleCount() const noexcept { return destroyCount_; }

private:
	std::array<float, kWindowSize> destroySamples_ {};
	std::array<float, kWindowSize> createSamples_ {};
	size_t destroyCount_ = 0;
	size_t destroyHead_ = 0;
	size_t createCount_ = 0;
	size_t createHead_ = 0;
	float observed_ = kDefaultStreamRadius;
};

class VwReconciler
{
public:
	static constexpr uint64_t kDiscontinuityGraceMs = 3000;
	static constexpr uint64_t kSuspendDwellMs = 2500;
	static constexpr uint64_t kSuspendedRecoveryWindowMs = 5000;
	static constexpr uint64_t kWholeNeighborhoodConfirmWindowMs = 30000;
	static constexpr uint64_t kEntryMissCooldownMs = 10000;
	static constexpr float kTeleportJumpMeters = 150.0f;
	static constexpr float kMaxDwellSpeedMps = 60.0f;

	enum class ReconcileAction : uint8_t
	{
		None,
		SuspendOtherVw,
		ReconcileMissing,
	};

	void reset() noexcept
	{
		state_ = VwState::Unknown;
		hasTeleport_ = false;
		hasInteriorChange_ = false;
		hasDiscontinuity_ = false;
		lastTeleportMs_ = 0;
		lastInteriorChangeMs_ = 0;
		lastDiscontinuityMs_ = 0;
		lastConfirmMs_ = 0;
		stableDwellStartMs_ = 0;
		suspendedConfirmCount_ = 0;
		suspendedConfirmWindowStartMs_ = 0;
		hasLastPos_ = false;
		lastPosX_ = lastPosY_ = lastPosZ_ = 0.0f;
		lastPosMs_ = 0;
	}

	VwState state() const noexcept { return state_; }

	bool inTeleportGrace(uint64_t nowMs) const noexcept
	{
		return hasTeleport_ && nowMs >= lastTeleportMs_ && (nowMs - lastTeleportMs_) < kDiscontinuityGraceMs;
	}

	bool inInteriorGrace(uint64_t nowMs) const noexcept
	{
		return hasInteriorChange_ && nowMs >= lastInteriorChangeMs_
			&& (nowMs - lastInteriorChangeMs_) < kDiscontinuityGraceMs;
	}

	bool inDiscontinuityGrace(uint64_t nowMs) const noexcept
	{
		return hasDiscontinuity_ && nowMs >= lastDiscontinuityMs_
			&& (nowMs - lastDiscontinuityMs_) < kDiscontinuityGraceMs;
	}

	bool notifyTeleport(uint64_t nowMs) noexcept
	{
		const VwState prev = state_;
		hasTeleport_ = true;
		hasDiscontinuity_ = true;
		lastTeleportMs_ = nowMs;
		lastDiscontinuityMs_ = nowMs;
		stableDwellStartMs_ = 0;
		suspendedConfirmCount_ = 0;
		suspendedConfirmWindowStartMs_ = 0;
		state_ = VwState::Unknown;
		return state_ != prev;
	}

	bool notifyInteriorChange(uint64_t nowMs) noexcept
	{
		const VwState prev = state_;
		hasInteriorChange_ = true;
		hasDiscontinuity_ = true;
		lastInteriorChangeMs_ = nowMs;
		lastDiscontinuityMs_ = nowMs;
		stableDwellStartMs_ = 0;
		suspendedConfirmCount_ = 0;
		suspendedConfirmWindowStartMs_ = 0;
		state_ = VwState::Unknown;
		return state_ != prev;
	}

	// Called when a live CreateObject matches an existing cached entry in currentInterior.
	// Returns true if VwState changed.
	bool onLiveMatch(uint64_t nowMs) noexcept
	{
		lastConfirmMs_ = nowMs;
		if (state_ == VwState::SuspendedOtherVw)
		{
			if (suspendedConfirmWindowStartMs_ == 0 || nowMs < suspendedConfirmWindowStartMs_
				|| (nowMs - suspendedConfirmWindowStartMs_) > kSuspendedRecoveryWindowMs)
			{
				suspendedConfirmWindowStartMs_ = nowMs;
				suspendedConfirmCount_ = 1;
			}
			else
			{
				++suspendedConfirmCount_;
			}
			if (suspendedConfirmCount_ >= 2)
			{
				state_ = VwState::ConfirmedMainVw;
				suspendedConfirmCount_ = 0;
				suspendedConfirmWindowStartMs_ = 0;
				return true;
			}
			return false;
		}
		if (state_ != VwState::ConfirmedMainVw)
		{
			state_ = VwState::ConfirmedMainVw;
			return true;
		}
		return false;
	}

	// Updates player position, detects unannounced teleports (> 150 m jump), and tracks dwell speed.
	// Returns true if a teleport discontinuity was detected.
	bool updatePosition(float x, float y, float z, uint64_t nowMs, float& outSpeedMps) noexcept
	{
		outSpeedMps = 0.0f;
		if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
		{
			stableDwellStartMs_ = 0;
			return false;
		}
		bool jumped = false;
		if (hasLastPos_ && nowMs < lastPosMs_)
		{
			lastPosX_ = x;
			lastPosY_ = y;
			lastPosZ_ = z;
			lastPosMs_ = nowMs;
			stableDwellStartMs_ = 0;
			return false;
		}
		if (hasLastPos_ && nowMs > lastPosMs_)
		{
			const float dx = x - lastPosX_;
			const float dy = y - lastPosY_;
			const float dz = z - lastPosZ_;
			const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
			const float dtSec = static_cast<float>(nowMs - lastPosMs_) * 0.001f;
			if (!std::isfinite(dist) || dist > kTeleportJumpMeters)
			{
				notifyTeleport(nowMs);
				jumped = true;
			}
			else if (dtSec > 1e-4f)
			{
				outSpeedMps = dist / dtSec;
			}
		}
		lastPosX_ = x;
		lastPosY_ = y;
		lastPosZ_ = z;
		lastPosMs_ = nowMs;
		hasLastPos_ = true;

		if (jumped || !std::isfinite(outSpeedMps) || outSpeedMps >= kMaxDwellSpeedMps)
			stableDwellStartMs_ = 0;
		else if (stableDwellStartMs_ == 0)
			stableDwellStartMs_ = nowMs;

		return jumped;
	}

	ReconcileAction evaluateDwell(
		bool spawned, uint64_t nowMs, float speedMps, uint32_t cachedInConfirm, uint32_t matchedInConfirm) noexcept
	{
		if (!spawned || inDiscontinuityGrace(nowMs) || speedMps >= kMaxDwellSpeedMps)
			return ReconcileAction::None;

		if (state_ == VwState::Unknown)
		{
			const bool dwelledEnough = stableDwellStartMs_ != 0 && nowMs >= stableDwellStartMs_
				&& (nowMs - stableDwellStartMs_) >= kSuspendDwellMs;
			if (dwelledEnough && cachedInConfirm >= 3 && matchedInConfirm == 0)
			{
				state_ = VwState::SuspendedOtherVw;
				suspendedConfirmCount_ = 0;
				suspendedConfirmWindowStartMs_ = 0;
				return ReconcileAction::SuspendOtherVw;
			}
			return ReconcileAction::None;
		}

		if (state_ == VwState::ConfirmedMainVw && cachedInConfirm > matchedInConfirm)
		{
			const float overlapRatio = cachedInConfirm > 0
				? static_cast<float>(matchedInConfirm) / static_cast<float>(cachedInConfirm)
				: 0.0f;
			const bool partialEdit = matchedInConfirm >= 2 || overlapRatio >= 0.25f;
			const bool wholeNeighborhoodDeleted = (matchedInConfirm == 0)
				&& lastConfirmMs_ != 0 && nowMs >= lastConfirmMs_
				&& (nowMs - lastConfirmMs_) <= kWholeNeighborhoodConfirmWindowMs
				&& lastDiscontinuityMs_ < lastConfirmMs_;
			if (partialEdit || wholeNeighborhoodDeleted)
				return ReconcileAction::ReconcileMissing;
		}

		return ReconcileAction::None;
	}

	static bool shouldEvictOnMiss(uint8_t missCount, uint8_t confirmCount) noexcept
	{
		return missCount >= 2 || (missCount >= 1 && confirmCount <= 1);
	}

private:
	VwState state_ = VwState::Unknown;
	bool hasTeleport_ = false;
	bool hasInteriorChange_ = false;
	bool hasDiscontinuity_ = false;
	uint64_t lastTeleportMs_ = 0;
	uint64_t lastInteriorChangeMs_ = 0;
	uint64_t lastDiscontinuityMs_ = 0;
	uint64_t lastConfirmMs_ = 0;
	uint64_t stableDwellStartMs_ = 0;
	uint8_t suspendedConfirmCount_ = 0;
	uint64_t suspendedConfirmWindowStartMs_ = 0;
	bool hasLastPos_ = false;
	float lastPosX_ = 0.0f, lastPosY_ = 0.0f, lastPosZ_ = 0.0f;
	uint64_t lastPosMs_ = 0;
};

// Single persistent background writer thread for atomic .sdmc persistence.
// Joins cleanly on shutdown() and destruction to avoid std::terminate(), and supports
// cancelling/draining jobs targeting a specific path before deleting that file on disk.
class BackgroundWriter
{
public:
	using WriteFn = std::function<bool(
		const std::filesystem::path& dir, const std::filesystem::path& dstPath, const std::vector<uint8_t>& bytes)>;

	explicit BackgroundWriter(WriteFn fn) : writeFn_(std::move(fn)) {}
	~BackgroundWriter() { shutdown(); }
	BackgroundWriter(const BackgroundWriter&) = delete;
	BackgroundWriter& operator=(const BackgroundWriter&) = delete;

	uint64_t enqueue(std::filesystem::path dir, std::filesystem::path dstPath, std::vector<uint8_t> bytes)
	{
		std::lock_guard lock(mtx_);
		if (!started_)
		{
			stopRequested_ = false;
			started_ = true;
			worker_ = std::thread([this]() { run(); });
		}
		const uint64_t gen = ++nextGen_;
		pending_ = Job { std::move(dir), std::move(dstPath), std::move(bytes), gen };
		hasPending_ = true;
		cv_.notify_one();
		return gen;
	}

	void waitForGeneration(uint64_t gen, uint64_t timeoutMs)
	{
		if (gen == 0)
			return;
		std::unique_lock lock(mtx_);
		if (!started_)
			return;
		doneCv_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&]() {
			return completedGen_ >= gen;
		});
	}

	void cancelAndWaitForPath(const std::filesystem::path& path)
	{
		std::unique_lock lock(mtx_);
		if (hasPending_ && pending_.dstPath == path)
		{
			if (pending_.generation > completedGen_)
				completedGen_ = pending_.generation;
			pending_ = {};
			hasPending_ = false;
			doneCv_.notify_all();
		}
		if (!started_)
			return;
		doneCv_.wait(lock, [&]() {
			return !inFlight_ || inFlightPath_ != path;
		});
	}

	void shutdown()
	{
		std::thread toJoin;
		{
			std::lock_guard lock(mtx_);
			if (!started_)
				return;
			stopRequested_ = true;
			cv_.notify_all();
			toJoin = std::move(worker_);
			started_ = false;
		}
		if (toJoin.joinable())
			toJoin.join();
	}

	std::atomic<size_t> lastWrittenBytes { 0 };

private:
	struct Job
	{
		std::filesystem::path dir;
		std::filesystem::path dstPath;
		std::vector<uint8_t> bytes;
		uint64_t generation = 0;
	};

	void run()
	{
		while (true)
		{
			Job job;
			{
				std::unique_lock lock(mtx_);
				cv_.wait(lock, [&]() { return stopRequested_ || hasPending_; });
				if (!hasPending_ && stopRequested_)
					break;
				job = std::move(pending_);
				hasPending_ = false;
				inFlight_ = true;
				inFlightPath_ = job.dstPath;
			}
			if (writeFn_ && writeFn_(job.dir, job.dstPath, job.bytes))
				lastWrittenBytes.store(job.bytes.size(), std::memory_order_relaxed);
			{
				std::lock_guard lock(mtx_);
				inFlight_ = false;
				inFlightPath_.clear();
				if (job.generation > completedGen_)
					completedGen_ = job.generation;
				doneCv_.notify_all();
			}
		}
	}

	WriteFn writeFn_;
	std::mutex mtx_;
	std::condition_variable cv_;
	std::condition_variable doneCv_;
	std::thread worker_;
	bool started_ = false;
	bool stopRequested_ = false;
	bool hasPending_ = false;
	bool inFlight_ = false;
	std::filesystem::path inFlightPath_;
	Job pending_;
	uint64_t nextGen_ = 0;
	uint64_t completedGen_ = 0;
};

// Runtime lifecycle (game thread, implemented in client/map_cache.cpp).
void initForServer(std::string_view host, uint16_t port);
void shutdownServer();
void flushAndShutdown();
void tick(bool spawned, const net::Vec3& playerPos, uint8_t interior, uint64_t nowMs);

// Discontinuity hooks (called from session.cpp).
void notifyTeleport(uint64_t nowMs);
void notifyInteriorChange(uint8_t newInterior, uint64_t nowMs);

// Live object hooks (called from world.cpp).
uint32_t onLiveCreateObject(int32_t modelId, const net::Vec3& pos, const net::Vec3& rot,
	float drawDist, uint8_t interior, bool isStaticEligible,
	const std::array<materials::Slot, materials::MaxSlots>& mats, uint16_t matMask,
	bool minimapInvisible, bool hasLiveActor);
void onLiveActorReady(uint32_t handle);
void onLiveUpdateMaterials(uint32_t handle,
	const std::array<materials::Slot, materials::MaxSlots>& mats, uint16_t matMask,
	bool minimapInvisible);
void onLiveMarkDynamic(uint32_t handle);
void onLiveDestroyObject(uint32_t handle, DestroyReason reason,
	bool spawned, const net::Vec3& playerPos, uint8_t currentInterior, uint64_t nowMs);

// Shared query contract for minimap_overlay (game thread only).
void forEachInactiveOverlayCandidate(uint8_t interior,
	void (*fn)(const world::OverlayCandidate&, void*), void* ctx);

// Shared query contract for far_objects (game thread only).
void forEachFarCandidate(uint8_t interior, float centerX, float centerY, float maxDistMeters,
	void (*fn)(const FarCandidate&, void*), void* ctx);
bool copyMaterialOverrides(uint32_t handle, std::vector<std::pair<uint8_t, materials::Slot>>& out);

// Config & commands.
bool enabled();
void setEnabled(bool on);
int ttlDays();
void setTtlDays(int days);
VwState vwState();
void clearActiveServerCache();
Status status();
}
