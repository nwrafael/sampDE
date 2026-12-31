#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <vector>

namespace sampde::world_map
{
inline constexpr float kStockWorldHalfExtent = 3000.0f;
inline constexpr float kStockGpsEdgeMargin = 2950.0f;
inline constexpr float kMaxCustomWorldCoord = 15000.0f;
inline constexpr float kDefaultPanMarginMeters = 600.0f;

struct Vec2
{
	float x = 0.0f;
	float y = 0.0f;
};

struct Vec3
{
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;
};

struct Vec4
{
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;
	float w = 0.0f;
};

inline Vec3 gtaToUeCm(const Vec3& gta) noexcept
{
	return { gta.x * 100.0f, -gta.y * 100.0f, gta.z * 100.0f };
}

inline Vec3 ueCmToGta(const Vec3& ue) noexcept
{
	return { ue.x * 0.01f, -ue.y * 0.01f, ue.z * 0.01f };
}

inline bool isOutsideStockMap(float x, float y, float threshold = kStockGpsEdgeMargin) noexcept
{
	return std::fabs(x) > threshold || std::fabs(y) > threshold;
}

inline bool shouldBypassStockWaypointBounds(float gtaX, float gtaY) noexcept
{
	return std::isfinite(gtaX) && std::isfinite(gtaY)
		&& isOutsideStockMap(gtaX, gtaY, kStockGpsEdgeMargin)
		&& std::fabs(gtaX) <= kMaxCustomWorldCoord
		&& std::fabs(gtaY) <= kMaxCustomWorldCoord;
}

inline float dist2D(float ax, float ay, float bx, float by) noexcept
{
	const float dx = bx - ax;
	const float dy = by - ay;
	return std::sqrt(dx * dx + dy * dy);
}

inline float distSq2D(float ax, float ay, float bx, float by) noexcept
{
	const float dx = bx - ax;
	const float dy = by - ay;
	return dx * dx + dy * dy;
}

struct WorldBounds2D
{
	float minX = 0.0f;
	float maxX = 0.0f;
	float minY = 0.0f;
	float maxY = 0.0f;
	bool valid = false;

	void reset() noexcept
	{
		minX = maxX = minY = maxY = 0.0f;
		valid = false;
	}

	void include(float x, float y) noexcept
	{
		if (!std::isfinite(x) || !std::isfinite(y))
			return;
		if (std::fabs(x) > kMaxCustomWorldCoord || std::fabs(y) > kMaxCustomWorldCoord)
			return;
		if (!valid)
		{
			minX = maxX = x;
			minY = maxY = y;
			valid = true;
			return;
		}
		if (x < minX) minX = x;
		if (x > maxX) maxX = x;
		if (y < minY) minY = y;
		if (y > maxY) maxY = y;
	}

	bool extendsBeyondStock() const noexcept
	{
		return valid
			&& (minX < -kStockWorldHalfExtent || maxX > kStockWorldHalfExtent
				|| minY < -kStockWorldHalfExtent || maxY > kStockWorldHalfExtent);
	}
};

// Expands AGTARadar's ZoomedInPositionBounds / ZoomedOutPositionBounds FVector4 by the delta
// that custom server objects extend beyond stock [-3000, +3000], preserving stock framing on
// unchanged edges. Auto-detects component order ((MinX,MaxX,MinY,MaxY) vs (MinX,MinY,MaxX,MaxY))
// and coordinate scale (UE4 cm with negated Y, GTA meters, or normalized map units).
inline Vec4 computeExpandedPanBounds(
	const Vec4& stockBounds,
	const WorldBounds2D& customBounds,
	float marginMeters = kDefaultPanMarginMeters) noexcept
{
	if (!customBounds.extendsBeyondStock())
		return stockBounds;

	const float clampedMinX = std::max(-kMaxCustomWorldCoord, customBounds.minX - marginMeters);
	const float clampedMaxX = std::min(kMaxCustomWorldCoord, customBounds.maxX + marginMeters);
	const float clampedMinY = std::max(-kMaxCustomWorldCoord, customBounds.minY - marginMeters);
	const float clampedMaxY = std::min(kMaxCustomWorldCoord, customBounds.maxY + marginMeters);

	const float deltaNegX = std::max(0.0f, -kStockWorldHalfExtent - clampedMinX);
	const float deltaPosX = std::max(0.0f, clampedMaxX - kStockWorldHalfExtent);
	const float deltaNegY = std::max(0.0f, -kStockWorldHalfExtent - clampedMinY);
	const float deltaPosY = std::max(0.0f, clampedMaxY - kStockWorldHalfExtent);

	if (deltaNegX <= 0.0f && deltaPosX <= 0.0f && deltaNegY <= 0.0f && deltaPosY <= 0.0f)
		return stockBounds;

	const float absMax = std::max(
		std::max(std::fabs(stockBounds.x), std::fabs(stockBounds.y)),
		std::max(std::fabs(stockBounds.z), std::fabs(stockBounds.w)));
	if (absMax < 1e-4f || !std::isfinite(absMax))
		return stockBounds;

	const bool isUeCm = absMax > 20000.0f;
	const bool isGtaMeters = !isUeCm && absMax > 50.0f;
	const float scale = isUeCm ? 100.0f : (isGtaMeters ? 1.0f : (absMax / kStockWorldHalfExtent));

	// In UE4 world space, ueY = -gtaY * 100, so GTA +Y expands toward -ueY and GTA -Y expands toward +ueY.
	const float dNegY = isUeCm ? deltaPosY : deltaNegY;
	const float dPosY = isUeCm ? deltaNegY : deltaPosY;

	Vec4 out = stockBounds;
	// Layout A: (MinX, MaxX, MinY, MaxY) -> x < 0, y > 0, z < 0, w > 0.
	if (stockBounds.x <= 0.0f && stockBounds.y >= 0.0f && stockBounds.z <= 0.0f && stockBounds.w >= 0.0f
		&& stockBounds.x < stockBounds.y && stockBounds.z < stockBounds.w)
	{
		out.x -= deltaNegX * scale;
		out.y += deltaPosX * scale;
		out.z -= dNegY * scale;
		out.w += dPosY * scale;
		return out;
	}
	// Layout B: (MinX, MinY, MaxX, MaxY) -> x < 0, y < 0, z > 0, w > 0.
	if (stockBounds.x <= 0.0f && stockBounds.y <= 0.0f && stockBounds.z >= 0.0f && stockBounds.w >= 0.0f
		&& stockBounds.x < stockBounds.z && stockBounds.y < stockBounds.w)
	{
		out.x -= deltaNegX * scale;
		out.y -= dNegY * scale;
		out.z += deltaPosX * scale;
		out.w += dPosY * scale;
		return out;
	}
	// Layout C: symmetric half-extents (halfX, halfY, ...), all non-negative.
	if (stockBounds.x > 0.0f && stockBounds.y > 0.0f)
	{
		const float maxDX = std::max(deltaNegX, deltaPosX);
		const float maxDY = std::max(deltaNegY, deltaPosY);
		out.x += maxDX * scale;
		out.y += maxDY * scale;
		return out;
	}
	return stockBounds;
}

// Road segment / drivable surface descriptor extracted from live or cached server map objects.
struct RoadSample
{
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;
	float rightX = 1.0f;
	float rightY = 0.0f;
	float fwdX = 0.0f;
	float fwdY = 1.0f;
	float halfExtentRight = 6.0f;
	float halfExtentFwd = 6.0f;
	float costMult = 1.0f; // 1.0 = paved/dirt road, >1.0 = fallback bridge/flat deck
	float rightZ = 0.0f;
	float fwdZ = 0.0f;
};

// Spatial-grid-indexed road navigation graph built lazily when server map objects change.
class RoadGraph
{
public:
	static constexpr float kCellSize = 24.0f;
	static constexpr float kMergeDistXY = 10.0f;
	static constexpr float kMergeDistZ = 6.0f;
	static constexpr float kMaxEdgeDistXY = 48.0f;
	static constexpr float kMaxGapBridgeDistXY = 72.0f;
	static constexpr float kMaxEdgeDistZ = 16.0f;
	static constexpr size_t kMaxEdgesPerNode = 8;
	static constexpr size_t kMaxNodes = 16384;

	struct Node
	{
		float x = 0.0f;
		float y = 0.0f;
		float z = 0.0f;
		float costMult = 1.0f;
		uint32_t edgeStart = 0;
		uint16_t edgeCount = 0;
	};

	struct Edge
	{
		uint32_t to = 0;
		float cost = 0.0f;
	};

	void clear()
	{
		nodes_.clear();
		edges_.clear();
		grid_.clear();
	}

	bool empty() const noexcept { return nodes_.empty(); }
	size_t nodeCount() const noexcept { return nodes_.size(); }
	size_t edgeCount() const noexcept { return edges_.size(); }
	const std::vector<Node>& nodes() const noexcept { return nodes_; }
	const std::vector<Edge>& edges() const noexcept { return edges_; }

	void build(const std::vector<RoadSample>& samples)
	{
		clear();
		if (samples.empty())
			return;

		nodes_.reserve(std::min(samples.size() * 2, kMaxNodes));

		for (const RoadSample& s : samples)
		{
			if (nodes_.size() >= kMaxNodes)
				break;
			if (!std::isfinite(s.x) || !std::isfinite(s.y) || !std::isfinite(s.z))
				continue;
			if (std::fabs(s.x) > kMaxCustomWorldCoord || std::fabs(s.y) > kMaxCustomWorldCoord)
				continue;

			const float hr = std::clamp(s.halfExtentRight, 0.0f, 120.0f);
			const float hf = std::clamp(s.halfExtentFwd, 0.0f, 120.0f);

			// Sample centerline along the longer 3D horizontal axis so sloped bridges/ramps preserve Z continuity.
			const bool alongRight = hr >= hf;
			const float majorHalf = alongRight ? hr : hf;
			const float axisX = alongRight ? s.rightX : s.fwdX;
			const float axisY = alongRight ? s.rightY : s.fwdY;
			const float axisZ = alongRight ? s.rightZ : s.fwdZ;
			const float axisLen = std::sqrt(axisX * axisX + axisY * axisY + axisZ * axisZ);

			if (majorHalf > 12.0f && axisLen > 1e-3f)
			{
				const float ux = axisX / axisLen;
				const float uy = axisY / axisLen;
				const float uz = axisZ / axisLen;
				const int steps = std::clamp(static_cast<int>(std::ceil((majorHalf * 2.0f) / 16.0f)), 2, 16);
				const float span = majorHalf * 0.95f;
				for (int i = 0; i <= steps && nodes_.size() < kMaxNodes; ++i)
				{
					const float t = -1.0f + 2.0f * (static_cast<float>(i) / static_cast<float>(steps));
					const float px = s.x + ux * (t * span);
					const float py = s.y + uy * (t * span);
					const float pz = s.z + uz * (t * span);
					addOrMergeNode(px, py, pz, s.costMult);
				}
			}
			else
			{
				addOrMergeNode(s.x, s.y, s.z, s.costMult);
			}
		}

		// Build adjacency edges by querying the local neighborhood (48m standard, plus up to 72m
		// directional gap-bridging for dead-end road/bridge endpoints so missing slabs don't break routes).
		struct CandidateEdge
		{
			uint32_t to;
			float dist;
			float cost;
			float dx;
			float dy;
		};
		std::vector<CandidateEdge> cands;
		std::vector<CandidateEdge> gapCands;
		cands.reserve(32);
		gapCands.reserve(16);
		edges_.reserve(nodes_.size() * 4);

		const int searchCells = static_cast<int>(std::ceil(kMaxGapBridgeDistXY / kCellSize));
		const float maxDistSq = kMaxEdgeDistXY * kMaxEdgeDistXY;
		const float maxGapSq = kMaxGapBridgeDistXY * kMaxGapBridgeDistXY;

		for (uint32_t i = 0; i < static_cast<uint32_t>(nodes_.size()); ++i)
		{
			const Node& a = nodes_[i];
			cands.clear();
			gapCands.clear();
			const int cx = cellCoord(a.x);
			const int cy = cellCoord(a.y);

			for (int dy = -searchCells; dy <= searchCells; ++dy)
			{
				for (int dx = -searchCells; dx <= searchCells; ++dx)
				{
					const auto it = grid_.find(cellKey(cx + dx, cy + dy));
					if (it == grid_.end())
						continue;
					for (uint32_t j : it->second)
					{
						if (j == i)
							continue;
						const Node& b = nodes_[j];
						if (std::fabs(a.z - b.z) > kMaxEdgeDistZ)
							continue;
						const float d2 = distSq2D(a.x, a.y, b.x, b.y);
						if (d2 > maxGapSq || d2 < 1e-4f)
							continue;
						const float d = std::sqrt(d2);
						const float avgMult = 0.5f * (a.costMult + b.costMult);
						const CandidateEdge ce { j, d, d * avgMult, b.x - a.x, b.y - a.y };
						if (d2 <= maxDistSq)
							cands.push_back(ce);
						else
							gapCands.push_back(ce);
					}
				}
			}

			if (cands.size() > kMaxEdgesPerNode)
			{
				std::partial_sort(
					cands.begin(),
					cands.begin() + kMaxEdgesPerNode,
					cands.end(),
					[](const CandidateEdge& l, const CandidateEdge& r) { return l.dist < r.dist; });
				cands.resize(kMaxEdgesPerNode);
			}

			// If this node is an endpoint (isolated, or all <=48m neighbors lie on one side),
			// bridge straight ahead across a missing road/bridge slab up to 72m.
			if (!gapCands.empty())
			{
				bool isEndpoint = cands.empty();
				float avgUx = 0.0f;
				float avgUy = 0.0f;
				if (!cands.empty())
				{
					for (const CandidateEdge& c : cands)
					{
						avgUx += c.dx / c.dist;
						avgUy += c.dy / c.dist;
					}
					const float meanLen = std::sqrt(avgUx * avgUx + avgUy * avgUy) / static_cast<float>(cands.size());
					if (meanLen > 0.70f)
					{
						isEndpoint = true;
						const float inv = 1.0f / std::sqrt(avgUx * avgUx + avgUy * avgUy);
						avgUx *= inv;
						avgUy *= inv;
					}
				}
				if (isEndpoint)
				{
					const CandidateEdge* bestGap = nullptr;
					for (const CandidateEdge& g : gapCands)
					{
						if (!cands.empty())
						{
							const float dot = (g.dx / g.dist) * avgUx + (g.dy / g.dist) * avgUy;
							if (dot > -0.35f)
								continue;
						}
						if (!bestGap || g.dist < bestGap->dist)
							bestGap = &g;
					}
					if (bestGap)
						cands.push_back(*bestGap);
				}
			}

			nodes_[i].edgeStart = static_cast<uint32_t>(edges_.size());
			nodes_[i].edgeCount = static_cast<uint16_t>(cands.size());
			for (const CandidateEdge& c : cands)
				edges_.push_back({ c.to, c.cost });
		}
	}

	// Returns nearest node index within maxDistMeters, or UINT32_MAX if none found.
	uint32_t findNearestNode(float x, float y, float z, float maxDistMeters, bool checkZ = false) const noexcept
	{
		if (nodes_.empty() || maxDistMeters <= 0.0f)
			return UINT32_MAX;

		const int cx = cellCoord(x);
		const int cy = cellCoord(y);
		const int radius = std::clamp(static_cast<int>(std::ceil(maxDistMeters / kCellSize)), 1, 12);
		const float maxDistSq = maxDistMeters * maxDistMeters;

		uint32_t best = UINT32_MAX;
		float bestScore = maxDistSq;

		for (int dy = -radius; dy <= radius; ++dy)
		{
			for (int dx = -radius; dx <= radius; ++dx)
			{
				const auto it = grid_.find(cellKey(cx + dx, cy + dy));
				if (it == grid_.end())
					continue;
				for (uint32_t idx : it->second)
				{
					const Node& n = nodes_[idx];
					const float dz = std::fabs(n.z - z);
					if (checkZ && dz > 25.0f)
						continue;
					const float d2 = distSq2D(x, y, n.x, n.y);
					if (d2 > maxDistSq)
						continue;
					const float score = d2 + (checkZ ? (dz * dz * 0.25f) : 0.0f);
					if (score < bestScore)
					{
						bestScore = score;
						best = idx;
					}
				}
			}
		}
		return best;
	}

private:
	static int cellCoord(float v) noexcept
	{
		return static_cast<int>(std::floor(v / kCellSize));
	}

	static int64_t cellKey(int cx, int cy) noexcept
	{
		return (static_cast<int64_t>(cx) << 32) | static_cast<uint32_t>(cy);
	}

	void addOrMergeNode(float x, float y, float z, float costMult)
	{
		const int cx = cellCoord(x);
		const int cy = cellCoord(y);
		const float mergeSq = kMergeDistXY * kMergeDistXY;

		for (int dy = -1; dy <= 1; ++dy)
		{
			for (int dx = -1; dx <= 1; ++dx)
			{
				const auto it = grid_.find(cellKey(cx + dx, cy + dy));
				if (it == grid_.end())
					continue;
				for (uint32_t idx : it->second)
				{
					Node& n = nodes_[idx];
					if (std::fabs(n.z - z) <= kMergeDistZ && distSq2D(n.x, n.y, x, y) <= mergeSq)
					{
						if (costMult < n.costMult)
							n.costMult = costMult;
						return;
					}
				}
			}
		}

		const uint32_t id = static_cast<uint32_t>(nodes_.size());
		nodes_.push_back({ x, y, z, costMult, 0, 0 });
		grid_[cellKey(cx, cy)].push_back(id);
	}

	std::vector<Node> nodes_;
	std::vector<Edge> edges_;
	std::unordered_map<int64_t, std::vector<uint32_t>> grid_;
};

// Resolves elevation for an out-of-bounds waypoint using the nearest custom road node when available.
inline float resolveCustomWaypointZ(
	const RoadGraph& graph, float gtaX, float gtaY, float fallbackZ, float maxSnapMeters = 80.0f) noexcept
{
	const uint32_t idx = graph.findNearestNode(gtaX, gtaY, fallbackZ, maxSnapMeters, false);
	if (idx != UINT32_MAX && idx < graph.nodes().size())
		return graph.nodes()[idx].z;
	return fallbackZ;
}

// Reusable A* pathfinder and stock<->custom route stitcher.
// Uses generation-stamped scratch arrays for zero per-query heap allocations after warmup.
class GpsRouter
{
public:
	static constexpr float kSnapRadiusMeters = 220.0f;
	static constexpr float kSimplifyEpsilonMeters = 1.5f;
	static constexpr float kStockGapThresholdMeters = 80.0f;
	static constexpr float kMinPointSpacingMeters = 1.0f;

	// Decides whether custom server-map routing should intercept or stitch a native GPS path.
	static bool shouldUseCustomRoute(
		const RoadGraph& graph,
		const Vec3& playerGta,
		const Vec3& targetGta,
		const Vec3* stockTargetToPlayer,
		size_t stockCount) noexcept
	{
		if (isOutsideStockMap(targetGta.x, targetGta.y) || isOutsideStockMap(playerGta.x, playerGta.y))
			return true;
		if (graph.empty())
			return false;
		if (!stockTargetToPlayer || stockCount < 2)
			return graph.findNearestNode(targetGta.x, targetGta.y, targetGta.z, kSnapRadiusMeters) != UINT32_MAX
				|| graph.findNearestNode(playerGta.x, playerGta.y, playerGta.z, kSnapRadiusMeters) != UINT32_MAX;

		// If stock path stopped far short of the target and a custom road exists near the target, stitch it.
		const float endGap = dist2D(stockTargetToPlayer[0].x, stockTargetToPlayer[0].y, targetGta.x, targetGta.y);
		if (endGap > kStockGapThresholdMeters
			&& graph.findNearestNode(targetGta.x, targetGta.y, targetGta.z, kSnapRadiusMeters) != UINT32_MAX)
			return true;

		return false;
	}

	// Routes from startGta -> targetGta on RoadGraph. Falls back to direct segment when no connected road exists.
	// Output is ordered startGta -> targetGta.
	bool route(const RoadGraph& graph, const Vec3& startGta, const Vec3& targetGta, std::vector<Vec3>& outStartToTarget)
	{
		outStartToTarget.clear();
		const float directDist = dist2D(startGta.x, startGta.y, targetGta.x, targetGta.y);
		if (directDist < 2.0f)
		{
			outStartToTarget.push_back(startGta);
			outStartToTarget.push_back(targetGta);
			return false;
		}

		if (graph.empty())
		{
			outStartToTarget.push_back(startGta);
			outStartToTarget.push_back(targetGta);
			return false;
		}

		const uint32_t startNode = graph.findNearestNode(startGta.x, startGta.y, startGta.z, kSnapRadiusMeters);
		const uint32_t goalNode = graph.findNearestNode(targetGta.x, targetGta.y, targetGta.z, kSnapRadiusMeters);
		if (startNode == UINT32_MAX || goalNode == UINT32_MAX)
		{
			outStartToTarget.push_back(startGta);
			outStartToTarget.push_back(targetGta);
			return false;
		}

		if (startNode == goalNode)
		{
			const auto& n = graph.nodes()[startNode];
			outStartToTarget.push_back(startGta);
			if (dist2D(startGta.x, startGta.y, n.x, n.y) > 4.0f && dist2D(targetGta.x, targetGta.y, n.x, n.y) > 4.0f)
				outStartToTarget.push_back({ n.x, n.y, n.z });
			outStartToTarget.push_back(targetGta);
			return true;
		}

		const bool found = runAStar(graph, startNode, goalNode, rawPath_);
		if (!found || rawPath_.empty())
		{
			outStartToTarget.push_back(startGta);
			outStartToTarget.push_back(targetGta);
			return false;
		}

		// Trim start/end road nodes that lie behind startGta or overshoot past targetGta.
		size_t firstIdx = 0;
		size_t lastIdx = rawPath_.size();
		if (lastIdx - firstIdx >= 2)
		{
			const Vec3& p0 = rawPath_[firstIdx];
			const Vec3& p1 = rawPath_[firstIdx + 1];
			const float dotStart = (p1.x - startGta.x) * (p0.x - startGta.x) + (p1.y - startGta.y) * (p0.y - startGta.y);
			if (dotStart < 0.0f)
				++firstIdx;
		}
		if (lastIdx - firstIdx >= 2)
		{
			const Vec3& pLast = rawPath_[lastIdx - 1];
			const Vec3& pPrev = rawPath_[lastIdx - 2];
			const float dotEnd = (pPrev.x - targetGta.x) * (pLast.x - targetGta.x) + (pPrev.y - targetGta.y) * (pLast.y - targetGta.y);
			if (dotEnd < 0.0f)
				--lastIdx;
		}

		// Prepend actual start and append actual target if offset from snapped nodes.
		assembled_.clear();
		assembled_.push_back(startGta);
		for (size_t i = firstIdx; i < lastIdx; ++i)
		{
			const Vec3& p = rawPath_[i];
			if (distSq2D(assembled_.back().x, assembled_.back().y, p.x, p.y) >= kMinPointSpacingMeters * kMinPointSpacingMeters)
				assembled_.push_back(p);
		}
		if (distSq2D(assembled_.back().x, assembled_.back().y, targetGta.x, targetGta.y) >= kMinPointSpacingMeters * kMinPointSpacingMeters)
			assembled_.push_back(targetGta);

		simplifyPolyline(assembled_, kSimplifyEpsilonMeters, outStartToTarget);
		return true;
	}

	// Optional callback querying GTA's native stock GPS pathfinder between two stock-map coordinates.
	// Must write points ordered endGta (index 0) -> startGta (index N-1) and return true when >= 2 points.
	using StockPathQueryFn = bool (*)(const Vec3& startGta, const Vec3& endGta, std::vector<Vec3>& outEndToStart, void* ctx);

	// Finds the best reachable stock-side bridge portal from a custom-map anchor using a single Dijkstra pass,
	// minimizing custom road cost + estimated stock distance (with gentle inland tie-breaking toward bridgeheads).
	// Output outAnchorToPortal is ordered customAnchorGta -> ... -> outPortalGta.
	bool findBestStockPortal(
		const RoadGraph& graph,
		const Vec3& customAnchorGta,
		const Vec3& stockEndpointGta,
		Vec3& outPortalGta,
		std::vector<Vec3>& outAnchorToPortal)
	{
		outAnchorToPortal.clear();
		if (graph.empty())
			return false;

		const uint32_t anchorNode = graph.findNearestNode(
			customAnchorGta.x, customAnchorGta.y, customAnchorGta.z, kSnapRadiusMeters);
		if (anchorNode == UINT32_MAX)
			return false;

		const auto& nodes = graph.nodes();
		const auto& edges = graph.edges();
		const size_t n = nodes.size();
		if (anchorNode >= n)
			return false;

		if (nodeGen_.size() < n)
		{
			nodeGen_.assign(n, 0);
			closedGen_.assign(n, 0);
			gScore_.resize(n);
			cameFrom_.resize(n);
		}
		if (++searchGen_ == 0)
		{
			std::fill(nodeGen_.begin(), nodeGen_.end(), 0);
			std::fill(closedGen_.begin(), closedGen_.end(), 0);
			searchGen_ = 1;
		}
		const uint32_t gen = searchGen_;

		openHeap_.clear();
		auto heapCmp = [](const HeapEntry& a, const HeapEntry& b) { return a.f > b.f; };

		nodeGen_[anchorNode] = gen;
		gScore_[anchorNode] = 0.0f;
		cameFrom_[anchorNode] = UINT32_MAX;
		openHeap_.push_back({ 0.0f, anchorNode });

		uint32_t bestPortal = UINT32_MAX;
		float bestScore = std::numeric_limits<float>::infinity();
		uint32_t expanded = 0;
		constexpr uint32_t kMaxPortalExpansions = static_cast<uint32_t>(RoadGraph::kMaxNodes);

		while (!openHeap_.empty() && expanded < kMaxPortalExpansions)
		{
			std::pop_heap(openHeap_.begin(), openHeap_.end(), heapCmp);
			const HeapEntry cur = openHeap_.back();
			openHeap_.pop_back();

			if (closedGen_[cur.node] == gen)
				continue;
			closedGen_[cur.node] = gen;
			++expanded;

			const auto& u = nodes[cur.node];
			const float gCur = gScore_[cur.node];

			// Once gCur alone exceeds bestScore, no further expansion can beat bestPortal.
			if (gCur >= bestScore)
				break;

			if (!isOutsideStockMap(u.x, u.y, kStockWorldHalfExtent))
			{
				const float stockStraight = dist2D(stockEndpointGta.x, stockEndpointGta.y, u.x, u.y);
				const float borderExtent = std::max(std::fabs(u.x), std::fabs(u.y));
				const float score = gCur + stockStraight * 1.15f + borderExtent * 0.15f;
				if (score < bestScore)
				{
					bestScore = score;
					bestPortal = cur.node;
				}
			}

			const uint32_t eEnd = u.edgeStart + u.edgeCount;
			for (uint32_t ei = u.edgeStart; ei < eEnd; ++ei)
			{
				const auto& e = edges[ei];
				if (closedGen_[e.to] == gen)
					continue;
				const float tentativeG = gCur + e.cost;
				if (nodeGen_[e.to] != gen || tentativeG < gScore_[e.to])
				{
					nodeGen_[e.to] = gen;
					gScore_[e.to] = tentativeG;
					cameFrom_[e.to] = cur.node;
					openHeap_.push_back({ tentativeG, e.to });
					std::push_heap(openHeap_.begin(), openHeap_.end(), heapCmp);
				}
			}
		}

		if (bestPortal == UINT32_MAX)
			return false;

		idxPath_.clear();
		for (uint32_t cur = bestPortal; cur != UINT32_MAX; cur = cameFrom_[cur])
		{
			idxPath_.push_back(cur);
			if (cur == anchorNode || idxPath_.size() > n)
				break;
		}
		if (idxPath_.empty() || idxPath_.back() != anchorNode)
			return false;

		rawPath_.clear();
		rawPath_.reserve(idxPath_.size());
		for (size_t i = idxPath_.size(); i-- > 0;)
		{
			const auto& nd = nodes[idxPath_[i]];
			rawPath_.push_back({ nd.x, nd.y, nd.z });
		}

		// Trim anchor node if it lies behind customAnchorGta along the first segment.
		size_t firstIdx = 0;
		if (rawPath_.size() >= 2)
		{
			const Vec3& p0 = rawPath_[0];
			const Vec3& p1 = rawPath_[1];
			const float dotStart = (p1.x - customAnchorGta.x) * (p0.x - customAnchorGta.x)
				+ (p1.y - customAnchorGta.y) * (p0.y - customAnchorGta.y);
			if (dotStart < 0.0f)
				firstIdx = 1;
		}

		assembled_.clear();
		assembled_.push_back(customAnchorGta);
		for (size_t i = firstIdx; i < rawPath_.size(); ++i)
			appendDedup(assembled_, rawPath_[i]);

		simplifyPolyline(assembled_, kSimplifyEpsilonMeters, outAnchorToPortal);
		const auto& pnd = nodes[bestPortal];
		outPortalGta = { pnd.x, pnd.y, pnd.z };
		return !outAnchorToPortal.empty();
	}

	// Builds a complete GTA-coordinate path ordered TARGET (index 0) -> PLAYER (index N-1),
	// matching AGTARadar::SetGPSPath's native ordering, stitching stock SA segments when present
	// or querying the native stock pathfinder to/from the optimal connecting bridge portal.
	void buildNativeGpsPath(
		const RoadGraph& graph,
		const Vec3& playerGta,
		const Vec3& targetGta,
		const Vec3* stockTargetToPlayer,
		size_t stockCount,
		std::vector<Vec3>& outTargetToPlayer,
		StockPathQueryFn stockQuery = nullptr,
		void* stockQueryCtx = nullptr)
	{
		outTargetToPlayer.clear();
		const bool playerOut = isOutsideStockMap(playerGta.x, playerGta.y);
		const bool targetOut = isOutsideStockMap(targetGta.x, targetGta.y);
		const bool hasStock = (stockTargetToPlayer != nullptr && stockCount >= 2);
		constexpr float kPortalDirectThresholdMeters = 35.0f;

		if (!playerOut && targetOut)
		{
			// Stock -> Custom: find the optimal stock-side bridge portal reachable from targetGta,
			// query native stock roads playerGta -> portal, and stitch [target -> ... -> portal] + stock.
			Vec3 portalGta {};
			if (findBestStockPortal(graph, targetGta, playerGta, portalGta, legBuf_))
			{
				for (const Vec3& p : legBuf_)
					appendDedup(outTargetToPlayer, p);

				if (dist2D(portalGta.x, portalGta.y, playerGta.x, playerGta.y) > kPortalDirectThresholdMeters
					&& stockQuery != nullptr
					&& stockQuery(playerGta, portalGta, stockQueryBuf_, stockQueryCtx)
					&& stockQueryBuf_.size() >= 2)
				{
					for (const Vec3& p : stockQueryBuf_)
						appendDedup(outTargetToPlayer, p);
				}
				else if (hasStock
					&& dist2D(stockTargetToPlayer[0].x, stockTargetToPlayer[0].y, portalGta.x, portalGta.y) <= kSnapRadiusMeters)
				{
					for (size_t i = 0; i < stockCount; ++i)
						appendDedup(outTargetToPlayer, stockTargetToPlayer[i]);
				}
				else
				{
					appendDedup(outTargetToPlayer, playerGta);
				}
				ensureMinSplinePoints(outTargetToPlayer);
				return;
			}

			if (hasStock)
			{
				const Vec3 stockEnd = stockTargetToPlayer[0];
				route(graph, stockEnd, targetGta, legBuf_);
				for (size_t i = legBuf_.size(); i-- > 0;)
					appendDedup(outTargetToPlayer, legBuf_[i]);
				for (size_t i = 0; i < stockCount; ++i)
					appendDedup(outTargetToPlayer, stockTargetToPlayer[i]);
				ensureMinSplinePoints(outTargetToPlayer);
				return;
			}
		}

		if (playerOut && !targetOut)
		{
			// Custom -> Stock: find the optimal stock-side bridge portal reachable from playerGta,
			// query native stock roads portal -> targetGta, and stitch stock + [portal -> ... -> player].
			Vec3 portalGta {};
			if (findBestStockPortal(graph, playerGta, targetGta, portalGta, legBuf_))
			{
				if (dist2D(portalGta.x, portalGta.y, targetGta.x, targetGta.y) > kPortalDirectThresholdMeters
					&& stockQuery != nullptr
					&& stockQuery(portalGta, targetGta, stockQueryBuf_, stockQueryCtx)
					&& stockQueryBuf_.size() >= 2)
				{
					for (const Vec3& p : stockQueryBuf_)
						appendDedup(outTargetToPlayer, p);
				}
				else if (hasStock
					&& dist2D(stockTargetToPlayer[stockCount - 1].x, stockTargetToPlayer[stockCount - 1].y, portalGta.x, portalGta.y) <= kSnapRadiusMeters)
				{
					for (size_t i = 0; i < stockCount; ++i)
						appendDedup(outTargetToPlayer, stockTargetToPlayer[i]);
				}
				else
				{
					appendDedup(outTargetToPlayer, targetGta);
				}

				for (size_t i = legBuf_.size(); i-- > 0;)
					appendDedup(outTargetToPlayer, legBuf_[i]);
				ensureMinSplinePoints(outTargetToPlayer);
				return;
			}

			if (hasStock)
			{
				const Vec3 stockStart = stockTargetToPlayer[stockCount - 1];
				route(graph, playerGta, stockStart, legBuf_);
				for (size_t i = 0; i < stockCount; ++i)
					appendDedup(outTargetToPlayer, stockTargetToPlayer[i]);
				for (size_t i = legBuf_.size(); i-- > 0;)
					appendDedup(outTargetToPlayer, legBuf_[i]);
				ensureMinSplinePoints(outTargetToPlayer);
				return;
			}
		}

		if (hasStock && !playerOut && !targetOut)
		{
			// Both inside stock bounds, but stock stopped short of a custom road area inside the map.
			const Vec3 stockEnd = stockTargetToPlayer[0];
			if (dist2D(stockEnd.x, stockEnd.y, targetGta.x, targetGta.y) > kStockGapThresholdMeters)
			{
				route(graph, stockEnd, targetGta, legBuf_);
				for (size_t i = legBuf_.size(); i-- > 0;)
					appendDedup(outTargetToPlayer, legBuf_[i]);
				for (size_t i = 0; i < stockCount; ++i)
					appendDedup(outTargetToPlayer, stockTargetToPlayer[i]);
				ensureMinSplinePoints(outTargetToPlayer);
				return;
			}
		}

		// Custom -> Custom (or fallback when no stock portal exists): try direct A* first.
		if (route(graph, playerGta, targetGta, legBuf_))
		{
			for (size_t i = legBuf_.size(); i-- > 0;)
				appendDedup(outTargetToPlayer, legBuf_[i]);
			ensureMinSplinePoints(outTargetToPlayer);
			return;
		}

		// Two disconnected custom islands that each bridge into stock SA: stitch customTarget + stock + customPlayer.
		if (playerOut && targetOut)
		{
			Vec3 portalStart {};
			Vec3 portalGoal {};
			if (findBestStockPortal(graph, playerGta, targetGta, portalStart, legBuf_)
				&& findBestStockPortal(graph, targetGta, portalStart, portalGoal, legBuf2_))
			{
				for (const Vec3& p : legBuf2_)
					appendDedup(outTargetToPlayer, p);

				if (dist2D(portalStart.x, portalStart.y, portalGoal.x, portalGoal.y) > kPortalDirectThresholdMeters
					&& stockQuery != nullptr
					&& stockQuery(portalStart, portalGoal, stockQueryBuf_, stockQueryCtx)
					&& stockQueryBuf_.size() >= 2)
				{
					for (const Vec3& p : stockQueryBuf_)
						appendDedup(outTargetToPlayer, p);
				}

				for (size_t i = legBuf_.size(); i-- > 0;)
					appendDedup(outTargetToPlayer, legBuf_[i]);
				ensureMinSplinePoints(outTargetToPlayer);
				return;
			}
		}

		// Final fallback when no connected road exists: direct segment (expanded to >= 3 pts for SetGPSPath).
		outTargetToPlayer.clear();
		outTargetToPlayer.push_back(targetGta);
		outTargetToPlayer.push_back(playerGta);
		ensureMinSplinePoints(outTargetToPlayer);
	}

private:
	static void ensureMinSplinePoints(std::vector<Vec3>& pts)
	{
		// AGTARadar::SetGPSPath skips copying when ArrayNum <= 2; insert a midpoint for 2-point segments.
		if (pts.size() == 2)
		{
			const Vec3 mid {
				0.5f * (pts[0].x + pts[1].x),
				0.5f * (pts[0].y + pts[1].y),
				0.5f * (pts[0].z + pts[1].z),
			};
			pts.insert(pts.begin() + 1, mid);
		}
	}
	struct HeapEntry
	{
		float f;
		uint32_t node;
	};

	static void appendDedup(std::vector<Vec3>& dst, const Vec3& p)
	{
		if (!dst.empty() && distSq2D(dst.back().x, dst.back().y, p.x, p.y) < kMinPointSpacingMeters * kMinPointSpacingMeters)
			return;
		dst.push_back(p);
	}

	bool runAStar(const RoadGraph& graph, uint32_t start, uint32_t goal, std::vector<Vec3>& outPath)
	{
		outPath.clear();
		const auto& nodes = graph.nodes();
		const auto& edges = graph.edges();
		const size_t n = nodes.size();
		if (start >= n || goal >= n)
			return false;

		if (nodeGen_.size() < n)
		{
			nodeGen_.assign(n, 0);
			closedGen_.assign(n, 0);
			gScore_.resize(n);
			cameFrom_.resize(n);
		}
		if (++searchGen_ == 0)
		{
			std::fill(nodeGen_.begin(), nodeGen_.end(), 0);
			std::fill(closedGen_.begin(), closedGen_.end(), 0);
			searchGen_ = 1;
		}
		const uint32_t gen = searchGen_;

		openHeap_.clear();
		auto heapCmp = [](const HeapEntry& a, const HeapEntry& b) { return a.f > b.f; };

		const float gx = nodes[goal].x;
		const float gy = nodes[goal].y;

		nodeGen_[start] = gen;
		gScore_[start] = 0.0f;
		cameFrom_[start] = UINT32_MAX;
		openHeap_.push_back({ dist2D(nodes[start].x, nodes[start].y, gx, gy), start });

		bool reached = false;
		uint32_t expanded = 0;
		constexpr uint32_t kMaxExpansions = static_cast<uint32_t>(RoadGraph::kMaxNodes);

		while (!openHeap_.empty() && expanded < kMaxExpansions)
		{
			std::pop_heap(openHeap_.begin(), openHeap_.end(), heapCmp);
			const HeapEntry cur = openHeap_.back();
			openHeap_.pop_back();

			if (closedGen_[cur.node] == gen)
				continue;
			closedGen_[cur.node] = gen;
			++expanded;

			if (cur.node == goal)
			{
				reached = true;
				break;
			}

			const auto& u = nodes[cur.node];
			const float gCur = gScore_[cur.node];
			const uint32_t eEnd = u.edgeStart + u.edgeCount;
			for (uint32_t ei = u.edgeStart; ei < eEnd; ++ei)
			{
				const auto& e = edges[ei];
				if (closedGen_[e.to] == gen)
					continue;
				const float tentativeG = gCur + e.cost;
				if (nodeGen_[e.to] != gen || tentativeG < gScore_[e.to])
				{
					nodeGen_[e.to] = gen;
					gScore_[e.to] = tentativeG;
					cameFrom_[e.to] = cur.node;
					const float h = dist2D(nodes[e.to].x, nodes[e.to].y, gx, gy);
					openHeap_.push_back({ tentativeG + h, e.to });
					std::push_heap(openHeap_.begin(), openHeap_.end(), heapCmp);
				}
			}
		}

		if (!reached)
			return false;

		idxPath_.clear();
		for (uint32_t cur = goal; cur != UINT32_MAX; cur = cameFrom_[cur])
		{
			idxPath_.push_back(cur);
			if (cur == start || idxPath_.size() > n)
				break;
		}
		if (idxPath_.empty() || idxPath_.back() != start)
			return false;

		outPath.reserve(idxPath_.size());
		for (size_t i = idxPath_.size(); i-- > 0;)
		{
			const auto& nd = nodes[idxPath_[i]];
			outPath.push_back({ nd.x, nd.y, nd.z });
		}
		return true;
	}

	// Iterative Ramer-Douglas-Peucker polyline simplification (zero recursion / heap churn).
	void simplifyPolyline(const std::vector<Vec3>& in, float epsilon, std::vector<Vec3>& out)
	{
		out.clear();
		if (in.size() <= 2)
		{
			out = in;
			return;
		}

		keepFlags_.assign(in.size(), 0);
		keepFlags_.front() = 1;
		keepFlags_.back() = 1;

		rdpStack_.clear();
		rdpStack_.push_back({ 0, in.size() - 1 });
		const float epsSq = epsilon * epsilon;

		while (!rdpStack_.empty())
		{
			const auto [first, last] = rdpStack_.back();
			rdpStack_.pop_back();
			if (last <= first + 1)
				continue;

			const Vec3& a = in[first];
			const Vec3& b = in[last];
			const float abx = b.x - a.x;
			const float aby = b.y - a.y;
			const float abLenSq = abx * abx + aby * aby;

			size_t maxIdx = first;
			float maxDistSq = 0.0f;

			for (size_t i = first + 1; i < last; ++i)
			{
				const float apx = in[i].x - a.x;
				const float apy = in[i].y - a.y;
				float dSq = 0.0f;
				if (abLenSq > 1e-6f)
				{
					const float t = std::clamp((apx * abx + apy * aby) / abLenSq, 0.0f, 1.0f);
					const float px = a.x + t * abx;
					const float py = a.y + t * aby;
					dSq = distSq2D(in[i].x, in[i].y, px, py);
				}
				else
				{
					dSq = apx * apx + apy * apy;
				}
				if (dSq > maxDistSq)
				{
					maxDistSq = dSq;
					maxIdx = i;
				}
			}

			if (maxDistSq > epsSq)
			{
				keepFlags_[maxIdx] = 1;
				rdpStack_.push_back({ first, maxIdx });
				rdpStack_.push_back({ maxIdx, last });
			}
		}

		for (size_t i = 0; i < in.size(); ++i)
			if (keepFlags_[i])
				out.push_back(in[i]);
	}

	uint32_t searchGen_ = 0;
	std::vector<uint32_t> nodeGen_;
	std::vector<uint32_t> closedGen_;
	std::vector<float> gScore_;
	std::vector<uint32_t> cameFrom_;
	std::vector<HeapEntry> openHeap_;
	std::vector<uint32_t> idxPath_;
	std::vector<Vec3> rawPath_;
	std::vector<Vec3> assembled_;
	std::vector<Vec3> legBuf_;
	std::vector<Vec3> legBuf2_;
	std::vector<Vec3> stockQueryBuf_;
	std::vector<uint8_t> keepFlags_;
	std::vector<std::pair<size_t, size_t>> rdpStack_;
};

// Runtime Win64/UE4 API (implemented in world_map.cpp).
void init();
void shutdown();
void reset();
void markObjectsDirty();
void tick(bool spawned, float playerX, float playerY, float playerZ, uint8_t currentInterior, uint64_t nowMs);
} // namespace sampde::world_map
