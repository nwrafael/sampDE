#pragma once

#include "encoding.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <list>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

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

// In GTA SA DE, MI_blackshadow3 and MI_blackshadow4 use BLEND_Masked (MI_Env_Masked_P_Base) with
// low-alpha DXT5 shadow textures (max_alpha <= 85/255 == 0.3333 OpacityMaskClipValue), clipping
// the entire surface invisible when SA-MP servers apply them as opaque black sign/billboard frames.
inline bool isMaskedBlackShadowTex(std::string_view s)
{
	if (s.size() != 12)
		return false;
	static constexpr std::string_view Prefix = "blackshadow";
	for (size_t i = 0; i < Prefix.size(); ++i)
	{
		const char c = (s[i] >= 'A' && s[i] <= 'Z') ? char(s[i] + ('a' - 'A')) : s[i];
		if (c != Prefix[i])
			return false;
	}
	return s[11] == '3' || s[11] == '4';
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
	if (isMaskedBlackShadowTex(tex))
		return { MaterialApplyMode::SolidBlank, abgr != 0 ? effectiveMaterialAbgr(abgr) : 0xFF000000u };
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

// SA-MP 0.3.7-R5 (0x10073AE0) unconditionally forces alpha 0xFF on {RRGGBB} color embeds,
// regardless of the base fontColor's alpha byte.
inline uint32_t materialTextEmbedColor(uint32_t rgb24) noexcept
{
	return 0xFF000000u | (rgb24 & 0x00FFFFFFu);
}

struct MaterialTextSpanRaw
{
	std::string text;
	uint32_t argb = 0xFFFFFFFFu;
};

// Pure-logic {RRGGBB} color-embed & explicit-newline parser matching samp.dll (0x10073BE0 / 0x10070980):
// - Initial active color preserves baseArgb verbatim (0x10073BFD).
// - Every valid {RRGGBB} tag forces opaque alpha 0xFF via materialTextEmbedColor (0x10073AE0).
// - Line breaks occur solely on '\n' (no DT_WORDBREAK).
inline std::vector<std::vector<MaterialTextSpanRaw>> parseMaterialTextLines(std::string_view src, uint32_t baseArgb)
{
	std::vector<std::vector<MaterialTextSpanRaw>> lines(1);
	uint32_t cur = baseArgb;
	std::string buf;
	auto flush = [&] {
		if (!buf.empty())
		{
			lines.back().push_back({ std::move(buf), cur });
			buf.clear();
		}
	};
	for (size_t i = 0; i < src.size(); ++i)
	{
		if (src[i] == '\r')
			continue;
		if (src[i] == '\n')
		{
			flush();
			lines.emplace_back();
			continue;
		}
		if (uint32_t rgb = 0; encoding::parseHexColor6(src, i, rgb))
		{
			flush();
			cur = materialTextEmbedColor(rgb);
			i += 7;
			continue;
		}
		buf.push_back(src[i]);
	}
	flush();
	return lines;
}

inline bool iequalsAscii(std::string_view a, std::string_view b) noexcept
{
	if (a.size() != b.size())
		return false;
	for (size_t i = 0; i < a.size(); ++i)
		if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
			return false;
	return true;
}

inline bool containsAsciiI(std::string_view haystack, std::string_view needle) noexcept
{
	if (needle.empty() || haystack.size() < needle.size())
		return false;
	for (size_t i = 0; i + needle.size() <= haystack.size(); ++i)
		if (iequalsAscii(haystack.substr(i, needle.size()), needle))
			return true;
	return false;
}

inline std::string_view trimAsciiWhitespace(std::string_view s) noexcept
{
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
		s.remove_prefix(1);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
		s.remove_suffix(1);
	return s;
}

// Trailing DE-only LOD/impostor/corona material slots appended after classic DFF slots.
inline bool isTrailingAuxMaterialSlotName(std::string_view name) noexcept
{
	if (name.size() >= 4 && iequalsAscii(name.substr(name.size() - 4), "_imp"))
		return true;
	return containsAsciiI(name, "corona");
}

// Runtime fallback mapping from classic SA-MP DFF material index to UE4 StaticMaterials slot bitmask.
// - /Game/SampDE/ meshes (custom models >= 18631 and cooked vanilla fallbacks) keep forward identity order.
// - Vanilla GTA SA DE multi-material meshes reverse classic DFF slot order in 97.9% of models,
//   excluding trailing DE-only *_Imp / *Corona* slots.
inline uint16_t resolveFallbackMaterialSlotMask(
	int32_t targetModel, uint8_t classicIndex, const std::vector<std::string_view>& slotNames,
	bool isSampDeMesh, int32_t customModelStart = 18631) noexcept
{
	const int32_t numMats = static_cast<int32_t>(slotNames.size());
	if (classicIndex >= MaxSlots || numMats <= 0)
		return 0;
	const bool identity = isSampDeMesh || targetModel >= customModelStart;
	if (identity)
		return classicIndex < numMats ? static_cast<uint16_t>(1u << classicIndex) : 0u;

	int32_t coreCount = numMats;
	while (coreCount > 0 && isTrailingAuxMaterialSlotName(slotNames[size_t(coreCount - 1)]))
		--coreCount;

	if (coreCount > 1 && classicIndex < coreCount)
	{
		const int32_t ueSlot = (coreCount - 1) - int32_t(classicIndex);
		return ueSlot < MaxSlots ? static_cast<uint16_t>(1u << ueSlot) : 0u;
	}
	return classicIndex < numMats ? static_cast<uint16_t>(1u << classicIndex) : 0u;
}

// Safe prefix+underscore match for GSG TXD-suffixed donor textures (e.g. ws_carpark2 -> ws_carpark2_imrancomp_las2).
inline bool matchesDonorPrefixSuffix(std::string_view candidateSan, std::string_view targetSan) noexcept
{
	return targetSan.size() >= 4 && candidateSan.size() > targetSan.size() + 1
		&& candidateSan.substr(0, targetSan.size()) == targetSan && candidateSan[targetSan.size()] == '_';
}

// Detects zero-thickness planar geometry from UE4 UStaticMeshComponent local bounds (in cm):
// thin axis extent < 2.0 cm while the other two axes are >= 10.0 cm.
// Returns 0 (X thin), 1 (Y thin), 2 (Z thin), or -1 if not planar.
inline int detectPlanarThinAxis(
	float minX, float minY, float minZ, float maxX, float maxY, float maxZ) noexcept
{
	const float ex = maxX - minX;
	const float ey = maxY - minY;
	const float ez = maxZ - minZ;
	if (!std::isfinite(ex) || !std::isfinite(ey) || !std::isfinite(ez) || ex < 0.0f || ey < 0.0f || ez < 0.0f)
		return -1;
	constexpr float ThinMaxCm = 2.0f;
	constexpr float WideMinCm = 10.0f;
	if (ex < ThinMaxCm && ey >= WideMinCm && ez >= WideMinCm)
		return 0;
	if (ey < ThinMaxCm && ex >= WideMinCm && ez >= WideMinCm)
		return 1;
	if (ez < ThinMaxCm && ex >= WideMinCm && ey >= WideMinCm)
		return 2;
	return -1;
}

// Computes outward clearance shift (in cm) when an inward trace from `basePos + normal * traceLenCm`
// to `basePos` hits a front face at `hitDistCm` from `start` (depth = traceLenCm - hitDistCm).
inline float computePlanarClearanceShiftCm(
	float hitDistCm, float traceLenCm = 12.0f, float marginCm = 1.5f, float maxShiftCm = 10.0f) noexcept
{
	if (!std::isfinite(hitDistCm) || hitDistCm <= 0.01f || hitDistCm >= traceLenCm)
		return 0.0f;
	const float depthCm = traceLenCm - hitDistCm;
	if (depthCm <= 0.0f || depthCm > maxShiftCm)
		return 0.0f;
	return std::min(depthCm + marginCm, maxShiftCm);
}

// Known icon-only font faces that lack ASCII letters/digits (e.g. Linux fc-match "Impact" -> FontAwesome).
inline bool isIconOnlyFontFace(std::string_view face) noexcept
{
	const std::string_view f = trimAsciiWhitespace(face);
	return iequalsAscii(f, "FontAwesome") || containsAsciiI(f, "Font Awesome")
		|| iequalsAscii(f, "icomoon") || iequalsAscii(f, "octicons")
		|| iequalsAscii(f, "Pomodoro") || iequalsAscii(f, "Marlett");
}

inline bool isExplicitSymbolFontRequest(std::string_view requestedFace) noexcept
{
	const std::string_view f = trimAsciiWhitespace(requestedFace);
	return iequalsAscii(f, "Webdings") || iequalsAscii(f, "Wingdings") || iequalsAscii(f, "Symbol")
		|| iequalsAscii(f, "GTAWeapon3") || iequalsAscii(f, "SAMPAUX3") || iequalsAscii(f, "Marlett");
}

struct FontResolutionPlan
{
	std::string face;
	int weight = 400; // FW_NORMAL = 400, FW_BOLD = 700, FW_HEAVY = 900
	bool substituted = false;
};

// Pure-logic cross-platform font resolver (used by renderMaterialText & unit tests).
// `hasFont(std::string_view face, bool requireNativeBold)` reports whether `face` is genuinely installed
// (and when `requireNativeBold` is true, whether a native Bold weight >= 700 exists without faux-bold).
template <typename HasFontFn>
inline FontResolutionPlan resolveMaterialFontPlan(
	std::string_view requestedFace, bool bold, HasFontFn&& hasFont)
{
	const int defaultWeight = bold ? 700 : 400;
	const std::string_view req = trimAsciiWhitespace(requestedFace);
	if (req.empty())
		return { "Arial", defaultWeight, false };

	const bool symbolReq = isExplicitSymbolFontRequest(req);
	if (!symbolReq && isIconOnlyFontFace(req))
		return { "Arial", defaultWeight, true };

	// Fast path for real Windows (or prefixes with native fonts installed):
	// Times New Roman & Georgia on Proton ship Regular-only; require native Bold when bold == true.
	const bool needsNativeBoldCheck = bold && (iequalsAscii(req, "Times New Roman") || iequalsAscii(req, "Georgia"));
	if (hasFont(req, needsNativeBoldCheck))
		return { std::string(req), defaultWeight, false };

	struct Candidate
	{
		std::string_view face;
		int weightOverride; // 0 => keep defaultWeight, 900 => FW_HEAVY
	};
	struct Rule
	{
		std::string_view requested;
		std::array<Candidate, 6> candidates;
	};
	static constexpr Rule Rules[] = {
		{ "Impact", {{ { "Anton", 0 }, { "Oswald", 0 }, { "Nimbus Sans Narrow", 900 }, { "NimbusSansNarrow", 900 }, { "DejaVu Sans Condensed", 900 }, { "Arial", 900 } }} },
		{ "Arial Black", {{ { "Arial", 900 }, { "Liberation Sans", 900 }, {}, {}, {}, {} }} },
		{ "Times New Roman", {{ { "Liberation Serif", 0 }, { "DejaVu Serif", 0 }, { "Times New Roman", 0 }, {}, {}, {} }} },
		{ "Georgia", {{ { "DejaVu Serif", 0 }, { "Liberation Serif", 0 }, { "Georgia", 0 }, {}, {}, {} }} },
		{ "Calibri", {{ { "Carlito", 0 }, { "Liberation Sans", 0 }, { "Arial", 0 }, {}, {}, {} }} },
		{ "Cambria", {{ { "Caladea", 0 }, { "Liberation Serif", 0 }, { "Times New Roman", 0 }, {}, {}, {} }} },
		{ "Verdana", {{ { "DejaVu Sans", 0 }, { "Tahoma", 0 }, { "Arial", 0 }, {}, {}, {} }} },
		{ "Trebuchet MS", {{ { "Cantarell", 0 }, { "Noto Sans", 0 }, { "Arial", 0 }, {}, {}, {} }} },
		{ "Comic Sans MS", {{ { "Comic Neue", 0 }, { "DejaVu Sans", 0 }, { "Arial", 0 }, {}, {}, {} }} },
		{ "Segoe UI", {{ { "Noto Sans", 0 }, { "Tahoma", 0 }, { "Arial", 0 }, {}, {}, {} }} },
		{ "Consolas", {{ { "Liberation Mono", 0 }, { "DejaVu Sans Mono", 0 }, { "Courier New", 0 }, {}, {}, {} }} },
		{ "BankGothic Md BT", {{ { "Nimbus Sans Narrow", 0 }, { "NimbusSansNarrow", 0 }, { "DejaVu Sans", 0 }, { "Arial", 0 }, {}, {} }} },
	};

	for (const Rule& rule : Rules)
	{
		if (!iequalsAscii(req, rule.requested))
			continue;
		// First pass: prefer candidates with native Bold when bold is requested and no heavy override.
		if (bold)
		{
			for (const Candidate& c : rule.candidates)
			{
				if (c.face.empty())
					break;
				if (hasFont(c.face, c.weightOverride == 0))
				{
					const int w = c.weightOverride != 0 ? c.weightOverride : defaultWeight;
					const bool sub = !iequalsAscii(c.face, req) || w != defaultWeight;
					return { std::string(c.face), w, sub };
				}
			}
		}
		// Second pass: any installed candidate in priority order.
		for (const Candidate& c : rule.candidates)
		{
			if (c.face.empty())
				break;
			if (hasFont(c.face, false))
			{
				const int w = c.weightOverride != 0 ? c.weightOverride : defaultWeight;
				const bool sub = !iequalsAscii(c.face, req) || w != defaultWeight;
				return { std::string(c.face), w, sub };
			}
		}
		break;
	}

	return { std::string(req), defaultWeight, false };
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
void shutdown();
void reset();
void beginFrame();
bool isReady();
ApplyResult apply(uint8_t* objPtr, uint8_t index, const Slot& slot, int32_t targetModel = -1, uint64_t actorAgeMs = 0);
bool computePlanarTextClearanceOffset(
	uint8_t* objPtr, const float basePosGta[3],
	uint8_t* const* nearbyObjPtrs, size_t nearbyCount,
	float outOffsetGta[3], bool& outIsPlanar);
void cacheActorMeshPositions(void* actor);
uint8_t* findStaticMeshComp(uint8_t* actor);
uint8_t* findMeshComp(uint8_t* actor);
uint8_t* staticMeshOfComp(uint8_t* meshComp);
void setPrimitiveCastShadow(uint8_t* primComp, bool castShadow);
uint8_t* createRadarAtlasMid(uint8_t* tex);
uint8_t* resolveSlotMaterial(const Slot& slot, int32_t targetModel, bool& outPending);

// Shared UE4 reflection & GC-safe UObject runtime helpers (initialized by materials::init()).
struct FLinearColor
{
	float r, g, b, a;
};

struct CachedObj
{
	uint8_t* ptr = nullptr;
	int32_t index = -1;
	uint64_t name = 0;

	explicit operator bool() const noexcept { return ptr != nullptr; }
};

bool isReadableMemory(const void* ptr, size_t size) noexcept;
CachedObj makeCachedObj(uint8_t* obj) noexcept;
uint8_t* resolveCachedObj(const CachedObj& c, uint32_t** outInternalFlags = nullptr) noexcept;
bool isLiveObject(const uint8_t* obj);
bool isLiveActor(const uint8_t* actor);
uint8_t* resolveValidActor(const CachedObj& c);
void processEvent(uint8_t* obj, uint8_t* fn, void* params);
uint8_t* findFunction(uint8_t* cls, const wchar_t* name);
uint8_t* findCdo(uint8_t* cls);
uint8_t*** guobjObjects();
int32_t* guobjNumElements();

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
