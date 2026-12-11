#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <list>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace sampde::materials
{
constexpr uint8_t MaxSlots = 16;

// Pure-logic helpers (shared with unit tests).
inline uint32_t effectiveMaterialAbgr(uint32_t abgr)
{
	// In SA-MP SetObjectMaterial, a non-zero RGB color with alpha 0 (0x00RRGGBB) renders opaque.
	return (abgr != 0 && (abgr & 0xFF000000u) == 0) ? (abgr | 0xFF000000u) : abgr;
}

// Converts SA-MP SetObjectMaterial ABGR (0xAABBGGRR) to UE4 PF_B8G8R8A8 little-endian uint32 (0xAARRGGBB).
inline uint32_t abgrToBgra(uint32_t abgr) noexcept
{
	return (abgr & 0xFF00FF00u) | ((abgr & 0xFFu) << 16) | ((abgr >> 16) & 0xFFu);
}

enum class MaterialApplyMode : uint8_t
{
	SolidBlank,
	RevertToOriginal,
	TintExisting,
	ResolveTexture,
};

struct MaterialApplyPlan
{
	MaterialApplyMode mode = MaterialApplyMode::ResolveTexture;
	uint32_t abgr = 0;
};

inline bool isNoneMaterialToken(std::string_view s)
{
	if (s.empty())
		return true;
	if (s.size() != 4)
		return false;
	return (s[0] == 'n' || s[0] == 'N') && (s[1] == 'o' || s[1] == 'O')
		&& (s[2] == 'n' || s[2] == 'N') && (s[3] == 'e' || s[3] == 'E');
}

// Matches samp.dll CObject::SetMaterial (0x100A8530-0x100A8682) & RPC caller (0x1001B1B2):
// - model == 0 ignores txd/tex and applies solid white "blanktex" when abgr == 0.
// - model == 0xFFFF or > 20000 maps to -1 (revert when abgr == 0; solid color if noneTex; else tint existing).
inline MaterialApplyPlan classifyMaterialApply(uint16_t model, std::string_view txd, std::string_view tex, uint32_t abgr)
{
	const bool modelBlank = (model == 0);
	const bool modelKeepTex = (model == 0xFFFFu || model > 20000u);
	const bool noneTex = isNoneMaterialToken(txd) && isNoneMaterialToken(tex);

	if (modelBlank || (noneTex && !modelKeepTex))
		return { MaterialApplyMode::SolidBlank, abgr != 0 ? effectiveMaterialAbgr(abgr) : 0xFFFFFFFFu };
	if (modelKeepTex)
	{
		if (abgr == 0)
			return { MaterialApplyMode::RevertToOriginal, 0u };
		if (noneTex)
			return { MaterialApplyMode::SolidBlank, effectiveMaterialAbgr(abgr) };
		return { MaterialApplyMode::TintExisting, effectiveMaterialAbgr(abgr) };
	}
	return { MaterialApplyMode::ResolveTexture, abgr != 0 ? effectiveMaterialAbgr(abgr) : 0u };
}

// SA-MP D3DXCreateFontA passes positive +fontSize (cell height, including internal leading).
inline int materialTextFontHeight(uint8_t fontSize)
{
	return std::max(1, int(fontSize));
}

// SA-MP CMaterialText::Create uses D3DFMT_X8R8G8B8 (opaque) for any non-zero backColor,
// and D3DFMT_A8R8G8B8 (transparent) only when backColor == 0.
inline uint32_t effectiveMaterialTextBgArgb(uint32_t bgArgb)
{
	return bgArgb != 0 ? (bgArgb | 0xFF000000u) : 0u;
}

// SA-MP CMaterialText::Create sets DT_VCENTER only for align == 1 (CENTER);
// align == 0 (LEFT) and align == 2 (RIGHT) are top-aligned (y = 0).
inline int materialTextStartY(int texHeight, int totalTextHeight, uint8_t align)
{
	return align == 1 ? (texHeight - totalTextHeight) / 2 : 0;
}

// Sanitize a SA-MP TXD/texture token for UE4 asset path lookup: lowercase ASCII, '-'/' ' -> '_'.
inline std::string sanitizeAssetToken(std::string_view s)
{
	std::string out;
	out.reserve(s.size());
	for (char c : s)
	{
		const unsigned char uc = static_cast<unsigned char>(c);
		if (std::isalnum(uc))
			out.push_back(static_cast<char>(std::tolower(uc)));
		else if (c == '-' || c == '_' || c == ' ')
			out.push_back('_');
	}
	return out;
}

// Allocation-free case-insensitive alphanumeric FNV-1a 64-bit hash (matches normKey equivalence).
inline uint64_t fnv1a64Norm(std::string_view s)
{
	uint64_t h = 14695981039346656037ull;
	for (char c : s)
	{
		const unsigned char uc = static_cast<unsigned char>(c);
		if (std::isalnum(uc))
		{
			h ^= static_cast<uint64_t>(std::tolower(uc));
			h *= 1099511628211ull;
		}
	}
	return h;
}

struct MidCacheKey
{
	int32_t baseMatIdx = -1;
	int32_t baseTexIdx = -1;
	uint32_t abgr = 0;
	uint8_t mode = 0; // 0 = textured+tint, 1 = colorOnly, 2 = text

	bool operator==(const MidCacheKey& o) const = default;
};

struct MidCacheKeyHash
{
	size_t operator()(const MidCacheKey& k) const noexcept
	{
		uint64_t h = 14695981039346656037ull;
		auto mix = [&](uint64_t v) {
			h ^= v;
			h *= 1099511628211ull;
		};
		mix(static_cast<uint32_t>(k.baseMatIdx));
		mix(static_cast<uint32_t>(k.baseTexIdx));
		mix(k.abgr);
		mix(k.mode);
		return static_cast<size_t>(h);
	}
};

template <typename K, typename V, typename Hash = std::hash<K>>
class LruCache
{
public:
	explicit LruCache(size_t capacity) : capacity_(capacity) {}

	V* find(const K& key)
	{
		const auto it = map_.find(key);
		if (it == map_.end())
			return nullptr;
		list_.splice(list_.begin(), list_, it->second);
		return &it->second->second;
	}

	V& put(const K& key, V value)
	{
		if (const auto it = map_.find(key); it != map_.end())
		{
			it->second->second = std::move(value);
			list_.splice(list_.begin(), list_, it->second);
			return it->second->second;
		}
		if (capacity_ > 0 && list_.size() >= capacity_)
		{
			map_.erase(list_.back().first);
			list_.pop_back();
		}
		list_.emplace_front(key, std::move(value));
		map_[list_.front().first] = list_.begin();
		return list_.front().second;
	}

	void clear()
	{
		map_.clear();
		list_.clear();
	}

	size_t size() const noexcept { return list_.size(); }

private:
	size_t capacity_;
	std::list<std::pair<K, V>> list_;
	std::unordered_map<K, typename std::list<std::pair<K, V>>::iterator, Hash> map_;
};

struct Slot
{
	enum class Type : uint8_t { None, Texture, Text };
	Type type = Type::None;
	uint16_t model = 0;
	std::string txd, tex;
	uint32_t abgr = 0;
	uint8_t materialSize = 90;
	std::string font = "Arial";
	uint8_t fontSize = 24;
	bool bold = false;
	uint32_t fontArgb = 0xFFFFFFFF;
	uint32_t bgArgb = 0;
	uint8_t align = 0;
	std::string text;
};

enum class ApplyResult : uint8_t
{
	Applied,
	Pending,
	PermanentFail,
};

void init();
void reset();
void beginFrame();
bool isReady();
ApplyResult apply(uint8_t* objPtr, uint8_t index, const Slot& slot, int32_t targetModel = -1, uint64_t actorAgeMs = 0);
uint8_t* findStaticMeshComp(uint8_t* actor);
uint8_t* staticMeshOfComp(uint8_t* meshComp);
void setPrimitiveCastShadow(uint8_t* primComp, bool castShadow);
uint8_t* radarBlipMaterial();
uint8_t* createRadarAtlasMid(uint8_t* tex);
uint8_t* resolveSlotMaterial(const Slot& slot, int32_t targetModel, bool& outPending);
bool isLiveObject(const uint8_t* obj);

uint8_t* loadObject(const wchar_t* path);
uint8_t* resolveModelAsset(uint16_t model, uint8_t** outActorClass = nullptr);
uint8_t* resolveModelAsset(int32_t modelId);
bool vehicleColor(int16_t colorId, float outLinearRgba[4]);
void applyMeshColorMult(uint8_t* meshComp, int32_t index, const float linearRgba[4]);
bool isStaticMesh(const uint8_t* obj);
uint8_t* staticMeshCompClass();
bool isA(const uint8_t* obj, const uint8_t* cls);
uint64_t makeName(const wchar_t* s);
std::string nameStr(uint64_t fn);
uint8_t* createBgTexture(int w, int h);
void updateBgTexture(uint8_t* tex, int w, int h, const uint32_t* bgraPixels);
void freeMem(void* ptr);
}
