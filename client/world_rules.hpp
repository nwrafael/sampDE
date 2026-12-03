#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace sampde::world
{
constexpr float MaxObjectDrawDistance = 300.0f;
constexpr float DefaultFoliageMinRadius = 2.0f;
constexpr float DefaultFoliageMaxSpecificRuleRadius = 5.0f;
constexpr float DefaultRemoveRescanMoveDist = 40.0f;
constexpr uint64_t DefaultRemoveRescanIntervalMs = 1000;
constexpr uint8_t DefaultMaxMissingActorRetries = 3;
constexpr uint64_t DefaultMissingActorRetryIntervalMs = 500;

struct RemoveRule
{
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;
	float radiusSq = 0.0f;
};

class RemoveRuleSet
{
public:
	bool add(int32_t model, float x, float y, float z, float radius)
	{
		if (radius < 0.0f || !std::isfinite(radius) || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
			return false;
		if (model != -1 && (model < 0 || model > 0xFFFF))
			return false;

		const RemoveRule rule { x, y, z, radius * radius };
		auto addUnique = [&](std::vector<RemoveRule>& list) {
			for (const RemoveRule& existing : list)
				if (existing.x == rule.x && existing.y == rule.y && existing.z == rule.z && existing.radiusSq == rule.radiusSq)
					return false;
			list.push_back(rule);
			return true;
		};

		if (model == -1)
			return addUnique(allRules_);
		return addUnique(byModel_[model]);
	}

	bool empty() const { return allRules_.empty() && byModel_.empty(); }

	void clear()
	{
		allRules_.clear();
		byModel_.clear();
	}

	bool matchesModel(int32_t model, float x, float y, float z) const
	{
		if (!allRules_.empty() && matchesList(allRules_, x, y, z, 0.0f))
			return true;
		if (byModel_.empty())
			return false;
		const auto it = byModel_.find(model);
		return it != byModel_.end() && matchesList(it->second, x, y, z, 0.0f);
	}

	// UE4 InstancedFoliageActor instances have no classic GTA model ID: match wildcard (-1) rules at their
	// exact radius, and only match localized specific-model rules (radius <= maxSpecificRuleRadius) with at
	// least `minSpecificRadius`. Large-radius specific-model sweeps (e.g. removing vending machines map-wide
	// with radius 6000) must NOT strip unrelated InstancedFoliageActor bushes/trees whose classic CBuilding
	// collision remains in CWorld.
	bool matchesFoliage(float x, float y, float z, float minSpecificRadius = DefaultFoliageMinRadius,
		float maxSpecificRuleRadius = DefaultFoliageMaxSpecificRuleRadius) const
	{
		if (!allRules_.empty() && matchesList(allRules_, x, y, z, 0.0f, -1.0f))
			return true;
		const float minSq = minSpecificRadius > 0.0f ? minSpecificRadius * minSpecificRadius : 0.0f;
		const float maxRuleSq = maxSpecificRuleRadius > 0.0f ? maxSpecificRuleRadius * maxSpecificRuleRadius : 0.0f;
		for (const auto& [model, list] : byModel_)
			if (matchesList(list, x, y, z, minSq, maxRuleSq))
				return true;
		return false;
	}

private:
	static bool matchesList(const std::vector<RemoveRule>& list, float x, float y, float z, float minRadiusSq,
		float maxRuleRadiusSq = -1.0f)
	{
		for (const RemoveRule& r : list)
		{
			if (maxRuleRadiusSq >= 0.0f && r.radiusSq > maxRuleRadiusSq)
				continue;
			const float dx = x - r.x;
			const float dy = y - r.y;
			const float dz = z - r.z;
			const float limitSq = std::max(r.radiusSq, minRadiusSq);
			if (dx * dx + dy * dy + dz * dz <= limitSq)
				return true;
		}
		return false;
	}

	std::vector<RemoveRule> allRules_;
	std::unordered_map<int32_t, std::vector<RemoveRule>> byModel_;
};

inline float effectiveDrawDistance(float current, float requested)
{
	if (requested <= 0.0f || !std::isfinite(requested))
		return current;
	return std::max(current, std::min(requested, MaxObjectDrawDistance));
}

class DrawDistanceOverrides
{
public:
	// Returns the new draw distance to apply and records the first original value for later restoration.
	float apply(int32_t model, float current, float requested)
	{
		const float next = effectiveDrawDistance(current, requested);
		if (next != current)
			originals_.try_emplace(model, current);
		return next;
	}

	template <typename Fn>
	void restoreAll(Fn&& restoreFn)
	{
		for (const auto& [model, orig] : originals_)
			restoreFn(model, orig);
		originals_.clear();
	}

	size_t size() const { return originals_.size(); }
	bool empty() const { return originals_.empty(); }

private:
	std::unordered_map<int32_t, float> originals_;
};

inline uint32_t effectiveMaterialAbgr(uint32_t abgr)
{
	// In SA-MP SetObjectMaterial, a non-zero RGB color with alpha 0 (0x00RRGGBB) renders opaque.
	return (abgr != 0 && (abgr & 0xFF000000u) == 0) ? (abgr | 0xFF000000u) : abgr;
}

inline bool shouldRescanRemoveBuildings(bool hasRules, bool hasLastPos, float curX, float curY, float curZ, float lastX,
	float lastY, float lastZ, uint64_t nowMs, uint64_t lastScanMs, float moveThreshold = DefaultRemoveRescanMoveDist,
	uint64_t minIntervalMs = DefaultRemoveRescanIntervalMs)
{
	if (!hasRules)
		return false;
	if (hasLastPos && nowMs >= lastScanMs && nowMs - lastScanMs < minIntervalMs)
		return false;
	if (!hasLastPos)
		return true;
	const float dx = curX - lastX;
	const float dy = curY - lastY;
	const float dz = curZ - lastZ;
	return dx * dx + dy * dy + dz * dz >= moveThreshold * moveThreshold;
}

inline bool shouldRetryMissingActor(uint8_t retries, uint8_t maxRetries, uint64_t nowMs, uint64_t lastRetryMs,
	uint64_t minIntervalMs = DefaultMissingActorRetryIntervalMs)
{
	if (retries >= maxRetries)
		return false;
	if (retries > 0 && nowMs >= lastRetryMs && nowMs - lastRetryMs < minIntervalMs)
		return false;
	return true;
}
}
