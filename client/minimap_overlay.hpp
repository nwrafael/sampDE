#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <string_view>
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

enum class Category : uint8_t
{
	Ignore = 0,
	Terrain = 1,
	Road = 2,
	Building = 3,
};
using FootprintCategory = Category;

// Default FColor palette (0xAARRGGBB) — linear values tuned for SceneCapture2D sRGB output
// to produce crisp native-GTA-SA-style contrast over ocean RGB(121, 194, 243).
constexpr uint32_t ColorTerrain = 0xFF2E421Cu;
constexpr uint32_t ColorRoad = 0xFF181A1Eu;
constexpr uint32_t ColorBuilding = 0xFF64666Cu;

// Constant out-of-range UVs within FVector2DHalf FP16 range (+-65504) to suppress gang-zone border SDF artifacts.
constexpr float SuppressBorderUvMin = -16000.0f;
constexpr float SuppressBorderUvMax = 16000.0f;

struct ModelFootprint
{
	Category category = Category::Ignore;
	float minX = 0.0f, maxX = 0.0f;
	float minY = 0.0f, maxY = 0.0f;
	float minZ = 0.0f, maxZ = 0.0f;
	uint32_t fcolor = 0;
};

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

	// Exact linear world-to-radar projection with NO +-3000 clamp.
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

struct OverlayQuadInput
{
	float minX = 0.0f, maxX = 0.0f;
	float minY = 0.0f, maxY = 0.0f;
	float worldMaxZ = 0.0f;
	float posX = 0.0f, posY = 0.0f;
	float rightX = 1.0f, rightY = 0.0f;
	float fwdX = 0.0f, fwdY = 1.0f;
	Category category = Category::Ignore;
	uint32_t fcolor = 0;
};

namespace detail
{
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

	inline bool hasRoadToken(std::string_view name) noexcept
	{
		static constexpr std::array<std::string_view, 17> Tokens = {
			"road", "bridge", "hwy", "fwy", "freeway", "street", "asphalt", "runway",
			"pier", "dock", "ramp", "track", "rail", "highway", "overpass", "viaduct", "tarmac",
		};
		for (std::string_view tok : Tokens)
			if (containsTokenCI(name, tok))
				return true;
		return false;
	}

	inline bool hasTerrainToken(std::string_view name) noexcept
	{
		static constexpr std::array<std::string_view, 24> Tokens = {
			"island", "terrain", "ground", "grass", "sand", "beach", "plaza", "land",
			"cliff", "hill", "park", "rock", "mount", "mtn", "canyon", "desert",
			"dirt", "coast", "mesa", "boulder", "ridge", "slope", "hillside", "mound",
		};
		for (std::string_view tok : Tokens)
			if (containsTokenCI(name, tok))
				return true;
		return false;
	}
}

// Computes upward-facing walkable surface area from GTA SA DE CColData (boxes + decompressed triangles).
inline float computeWalkableArea(const GtaColData* colData, size_t maxTris = 4096) noexcept
{
	if (!colData)
		return 0.0f;

	float walkableArea = 0.0f;

	if (colData->boxes && colData->numBoxes > 0)
	{
		for (uint16_t i = 0; i < colData->numBoxes; ++i)
		{
			const GtaColBox& b = colData->boxes[i];
			const float dx = b.max[0] - b.min[0];
			const float dy = b.max[1] - b.min[1];
			if (std::isfinite(dx) && std::isfinite(dy) && dx > 0.0f && dy > 0.0f)
				walkableArea += dx * dy;
		}
	}

	if (colData->tris && colData->vertices && colData->numTriangles > 0)
	{
		const size_t triCount = std::min<size_t>(colData->numTriangles, maxTris);
		for (size_t i = 0; i < triCount; ++i)
		{
			const GtaColTriangle& t = colData->tris[i];
			// Classic GTA COL vertex indices fit in uint16_t; reject corrupt indices.
			if (t.a >= 65536u || t.b >= 65536u || t.c >= 65536u)
				continue;
			const GtaColVertex& va = colData->vertices[t.a];
			const GtaColVertex& vb = colData->vertices[t.b];
			const GtaColVertex& vc = colData->vertices[t.c];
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
			if (std::fabs(nz) / len > 0.707f)
				walkableArea += 0.5f * len;
		}
	}

	return walkableArea;
}

// Zero-hardcode model classification from local AABB, walkable surface area, and generic asset name tokens.
inline ModelFootprint classifyModelGeometry(
	const float boundMin[3], const float boundMax[3], float walkableArea, std::string_view assetNameLower) noexcept
{
	if (!boundMin || !boundMax)
		return {};
	for (int i = 0; i < 3; ++i)
		if (!std::isfinite(boundMin[i]) || !std::isfinite(boundMax[i]) || boundMax[i] < boundMin[i])
			return {};

	const float width = boundMax[0] - boundMin[0];
	const float length = boundMax[1] - boundMin[1];
	const float height = boundMax[2] - boundMin[2];
	const float area = width * length;
	const float maxDim = std::max(width, length);
	const float minDim = std::max(0.01f, std::min(width, length));
	const float aspect = maxDim / minDim;

	// Noise rejection: tiny props, corrupt bounds, thin vertical fences/billboards.
	if (maxDim < 3.5f || area < 12.0f || maxDim > 1000.0f)
		return {};
	if (walkableArea < 6.0f && height > 2.5f && minDim < 1.5f)
		return {};

	ModelFootprint fp;
	fp.minX = boundMin[0];
	fp.maxX = boundMax[0];
	fp.minY = boundMin[1];
	fp.maxY = boundMax[1];
	fp.minZ = boundMin[2];
	fp.maxZ = boundMax[2];

	// Priority 1: Explicit road/bridge/runway token
	if (detail::hasRoadToken(assetNameLower))
	{
		fp.category = Category::Road;
		fp.fcolor = ColorRoad;
		return fp;
	}

	// Priority 2: Explicit terrain/mountain/rock/grass token (never demoted to Building or Road regardless of height/aspect)
	if (detail::hasTerrainToken(assetNameLower))
	{
		fp.category = Category::Terrain;
		fp.fcolor = ColorTerrain;
		return fp;
	}

	// Priority 3: Geometric road / flat walkable deck
	if (walkableArea >= 12.0f && height <= 8.0f && (aspect >= 2.0f || (minDim >= 5.0f && height <= 3.0f)))
	{
		fp.category = Category::Road;
		fp.fcolor = ColorRoad;
		return fp;
	}

	// Priority 4: Geometric terrain / island / plaza
	if (area >= 200.0f && walkableArea >= 80.0f && height <= std::max(12.0f, 0.35f * minDim))
	{
		fp.category = Category::Terrain;
		fp.fcolor = ColorTerrain;
		return fp;
	}

	// Priority 5: Building / Structure
	if ((area >= 25.0f && height > 4.0f) || area >= 50.0f)
	{
		fp.category = Category::Building;
		fp.fcolor = ColorBuilding;
		return fp;
	}

	return {};
}

// Returns true when colModel has populated collision geometry (boxes or triangles).
inline bool hasPopulatedColData(const GtaColModel* col) noexcept
{
	if (!col || !col->colData)
		return false;
	const auto* data = reinterpret_cast<const GtaColData*>(col->colData);
	return data->numBoxes > 0 || data->numTriangles > 0;
}

// Fallback classification after streaming retries expire for models with permanently empty colData:
// only road/terrain-named models with valid bounds are classified from boundBox.
inline ModelFootprint classifyEmptyColFallback(const GtaColModel* col, std::string_view assetNameLower) noexcept
{
	if (!col)
		return {};
	if (!detail::hasRoadToken(assetNameLower) && !detail::hasTerrainToken(assetNameLower))
		return {};
	return classifyModelGeometry(col->boundMin, col->boundMax, 0.0f, assetNameLower);
}

// Extracts a classified ModelFootprint directly from a GtaColModel pointer + lowercased asset name.
inline ModelFootprint extractModelFootprint(const GtaColModel* col, std::string_view assetNameLower) noexcept
{
	if (!hasPopulatedColData(col))
		return {};
	const auto* data = reinterpret_cast<const GtaColData*>(col->colData);
	const float walkableArea = computeWalkableArea(data);
	return classifyModelGeometry(col->boundMin, col->boundMax, walkableArea, assetNameLower);
}

// Computes 2D right/forward basis vectors from SA-MP Euler degrees (R = Rz * Ry * Rx, matching CMatrix::SetRotate).
inline void eulerToBasis2D(float rxDeg, float ryDeg, float rzDeg,
	float& outRightX, float& outRightY, float& outFwdX, float& outFwdY) noexcept
{
	constexpr float DegToRad = std::numbers::pi_v<float> / 180.0f;
	const float rx = rxDeg * DegToRad;
	const float ry = ryDeg * DegToRad;
	const float rz = rzDeg * DegToRad;
	const float cx = std::cos(rx), sx = std::sin(rx);
	const float cy = std::cos(ry), sy = std::sin(ry);
	const float cz = std::cos(rz), sz = std::sin(rz);
	// R = Rz * Ry * Rx:
	// Col 0 (right):   (cz * cy, sz * cy, -sy)
	// Col 1 (forward): (cz * sy * sx - sz * cx, sz * sy * sx + cz * cx, cy * sx)
	outRightX = cz * cy;
	outRightY = sz * cy;
	outFwdX = cz * sy * sx - sz * cx;
	outFwdY = sz * sy * sx + cz * cx;
}

// Quantizes player Z into 10 m buckets to prevent rebuilds during normal walking/driving.
inline int32_t computeZBandBucket(float playerZ) noexcept
{
	if (!std::isfinite(playerZ))
		return 0;
	return static_cast<int32_t>(std::floor(playerZ / 10.0f));
}

inline bool isZIntervalInBand(float worldMinZ, float worldMaxZ, int32_t zBandBucket, bool pauseMap) noexcept
{
	if (!std::isfinite(worldMinZ) || !std::isfinite(worldMaxZ))
		return false;
	if (worldMinZ > worldMaxZ)
		std::swap(worldMinZ, worldMaxZ);
	const float bucketCenterZ = static_cast<float>(zBandBucket) * 10.0f + 5.0f;
	const float bandMinZ = bucketCenterZ - 60.0f;
	const float bandMaxZ = bucketCenterZ + ((pauseMap && bucketCenterZ <= 150.0f) ? 120.0f : 40.0f);
	return worldMinZ <= bandMaxZ && worldMaxZ >= bandMinZ;
}

inline bool isObjectInZBand(float objZ, int32_t zBandBucket, bool pauseMap) noexcept
{
	return isZIntervalInBand(objZ, objZ, zBandBucket, pauseMap);
}

// Deterministic in-place sort: Terrain -> Road -> Building, ascending worldMaxZ within each category.
inline void sortOverlayQuads(std::vector<OverlayQuadInput>& quads)
{
	std::sort(quads.begin(), quads.end(), [](const OverlayQuadInput& a, const OverlayQuadInput& b) {
		if (a.category != b.category)
			return static_cast<uint8_t>(a.category) < static_cast<uint8_t>(b.category);
		return a.worldMaxZ < b.worldMaxZ;
	});
}

// Builds oriented 4-corner quads in ZonesMesh local space using pre-reserved buffers (zero reallocations).
inline void buildOrientedOverlayMesh(
	const std::vector<OverlayQuadInput>& sortedQuads,
	const RadarTransform& xform,
	float zonesBaseZ,
	float engineZStep,
	std::vector<UeVec3>& outVerts,
	std::vector<int32_t>& outTris,
	std::vector<UeVec2>& outUv0,
	std::vector<UeVec2>& outUv1,
	std::vector<uint32_t>& outColors)
{
	outVerts.clear();
	outTris.clear();
	outUv0.clear();
	outUv1.clear();
	outColors.clear();

	const size_t quadCount = sortedQuads.size();
	if (quadCount == 0)
		return;

	const float safeBaseZ = std::max(0.01f, zonesBaseZ);
	const float maxNegDepth = safeBaseZ * 0.5f;
	const float safeEngineStep = std::max(1e-4f, engineZStep);
	const float step = std::min(safeEngineStep, maxNegDepth / static_cast<float>(quadCount + 1));
	const float expectedSign = -(xform.planeExtentX * xform.planeExtentY);

	for (size_t i = 0; i < quadCount; ++i)
	{
		const OverlayQuadInput& q = sortedQuads[i];
		const float z = -static_cast<float>(quadCount - i) * step;

		auto corner = [&](float lx, float ly) -> UeVec2 {
			const float wx = q.posX + q.rightX * lx + q.fwdX * ly;
			const float wy = q.posY + q.rightY * lx + q.fwdY * ly;
			return xform.gtaToRadar(wx, wy);
		};

		// Local corners: c0 = NW (minX, maxY), c1 = NE (maxX, maxY), c2 = SW (minX, minY), c3 = SE (maxX, minY)
		const UeVec2 p0 = corner(q.minX, q.maxY);
		const UeVec2 p1 = corner(q.maxX, q.maxY);
		const UeVec2 p2 = corner(q.minX, q.minY);
		const UeVec2 p3 = corner(q.maxX, q.minY);

		const int32_t v = static_cast<int32_t>(outVerts.size());
		outVerts.push_back({ p0.x, p0.y, z });
		outVerts.push_back({ p1.x, p1.y, z });
		outVerts.push_back({ p2.x, p2.y, z });
		outVerts.push_back({ p3.x, p3.y, z });

		for (int c = 0; c < 4; ++c)
		{
			outUv0.push_back({ SuppressBorderUvMin, SuppressBorderUvMin });
			outUv1.push_back({ SuppressBorderUvMax, SuppressBorderUvMax });
			outColors.push_back(q.fcolor);
		}

		// Automatic front-face winding guard (matches UGTARadar::AppendZoneQuad at yaw = 0).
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

// Returns true when a SA-MP SetObjectMaterial slot is the invisible/transparent idiom
// (Texture slot with empty or "none" txd/tex and abgr == 0).
inline bool isInvisibleTextureSlot(bool isTexture, std::string_view txd, std::string_view tex, uint32_t abgr) noexcept
{
	if (!isTexture || abgr != 0)
		return false;
	auto isNoneOrEmpty = [](std::string_view s) noexcept {
		if (s.empty())
			return true;
		if (s.size() != 4)
			return false;
		return std::tolower(static_cast<unsigned char>(s[0])) == 'n'
			&& std::tolower(static_cast<unsigned char>(s[1])) == 'o'
			&& std::tolower(static_cast<unsigned char>(s[2])) == 'n'
			&& std::tolower(static_cast<unsigned char>(s[3])) == 'e';
	};
	return isNoneOrEmpty(txd) && isNoneOrEmpty(tex);
}

constexpr uint64_t kObjectRebuildCooldownMs = 250;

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
void updatePlayerState(float playerZ, uint8_t interior);
}
