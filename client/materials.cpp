#include "materials.hpp"

#include "custom_models.hpp"
#include "game.hpp"
#include "log.hpp"
#include "memory.hpp"
#include "slotmap.hpp"
#include "texmap.hpp"

#include <safetyhook.hpp>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <list>
#include <memory>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace sampde::materials
{
namespace
{
	struct FString
	{
		wchar_t* data = nullptr;
		int32_t num = 0;
		int32_t max = 0;
	};

	struct FStringView
	{
		const wchar_t* data;
		int32_t len;
		uint8_t isWide;
	};

	struct FMaterialParameterInfo
	{
		uint64_t name;
		uint8_t association;
		uint8_t pad[3] {};
		int32_t index;
	};

	struct FHashedMaterialParameterInfo
	{
		uint32_t comparisonIndex;
		uint32_t displayIndex;
		int32_t number;
		int32_t index;
		uint8_t association;
		uint8_t pad[3] {};
	};

	uint8_t** sanAndreasInterface;
	uint8_t* (*uobjectStaticClass)();
	uint8_t* (*staticMeshStaticClass)();
	uint8_t* (*staticMeshCompStaticClass)();
	uint8_t* (*staticLoadObject)(uint8_t* cls, uint8_t* outer, const wchar_t* name, const wchar_t* file, uint32_t flags, void* sandbox);
	uint8_t* (*softObjectTryLoad)(const uint8_t* softPtr);
	void (*fnameToString)(const uint64_t* fname, FString* out);
	void (*fmemoryFree)(void* ptr);
	void (*fnameInit)(uint64_t* out, const FStringView* view, int32_t findType, int32_t number);
	int32_t (*fnameNumber)(const wchar_t* str, int32_t* inOutLen);
	uint8_t* (*createTransientTex)(int32_t w, int32_t h, int32_t format, uint64_t name);
	void* (*bulkLock)(uint8_t* bulk, uint32_t flags);
	uint8_t* (*umidCreate)(uint8_t* parent, uint8_t* outer, uint64_t name);
	void (*umidSetTexture)(uint8_t* mid, uint64_t name, uint8_t* tex);
	void (*umidSetVector)(uint8_t* mid, const FMaterialParameterInfo* info, const FLinearColor* color);
	uint8_t* (*findFunctionByName)(uint8_t* cls, uint64_t name, int32_t includeSuper);

	bool ready;
	uint64_t fnBaseColor;
	uint64_t fnColorMult;
	uint64_t fnEmissiveMult;
	uint64_t fnSlateUI;
	uint64_t fnTintColorAndOpacity;
	uint64_t fnNameGetCompByClass;
	uint64_t fnNameGetCompsByClass;
	uint64_t fnNameSetCastShadow;
	uint64_t fnNameSetScalarParam;
	uint64_t fnNameGetNumMaterials;
	uint64_t fnNameGetLocalBounds;
	uint64_t fnNameGetForwardVector;
	uint64_t fnNameGetRightVector;
	uint64_t fnNameGetUpVector;
	uint64_t fnNameGetCompLocation;
	uint64_t fnNameGetCompScale;
	uint8_t*** gGuobjObjects;
	int32_t* gGuobjNumElements;

	struct ModelCacheEntry
	{
		CachedObj mesh {};
		bool missing = false;
		bool pending = false;
		uint64_t requestedAt = 0;
	};

	struct MatCacheKey
	{
		uint16_t model = 0;
		uint64_t txdHash = 0;
		uint64_t texHash = 0;

		bool operator==(const MatCacheKey& o) const = default;
	};

	struct MatCacheKeyHash
	{
		size_t operator()(const MatCacheKey& k) const noexcept
		{
			uint64_t h = k.texHash ^ (k.txdHash * 0x9E3779B97F4A7C15ull) ^ (uint64_t(k.model) << 48);
			h ^= h >> 33;
			h *= 0xFF51AFD7ED558CCDull;
			h ^= h >> 33;
			return static_cast<size_t>(h);
		}
	};

	struct MatCacheEntry
	{
		CachedObj mat {};
		bool isTexture = false;
		bool missing = false;
		bool loggedMiss = false;
	};

	struct DirectMatCacheKey
	{
		uint64_t txdHash = 0;
		uint64_t texHash = 0;

		bool operator==(const DirectMatCacheKey& o) const = default;
	};

	struct DirectMatCacheKeyHash
	{
		size_t operator()(const DirectMatCacheKey& k) const noexcept
		{
			uint64_t h = k.texHash ^ (k.txdHash * 0x9E3779B97F4A7C15ull);
			h ^= h >> 33;
			h *= 0xFF51AFD7ED558CCDull;
			h ^= h >> 33;
			return static_cast<size_t>(h);
		}
	};

	struct DirectMatCacheEntry
	{
		CachedObj mat {};
		bool isTexture = false;
		bool missing = false;
	};

	struct NoMeshRecord
	{
		uintptr_t firstActor = 0;
		uint8_t distinctCount = 0;
	};

	enum class BaseAsset : uint8_t
	{
		Opaque,
		Trans,
		Masked,
		EmissiveMasked,
		EmissiveOpaque2Sided,
		WhiteTex,
		ActorClass,
		PrimCompClass,
		SkeletalMeshCompClass,
		MidClass,
		SceneCompClass,
		KismetSysClass,
		HitResultStruct,
		RadarAtlas,
		Count
	};

	constexpr size_t MaxMaterialCache = 4096;
	constexpr size_t MaxDirectMaterialCache = 2048;
	constexpr size_t MaxMidCache = 1024;
	constexpr size_t MaxTextTexCache = 256;
	constexpr size_t MaxSolidTexCache = 256;
	constexpr size_t MaxLoggedSlotOob = 64;
	constexpr int MaxDirectResolvesPerFrame = 2;
	constexpr uint64_t NoStaticMeshGraceMs = 500;
	constexpr uint64_t DonorModelTimeoutMs = 5000;
	constexpr float TextEmissiveMult = 0.55f;

	struct FontAvailState
	{
		bool checked = false;
		bool hasRegular = false;
		bool hasBold = false;
	};

	struct ResolvedFontEntry
	{
		std::wstring face;
		int weight = FW_NORMAL;
	};

	std::array<CachedObj, size_t(BaseAsset::Count)> baseAssets {};
	CachedObj cachedFnGetCompByClass {};
	CachedObj cachedFnGetCompsByClass {};
	CachedObj cachedFnSetCastShadow {};
	CachedObj cachedFnSetScalarParam {};
	CachedObj cachedFnGetNumMaterials {};
	CachedObj cachedFnGetLocalBounds {};
	CachedObj cachedFnGetForwardVector {};
	CachedObj cachedFnGetRightVector {};
	CachedObj cachedFnGetUpVector {};
	CachedObj cachedFnGetCompLocation {};
	CachedObj cachedFnGetCompScale {};
	int32_t cachedRenderDataOff = -1;
	int32_t cachedPosVbStrideOff = -1;
	// Bounded LRU snapshots of CPU-resident FPositionVertexBuffer floats (x,y,z cm) keyed by
	// UStaticMesh* and validated against InternalIndex (+0x0C) & FName (+0x18) so GC address reuse
	// never returns stale geometry. Populated synchronously in UStaticMesh::InitResources hook
	// before RenderThread InitRHI() frees the CPU copy.
	struct CachedPosVerts
	{
		int32_t internalIndex = -1;
		uint64_t name = 0;
		std::shared_ptr<const std::vector<float>> verts;
	};
	struct CachedPosVbEntry
	{
		void* posVb = nullptr;
		void* rhiBuf = nullptr;
		uint32_t numVerts = 0;
		std::shared_ptr<const std::vector<float>> verts;
	};
	constexpr size_t MaxStaticMeshPosCacheEntries = 2048;
	constexpr size_t MaxStaticMeshPosCacheFloats = (24u * 1024u * 1024u) / sizeof(float); // 24 MB
	using PosCacheList = std::list<std::pair<uint8_t*, CachedPosVerts>>;
	using PosVbCacheList = std::list<CachedPosVbEntry>;
	std::mutex staticMeshPosMutex;
	PosCacheList staticMeshPosLru;
	std::unordered_map<uint8_t*, PosCacheList::iterator> staticMeshPosIndex;
	size_t staticMeshPosTotalFloats = 0;
	PosVbCacheList posVbLru;
	std::unordered_map<void*, PosVbCacheList::iterator> posVbByVb;
	std::unordered_map<void*, PosVbCacheList::iterator> posVbByRhi;
	size_t posVbTotalFloats = 0;
	safetyhook::InlineHook staticMeshInitResourcesHook;
	safetyhook::InlineHook posVbCreateRhiRtHook;
	safetyhook::InlineHook posVbCreateRhiAsyncHook;
	thread_local bool inInitResourcesSnapshot = false;
	std::unordered_set<uint8_t*> loggedUnreadableClearanceMeshes;
	std::unordered_map<uint16_t, ModelCacheEntry> modelMeshCache;
	LruCache<MatCacheKey, MatCacheEntry, MatCacheKeyHash> materialCache { MaxMaterialCache };
	LruCache<DirectMatCacheKey, DirectMatCacheEntry, DirectMatCacheKeyHash> directMaterialCache { MaxDirectMaterialCache };
	LruCache<MidCacheKey, CachedObj, MidCacheKeyHash> midCache { MaxMidCache };
	LruCache<std::string, CachedObj> textTexCache { MaxTextTexCache };
	LruCache<uint32_t, CachedObj> solidTexCache { MaxSolidTexCache };
	std::unordered_set<uint64_t> loggedSlotOob;
	std::unordered_set<int32_t> noStaticMeshModels;
	std::unordered_map<int32_t, NoMeshRecord> noStaticMeshFailCount;
	std::vector<std::wstring> loadedPrivateFonts;
	std::unordered_map<std::string, FontAvailState> fontAvailCache;
	std::unordered_map<std::string, ResolvedFontEntry> resolvedFontCache;
	std::unordered_set<std::string> loggedFontSubs;
	int directResolvesThisFrame = 0;
	int32_t staticMeshMemberOffset = -1;

	constexpr uint32_t kInternalFlagsInvalid = (1u << 28) | (1u << 29); // Unreachable | PendingKill
	constexpr uint32_t kObjectFlagsDestroyed = 0x00008000u | 0x00010000u; // RF_BeginDestroyed | RF_FinishDestroyed

	bool isLiveUObject(const uint8_t* ptr)
	{
		if (!ptr || uintptr_t(ptr) < 0x10000 || (uintptr_t(ptr) & 7u) != 0 || !gGuobjObjects || !*gGuobjObjects || !gGuobjNumElements)
			return false;
		if (!isReadableMemory(ptr, 0x20))
			return false;
		const int32_t idx = *reinterpret_cast<const int32_t*>(ptr + 0x0C);
		if (idx < 0 || idx >= *gGuobjNumElements)
			return false;
		uint8_t* chunk = (*gGuobjObjects)[idx >> 16];
		if (!chunk)
			return false;
		const uint8_t* item = chunk + size_t(idx & 0xFFFF) * 0x18;
		if (*reinterpret_cast<uint8_t* const*>(item) != ptr)
			return false;
		if ((*reinterpret_cast<const uint32_t*>(item + 8) & kInternalFlagsInvalid) != 0)
			return false;
		return (*reinterpret_cast<const uint32_t*>(ptr + 0x08) & kObjectFlagsDestroyed) == 0;
	}

	template <typename T>
	T vfunc(const void* obj, size_t offset)
	{
		auto* vtbl = *reinterpret_cast<uint8_t* const* const*>(obj);
		return reinterpret_cast<T>(vtbl[offset / sizeof(void*)]);
	}

	bool isObjA(const uint8_t* obj, const uint8_t* cls)
	{
		if (!obj || !cls)
			return false;
		const uint8_t* objCls = *reinterpret_cast<uint8_t* const*>(obj + 0x10);
		if (!objCls)
			return false;
		const int32_t clsIdx = *reinterpret_cast<const int32_t*>(cls + 0x38);
		const int32_t objMax = *reinterpret_cast<const int32_t*>(objCls + 0x38);
		if (clsIdx < 0 || clsIdx > objMax)
			return false;
		const auto* const* chain = *reinterpret_cast<const uint8_t* const* const*>(objCls + 0x30);
		return chain && chain[clsIdx] == cls + 0x30;
	}

	uint64_t makeFName(const wchar_t* s)
	{
		FStringView view { s, int32_t(std::wcslen(s)), 0 };
		for (int32_t i = 0; i < view.len; ++i)
			if (s[i] > 127)
			{
				view.isWide = 1;
				break;
			}
		const int32_t num = fnameNumber(s, &view.len);
		uint64_t fn = 0;
		fnameInit(&fn, &view, 1, num);
		return fn;
	}

	std::string fnameStr(uint64_t fn)
	{
		FString fs;
		fnameToString(&fn, &fs);
		std::string out;
		if (fs.data && fs.num > 1)
		{
			out.reserve(size_t(fs.num - 1));
			for (int32_t i = 0; i < fs.num - 1; ++i)
				out.push_back(char(fs.data[i] <= 127 ? fs.data[i] : '?'));
		}
		if (fs.data)
			fmemoryFree(fs.data);
		return out;
	}

	bool iequals(std::string_view a, std::string_view b)
	{
		return a.size() == b.size()
			&& std::equal(a.begin(), a.end(), b.begin(),
				[](char x, char y) { return std::tolower(uint8_t(x)) == std::tolower(uint8_t(y)); });
	}

	std::string normKey(std::string_view s)
	{
		std::string out;
		out.reserve(s.size());
		for (char c : s)
			if (std::isalnum(uint8_t(c)))
				out.push_back(char(std::tolower(uint8_t(c))));
		return out;
	}

	std::wstring toWide(std::string_view s)
	{
		if (s.empty())
			return {};
		UINT cp = CP_UTF8;
		int len = MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), nullptr, 0);
		if (len <= 0)
		{
			cp = CP_ACP;
			len = MultiByteToWideChar(cp, 0, s.data(), int(s.size()), nullptr, 0);
		}
		if (len <= 0)
			return {};
		std::wstring out(size_t(len), L'\0');
		MultiByteToWideChar(cp, 0, s.data(), int(s.size()), out.data(), len);
		return out;
	}

	float srgbToLinear(uint8_t v)
	{
		const float c = v / 255.0f;
		return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
	}

	FLinearColor abgrToLinear(uint32_t abgr)
	{
		return {
			srgbToLinear(uint8_t(abgr & 0xFF)),
			srgbToLinear(uint8_t((abgr >> 8) & 0xFF)),
			srgbToLinear(uint8_t((abgr >> 16) & 0xFF)),
			((abgr >> 24) & 0xFF) / 255.0f,
		};
	}

	uint8_t* loadAsset(const wchar_t* path)
	{
		return staticLoadObject(uobjectStaticClass(), nullptr, path, nullptr, 0, nullptr);
	}

	uint8_t* getBaseAsset(BaseAsset kind)
	{
		CachedObj& cached = baseAssets[size_t(kind)];
		if (uint8_t* obj = resolveCachedObj(cached))
			return obj;
		static constexpr const wchar_t* Paths[] = {
			L"/Game/Common/Materials/MI_Env_Base.MI_Env_Base",
			L"/Game/Common/Materials/MI_Env_Trans_Base.MI_Env_Trans_Base",
			L"/Game/Common/Materials/MI_Env_Masked_Base.MI_Env_Masked_Base",
			L"/Game/Common/Materials/MI_Emissive_Masked_Base.MI_Emissive_Masked_Base",
			L"/Game/Common/Materials/MI_Emissive_2Sided_Base.MI_Emissive_2Sided_Base",
			L"/Engine/EngineResources/WhiteSquareTexture.WhiteSquareTexture",
			L"/Script/Engine.Actor",
			L"/Script/Engine.PrimitiveComponent",
			L"/Script/Engine.SkeletalMeshComponent",
			L"/Script/Engine.MaterialInstanceDynamic",
			L"/Script/Engine.SceneComponent",
			L"/Script/Engine.KismetSystemLibrary",
			L"/Script/Engine.HitResult",
			L"/Engine/EngineMaterials/Widget3DPassThrough_Masked.Widget3DPassThrough_Masked",
		};
		static_assert(std::size(Paths) == size_t(BaseAsset::Count));
		uint8_t* obj = loadAsset(Paths[size_t(kind)]);
		cached = makeCachedObj(obj);
		return obj;
	}

	uint8_t* getFnSetCastShadow()
	{
		if (uint8_t* fn = resolveCachedObj(cachedFnSetCastShadow))
			return fn;
		if (!findFunctionByName || !fnNameSetCastShadow)
			return nullptr;
		uint8_t* primCompCls = getBaseAsset(BaseAsset::PrimCompClass);
		if (!primCompCls)
			return nullptr;
		uint8_t* fn = findFunctionByName(primCompCls, fnNameSetCastShadow, 1);
		cachedFnSetCastShadow = makeCachedObj(fn);
		return fn;
	}

	uint8_t* getFnGetCompByClass()
	{
		if (uint8_t* fn = resolveCachedObj(cachedFnGetCompByClass))
			return fn;
		if (!findFunctionByName || !fnNameGetCompByClass)
			return nullptr;
		uint8_t* actorCls = getBaseAsset(BaseAsset::ActorClass);
		if (!actorCls)
			return nullptr;
		uint8_t* fn = findFunctionByName(actorCls, fnNameGetCompByClass, 1);
		cachedFnGetCompByClass = makeCachedObj(fn);
		return fn;
	}

	uint8_t* getFnGetCompsByClass()
	{
		if (uint8_t* fn = resolveCachedObj(cachedFnGetCompsByClass))
			return fn;
		if (!findFunctionByName || !fnNameGetCompsByClass)
			return nullptr;
		uint8_t* actorCls = getBaseAsset(BaseAsset::ActorClass);
		if (!actorCls)
			return nullptr;
		uint8_t* fn = findFunctionByName(actorCls, fnNameGetCompsByClass, 1);
		cachedFnGetCompsByClass = makeCachedObj(fn);
		return fn;
	}

	uint8_t* getFnSetScalarParam()
	{
		if (uint8_t* fn = resolveCachedObj(cachedFnSetScalarParam))
			return fn;
		if (!findFunctionByName || !fnNameSetScalarParam)
			return nullptr;
		uint8_t* midCls = getBaseAsset(BaseAsset::MidClass);
		if (!midCls)
			return nullptr;
		uint8_t* fn = findFunctionByName(midCls, fnNameSetScalarParam, 1);
		cachedFnSetScalarParam = makeCachedObj(fn);
		return fn;
	}

	uint8_t* getFnGetNumMaterials()
	{
		if (uint8_t* fn = resolveCachedObj(cachedFnGetNumMaterials))
			return fn;
		if (!findFunctionByName || !fnNameGetNumMaterials)
			return nullptr;
		uint8_t* primCompCls = getBaseAsset(BaseAsset::PrimCompClass);
		if (!primCompCls)
			return nullptr;
		uint8_t* fn = findFunctionByName(primCompCls, fnNameGetNumMaterials, 1);
		cachedFnGetNumMaterials = makeCachedObj(fn);
		return fn;
	}

	int32_t getComponentNumMaterials(uint8_t* comp)
	{
		if (!comp || !isLiveUObject(comp))
			return 0;
		if (staticMeshCompStaticClass && isObjA(comp, staticMeshCompStaticClass()))
			return vfunc<int32_t (*)(uint8_t*)>(comp, 0x6B8)(comp); // UStaticMeshComponent::GetNumMaterials
		if (uint8_t* fn = getFnGetNumMaterials())
		{
			alignas(16) struct
			{
				int32_t ret;
				uint8_t pad[28];
			} p { 0, {} };
			vfunc<void (*)(uint8_t*, uint8_t*, void*)>(comp, 0x218)(comp, fn, &p); // UObject::ProcessEvent
			return p.ret;
		}
		return 0;
	}

	void setMidScalarParam(uint8_t* mid, uint64_t paramName, float value)
	{
		if (!mid || !paramName || !isLiveUObject(mid))
			return;
		uint8_t* fn = getFnSetScalarParam();
		if (!fn)
			return;
		alignas(16) struct
		{
			uint64_t name;
			float value;
			uint8_t pad[20];
		} p { paramName, value, {} };
		vfunc<void (*)(uint8_t*, uint8_t*, void*)>(mid, 0x218)(mid, fn, &p); // UObject::ProcessEvent
	}

	uint8_t* getFnGetLocalBounds()
	{
		if (uint8_t* fn = resolveCachedObj(cachedFnGetLocalBounds))
			return fn;
		if (!findFunctionByName || !fnNameGetLocalBounds || !staticMeshCompStaticClass)
			return nullptr;
		uint8_t* cls = staticMeshCompStaticClass();
		if (!cls)
			return nullptr;
		uint8_t* fn = findFunctionByName(cls, fnNameGetLocalBounds, 1);
		cachedFnGetLocalBounds = makeCachedObj(fn);
		return fn;
	}

	uint8_t* getFnSceneAxis(int axis)
	{
		CachedObj* slot = axis == 0 ? &cachedFnGetForwardVector
			: (axis == 1 ? &cachedFnGetRightVector : &cachedFnGetUpVector);
		const uint64_t name = axis == 0 ? fnNameGetForwardVector
			: (axis == 1 ? fnNameGetRightVector : fnNameGetUpVector);
		if (uint8_t* fn = resolveCachedObj(*slot))
			return fn;
		if (!findFunctionByName || !name)
			return nullptr;
		uint8_t* cls = getBaseAsset(BaseAsset::SceneCompClass);
		if (!cls)
			return nullptr;
		uint8_t* fn = findFunctionByName(cls, name, 1);
		*slot = makeCachedObj(fn);
		return fn;
	}

	uint8_t* getFnSceneComp(CachedObj& slot, uint64_t name)
	{
		if (uint8_t* fn = resolveCachedObj(slot))
			return fn;
		if (!findFunctionByName || !name)
			return nullptr;
		uint8_t* cls = getBaseAsset(BaseAsset::SceneCompClass);
		if (!cls)
			return nullptr;
		uint8_t* fn = findFunctionByName(cls, name, 1);
		slot = makeCachedObj(fn);
		return fn;
	}

	bool isReadableMem(const void* p, size_t bytes)
	{
		const uintptr_t start = reinterpret_cast<uintptr_t>(p);
		if (start < 0x10000ull || start >= 0x00007FFFFFFFFFFFull)
			return false;
		if (bytes == 0)
			return true;
		const uintptr_t reqEnd = start + bytes;
		if (reqEnd < start || reqEnd > 0x00007FFFFFFFFFFFull)
			return false;
		constexpr DWORD ReadableFlags = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY
			| PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
		uintptr_t cur = start;
		while (cur < reqEnd)
		{
			MEMORY_BASIC_INFORMATION mbi {};
			if (VirtualQuery(reinterpret_cast<const void*>(cur), &mbi, sizeof(mbi)) != sizeof(mbi))
				return false;
			if (mbi.State != MEM_COMMIT)
				return false;
			if ((mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0 || (mbi.Protect & ReadableFlags) == 0)
				return false;
			const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
			if (regionEnd <= cur)
				return false;
			cur = regionEnd;
		}
		return true;
	}

	std::shared_ptr<const std::vector<float>> findCachedPosVertsLocked(uint8_t* sm)
	{
		const auto it = staticMeshPosIndex.find(sm);
		if (it == staticMeshPosIndex.end())
			return {};
		if (!isReadableMemory(sm, 0x20))
			return {};
		const int32_t curIdx = *reinterpret_cast<const int32_t*>(sm + 0x0C);
		const uint64_t curName = *reinterpret_cast<const uint64_t*>(sm + 0x18);
		CachedPosVerts& entry = it->second->second;
		if (entry.internalIndex != curIdx || entry.name != curName || !entry.verts)
		{
			if (entry.verts)
				staticMeshPosTotalFloats -= entry.verts->size();
			staticMeshPosLru.erase(it->second);
			staticMeshPosIndex.erase(it);
			return {};
		}
		staticMeshPosLru.splice(staticMeshPosLru.begin(), staticMeshPosLru, it->second);
		return entry.verts;
	}

	void putCachedPosVertsLocked(uint8_t* sm, std::shared_ptr<const std::vector<float>> verts)
	{
		if (!verts || !isReadableMemory(sm, 0x20))
			return;
		const int32_t curIdx = *reinterpret_cast<const int32_t*>(sm + 0x0C);
		const uint64_t curName = *reinterpret_cast<const uint64_t*>(sm + 0x18);
		if (const auto it = staticMeshPosIndex.find(sm); it != staticMeshPosIndex.end())
		{
			if (it->second->second.verts)
				staticMeshPosTotalFloats -= it->second->second.verts->size();
			staticMeshPosLru.erase(it->second);
			staticMeshPosIndex.erase(it);
		}
		const size_t incoming = verts->size();
		while (!staticMeshPosLru.empty()
			&& (staticMeshPosLru.size() >= MaxStaticMeshPosCacheEntries
				|| staticMeshPosTotalFloats + incoming > MaxStaticMeshPosCacheFloats))
		{
			auto& back = staticMeshPosLru.back();
			if (back.second.verts)
				staticMeshPosTotalFloats -= back.second.verts->size();
			staticMeshPosIndex.erase(back.first);
			staticMeshPosLru.pop_back();
		}
		staticMeshPosLru.emplace_front(sm, CachedPosVerts { curIdx, curName, std::move(verts) });
		staticMeshPosIndex[sm] = staticMeshPosLru.begin();
		staticMeshPosTotalFloats += staticMeshPosLru.front().second.verts->size();
	}

	void erasePosVbEntryLocked(PosVbCacheList::iterator it)
	{
		if (it->posVb)
		{
			if (const auto vbIt = posVbByVb.find(it->posVb); vbIt != posVbByVb.end() && vbIt->second == it)
				posVbByVb.erase(vbIt);
		}
		if (it->rhiBuf)
		{
			if (const auto rhiIt = posVbByRhi.find(it->rhiBuf); rhiIt != posVbByRhi.end() && rhiIt->second == it)
				posVbByRhi.erase(rhiIt);
		}
		if (it->verts)
			posVbTotalFloats -= it->verts->size();
		posVbLru.erase(it);
	}

	std::shared_ptr<const std::vector<float>> findCachedPosVbLocked(void* posVb, void* rhiBuf, uint32_t expectedNumVerts)
	{
		if (rhiBuf)
		{
			if (const auto it = posVbByRhi.find(rhiBuf); it != posVbByRhi.end())
			{
				CachedPosVbEntry& entry = *it->second;
				if (entry.numVerts == expectedNumVerts && entry.verts)
				{
					posVbLru.splice(posVbLru.begin(), posVbLru, it->second);
					return entry.verts;
				}
			}
		}
		if (posVb)
		{
			if (const auto it = posVbByVb.find(posVb); it != posVbByVb.end())
			{
				CachedPosVbEntry& entry = *it->second;
				if (entry.numVerts == expectedNumVerts && entry.verts)
				{
					posVbLru.splice(posVbLru.begin(), posVbLru, it->second);
					return entry.verts;
				}
			}
		}
		return {};
	}

	void putCachedPosVbLocked(void* posVb, void* rhiBuf, uint32_t numVerts, std::shared_ptr<const std::vector<float>> verts)
	{
		if ((!posVb && !rhiBuf) || !verts)
			return;
		if (rhiBuf)
		{
			if (const auto it = posVbByRhi.find(rhiBuf); it != posVbByRhi.end())
				erasePosVbEntryLocked(it->second);
		}
		if (posVb)
		{
			if (const auto it = posVbByVb.find(posVb); it != posVbByVb.end())
			{
				// If a temporary FPositionVertexBuffer address from FStaticMeshStreamIn is reused
				// while the previous mesh's FRHIVertexBuffer* is still live, detach only posVb
				// so the prior mesh remains lookup-able by its rhiBuf key.
				if (it->second->rhiBuf && it->second->rhiBuf != rhiBuf)
				{
					it->second->posVb = nullptr;
					posVbByVb.erase(it);
				}
				else
				{
					erasePosVbEntryLocked(it->second);
				}
			}
		}
		const size_t incoming = verts->size();
		while (!posVbLru.empty()
			&& (posVbLru.size() >= MaxStaticMeshPosCacheEntries
				|| posVbTotalFloats + incoming > MaxStaticMeshPosCacheFloats))
		{
			erasePosVbEntryLocked(std::prev(posVbLru.end()));
		}
		posVbLru.emplace_front(CachedPosVbEntry { posVb, rhiBuf, numVerts, std::move(verts) });
		const auto head = posVbLru.begin();
		if (posVb)
			posVbByVb[posVb] = head;
		if (rhiBuf)
			posVbByRhi[rhiBuf] = head;
		posVbTotalFloats += head->verts->size();
	}

	// Resolves a UE4 TMemoryImagePtr<T> field in place (verified in SanAndreas.exe at
	// 0x14352abde, 0x140b68610, 0x140b68750): bit 0 == 1 encodes a signed relative offset
	// ((raw >> 1) + &field); bit 0 == 0 is a direct raw pointer.
	const uint8_t* resolveMemoryImagePtr(const uint8_t* fieldAddr)
	{
		if (!fieldAddr || !isReadableMem(fieldAddr, sizeof(uint64_t)))
			return nullptr;
		const uint64_t raw = *reinterpret_cast<const uint64_t*>(fieldAddr);
		if (raw == 0)
			return nullptr;
		if ((raw & 1u) != 0)
		{
			const int64_t offset = static_cast<int64_t>(raw) >> 1;
			return reinterpret_cast<const uint8_t*>(
				reinterpret_cast<uintptr_t>(fieldAddr) + static_cast<uintptr_t>(offset));
		}
		return reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(raw));
	}

	bool copyValidPosVerts(const float* dataPtr, uint32_t nverts, std::vector<float>& valid)
	{
		valid.clear();
		if (!dataPtr || nverts < 4 || !isReadableMem(dataPtr, size_t(nverts) * 12))
			return false;
		// Copy finite plausible vertices (skip any degenerate/NaN entries, reject if mostly garbage).
		constexpr float MaxCoordCm = 50000.0f;
		valid.reserve(size_t(nverts) * 3);
		for (uint32_t vi = 0; vi < nverts; ++vi)
		{
			const float vx = dataPtr[vi * 3 + 0];
			const float vy = dataPtr[vi * 3 + 1];
			const float vz = dataPtr[vi * 3 + 2];
			if (std::isfinite(vx) && std::isfinite(vy) && std::isfinite(vz)
				&& std::fabs(vx) <= MaxCoordCm && std::fabs(vy) <= MaxCoordCm && std::fabs(vz) <= MaxCoordCm)
			{
				valid.push_back(vx);
				valid.push_back(vy);
				valid.push_back(vz);
			}
		}
		const uint32_t validVerts = static_cast<uint32_t>(valid.size() / 3);
		return validVerts >= 4 && validVerts * 2 >= nverts;
	}

	// Reads CPU position vertices from FPositionVertexBuffer, trying both the cached Data pointer
	// (+0x28) and the authoritative TMemoryImagePtr<FStaticMeshVertexDataInterface> VertexData
	// (+0x20 -> TResourceArray Data TMemoryImagePtr at +0x10, ArrayNum at +0x18).
	bool readPosVbVerts(const uint8_t* posVb, uint32_t maxVerts, uint32_t& outNumVerts, std::vector<float>& outValid)
	{
		outNumVerts = 0;
		outValid.clear();
		if (!posVb || !isReadableMem(posVb, 0x38))
			return false;
		const uint32_t stride = *reinterpret_cast<const uint32_t*>(posVb + 0x30);
		const uint32_t nverts = *reinterpret_cast<const uint32_t*>(posVb + 0x34);
		if (stride != 12 || nverts < 4 || nverts > maxVerts)
			return false;
		const float* dataPtr = *reinterpret_cast<const float* const*>(posVb + 0x28);
		if (copyValidPosVerts(dataPtr, nverts, outValid))
		{
			outNumVerts = nverts;
			return true;
		}
		const uint8_t* vertexData = resolveMemoryImagePtr(posVb + 0x20);
		if (vertexData && isReadableMem(vertexData, 0x20))
		{
			const int32_t arrayNum = *reinterpret_cast<const int32_t*>(vertexData + 0x18);
			if (arrayNum >= static_cast<int32_t>(nverts) && arrayNum <= static_cast<int32_t>(maxVerts))
			{
				const uint8_t* rawData = resolveMemoryImagePtr(vertexData + 0x10);
				if (copyValidPosVerts(reinterpret_cast<const float*>(rawData), nverts, outValid))
				{
					outNumVerts = nverts;
					return true;
				}
			}
		}
		return false;
	}

	std::shared_ptr<const std::vector<float>> capturePosVbBeforeRhi(const uint8_t* posVb, uint32_t& outNumVerts)
	{
		outNumVerts = 0;
		std::vector<float> valid;
		if (!readPosVbVerts(posVb, 100000, outNumVerts, valid))
			return {};
		if (valid.size() > MaxStaticMeshPosCacheFloats)
			return {};
		return std::make_shared<const std::vector<float>>(std::move(valid));
	}

	void storePosVbAfterRhi(
		uint8_t* posVb, void* outRef, uint32_t numVerts, std::shared_ptr<const std::vector<float>> verts)
	{
		if (!verts)
			return;
		void* rhiBuf = nullptr;
		if (outRef && isReadableMem(outRef, sizeof(void*)))
			rhiBuf = *reinterpret_cast<void* const*>(outRef);
		std::lock_guard lock(staticMeshPosMutex);
		putCachedPosVbLocked(posVb, rhiBuf, numVerts, std::move(verts));
	}

	// Hooks on FPositionVertexBuffer::CreateRHIBuffer_RenderThread & CreateRHIBuffer_Async:
	// catches BOTH initial InitRHI() and async streamed-LOD uploads (FStaticMeshStreamIn)
	// before DX11/DX12 RHI frees the CPU vertex buffer, keying by both posVb and the returned
	// FRHIVertexBuffer* (*outRef) so temporary FPositionVertexBuffer swaps in StreamIn still hit.
	void* hookedPosVbCreateRhiRt(uint8_t* posVb, void* outRef)
	{
		uint32_t numVerts = 0;
		auto verts = capturePosVbBeforeRhi(posVb, numVerts);
		void* ret = posVbCreateRhiRtHook.call<void*>(posVb, outRef);
		storePosVbAfterRhi(posVb, outRef, numVerts, std::move(verts));
		return ret;
	}

	void* hookedPosVbCreateRhiAsync(uint8_t* posVb, void* outRef)
	{
		uint32_t numVerts = 0;
		auto verts = capturePosVbBeforeRhi(posVb, numVerts);
		void* ret = posVbCreateRhiAsyncHook.call<void*>(posVb, outRef);
		storePosVbAfterRhi(posVb, outRef, numVerts, std::move(verts));
		return ret;
	}

	void pruneDeadCachedPosVerts()
	{
		std::lock_guard lock(staticMeshPosMutex);
		for (auto it = staticMeshPosLru.begin(); it != staticMeshPosLru.end(); )
		{
			uint8_t* sm = it->first;
			const CachedPosVerts& entry = it->second;
			const bool alive = isLiveUObject(sm)
				&& *reinterpret_cast<const int32_t*>(sm + 0x0C) == entry.internalIndex
				&& *reinterpret_cast<const uint64_t*>(sm + 0x18) == entry.name;
			if (!alive)
			{
				if (entry.verts)
					staticMeshPosTotalFloats -= entry.verts->size();
				staticMeshPosIndex.erase(sm);
				it = staticMeshPosLru.erase(it);
			}
			else
			{
				++it;
			}
		}
	}

	// Reads FStaticMeshRenderData -> LODResources[0] -> PositionVertexBuffer (CPU-resident float3 array
	// in UE4 local cm) and snapshots valid positions into the bounded LRU cache keyed by UStaticMesh*
	// (validated by InternalIndex + FName), since UE4 frees the CPU vertex data once InitRHI() runs.
	// Thread-safe: returns a shared_ptr to an immutable vertex buffer so concurrent LRU eviction
	// can never dangle caller pointers.
	bool extractStaticMeshPositions(
		uint8_t* sm, std::shared_ptr<const std::vector<float>>& outVerts, uint32_t& outCount, uint32_t maxVerts = 100000)
	{
		outVerts.reset();
		outCount = 0;
		if (!sm || !isLiveUObject(sm))
			return false;

		int32_t rdOff = -1;
		int32_t strideOff = -1;
		{
			std::lock_guard lock(staticMeshPosMutex);
			if (auto cached = findCachedPosVertsLocked(sm))
			{
				outCount = static_cast<uint32_t>(cached->size() / 3);
				outVerts = std::move(cached);
				return outCount >= 4;
			}
			rdOff = cachedRenderDataOff;
			strideOff = cachedPosVbStrideOff;
		}

		auto tryOffsets = [&](int32_t offRD, int32_t offStride) -> std::shared_ptr<const std::vector<float>> {
			if (!isReadableMem(sm + offRD, sizeof(void*)))
				return {};
			uint8_t* rd = *reinterpret_cast<uint8_t**>(sm + offRD);
			if (!isReadableMem(rd, 0x10))
				return {};
			uint8_t** lodArr = *reinterpret_cast<uint8_t***>(rd + 0x00);
			const int32_t lodNum = *reinterpret_cast<const int32_t*>(rd + 0x08);
			const int32_t lodMax = *reinterpret_cast<const int32_t*>(rd + 0x0C);
			if (lodNum < 1 || lodNum > 8 || lodMax < lodNum || lodMax > 16 || !isReadableMem(lodArr, sizeof(void*)))
				return {};
			uint8_t* lod0 = lodArr[0];
			if (!isReadableMem(lod0, static_cast<size_t>(offStride) + 8))
				return {};
			const uint32_t stride = *reinterpret_cast<const uint32_t*>(lod0 + offStride);
			const uint32_t nverts = *reinterpret_cast<const uint32_t*>(lod0 + offStride + 4);
			if (stride != 12 || nverts < 4 || nverts > maxVerts)
				return {};
			// Check RHI-hooked FPositionVertexBuffer snapshot first (keyed by both FRHIVertexBuffer*
			// at posVb+0x10 and posVb* itself — works even after FStaticMeshStreamIn swaps a temporary
			// FPositionVertexBuffer and DX11/DX12 frees CPU Data to nullptr).
			if (offStride >= 0x30)
			{
				uint8_t* posVb = lod0 + (offStride - 0x30);
				void* rhiBuf = *reinterpret_cast<void* const*>(posVb + 0x10);
				{
					std::lock_guard lock(staticMeshPosMutex);
					if (auto cached = findCachedPosVbLocked(posVb, rhiBuf, nverts))
						return cached;
				}
				uint32_t readNverts = 0;
				std::vector<float> valid;
				if (readPosVbVerts(posVb, maxVerts, readNverts, valid))
					return std::make_shared<const std::vector<float>>(std::move(valid));
				return {};
			}
			const float* dataPtr = *reinterpret_cast<const float* const*>(lod0 + offStride - 8);
			std::vector<float> valid;
			if (!copyValidPosVerts(dataPtr, nverts, valid))
				return {};
			return std::make_shared<const std::vector<float>>(std::move(valid));
		};

		std::shared_ptr<const std::vector<float>> vertsPtr;
		int32_t discoveredRD = -1;
		int32_t discoveredStride = -1;

		if (rdOff > 0 && strideOff > 0)
		{
			vertsPtr = tryOffsets(rdOff, strideOff);
		}
		else if ((vertsPtr = tryOffsets(0x70, 0x130)))
		{
			// Fast path: verified UE 4.26 offsets.
			discoveredRD = 0x70;
			discoveredStride = 0x130;
		}
		else
		{
			for (int32_t offRD = 0x50; offRD <= 0x98 && !vertsPtr; offRD += 8)
			{
				if (!isReadableMem(sm + offRD, sizeof(void*)))
					continue;
				uint8_t* rd = *reinterpret_cast<uint8_t**>(sm + offRD);
				if (!isReadableMem(rd, 0x10))
					continue;
				uint8_t** lodArr = *reinterpret_cast<uint8_t***>(rd + 0x00);
				const int32_t lodNum = *reinterpret_cast<const int32_t*>(rd + 0x08);
				const int32_t lodMax = *reinterpret_cast<const int32_t*>(rd + 0x0C);
				if (lodNum < 1 || lodNum > 8 || lodMax < lodNum || lodMax > 16 || !isReadableMem(lodArr, sizeof(void*)))
					continue;
				uint8_t* lod0 = lodArr[0];
				if (!isReadableMem(lod0, 0x208))
					continue;
				for (int32_t offS = 0x80; offS < 0x200; offS += 4)
				{
					if ((vertsPtr = tryOffsets(offRD, offS)))
					{
						discoveredRD = offRD;
						discoveredStride = offS;
						break;
					}
				}
			}
		}

		if (!vertsPtr)
			return false;

		bool logDiscovered = false;
		{
			std::lock_guard lock(staticMeshPosMutex);
			if (discoveredRD > 0 && discoveredStride > 0 && cachedRenderDataOff < 0)
			{
				cachedRenderDataOff = discoveredRD;
				cachedPosVbStrideOff = discoveredStride;
				logDiscovered = true;
			}
			if (vertsPtr->size() <= MaxStaticMeshPosCacheFloats)
				putCachedPosVertsLocked(sm, vertsPtr);
		}
		if (logDiscovered)
			log("materials: discovered UStaticMesh RenderData=+0x%X PosVBStride=+0x%X", discoveredRD, discoveredStride);

		outCount = static_cast<uint32_t>(vertsPtr->size() / 3);
		outVerts = std::move(vertsPtr);
		return outCount >= 4;
	}

	// Hook on UStaticMesh::InitResources: snapshots CPU-resident PositionVertexBuffer positions
	// BEFORE FStaticMeshRenderData::InitResources enqueues BeginInitResource to RenderThread
	// (which on DX11 frees CPU Data synchronously in <1ms). Safe to invoke from any thread.
	void hookedStaticMeshInitResources(uint8_t* sm)
	{
		if (ready && sm && !inInitResourcesSnapshot && isLiveUObject(sm))
		{
			inInitResourcesSnapshot = true;
			std::shared_ptr<const std::vector<float>> verts;
			uint32_t nverts = 0;
			extractStaticMeshPositions(sm, verts, nverts);
			inInitResourcesSnapshot = false;
		}
		staticMeshInitResourcesHook.call(sm);
	}

	std::string_view stripM6Suffix(std::string_view s)
	{
		// M6 cooked materials use MI_<txd>_<tex>_b<0..3>[_2s | _<8-hex rgba>].
		if (s.size() > 6 && iequals(s.substr(s.size() - 3), "_2s"))
			s.remove_suffix(3);
		else if (s.size() > 12 && s[s.size() - 9] == '_')
		{
			bool hex = true;
			for (size_t i = s.size() - 8; i < s.size(); ++i)
			{
				if (!std::isxdigit(uint8_t(s[i])))
				{
					hex = false;
					break;
				}
			}
			if (hex)
				s.remove_suffix(9);
		}
		if (s.size() > 3 && s[s.size() - 3] == '_' && (s[s.size() - 2] == 'b' || s[s.size() - 2] == 'B')
			&& s.back() >= '0' && s.back() <= '3')
			s.remove_suffix(3);
		return s;
	}

	uint8_t* resolveModelMesh(uint16_t model, bool& outPending)
	{
		outPending = false;
		const int32_t mapped = custom_models::objectSpawnModel(int32_t(model));
		if (mapped >= 0 && mapped <= 0xFFFF)
			model = static_cast<uint16_t>(mapped);
		if (const auto it = modelMeshCache.find(model); it != modelMeshCache.end())
		{
			if (it->second.missing)
				return nullptr;
			if (!it->second.pending)
			{
				if (uint8_t* cached = resolveCachedObj(it->second.mesh))
					return cached;
			}
		}
		if (!custom_models::hasModelAsset(model))
		{
			modelMeshCache[model] = { {}, true, false, 0 };
			return nullptr;
		}
		if (!sanAndreasInterface || !*sanAndreasInterface)
			return nullptr;
		uint8_t* modelData = *reinterpret_cast<uint8_t**>(*sanAndreasInterface + 0x170);
		if (!modelData)
			return nullptr;
		uint8_t* entries = *reinterpret_cast<uint8_t**>(modelData + 0x30);
		const int32_t count = *reinterpret_cast<int32_t*>(modelData + 0x38);
		if (!entries || model >= count)
		{
			modelMeshCache[model] = { {}, true, false, 0 };
			return nullptr;
		}

		const uint8_t* softPtr = entries + size_t(model) * 0xA0 + 0x28;
		if (*reinterpret_cast<const uint64_t*>(softPtr) == 0)
		{
			modelMeshCache[model] = { {}, true, false, 0 };
			return nullptr;
		}

		// Check if we already issued an async requestModel for this donor model.
		if (const auto it = modelMeshCache.find(model); it != modelMeshCache.end() && it->second.pending)
		{
			uint8_t* asset = softObjectTryLoad(softPtr);
			if (asset)
			{
				game::releaseModel(model);
				if (isObjA(asset, staticMeshStaticClass()))
				{
					it->second = { makeCachedObj(asset), false, false, 0 };
					return asset;
				}
				it->second = { {}, true, false, 0 };
				return nullptr;
			}
			if (game::isModelLoaded(model) || (GetTickCount64() - it->second.requestedAt) >= DonorModelTimeoutMs)
			{
				game::releaseModel(model);
				it->second = { {}, true, false, 0 };
				return nullptr;
			}
			outPending = true;
			return nullptr;
		}

		// FSoftObjectPath::TryLoad loads directly from UE pak without stalling classic streaming (0x038B).
		uint8_t* asset = softObjectTryLoad(softPtr);
		if (!asset && !game::isModelLoaded(model))
		{
			game::requestModel(model);
			modelMeshCache[model] = { {}, false, true, GetTickCount64() };
			outPending = true;
			return nullptr;
		}
		if (!asset || !isObjA(asset, staticMeshStaticClass()))
		{
			modelMeshCache[model] = { {}, true, false, 0 };
			return nullptr;
		}
		modelMeshCache[model] = { makeCachedObj(asset), false, false, 0 };
		return asset;
	}

	uint8_t* tryLoadNamedAsset(const char* prefix, std::string_view assetName)
	{
		if (assetName.empty())
			return nullptr;
		std::wstring path;
		const size_t plen = std::strlen(prefix);
		path.reserve(plen + assetName.size() * 2 + 2);
		for (size_t i = 0; i < plen; ++i)
			path.push_back(wchar_t(uint8_t(prefix[i])));
		for (char c : assetName)
			path.push_back(wchar_t(uint8_t(c)));
		path.push_back(L'.');
		for (char c : assetName)
			path.push_back(wchar_t(uint8_t(c)));
		return loadAsset(path.c_str());
	}

	uint8_t* probeMaterialDirect(std::string_view txdName, std::string_view texName, bool& outIsTexture)
	{
		outIsTexture = false;
		const std::string texSan = sanitizeAssetToken(texName);
		if (texSan.empty())
			return nullptr;
		const std::string txdSan = sanitizeAssetToken(txdName);

		// Tier 1-3: Fast O(log N) in-memory lookup via sampde_texmap.dat (0 wasted StaticLoadObject calls on misses).
		if (texmap::isLoaded())
		{
			texmap::Result res;
			if (texmap::resolve(txdName, texName, res))
			{
				const std::wstring wpath = encoding::utf8ToWide(res.uePath);
				if (uint8_t* asset = loadAsset(wpath.c_str()))
				{
					outIsTexture = !res.isMaterial;
					return asset;
				}
			}
			// Fallback for black32/black64 aliases if custom pak is absent.
			if (iequals(texSan, "black32"))
			{
				if (uint8_t* mat = tryLoadNamedAsset("/Game/SanAndreas/Environment/Vegas/vegasE/", "MI_wee_blak"))
					return mat;
			}
			else if (iequals(texSan, "black64"))
			{
				if (uint8_t* mat = tryLoadNamedAsset("/Game/SanAndreas/Environment/Props/", "MI_black64_ap_jumbos"))
					return mat;
				if (uint8_t* mat = tryLoadNamedAsset("/Game/SanAndreas/Environment/Vegas/vegasE/", "MI_wee_blak"))
					return mat;
			}
			return nullptr;
		}

		// Tier 4: Graceful fallback when sampde_texmap.dat is not deployed.
		if (!txdSan.empty() && !iequals(txdName, "none"))
		{
			// SA-MP custom cooked materials: /Game/SampDE/Materials/MI_<txd>_<tex>_b0..b3[_2s]
			std::string base = "MI_" + txdSan + "_" + texSan + "_b0";
			for (char b = '0'; b <= '3'; ++b)
			{
				base.back() = b;
				if (uint8_t* mat = tryLoadNamedAsset("/Game/SampDE/Materials/", base))
					return mat;
				if (uint8_t* mat = tryLoadNamedAsset("/Game/SampDE/Materials/", base + "_2s"))
					return mat;
			}
			// SA-MP custom textures: /Game/SampDE/Textures/T_<txd>_<tex>
			const std::string customTex = "T_" + txdSan + "_" + texSan;
			if (uint8_t* tex = tryLoadNamedAsset("/Game/SampDE/Textures/", customTex))
			{
				outIsTexture = true;
				return tex;
			}
		}

		// Vanilla DE textures live in subdirectories under /Game/SanAndreas/.
		static constexpr const char* VanillaTexDirs[] = {
			"/Game/SanAndreas/Textures/gta3/Tilables/",
			"/Game/SanAndreas/Textures/gta3/Misc/",
			"/Game/SanAndreas/Textures/gta_int/Misc/",
			"/Game/SanAndreas/Textures/gta_int/Tileables/",
			"/Game/SanAndreas/Textures/gta3/Buildings/",
			"/Game/SanAndreas/Textures/gta3/Buildings/DoorsWindows/",
			"/Game/SanAndreas/Textures/gta3/Signs/",
			"/Game/SanAndreas/Textures/gta_int/Signs/",
			"/Game/SanAndreas/Textures/gta3/StoreFront/",
			"/Game/SanAndreas/Textures/gta3/Foliage/",
			"/Game/SanAndreas/Textures/cutscene/",
			"/Game/SanAndreas/Textures/txd/",
			"/Game/SanAndreas/Textures/",
			"/Game/SanAndreas/Environment/Textures/",
			"/Game/SanAndreas/Characters/Peds/Textures/",
			"/Game/SanAndreas/Textures/gta3/Vehicles/",
			"/Game/SanAndreas/Textures/player/",
			"/Game/SanAndreas/Textures/Foliage/",
			"/Game/SanAndreas/Environment/Clutter/Meshes/Textures/",
			"/Game/SanAndreas/Weapons/",
			"/Game/SanAndreas/Textures/gta_int/DoorsWindows/",
			"/Game/SanAndreas/Textures/gta_int/Arcade/",
			"/Game/SanAndreas/Textures/gta_int/Clothing/",
		};
		const std::string bcName = "T_" + texSan + "_BC";
		for (const char* dir : VanillaTexDirs)
		{
			if (uint8_t* tex = tryLoadNamedAsset(dir, bcName))
			{
				outIsTexture = true;
				return tex;
			}
		}
		// Strip trailing "_copy" (e.g. "concreteyellow256 copy" -> "T_concreteyellow256_BC").
		if (texSan.size() > 5 && iequals(std::string_view(texSan).substr(texSan.size() - 5), "_copy"))
		{
			const std::string strippedBc = "T_" + texSan.substr(0, texSan.size() - 5) + "_BC";
			for (const char* dir : VanillaTexDirs)
			{
				if (uint8_t* tex = tryLoadNamedAsset(dir, strippedBc))
				{
					outIsTexture = true;
					return tex;
				}
			}
		}
		// Strip regional suffixes ("_la", "_sf", "_lv") that GTA SA DE omitted (e.g. "barbersflr1_LA" -> "barbersflr1").
		if (texSan.size() > 3)
		{
			const std::string_view suf = std::string_view(texSan).substr(texSan.size() - 3);
			if (iequals(suf, "_la") || iequals(suf, "_sf") || iequals(suf, "_lv"))
			{
				const std::string stripped = texSan.substr(0, texSan.size() - 3);
				const std::string strippedBc = "T_" + stripped + "_BC";
				for (const char* dir : VanillaTexDirs)
				{
					if (uint8_t* tex = tryLoadNamedAsset(dir, strippedBc))
					{
						outIsTexture = true;
						return tex;
					}
				}
				if (uint8_t* mat = tryLoadNamedAsset("/Game/SanAndreas/Environment/INT/", "MI_" + stripped))
					return mat;
			}
		}
		if (uint8_t* mat = tryLoadNamedAsset("/Game/SanAndreas/Environment/INT/", "MI_" + texSan))
			return mat;
		if (iequals(texSan, "black32"))
		{
			if (uint8_t* mat = tryLoadNamedAsset("/Game/SanAndreas/Environment/Vegas/vegasE/", "MI_wee_blak"))
				return mat;
		}
		if (iequals(texSan, "black64"))
		{
			if (uint8_t* mat = tryLoadNamedAsset("/Game/SanAndreas/Environment/Props/", "MI_black64_ap_jumbos"))
				return mat;
			if (uint8_t* mat = tryLoadNamedAsset("/Game/SanAndreas/Environment/Vegas/vegasE/", "MI_wee_blak"))
				return mat;
		}
		const std::string rawName = "T_" + texSan;
		if (uint8_t* tex = tryLoadNamedAsset("/Game/SanAndreas/Textures/", rawName))
		{
			outIsTexture = true;
			return tex;
		}
		return nullptr;
	}

	uint8_t* resolveMaterialDirect(
		std::string_view txdName, std::string_view texName, bool& outIsTexture, bool& outBudgetExhausted)
	{
		outIsTexture = false;
		outBudgetExhausted = false;
		const DirectMatCacheKey directKey { fnv1a64Norm(txdName), fnv1a64Norm(texName) };
		if (DirectMatCacheEntry* entry = directMaterialCache.find(directKey))
		{
			if (entry->missing)
				return nullptr;
			if (uint8_t* cached = resolveCachedObj(entry->mat))
			{
				outIsTexture = entry->isTexture;
				return cached;
			}
		}
		if (directResolvesThisFrame >= MaxDirectResolvesPerFrame)
		{
			outBudgetExhausted = true;
			return nullptr;
		}
		++directResolvesThisFrame;
		uint8_t* found = probeMaterialDirect(txdName, texName, outIsTexture);
		directMaterialCache.put(directKey, DirectMatCacheEntry { makeCachedObj(found), outIsTexture, found == nullptr });
		return found;
	}

	uint8_t* resolveMaterial(uint16_t model, std::string_view txdName, std::string_view texName, bool& outIsTexture, bool& outPending)
	{
		outIsTexture = false;
		outPending = false;
		const MatCacheKey cacheKey { model, fnv1a64Norm(txdName), fnv1a64Norm(texName) };
		if (MatCacheEntry* entry = materialCache.find(cacheKey))
		{
			if (entry->missing)
				return nullptr;
			if (uint8_t* cached = resolveCachedObj(entry->mat))
			{
				outIsTexture = entry->isTexture;
				return cached;
			}
		}

		uint8_t* found = nullptr;
		if (model > 0)
		{
			uint8_t* asset = resolveModelMesh(model, outPending);
			if (outPending)
				return nullptr;
			if (asset)
			{
				const uint8_t* slots = *reinterpret_cast<uint8_t* const*>(asset + 0x88);
				const int32_t numSlots = *reinterpret_cast<const int32_t*>(asset + 0x90);
				if (slots && numSlots > 0)
				{
					const std::string targetTxdNorm = normKey(txdName);
					const std::string targetNorm = normKey(texName);
					const std::string targetTxdTexNorm = !targetTxdNorm.empty() ? targetTxdNorm + targetNorm : std::string {};
					const std::string targetSan = sanitizeAssetToken(texName);

					uint8_t* exactMatch = nullptr;
					uint8_t* fuzzyMatch = nullptr;
					uint8_t* prefixMatch = nullptr;
					for (int32_t i = 0; i < numSlots; ++i)
					{
						const uint8_t* slot = slots + size_t(i) * 0x30;
						uint8_t* mat = *reinterpret_cast<uint8_t* const*>(slot);
						if (!mat)
							continue;
						std::string name = fnameStr(*reinterpret_cast<const uint64_t*>(mat + 0x18));
						std::string_view stem = name;
						if (stem.size() > 3 && iequals(stem.substr(0, 3), "MI_"))
							stem.remove_prefix(3);
						else if (stem.size() > 2 && iequals(stem.substr(0, 2), "M_"))
							stem.remove_prefix(2);
						const std::string_view m6Stem = stripM6Suffix(stem);
						if (iequals(stem, texName) || iequals(m6Stem, texName) || iequals(m6Stem, targetSan))
						{
							exactMatch = mat;
							break;
						}
						std::string slotName = fnameStr(*reinterpret_cast<const uint64_t*>(slot + 0x08));
						std::string_view slotStem = slotName;
						if (slotStem.size() > 3 && iequals(slotStem.substr(0, 3), "MI_"))
							slotStem.remove_prefix(3);
						const std::string_view m6Slot = stripM6Suffix(slotStem);
						if (iequals(slotName, texName) || iequals(m6Slot, texName) || iequals(m6Slot, targetSan))
						{
							exactMatch = mat;
							break;
						}
						if (!fuzzyMatch)
						{
							const std::string stemNorm = normKey(m6Stem);
							const std::string slotNorm = normKey(m6Slot);
							if (stemNorm == targetNorm || slotNorm == targetNorm
								|| (!targetTxdTexNorm.empty() && (stemNorm == targetTxdTexNorm || slotNorm == targetTxdTexNorm)))
								fuzzyMatch = mat;
						}
						if (!prefixMatch && !targetSan.empty())
						{
							if (matchesDonorPrefixSuffix(sanitizeAssetToken(m6Stem), targetSan)
								|| matchesDonorPrefixSuffix(sanitizeAssetToken(m6Slot), targetSan))
								prefixMatch = mat;
						}
					}
					found = exactMatch ? exactMatch : (fuzzyMatch ? fuzzyMatch : prefixMatch);
				}
			}
		}

		if (!found)
		{
			bool budgetExhausted = false;
			found = resolveMaterialDirect(txdName, texName, outIsTexture, budgetExhausted);
			if (budgetExhausted)
			{
				outPending = true;
				return nullptr;
			}
		}

		if (found)
		{
			materialCache.put(cacheKey, MatCacheEntry { makeCachedObj(found), outIsTexture, false, false });
			return found;
		}

		materialCache.put(cacheKey, MatCacheEntry { {}, false, true, true });
		log("object material: model %u txd '%.*s' tex '%.*s' not resolved",
			model, int(txdName.size()), txdName.data(), int(texName.size()), texName.data());
		return nullptr;
	}

	uint8_t* getOrCreateMid(uint8_t* baseMat, uint8_t* baseTex, uint32_t abgr, uint8_t mode)
	{
		if (!baseMat || !isLiveUObject(baseMat))
			return nullptr;
		const int32_t baseMatIdx = *reinterpret_cast<const int32_t*>(baseMat + 0x0C);
		const int32_t baseTexIdx = (baseTex && isLiveUObject(baseTex)) ? *reinterpret_cast<const int32_t*>(baseTex + 0x0C) : -1;
		const MidCacheKey key { baseMatIdx, baseTexIdx, abgr, mode };
		if (CachedObj* cached = midCache.find(key))
		{
			if (uint8_t* live = resolveCachedObj(*cached))
				return live;
		}
		// InOuter = nullptr uses GetTransientPackage() (verified in SanAndreas.exe UMaterialInstanceDynamic::Create),
		// allowing safe MID reuse across actors so UE4 Mesh Draw Command state-bucket batching works.
		uint8_t* mid = umidCreate(baseMat, nullptr, 0);
		if (!mid)
			return nullptr;
		if (baseTex && baseTexIdx >= 0)
			umidSetTexture(mid, fnBaseColor, baseTex);
		if (mode == 3)
			setMidScalarParam(mid, fnEmissiveMult, TextEmissiveMult);
		else if (mode != 2 && abgr != 0)
		{
			const FMaterialParameterInfo info { fnColorMult, 2, {}, -1 };
			alignas(16) const FLinearColor col = abgrToLinear(abgr);
			umidSetVector(mid, &info, &col);
		}
		midCache.put(key, makeCachedObj(mid));
		return mid;
	}

	void writeTexturePixels(uint8_t* tex, int w, int h, const uint32_t* bgraPixels)
	{
		if (!tex || !bgraPixels || !isLiveUObject(tex))
			return;
		uint8_t* platformData = *reinterpret_cast<uint8_t**>(tex + 0xF0);
		if (!platformData)
			return;
		uint8_t** mips = *reinterpret_cast<uint8_t***>(platformData + 0x18);
		if (!mips || !mips[0])
			return;
		uint8_t* mip0 = mips[0];
		void* dst = bulkLock(mip0 + 0x10, 2);
		if (!dst)
			return;
		std::memcpy(dst, bgraPixels, size_t(w) * size_t(h) * 4);
		mip0[0x34] = 0;
		vfunc<void (*)(uint8_t*)>(tex, 0x2C8)(tex); // UTexture::UpdateResource
	}

	uint8_t* buildTexture(int w, int h, const uint32_t* bgraPixels)
	{
		uint8_t* tex = createTransientTex(w, h, 2 /*PF_B8G8R8A8*/, 0);
		if (!tex)
			return nullptr;
		writeTexturePixels(tex, w, h, bgraPixels);
		return tex;
	}

	uint8_t* getOrCreateSolidTexture(uint32_t abgr)
	{
		if (CachedObj* cached = solidTexCache.find(abgr))
		{
			if (uint8_t* live = resolveCachedObj(*cached))
				return live;
		}
		const uint32_t bgra = abgrToBgra(abgr);
		std::array<uint32_t, 16> pixels;
		pixels.fill(bgra);
		uint8_t* tex = buildTexture(4, 4, pixels.data());
		if (tex)
			solidTexCache.put(abgr, makeCachedObj(tex));
		return tex;
	}

	struct TextSpan
	{
		std::wstring text;
		uint32_t argb;
	};

	std::string lowerAscii(std::string_view s)
	{
		std::string out;
		out.reserve(s.size());
		for (char c : s)
			out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
		return out;
	}

	std::string wideToAscii(std::wstring_view ws)
	{
		std::string out;
		out.reserve(ws.size());
		for (wchar_t wc : ws)
			out.push_back(wc < 0x80 ? static_cast<char>(wc) : '?');
		return out;
	}

	void addPrivateFontFile(const std::wstring& path)
	{
		if (path.empty())
			return;
		if (AddFontResourceExW(path.c_str(), FR_PRIVATE, nullptr) > 0)
			loadedPrivateFonts.push_back(path);
	}

	void scanPrivateFontDir(const std::wstring& dir, const wchar_t* pattern)
	{
		WIN32_FIND_DATAW fd {};
		HANDLE h = FindFirstFileW((dir + L"\\" + pattern).c_str(), &fd);
		if (h == INVALID_HANDLE_VALUE)
			return;
		do
		{
			if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
				addPrivateFontFile(dir + L"\\" + fd.cFileName);
		} while (FindNextFileW(h, &fd));
		FindClose(h);
	}

	std::wstring moduleDirOf(const void* addr)
	{
		HMODULE mod = nullptr;
		if (addr)
		{
			if (!GetModuleHandleExW(
					GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
					reinterpret_cast<LPCWSTR>(addr), &mod))
				return {};
		}
		wchar_t buf[MAX_PATH] {};
		const DWORD len = GetModuleFileNameW(mod, buf, MAX_PATH);
		if (len == 0 || len >= MAX_PATH)
			return {};
		std::wstring path(buf, len);
		const size_t slash = path.find_last_of(L"\\/");
		return slash != std::wstring::npos ? path.substr(0, slash) : std::wstring {};
	}

	void loadPrivateFonts()
	{
		if (!loadedPrivateFonts.empty())
			return;
		const std::wstring dllDir = moduleDirOf(reinterpret_cast<const void*>(&loadPrivateFonts));
		const std::wstring exeDir = moduleDirOf(nullptr);
		if (!dllDir.empty())
		{
			const std::wstring fontsDir = dllDir + L"\\fonts";
			scanPrivateFontDir(fontsDir, L"*.ttf");
			scanPrivateFontDir(fontsDir, L"*.otf");
			addPrivateFontFile(dllDir + L"\\gtaweap3.ttf");
			addPrivateFontFile(dllDir + L"\\sampaux3.ttf");
		}
		if (!exeDir.empty() && exeDir != dllDir)
		{
			addPrivateFontFile(exeDir + L"\\gtaweap3.ttf");
			addPrivateFontFile(exeDir + L"\\sampaux3.ttf");
		}
		if (!loadedPrivateFonts.empty())
		{
			fontAvailCache.clear();
			resolvedFontCache.clear();
			log("materials: loaded %zu private font(s)", loadedPrivateFonts.size());
		}
	}

	void unloadPrivateFonts()
	{
		for (const std::wstring& p : loadedPrivateFonts)
			RemoveFontResourceExW(p.c_str(), FR_PRIVATE, nullptr);
		loadedPrivateFonts.clear();
		fontAvailCache.clear();
		resolvedFontCache.clear();
		loggedFontSubs.clear();
	}

	struct PrivateFontGuard
	{
		~PrivateFontGuard() { unloadPrivateFonts(); }
	} privateFontGuard;

	struct EnumFontCtx
	{
		std::wstring target;
		FontAvailState* state = nullptr;
	};

	int CALLBACK enumFontFamilyCb(const LOGFONTW* lf, const TEXTMETRICW*, DWORD, LPARAM lparam)
	{
		if (!lf || !lparam)
			return 1;
		auto* ctx = reinterpret_cast<EnumFontCtx*>(lparam);
		if (_wcsicmp(lf->lfFaceName, ctx->target.c_str()) == 0)
		{
			ctx->state->hasRegular = true;
			if (lf->lfWeight >= FW_BOLD)
				ctx->state->hasBold = true;
		}
		return 1;
	}

	bool hasInstalledFont(HDC hdc, std::string_view face, bool requireNativeBold)
	{
		const std::string key = lowerAscii(trimAsciiWhitespace(face));
		if (key.empty())
			return false;
		FontAvailState& state = fontAvailCache[key];
		if (!state.checked)
		{
			state.checked = true;
			const std::wstring wface = toWide(trimAsciiWhitespace(face));
			if (!wface.empty() && wface.size() < LF_FACESIZE)
			{
				LOGFONTW lf {};
				lf.lfCharSet = DEFAULT_CHARSET;
				const std::size_t copyLen = std::min<std::size_t>(wface.size(), LF_FACESIZE - 1);
				std::copy_n(wface.data(), copyLen, lf.lfFaceName);
				lf.lfFaceName[copyLen] = L'\0';
				EnumFontCtx ctx { wface, &state };
				EnumFontFamiliesExW(hdc, &lf, enumFontFamilyCb, reinterpret_cast<LPARAM>(&ctx), 0);
			}
		}
		return requireNativeBold ? state.hasBold : state.hasRegular;
	}

	ResolvedFontEntry resolveMaterialFont(HDC hdc, std::string_view requestedFace, bool bold)
	{
		const std::string_view trimmed = trimAsciiWhitespace(requestedFace);
		const std::string cacheKey = lowerAscii(trimmed) + (bold ? "|1" : "|0");
		if (const auto it = resolvedFontCache.find(cacheKey); it != resolvedFontCache.end())
			return it->second;

		const FontResolutionPlan plan = resolveMaterialFontPlan(
			trimmed, bold, [&](std::string_view cand, bool needBold) {
				return hasInstalledFont(hdc, cand, needBold);
			});
		std::wstring wface = toWide(plan.face);
		if (wface.empty())
			wface = L"Arial";
		const ResolvedFontEntry entry { std::move(wface), plan.weight };
		resolvedFontCache.emplace(cacheKey, entry);
		if (plan.substituted && loggedFontSubs.insert(cacheKey).second)
		{
			log("materials: font '%.*s' -> '%ls' (weight=%d)",
				int(trimmed.size()), trimmed.data(), entry.face.c_str(), entry.weight);
		}
		return entry;
	}

	std::vector<std::vector<TextSpan>> parseTextLines(std::string_view src, uint32_t baseArgb)
	{
		const auto rawLines = parseMaterialTextLines(src, baseArgb);
		std::vector<std::vector<TextSpan>> lines;
		lines.reserve(rawLines.size());
		for (const auto& rawLine : rawLines)
		{
			auto& outLine = lines.emplace_back();
			outLine.reserve(rawLine.size());
			for (const MaterialTextSpanRaw& sp : rawLine)
				outLine.push_back({ toWide(sp.text), sp.argb });
		}
		return lines;
	}

	std::pair<int, int> materialDimensions(uint8_t sizeCode)
	{
		switch (sizeCode)
		{
		case 10: return { 32, 32 };
		case 20: return { 64, 32 };
		case 30: return { 64, 64 };
		case 40: return { 128, 32 };
		case 50: return { 128, 64 };
		case 60: return { 128, 128 };
		case 70: return { 256, 32 };
		case 80: return { 256, 64 };
		case 90: return { 256, 128 };
		case 100: return { 256, 256 };
		case 110: return { 512, 64 };
		case 120: return { 512, 128 };
		case 130: return { 512, 256 };
		case 140: return { 512, 512 };
		default: return { 256, 128 };
		}
	}

	std::string textCacheKey(const Slot& slot, int w, int h)
	{
		std::string key;
		key.reserve(32 + slot.font.size() + slot.text.size());
		auto appendVal = [&](auto v) {
			key.append(reinterpret_cast<const char*>(&v), sizeof(v));
		};
		appendVal(w);
		appendVal(h);
		appendVal(slot.fontSize);
		appendVal(slot.bold);
		appendVal(slot.fontArgb);
		appendVal(effectiveMaterialTextBgArgb(slot.bgArgb));
		appendVal(slot.align);
		key += slot.font;
		key.push_back('\0');
		key += slot.text;
		return key;
	}

	uint8_t* renderMaterialText(const Slot& slot, int w, int h)
	{
		std::string key = textCacheKey(slot, w, h);
		if (CachedObj* cached = textTexCache.find(key))
		{
			if (uint8_t* live = resolveCachedObj(*cached))
				return live;
		}

		HDC hdc = CreateCompatibleDC(nullptr);
		if (!hdc)
			return nullptr;
		BITMAPINFO bmi {};
		bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
		bmi.bmiHeader.biWidth = w;
		bmi.bmiHeader.biHeight = -h;
		bmi.bmiHeader.biPlanes = 1;
		bmi.bmiHeader.biBitCount = 32;
		bmi.bmiHeader.biCompression = BI_RGB;

		void* dibBits = nullptr;
		HBITMAP bmp = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0);
		if (!bmp || !dibBits)
		{
			if (bmp)
				DeleteObject(bmp);
			DeleteDC(hdc);
			return nullptr;
		}
		HGDIOBJ oldBmp = SelectObject(hdc, bmp);

		const ResolvedFontEntry resolvedFont = resolveMaterialFont(hdc, slot.font, slot.bold);
		// SA-MP 0.3.7-R5 passes positive +fontSize (cell height) to D3DXCreateFontA.
		const int heightPx = materialTextFontHeight(slot.fontSize);
		auto createGdiFont = [&](const wchar_t* face, int weight) -> HFONT {
			return CreateFontW(heightPx, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
				OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face);
		};
		HFONT font = createGdiFont(resolvedFont.face.empty() ? L"Arial" : resolvedFont.face.c_str(), resolvedFont.weight);
		HGDIOBJ oldFont = font ? SelectObject(hdc, font) : nullptr;

		// Icon-font & missing-ASCII glyph guard (prevents Linux fc-match "Impact" -> FontAwesome blank signs).
		if (font && !isExplicitSymbolFontRequest(slot.font))
		{
			wchar_t actualFace[LF_FACESIZE] {};
			GetTextFaceW(hdc, LF_FACESIZE, actualFace);
			const std::string actualAscii = wideToAscii(actualFace);
			WORD glyphIdx[2] { 0xFFFF, 0xFFFF };
			const DWORD gres = GetGlyphIndicesW(hdc, L"A0", 2, glyphIdx, GGI_MARK_NONEXISTING_GLYPHS);
			const bool missingAscii = (gres == GDI_ERROR || glyphIdx[0] == 0xFFFF || glyphIdx[1] == 0xFFFF);
			if (isIconOnlyFontFace(actualAscii) || missingAscii)
			{
				const std::string guardKey = "guard|" + lowerAscii(trimAsciiWhitespace(slot.font)) + (slot.bold ? "|1" : "|0");
				if (loggedFontSubs.insert(guardKey).second)
				{
					log("materials: font '%s' -> 'Arial' (weight=%d, rejected '%s' missingAscii=%d)",
						slot.font.c_str(), resolvedFont.weight, actualAscii.c_str(), missingAscii ? 1 : 0);
				}
				SelectObject(hdc, oldFont);
				DeleteObject(font);
				font = createGdiFont(L"Arial", resolvedFont.weight);
				oldFont = font ? SelectObject(hdc, font) : nullptr;
			}
		}

		TEXTMETRICW tm {};
		GetTextMetricsW(hdc, &tm);
		const int lineHeight = std::max<int>(1, tm.tmHeight);

		const auto lines = parseTextLines(slot.text, slot.fontArgb);
		std::vector<int> lineWidths(lines.size(), 0);
		for (size_t li = 0; li < lines.size(); ++li)
		{
			for (const TextSpan& sp : lines[li])
			{
				SIZE sz {};
				GetTextExtentPoint32W(hdc, sp.text.c_str(), int(sp.text.size()), &sz);
				lineWidths[li] += sz.cx;
			}
		}

		const uint32_t bgArgb = effectiveMaterialTextBgArgb(slot.bgArgb);
		std::vector<uint32_t> out(size_t(w) * size_t(h), bgArgb);
		auto* scratch = static_cast<uint32_t*>(dibBits);
		std::memset(dibBits, 0, size_t(w) * size_t(h) * 4);

		SetBkMode(hdc, TRANSPARENT);
		SetTextColor(hdc, RGB(255, 255, 255));

		const int totalH = int(lines.size()) * lineHeight;
		int y = materialTextStartY(h, totalH, slot.align);
		for (size_t li = 0; li < lines.size(); ++li, y += lineHeight)
		{
			int x = 0;
			if (slot.align == 1)
				x = (w - lineWidths[li]) / 2;
			else if (slot.align == 2)
				x = w - lineWidths[li];

			for (const TextSpan& sp : lines[li])
			{
				SIZE sz {};
				GetTextExtentPoint32W(hdc, sp.text.c_str(), int(sp.text.size()), &sz);
				TextOutW(hdc, x, y, sp.text.c_str(), int(sp.text.size()));

				const float sa = ((sp.argb >> 24) & 0xFF) / 255.0f;
				const float sr = float((sp.argb >> 16) & 0xFF);
				const float sg = float((sp.argb >> 8) & 0xFF);
				const float sb = float(sp.argb & 0xFF);

				const int padX = std::max(8, int(tm.tmOverhang) + 6);
				const int x0 = std::max(0, x - padX), x1 = std::min(w, x + int(sz.cx) + padX);
				const int y0 = std::max(0, y - 2), y1 = std::min(h, y + lineHeight + 2);
				for (int py = y0; py < y1; ++py)
				{
					const uint32_t* srow = scratch + size_t(py) * size_t(w);
					uint32_t* drow = out.data() + size_t(py) * size_t(w);
					for (int px = x0; px < x1; ++px)
					{
						const uint32_t g = srow[px];
						if (!g)
							continue;
						const uint8_t cov = std::max({ uint8_t(g & 0xFF), uint8_t((g >> 8) & 0xFF), uint8_t((g >> 16) & 0xFF) });
						if (!cov)
							continue;
						const float a = sa * (cov / 255.0f);
						uint32_t& dst = drow[px];
						const float da = ((dst >> 24) & 0xFF) / 255.0f;
						const float outA = a + da * (1.0f - a);
						if (outA <= 0.0f)
							continue;
						const float dr = float((dst >> 16) & 0xFF);
						const float dg = float((dst >> 8) & 0xFF);
						const float db = float(dst & 0xFF);
						const auto mix = [&](float s, float d) {
							return uint8_t(std::clamp((s * a + d * da * (1.0f - a)) / outA + 0.5f, 0.0f, 255.0f));
						};
						const uint8_t oa = uint8_t(std::clamp(outA * 255.0f + 0.5f, 0.0f, 255.0f));
						dst = (uint32_t(oa) << 24) | (uint32_t(mix(sr, dr)) << 16) | (uint32_t(mix(sg, dg)) << 8) | mix(sb, db);
					}
				}
				const int cx0 = std::max(0, x0 - 2), cx1 = std::min(w, x1 + 2);
				const int cy0 = y0, cy1 = y1;
				if (cx0 < cx1)
					for (int py = cy0; py < cy1; ++py)
						std::memset(scratch + size_t(py) * size_t(w) + size_t(cx0), 0, size_t(cx1 - cx0) * 4);
				x += sz.cx;
			}
		}

		if (font)
		{
			SelectObject(hdc, oldFont);
			DeleteObject(font);
		}
		SelectObject(hdc, oldBmp);
		DeleteObject(bmp);
		DeleteDC(hdc);

		uint8_t* tex = buildTexture(w, h, out.data());
		if (tex)
			textTexCache.put(std::move(key), makeCachedObj(tex));
		return tex;
	}
}

void init()
{
	if (ready)
		return;
	sanAndreasInterface = reinterpret_cast<uint8_t**>(mem::global("48 8B 05 ? ? ? ? 45 33 F6 48 8B 88 70 01 00 00", 3));
	uobjectStaticClass = reinterpret_cast<decltype(uobjectStaticClass)>(mem::find(
		"4C 8B DC 48 81 EC 88 00 00 00 48 8B 05 ? ? ? ? 48 85 C0 0F 85 ? ? ? ? 48 8D 05 ? ? ? ? 49 89 43 E0 4C 8D 0D ? ? ? ? 49 89 43 D8 4C 8D 05 ? ? ? ? 48 8D 05 ? ? ? ? 49 89 43 D0 48 8D 15 ? ? ? ? 48 8D 05 ? ? ? ? 49 89 43 C8 48 8D 0D ? ? ? ? 48 8D 05 ? ? ? ? 49 89 43 C0 48 8D 05 ? ? ? ? 49 89 43 B8 49 C7 43 B0 00 00 00 00 C7 44 24 30 21 01 00 10"));
	staticMeshStaticClass = reinterpret_cast<decltype(staticMeshStaticClass)>(
		mem::global("48 85 F6 0F 84 C7 02 00 00 E8 ? ? ? ?", 10));
	staticMeshCompStaticClass = reinterpret_cast<decltype(staticMeshCompStaticClass)>(mem::find(
		"4C 8B DC 48 81 EC 88 00 00 00 48 8B 05 ? ? ? ? 48 85 C0 0F 85 ? ? ? ? 48 8D 05 ? ? ? ? 49 89 43 E0 4C 8D 0D ? ? ? ? 48 8D 05 ? ? ? ? 49 89 43 D8 4C 8D 05 ? ? ? ? 48 8D 05 ? ? ? ? 49 89 43 D0 48 8D 15 ? ? ? ? 48 8D 05 ? ? ? ? 49 89 43 C8 48 8D 0D ? ? ? ? 48 8D 05 ? ? ? ? 49 89 43 C0 48 8D 05 ? ? ? ? 49 89 43 B8 48 B8 00 00 00 00 00 20 00 00"));
	staticLoadObject = reinterpret_cast<decltype(staticLoadObject)>(
		mem::find("40 55 53 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 A8 F9 FF FF"));
	softObjectTryLoad = reinterpret_cast<decltype(softObjectTryLoad)>(
		mem::find("48 89 5C 24 08 57 48 83 EC 60 48 8B 01 33 DB"));
	fnameToString = reinterpret_cast<decltype(fnameToString)>(mem::find("40 53 48 83 EC 30 83 79 04 00"));
	mem::scan(
		"48 85 C9 74 2E 53 48 83 EC 20 48 8B D9 48 8B 0D ? ? ? ? 48 85 C9 75 0C E8 ? ? ? ? 48 8B 0D ? ? ? ? 48 8B 01 48 8B D3 FF 50 30 48 83 C4 20 5B C3",
		[](uint8_t* p) {
			if (!fmemoryFree)
				fmemoryFree = reinterpret_cast<decltype(fmemoryFree)>(p);
		});
	fnameInit = reinterpret_cast<decltype(fnameInit)>(
		mem::find("48 89 5C 24 18 48 89 74 24 20 55 57 41 57 48 8D AC 24 60 FC FF FF"));
	fnameNumber = reinterpret_cast<decltype(fnameNumber)>(mem::find("48 89 5C 24 08 48 89 7C 24 10 4C 63 1A"));
	createTransientTex = reinterpret_cast<decltype(createTransientTex)>(mem::find("4C 8B DC 53 55 41 55 41 56"));
	bulkLock = reinterpret_cast<decltype(bulkLock)>(
		mem::find("48 89 5C 24 08 57 48 83 EC 20 8B FA 48 8B D9 E8 ? ? ? ? 40 F6 C7 02"));
	umidCreate = reinterpret_cast<decltype(umidCreate)>(mem::find("4C 8B DC 49 89 5B 20 4D 89 43 18"));
	umidSetTexture = reinterpret_cast<decltype(umidSetTexture)>(
		mem::find("48 8B C4 57 41 56 41 57 48 83 EC 70 4D 8B F8"));
	umidSetVector = reinterpret_cast<decltype(umidSetVector)>(
		mem::find("48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41 56 41 57 48 83 EC 20 44 8B 0A"));
	findFunctionByName = reinterpret_cast<decltype(findFunctionByName)>(
		mem::find("44 89 44 24 18 53 55 57 41 55 48 83 EC 48 8B 81 38 01 00 00"));
	if (uint8_t* gu = mem::find(
			"F6 41 5C 08 48 8B D9 75 62 8B 41 0C 3B 05 ? ? ? ? 7D 2A 99 0F B7 D2 03 C2 8B C8 0F B7 C0 2B C2 48 98 C1 F9 10 48 63 C9 48 8D 14 40 48 8B 05 ? ? ? ?"))
	{
		gGuobjNumElements = reinterpret_cast<int32_t*>(mem::rip(gu + 14));
		gGuobjObjects = reinterpret_cast<uint8_t***>(mem::rip(gu + 48));
	}

	ready = sanAndreasInterface && uobjectStaticClass && staticMeshStaticClass && staticMeshCompStaticClass
		&& staticLoadObject && softObjectTryLoad && fnameToString && fmemoryFree && fnameInit && fnameNumber
		&& createTransientTex && bulkLock && umidCreate && umidSetTexture && umidSetVector;
	if (ready)
	{
		fnBaseColor = makeFName(L"BaseColor");
		fnColorMult = makeFName(L"ColorMult");
		fnEmissiveMult = makeFName(L"EmissiveMult");
		fnSlateUI = makeFName(L"SlateUI");
		fnTintColorAndOpacity = makeFName(L"TintColorAndOpacity");
		fnNameGetCompByClass = makeFName(L"GetComponentByClass");
		fnNameGetCompsByClass = makeFName(L"K2_GetComponentsByClass");
		fnNameSetCastShadow = makeFName(L"SetCastShadow");
		fnNameSetScalarParam = makeFName(L"SetScalarParameterValue");
		fnNameGetNumMaterials = makeFName(L"GetNumMaterials");
		fnNameGetLocalBounds = makeFName(L"GetLocalBounds");
		fnNameGetForwardVector = makeFName(L"GetForwardVector");
		fnNameGetRightVector = makeFName(L"GetRightVector");
		fnNameGetUpVector = makeFName(L"GetUpVector");
		fnNameGetCompLocation = makeFName(L"K2_GetComponentLocation");
		fnNameGetCompScale = makeFName(L"K2_GetComponentScale");
		getFnGetCompByClass();
		getFnGetCompsByClass();
		getFnSetCastShadow();
		getFnSetScalarParam();
		getFnGetNumMaterials();
		loadPrivateFonts();

		// Hook UStaticMesh::InitResources on the GameThread (1/1 unique signature in SanAndreas.exe)
		// to snapshot CPU-resident FPositionVertexBuffer vertices before RenderThread InitRHI() frees them.
		if (uint8_t* fnInitRes = mem::find(
				"48 89 5C 24 10 57 48 83 EC 20 80 89 B4 00 00 00 40 48 8B D9 4C 8B 49 70 48 C7 41 58 00 00 00 00 4D 85 C9"))
		{
			staticMeshInitResourcesHook = safetyhook::create_inline(fnInitRes, hookedStaticMeshInitResources);
			log("materials: hooked UStaticMesh::InitResources at %p", fnInitRes);
		}
		else
		{
			log("materials: UStaticMesh::InitResources pattern not found; using actor-creation snapshot fallback");
		}
		// Hook FPositionVertexBuffer::CreateRHIBuffer_RenderThread & CreateRHIBuffer_Async (1/1 unique
		// signatures in SanAndreas.exe) so streamed-in LOD0 meshes (FStaticMeshStreamIn) are also
		// snapshotted before DX11/DX12 RHI frees their CPU vertex buffers.
		if (uint8_t* fnPosRhiRt = mem::find(
				"4C 8B DC 41 56 48 81 EC A0 00 00 00 48 8B 05 ? ? ? ? 48 33 C4 48 89 84 24 90 00 00 00 83 79 34 00 4C 8B F2 4C 8B C1 0F 84 ? ? ? ? 0F B6 51 20"))
		{
			posVbCreateRhiRtHook = safetyhook::create_inline(fnPosRhiRt, hookedPosVbCreateRhiRt);
			log("materials: hooked FPositionVertexBuffer::CreateRHIBuffer_RenderThread at %p", fnPosRhiRt);
		}
		if (uint8_t* fnPosRhiAsync = mem::find(
				"4C 8B DC 41 56 48 81 EC 90 00 00 00 48 8B 05 ? ? ? ? 48 33 C4 48 89 84 24 80 00 00 00 83 79 34 00 4C 8B F2 4C 8B C1 0F 84 ? ? ? ? 0F B6 51 20"))
		{
			posVbCreateRhiAsyncHook = safetyhook::create_inline(fnPosRhiAsync, hookedPosVbCreateRhiAsync);
			log("materials: hooked FPositionVertexBuffer::CreateRHIBuffer_Async at %p", fnPosRhiAsync);
		}

		// Load sampde_texmap.dat using the same search order as slotmap::loadFromFile().
		{
			std::filesystem::path candidates[3];
			size_t count = 0;
			HMODULE selfMod = nullptr;
			wchar_t modPath[MAX_PATH] {};
			if (GetModuleHandleExW(
					GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
					reinterpret_cast<LPCWSTR>(&init), &selfMod)
				&& GetModuleFileNameW(selfMod, modPath, MAX_PATH) > 0)
			{
				const std::filesystem::path dllDir = std::filesystem::path(modPath).parent_path();
				candidates[count++] = dllDir / L"models" / L"sampde_texmap.dat";
				candidates[count++] = dllDir / L"sampde_texmap.dat";
			}
			wchar_t exePath[MAX_PATH] {};
			if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0)
				candidates[count++] = std::filesystem::path(exePath).parent_path() / L".." / L".." / L"Content" / L"Paks" / L"~mods" / L"sampde_texmap.dat";

			bool loaded = false;
			for (size_t i = 0; i < count; ++i)
			{
				std::error_code ec;
				if (std::filesystem::exists(candidates[i], ec) && texmap::loadFromFile(candidates[i]))
				{
					log("texmap: loaded %zu entries (%zu dirs) from %ls",
						texmap::entryCount(), texmap::dirCount(), candidates[i].c_str());
					loaded = true;
					break;
				}
			}
			if (!loaded)
				log("texmap: sampde_texmap.dat not found, using VanillaTexDirs fallback");
		}
	}
	log("materials: ready=%d iface=%p staticLoad=%p umid=%p gu=%p getCompFn=%p getCompsFn=%p setCastShadowFn=%p",
		ready ? 1 : 0, sanAndreasInterface, staticLoadObject, umidCreate, gGuobjObjects,
		cachedFnGetCompByClass.ptr, cachedFnGetCompsByClass.ptr, cachedFnSetCastShadow.ptr);
}

void shutdown()
{
	staticMeshInitResourcesHook = {};
	posVbCreateRhiRtHook = {};
	posVbCreateRhiAsyncHook = {};
	{
		std::lock_guard lock(staticMeshPosMutex);
		staticMeshPosLru.clear();
		staticMeshPosIndex.clear();
		staticMeshPosTotalFloats = 0;
		posVbLru.clear();
		posVbByVb.clear();
		posVbByRhi.clear();
		posVbTotalFloats = 0;
	}
	unloadPrivateFonts();
}

void reset()
{
	for (const auto& [model, entry] : modelMeshCache)
		if (entry.pending)
			game::releaseModel(model);
	baseAssets = {};
	cachedFnGetCompByClass = {};
	cachedFnGetCompsByClass = {};
	cachedFnSetCastShadow = {};
	cachedFnSetScalarParam = {};
	cachedFnGetNumMaterials = {};
	cachedFnGetLocalBounds = {};
	cachedFnGetForwardVector = {};
	cachedFnGetRightVector = {};
	cachedFnGetUpVector = {};
	cachedFnGetCompLocation = {};
	cachedFnGetCompScale = {};
	// Preserve live UStaticMesh* vertex position snapshots across reconnects since UE4's
	// RenderThread InitRHI() already freed their CPU buffers; prune only GC'd/dead meshes.
	pruneDeadCachedPosVerts();
	loggedUnreadableClearanceMeshes.clear();
	modelMeshCache.clear();
	materialCache.clear();
	directMaterialCache.clear();
	midCache.clear();
	textTexCache.clear();
	solidTexCache.clear();
	loggedSlotOob.clear();
	noStaticMeshModels.clear();
	noStaticMeshFailCount.clear();
	directResolvesThisFrame = 0;
}

void beginFrame()
{
	directResolvesThisFrame = 0;
}

void setPrimitiveCastShadow(uint8_t* primComp, bool castShadow)
{
	if (!ready || !isLiveUObject(primComp))
		return;
	uint8_t* fn = getFnSetCastShadow();
	if (!fn)
		return;
	alignas(16) struct { uint8_t v; uint8_t pad[31]; } p { static_cast<uint8_t>(castShadow ? 1 : 0), {} };
	vfunc<void (*)(uint8_t*, uint8_t*, void*)>(primComp, 0x218)(primComp, fn, &p); // UObject::ProcessEvent
}

uint8_t* createRadarAtlasMid(uint8_t* tex)
{
	if (!ready || !tex || !isLiveUObject(tex))
		return nullptr;
	uint8_t* baseMat = getBaseAsset(BaseAsset::RadarAtlas);
	if (!baseMat || !isLiveUObject(baseMat))
		return nullptr;
	uint8_t* mid = umidCreate(baseMat, nullptr, 0);
	if (!mid)
		return nullptr;
	umidSetTexture(mid, fnSlateUI, tex);
	if (umidSetVector && fnTintColorAndOpacity)
	{
		const FMaterialParameterInfo info { fnTintColorAndOpacity, 2, {}, -1 };
		alignas(16) const FLinearColor white { 1.0f, 1.0f, 1.0f, 1.0f };
		umidSetVector(mid, &info, &white);
	}
	const int32_t texParams = *reinterpret_cast<const int32_t*>(mid + 0x108);
	log("materials: createRadarAtlasMid mid=%p tex=%p texParams=%d", mid, tex, texParams);
	return mid;
}

bool isReadableMemory(const void* ptr, size_t size) noexcept
{
	if (!ptr || reinterpret_cast<uintptr_t>(ptr) < 0x10000u)
		return false;
	MEMORY_BASIC_INFORMATION mbi {};
	if (VirtualQuery(ptr, &mbi, sizeof(mbi)) != sizeof(mbi))
		return false;
	if (mbi.State != MEM_COMMIT)
		return false;
	const DWORD prot = mbi.Protect & 0xFFu;
	if (prot == PAGE_NOACCESS || (mbi.Protect & PAGE_GUARD) != 0)
		return false;
	const uintptr_t start = reinterpret_cast<uintptr_t>(ptr);
	const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
	const uintptr_t reqEnd = start + size;
	return reqEnd >= start && reqEnd <= regionEnd;
}

CachedObj makeCachedObj(uint8_t* obj) noexcept
{
	if (!obj || reinterpret_cast<uintptr_t>(obj) < 0x10000u || (reinterpret_cast<uintptr_t>(obj) & 7u) != 0)
		return {};
	if (!isReadableMemory(obj, 0x20))
		return {};
	if (gGuobjObjects && *gGuobjObjects && gGuobjNumElements)
	{
		const int32_t idx = *reinterpret_cast<const int32_t*>(obj + 0x0C);
		if (idx < 0 || idx >= *gGuobjNumElements)
			return {};
		uint8_t* chunk = (*gGuobjObjects)[idx >> 16];
		if (!chunk)
			return {};
		const uint8_t* item = chunk + static_cast<size_t>(idx & 0xFFFF) * 0x18;
		if (*reinterpret_cast<uint8_t* const*>(item) != obj)
			return {};
		if ((*reinterpret_cast<const uint32_t*>(item + 8) & kInternalFlagsInvalid) != 0)
			return {};
		if ((*reinterpret_cast<const uint32_t*>(obj + 0x08) & kObjectFlagsDestroyed) != 0)
			return {};
		return { obj, idx, *reinterpret_cast<const uint64_t*>(obj + 0x18) };
	}
	return { obj, *reinterpret_cast<const int32_t*>(obj + 0x0C), *reinterpret_cast<const uint64_t*>(obj + 0x18) };
}

// Index-first GUObjectArray validation: never dereferences c.ptr before confirming
// GUObjectArray[c.index].Object == c.ptr and flags are valid.
uint8_t* resolveCachedObj(const CachedObj& c, uint32_t** outInternalFlags) noexcept
{
	if (!c.ptr || reinterpret_cast<uintptr_t>(c.ptr) < 0x10000u || (reinterpret_cast<uintptr_t>(c.ptr) & 7u) != 0
		|| c.index < 0 || !gGuobjObjects || !*gGuobjObjects || !gGuobjNumElements)
		return nullptr;
	if (c.index >= *gGuobjNumElements)
		return nullptr;
	uint8_t* chunk = (*gGuobjObjects)[c.index >> 16];
	if (!chunk)
		return nullptr;
	uint8_t* item = chunk + static_cast<size_t>(c.index & 0xFFFF) * 0x18;
	if (*reinterpret_cast<uint8_t**>(item) != c.ptr)
		return nullptr;
	auto* flags = reinterpret_cast<uint32_t*>(item + 8);
	if ((*flags & kInternalFlagsInvalid) != 0)
		return nullptr;
	if ((*reinterpret_cast<const uint32_t*>(c.ptr + 0x08) & kObjectFlagsDestroyed) != 0)
		return nullptr;
	if (*reinterpret_cast<const int32_t*>(c.ptr + 0x0C) != c.index)
		return nullptr;
	if (*reinterpret_cast<const uint64_t*>(c.ptr + 0x18) != c.name)
		return nullptr;
	if (outInternalFlags)
		*outInternalFlags = flags;
	return c.ptr;
}

bool isLiveObject(const uint8_t* obj)
{
	return ready && isLiveUObject(obj);
}

bool isLiveActor(const uint8_t* actor)
{
	return isLiveUObject(actor) && (*reinterpret_cast<const uint8_t*>(actor + 0x5C) & 8u) == 0;
}

uint8_t* resolveValidActor(const CachedObj& c)
{
	uint8_t* actor = resolveCachedObj(c);
	return (actor && (*reinterpret_cast<const uint8_t*>(actor + 0x5C) & 8u) == 0) ? actor : nullptr;
}

void processEvent(uint8_t* obj, uint8_t* fn, void* params)
{
	if (!obj || !fn)
		return;
	vfunc<void (*)(uint8_t*, uint8_t*, void*)>(obj, 0x218)(obj, fn, params);
}

uint8_t* findFunction(uint8_t* cls, const wchar_t* name)
{
	if (!cls || !findFunctionByName)
		return nullptr;
	return findFunctionByName(cls, makeName(name), 1);
}

uint8_t* findCdo(uint8_t* cls)
{
	if (!cls || !gGuobjObjects || !*gGuobjObjects || !gGuobjNumElements)
		return nullptr;
	const int32_t count = *gGuobjNumElements;
	uint8_t** chunks = *gGuobjObjects;
	for (int32_t i = 0; i < count; ++i)
	{
		uint8_t* chunk = chunks[i >> 16];
		if (!chunk)
			continue;
		uint8_t* item = chunk + static_cast<size_t>(i & 0xFFFF) * 0x18;
		if ((*reinterpret_cast<const uint32_t*>(item + 8) & kInternalFlagsInvalid) != 0)
			continue;
		uint8_t* obj = *reinterpret_cast<uint8_t**>(item);
		if (!obj)
			continue;
		const uint32_t objFlags = *reinterpret_cast<const uint32_t*>(obj + 0x08);
		if ((objFlags & 0x10u) && (objFlags & kObjectFlagsDestroyed) == 0
			&& *reinterpret_cast<uint8_t* const*>(obj + 0x10) == cls)
			return obj;
	}
	return nullptr;
}

uint8_t*** guobjObjects()
{
	return gGuobjObjects;
}

int32_t* guobjNumElements()
{
	return gGuobjNumElements;
}
bool isReady()
{
	return ready;
}

uint8_t* loadObject(const wchar_t* path)
{
	return ready && path ? loadAsset(path) : nullptr;
}

uint8_t* resolveModelAsset(uint16_t model, uint8_t** outActorClass)
{
	if (outActorClass)
		*outActorClass = nullptr;
	if (!ready || !sanAndreasInterface || !*sanAndreasInterface)
		return nullptr;
	uint8_t* modelData = *reinterpret_cast<uint8_t**>(*sanAndreasInterface + 0x170);
	if (!modelData)
		return nullptr;
	uint8_t* entries = *reinterpret_cast<uint8_t**>(modelData + 0x30);
	const int32_t count = *reinterpret_cast<int32_t*>(modelData + 0x38);
	if (!entries || model >= count)
		return nullptr;
	uint8_t* entry = entries + size_t(model) * 0xA0;
	auto tryLoadEntry = [&]() -> uint8_t* {
		if (outActorClass && *reinterpret_cast<const uint64_t*>(entry + 0x50) != 0)
			*outActorClass = softObjectTryLoad(entry + 0x50);
		return *reinterpret_cast<const uint64_t*>(entry + 0x28) != 0 ? softObjectTryLoad(entry + 0x28) : nullptr;
	};
	// Try direct UE pak load first; never stall GameThread with synchronous 0x038B (LOAD_ALL_MODELS_NOW).
	uint8_t* ret = tryLoadEntry();
	if (!ret && !(outActorClass && *outActorClass) && !game::isModelLoaded(model) && custom_models::hasModelAsset(model))
		game::requestModel(model);
	return ret;
}

uint8_t* resolveModelAsset(int32_t modelId)
{
	const int32_t mapped = custom_models::objectSpawnModel(modelId);
	if (mapped < 0 || mapped > 0xFFFF)
		return nullptr;
	return resolveModelAsset(static_cast<uint16_t>(mapped), nullptr);
}

bool vehicleColor(int16_t colorId, float outLinearRgba[4])
{
	if (!ready || colorId < 0)
		return false;
	uint8_t* world = static_cast<uint8_t*>(game::uiWorld());
	uint8_t* level = world ? *reinterpret_cast<uint8_t**>(world + 0x30) : nullptr;
	uint8_t* ws = level ? *reinterpret_cast<uint8_t**>(level + 0x270) : nullptr;
	uint8_t* colorDb = ws ? *reinterpret_cast<uint8_t**>(ws + 0x490) : nullptr;
	if (!colorDb)
		return false;
	const uint8_t* entries = *reinterpret_cast<const uint8_t* const*>(colorDb + 0x30);
	const int32_t count = *reinterpret_cast<const int32_t*>(colorDb + 0x38);
	if (!entries || count <= 0)
		return false;
	for (int32_t i = 0; i < count; ++i)
	{
		const uint8_t* entry = entries + size_t(i) * 0x34;
		if (*reinterpret_cast<const int32_t*>(entry + 0x08) == int32_t(colorId))
		{
			std::memcpy(outLinearRgba, entry + 0x14, sizeof(float) * 4);
			return true;
		}
	}
	return false;
}

void applyMeshColorMult(uint8_t* meshComp, int32_t index, const float linearRgba[4])
{
	if (!ready || !isLiveUObject(meshComp))
		return;
	uint8_t* srcMat = vfunc<uint8_t* (*)(uint8_t*, int32_t)>(meshComp, 0x560)(meshComp, index);
	if (!srcMat)
		return;
	uint8_t* mid = vfunc<uint8_t* (*)(uint8_t*, int32_t, uint8_t*, uint64_t)>(meshComp, 0x588)(meshComp, index, srcMat, 0);
	if (!mid)
		return;
	const FMaterialParameterInfo info { fnColorMult, 2, {}, -1 };
	alignas(16) const FLinearColor col { linearRgba[0], linearRgba[1], linearRgba[2], linearRgba[3] };
	umidSetVector(mid, &info, &col);
	vfunc<void (*)(uint8_t*, int32_t, uint8_t*)>(meshComp, 0x568)(meshComp, index, mid);
}

bool isStaticMesh(const uint8_t* obj)
{
	return ready && obj && isA(obj, staticMeshStaticClass());
}

uint8_t* staticMeshCompClass()
{
	return ready ? staticMeshCompStaticClass() : nullptr;
}

bool isA(const uint8_t* obj, const uint8_t* cls)
{
	return isObjA(obj, cls);
}

uint64_t makeName(const wchar_t* s)
{
	return ready && s ? makeFName(s) : 0;
}

std::string nameStr(uint64_t fn)
{
	return ready ? fnameStr(fn) : std::string {};
}

uint8_t* createBgTexture(int w, int h)
{
	return ready && w > 0 && h > 0 ? createTransientTex(w, h, 2 /*PF_B8G8R8A8*/, 0) : nullptr;
}

void updateBgTexture(uint8_t* tex, int w, int h, const uint32_t* bgraPixels)
{
	if (ready)
		writeTexturePixels(tex, w, h, bgraPixels);
}

void freeMem(void* ptr)
{
	if (ready && ptr)
		fmemoryFree(ptr);
}

namespace
{
	uint8_t* findMeshCompOfClass(uint8_t* actor, uint8_t* meshCls)
	{
		if (!ready || !isLiveUObject(actor) || !meshCls)
			return nullptr;
		uint8_t* root = *reinterpret_cast<uint8_t**>(actor + 0x130);
		if (isLiveUObject(root) && isObjA(root, meshCls))
			return root;
		// Fallback for BP_* Blueprint actors whose RootComponent is DefaultSceneRoot (USceneComponent)
		// and which may own multiple mesh components. Pick the component with the most material slots.
		if (uint8_t* fnMulti = getFnGetCompsByClass())
		{
			alignas(16) struct
			{
				uint8_t* compClass;
				uint8_t** retData;
				int32_t retNum;
				int32_t retMax;
				uint8_t pad[64];
			} p { meshCls, nullptr, 0, 0, {} };
			vfunc<void (*)(uint8_t*, uint8_t*, void*)>(actor, 0x218)(actor, fnMulti, &p); // UObject::ProcessEvent
			uint8_t* best = nullptr;
			int32_t bestMats = -1;
			if (p.retData && p.retNum > 0 && p.retNum < 256)
			{
				for (int32_t i = 0; i < p.retNum; ++i)
				{
					uint8_t* comp = p.retData[i];
					if (!isLiveUObject(comp) || !isObjA(comp, meshCls))
						continue;
					const int32_t n = getComponentNumMaterials(comp);
					if (n > bestMats)
					{
						bestMats = n;
						best = comp;
					}
				}
			}
			if (p.retData)
				fmemoryFree(p.retData);
			// K2_GetComponentsByClass already enumerated every matching component; never fall back to GetComponentByClass.
			return best;
		}
		uint8_t* fn = getFnGetCompByClass();
		if (!fn)
			return nullptr;
		alignas(16) struct
		{
			uint8_t* compClass;
			uint8_t* ret;
			uint8_t pad[64];
		} p { meshCls, nullptr, {} };
		vfunc<void (*)(uint8_t*, uint8_t*, void*)>(actor, 0x218)(actor, fn, &p); // UObject::ProcessEvent
		return (isLiveUObject(p.ret) && isObjA(p.ret, meshCls)) ? p.ret : nullptr;
	}
}

uint8_t* findStaticMeshComp(uint8_t* actor)
{
	return ready ? findMeshCompOfClass(actor, staticMeshCompStaticClass()) : nullptr;
}

uint8_t* findMeshComp(uint8_t* actor)
{
	if (!ready || !isLiveUObject(actor))
		return nullptr;
	if (uint8_t* smComp = findMeshCompOfClass(actor, staticMeshCompStaticClass()))
		return smComp;
	if (uint8_t* skelCls = getBaseAsset(BaseAsset::SkeletalMeshCompClass))
		return findMeshCompOfClass(actor, skelCls);
	return nullptr;
}

uint8_t* staticMeshOfComp(uint8_t* meshComp)
{
	if (!ready || !isLiveUObject(meshComp))
		return nullptr;
	uint8_t* meshCompCls = staticMeshCompStaticClass();
	uint8_t* meshCls = staticMeshStaticClass();
	if (!meshCompCls || !meshCls || !isObjA(meshComp, meshCompCls))
		return nullptr;

	if (staticMeshMemberOffset >= 0)
	{
		uint8_t* cand = *reinterpret_cast<uint8_t**>(meshComp + staticMeshMemberOffset);
		return (isLiveUObject(cand) && isObjA(cand, meshCls)) ? cand : nullptr;
	}

	int32_t propSize = *reinterpret_cast<const int32_t*>(meshCompCls + 0x58); // UStruct::PropertiesSize
	if (propSize < 0x480 || propSize > 0x2000)
		propSize = 0x540;
	const int32_t scanEnd = std::min<int32_t>(propSize - int32_t(sizeof(void*)), 0x600);
	for (int32_t off = 0x440; off <= scanEnd; off += 8)
	{
		uint8_t* cand = *reinterpret_cast<uint8_t**>(meshComp + off);
		if ((reinterpret_cast<uintptr_t>(cand) & 7u) == 0 && isReadableMemory(cand, 0x20) && isLiveUObject(cand) && isObjA(cand, meshCls))
		{
			staticMeshMemberOffset = off;
			log("materials: discovered UStaticMeshComponent::StaticMesh offset=0x%X", off);
			return cand;
		}
	}
	return nullptr;
}

uint8_t* resolveSlotMaterial(const Slot& slot, int32_t targetModel, bool& outPending)
{
	(void)targetModel;
	outPending = false;
	if (!ready || slot.type != Slot::Type::Texture)
		return nullptr;

	auto resolveSolidBlank = [&](uint32_t abgr) -> uint8_t* {
		const uint8_t alpha = uint8_t((abgr >> 24) & 0xFF);
		const bool translucent = alpha < 255;
		uint8_t* baseMat = getBaseAsset(translucent ? BaseAsset::Trans : BaseAsset::Opaque);
		uint8_t* solidTex = getOrCreateSolidTexture(abgr);
		return solidTex
			? getOrCreateMid(baseMat, solidTex, 0, 2)
			: getOrCreateMid(baseMat, getBaseAsset(BaseAsset::WhiteTex), abgr, 1);
	};

	const MaterialApplyPlan plan = classifyMaterialApply(slot.model, slot.txd, slot.tex, slot.abgr);
	switch (plan.mode)
	{
	case MaterialApplyMode::SolidBlank:
		return resolveSolidBlank(plan.abgr);
	case MaterialApplyMode::RevertToOriginal:
	case MaterialApplyMode::TintExisting:
		return nullptr;
	case MaterialApplyMode::ResolveTexture:
		break;
	}

	bool isDirectTexture = false;
	bool pendingDonor = false;
	uint8_t* srcAsset = resolveMaterial(slot.model, slot.txd, slot.tex, isDirectTexture, pendingDonor);
	if (pendingDonor)
	{
		outPending = true;
		return nullptr;
	}
	if (!srcAsset)
	{
		if (iequals(slot.tex, "black32") || iequals(slot.tex, "black64"))
			return resolveSolidBlank(plan.abgr != 0 ? plan.abgr : 0xFF000000u);
		return nullptr;
	}

	if (isDirectTexture)
	{
		const uint32_t abgr = plan.abgr != 0 ? plan.abgr : 0xFFFFFFFFu;
		const uint8_t alpha = uint8_t((abgr >> 24) & 0xFF);
		const bool translucent = alpha < 255;
		uint8_t* baseMat = getBaseAsset(translucent ? BaseAsset::Trans : BaseAsset::Opaque);
		return getOrCreateMid(baseMat, srcAsset, abgr, 0);
	}

	if (plan.abgr == 0)
		return srcAsset;

	uint8_t* baseTex = nullptr;
	const FHashedMaterialParameterInfo hashed {
		uint32_t(fnBaseColor), uint32_t(fnBaseColor), int32_t(fnBaseColor >> 32), -1, 2, {}
	};
	vfunc<bool (*)(uint8_t*, const FHashedMaterialParameterInfo*, uint8_t**, bool)>(srcAsset, 0x3D8)(
		srcAsset, &hashed, &baseTex, false);

	const uint8_t alpha = uint8_t((plan.abgr >> 24) & 0xFF);
	const bool translucent = alpha < 255;
	uint8_t* mid = nullptr;
	if (baseTex && isLiveUObject(baseTex))
	{
		uint8_t* baseMat = getBaseAsset(translucent ? BaseAsset::Trans : BaseAsset::Opaque);
		mid = getOrCreateMid(baseMat, baseTex, plan.abgr, 0);
	}
	if (!mid)
		mid = getOrCreateMid(srcAsset, nullptr, plan.abgr, 0);
	return mid;
}

ApplyResult apply(uint8_t* objPtr, uint8_t index, const Slot& slot, int32_t targetModel, uint64_t actorAgeMs)
{
	if (!ready || slot.type == Slot::Type::None)
		return ApplyResult::Applied;
	if (!objPtr)
		return ApplyResult::Pending;
	uint8_t* actor = *reinterpret_cast<uint8_t**>(objPtr + 0x20);
	uint8_t* actorCls = getBaseAsset(BaseAsset::ActorClass);
	if (!isLiveUObject(actor) || !actorCls || !isA(actor, actorCls) || (*reinterpret_cast<const uint8_t*>(actor + 0x5C) & 8u) != 0)
		return ApplyResult::Pending;
	if (targetModel >= 0 && noStaticMeshModels.contains(targetModel))
		return ApplyResult::PermanentFail;
	uint8_t* meshComp = findMeshComp(actor);
	if (!meshComp)
	{
		if (actorAgeMs >= NoStaticMeshGraceMs)
		{
			if (targetModel >= 0)
			{
				auto& rec = noStaticMeshFailCount[targetModel];
				const uintptr_t actorAddr = reinterpret_cast<uintptr_t>(actor);
				if (rec.distinctCount == 0)
				{
					rec.firstActor = actorAddr;
					rec.distinctCount = 1;
				}
				else if (actorAddr != rec.firstActor)
				{
					rec.distinctCount = 2;
					noStaticMeshModels.insert(targetModel);
					noStaticMeshFailCount.erase(targetModel);
				}
			}
			return ApplyResult::PermanentFail;
		}
		return ApplyResult::Pending;
	}
	const int32_t numMats = getComponentNumMaterials(meshComp);
	if (numMats <= 0)
		return actorAgeMs >= NoStaticMeshGraceMs ? ApplyResult::PermanentFail : ApplyResult::Pending;

	auto isSampDeStaticMesh = [&]() -> bool {
		if (targetModel >= custom_models::BaseSpecialStart)
			return true;
		uint8_t* mesh = staticMeshOfComp(meshComp);
		if (!mesh || !isLiveUObject(mesh))
			return false;
		uint8_t* cur = mesh;
		for (int hop = 0; hop < 8; ++hop)
		{
			uint8_t* outer = *reinterpret_cast<uint8_t**>(cur + 0x20); // UObject::OuterPrivate
			if (!outer || !isLiveUObject(outer))
				break;
			cur = outer;
		}
		const std::string pkgName = fnameStr(*reinterpret_cast<const uint64_t*>(cur + 0x18));
		constexpr std::string_view Prefix = "/Game/SampDE/";
		return pkgName.size() >= Prefix.size() && iequalsAscii(std::string_view(pkgName).substr(0, Prefix.size()), Prefix);
	};

	const auto getMaterial = vfunc<uint8_t* (*)(uint8_t*, int32_t)>(meshComp, 0x560); // GetMaterial
	const auto setMaterial = vfunc<void (*)(uint8_t*, int32_t, uint8_t*)>(meshComp, 0x568);

	auto resolveTargetMaterialSlots = [&](int32_t modelId, uint8_t classicIdx, int32_t slotCount, bool isSampDeMesh) -> uint16_t {
		const int32_t clamped = std::min<int32_t>(slotCount, int32_t(MaxSlots));
		int32_t ueNonImpMats = clamped;
		while (ueNonImpMats > 0)
		{
			uint8_t* m = getMaterial(meshComp, ueNonImpMats - 1);
			if (!m || !isLiveUObject(m))
				break;
			const std::string name = fnameStr(*reinterpret_cast<const uint64_t*>(m + 0x18));
			if (!isTrailingAuxMaterialSlotName(name))
				break;
			--ueNonImpMats;
		}
		return slotmap::resolve(modelId, classicIdx, slotCount, ueNonImpMats, isSampDeMesh);
	};

	const bool isSampDeMesh = isSampDeStaticMesh();
	const uint16_t ueSlotMask = resolveTargetMaterialSlots(targetModel, index, numMats, isSampDeMesh);
	if (ueSlotMask == 0)
	{
		const uint64_t oobKey = (uint64_t(uint32_t(targetModel)) << 16) | (uint64_t(uint32_t(numMats)) << 8) | uint64_t(index);
		if (loggedSlotOob.size() < MaxLoggedSlotOob && loggedSlotOob.insert(oobKey).second)
			log("object material: model %d slot %u >= numMats %d", targetModel, index, numMats);
		return ApplyResult::Applied;
	}

	auto forEachTargetSlot = [&](auto&& fn) {
		for (int32_t s = 0; s < int32_t(MaxSlots) && s < numMats; ++s)
		{
			if ((ueSlotMask & uint16_t(1u << s)) != 0)
				fn(s);
		}
	};

	if (slot.type == Slot::Type::Texture)
	{
		auto applySolidBlankToSlot = [&](int32_t ueSlot, uint32_t abgr) {
			const uint8_t alpha = uint8_t((abgr >> 24) & 0xFF);
			const bool translucent = alpha < 255;
			uint8_t* baseMat = getBaseAsset(translucent ? BaseAsset::Trans : BaseAsset::Opaque);
			// Bake the exact solid color into a cached 4x4 PF_B8G8R8A8 UTexture2D instead of
			// relying on WhiteSquareTexture + M_Environment ColorMult, matching renderMaterialText.
			uint8_t* solidTex = getOrCreateSolidTexture(abgr);
			uint8_t* mid = solidTex
				? getOrCreateMid(baseMat, solidTex, 0, 2)
				: getOrCreateMid(baseMat, getBaseAsset(BaseAsset::WhiteTex), abgr, 1);
			if (!mid)
			{
				log("object material: umidCreate failed (baseMat=%p)", baseMat);
				return;
			}
			setMaterial(meshComp, ueSlot, mid);
			if (translucent)
				setPrimitiveCastShadow(meshComp, false);
		};

		auto applyTintedMaterialToSlot = [&](int32_t ueSlot, uint8_t* srcMat, uint32_t abgr) -> bool {
			uint8_t* baseTex = nullptr;
			const FHashedMaterialParameterInfo hashed {
				uint32_t(fnBaseColor), uint32_t(fnBaseColor), int32_t(fnBaseColor >> 32), -1, 2, {}
			};
			vfunc<bool (*)(uint8_t*, const FHashedMaterialParameterInfo*, uint8_t**, bool)>(srcMat, 0x3D8)(
				srcMat, &hashed, &baseTex, false);

			const uint8_t alpha = uint8_t((abgr >> 24) & 0xFF);
			const bool translucent = alpha < 255;
			uint8_t* mid = nullptr;
			bool usedTransBase = false;
			if (baseTex && isLiveUObject(baseTex))
			{
				uint8_t* baseMat = getBaseAsset(translucent ? BaseAsset::Trans : BaseAsset::Opaque);
				mid = getOrCreateMid(baseMat, baseTex, abgr, 0);
				usedTransBase = translucent && (mid != nullptr);
			}
			if (!mid)
				mid = getOrCreateMid(srcMat, nullptr, abgr, 0);
			if (!mid)
				return false;
			setMaterial(meshComp, ueSlot, mid);
			if (usedTransBase)
				setPrimitiveCastShadow(meshComp, false);
			return true;
		};

		const MaterialApplyPlan plan = classifyMaterialApply(slot.model, slot.txd, slot.tex, slot.abgr);
		switch (plan.mode)
		{
		case MaterialApplyMode::SolidBlank:
			forEachTargetSlot([&](int32_t s) { applySolidBlankToSlot(s, plan.abgr); });
			return ApplyResult::Applied;
		case MaterialApplyMode::RevertToOriginal:
			forEachTargetSlot([&](int32_t s) { setMaterial(meshComp, s, nullptr); });
			return ApplyResult::Applied;
		case MaterialApplyMode::TintExisting:
			forEachTargetSlot([&](int32_t s) {
				uint8_t* existingMat = getMaterial(meshComp, s);
				if (!existingMat || !isLiveUObject(existingMat) || !applyTintedMaterialToSlot(s, existingMat, plan.abgr))
					applySolidBlankToSlot(s, plan.abgr);
			});
			return ApplyResult::Applied;
		case MaterialApplyMode::ResolveTexture:
			break;
		}

		bool isDirectTexture = false;
		bool pendingDonor = false;
		uint8_t* srcAsset = resolveMaterial(slot.model, slot.txd, slot.tex, isDirectTexture, pendingDonor);
		if (pendingDonor)
			return ApplyResult::Pending;
		if (!srcAsset)
		{
			if (iequals(slot.tex, "black32") || iequals(slot.tex, "black64"))
			{
				forEachTargetSlot([&](int32_t s) { applySolidBlankToSlot(s, plan.abgr != 0 ? plan.abgr : 0xFF000000u); });
				return ApplyResult::Applied;
			}
			if (plan.abgr != 0)
			{
				// Match samp.dll (0x100A8530 / 0x100A8840): m_dwMaterialColor still tints the
				// existing slot material even when the donor texture could not be loaded.
				forEachTargetSlot([&](int32_t s) {
					uint8_t* existingMat = getMaterial(meshComp, s);
					if (!existingMat || !isLiveUObject(existingMat) || !applyTintedMaterialToSlot(s, existingMat, plan.abgr))
						applySolidBlankToSlot(s, plan.abgr);
				});
			}
			return ApplyResult::Applied;
		}

		if (isDirectTexture)
		{
			const uint32_t abgr = plan.abgr != 0 ? plan.abgr : 0xFFFFFFFFu;
			const uint8_t alpha = uint8_t((abgr >> 24) & 0xFF);
			const bool translucent = alpha < 255;
			uint8_t* baseMat = getBaseAsset(translucent ? BaseAsset::Trans : BaseAsset::Opaque);
			uint8_t* mid = getOrCreateMid(baseMat, srcAsset, abgr, 0);
			if (mid)
			{
				forEachTargetSlot([&](int32_t s) { setMaterial(meshComp, s, mid); });
				if (translucent)
					setPrimitiveCastShadow(meshComp, false);
			}
			return ApplyResult::Applied;
		}

		if (plan.abgr == 0)
		{
			forEachTargetSlot([&](int32_t s) { setMaterial(meshComp, s, srcAsset); });
			return ApplyResult::Applied;
		}

		forEachTargetSlot([&](int32_t s) { applyTintedMaterialToSlot(s, srcAsset, plan.abgr); });
		return ApplyResult::Applied;
	}

	const auto [w, h] = materialDimensions(slot.materialSize);
	uint8_t* tex = renderMaterialText(slot, w, h);
	if (!tex)
		return ApplyResult::Applied;
	const uint32_t effectiveBg = effectiveMaterialTextBgArgb(slot.bgArgb);
	uint8_t* baseMat = getBaseAsset(effectiveBg == 0 ? BaseAsset::EmissiveMasked : BaseAsset::EmissiveOpaque2Sided);
	bool usedEmissive = baseMat != nullptr;
	if (!baseMat)
		baseMat = getBaseAsset(effectiveBg == 0 ? BaseAsset::Masked : BaseAsset::Opaque);
	uint8_t* mid = getOrCreateMid(baseMat, tex, 0, usedEmissive ? 3 : 2);
	if (!mid)
	{
		log("object material: text umidCreate failed (baseMat=%p)", baseMat);
		return ApplyResult::Applied;
	}
	forEachTargetSlot([&](int32_t s) { setMaterial(meshComp, s, mid); });
	return ApplyResult::Applied;
}

bool computePlanarTextClearanceOffset(
	uint8_t* objPtr, const float basePosGta[3],
	uint8_t* const* nearbyObjPtrs, size_t nearbyCount,
	float outOffsetGta[3], bool& outIsPlanar)
{
	outOffsetGta[0] = outOffsetGta[1] = outOffsetGta[2] = 0.0f;
	outIsPlanar = false;
	if (!ready || !objPtr || !basePosGta)
		return false;

	uint8_t* actor = *reinterpret_cast<uint8_t**>(objPtr + 0x20);
	uint8_t* actorCls = getBaseAsset(BaseAsset::ActorClass);
	if (!isLiveUObject(actor) || !actorCls || !isA(actor, actorCls) || (*reinterpret_cast<const uint8_t*>(actor + 0x5C) & 8u) != 0)
		return false;

	uint8_t* meshComp = findStaticMeshComp(actor);
	if (!meshComp || !isLiveUObject(meshComp))
		return false;

	uint8_t* fnBounds = getFnGetLocalBounds();
	if (!fnBounds)
		return false;
	alignas(16) struct
	{
		float minV[3];
		float maxV[3];
		uint8_t pad[24];
	} boundsP {};
	vfunc<void (*)(uint8_t*, uint8_t*, void*)>(meshComp, 0x218)(meshComp, fnBounds, &boundsP);

	const int thinAxis = detectPlanarThinAxis(
		boundsP.minV[0], boundsP.minV[1], boundsP.minV[2],
		boundsP.maxV[0], boundsP.maxV[1], boundsP.maxV[2]);
	if (thinAxis < 0)
		return false;
	outIsPlanar = true;

	auto readVec3 = [](uint8_t* comp, uint8_t* fn, float out[3]) -> bool {
		if (!comp || !fn)
			return false;
		alignas(16) struct
		{
			float v[3];
			uint8_t pad[20];
		} p {};
		vfunc<void (*)(uint8_t*, uint8_t*, void*)>(comp, 0x218)(comp, fn, &p);
		if (!std::isfinite(p.v[0]) || !std::isfinite(p.v[1]) || !std::isfinite(p.v[2]))
			return false;
		out[0] = p.v[0];
		out[1] = p.v[1];
		out[2] = p.v[2];
		return true;
	};
	auto readUnitAxis = [&](uint8_t* comp, int axis, float out[3]) -> bool {
		if (!readVec3(comp, getFnSceneAxis(axis), out))
			return false;
		const float len = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
		if (!std::isfinite(len) || len < 0.5f)
			return false;
		out[0] /= len;
		out[1] /= len;
		out[2] /= len;
		return true;
	};

	const int uAxisIdx = (thinAxis + 1) % 3;
	const int vAxisIdx = (thinAxis + 2) % 3;
	float nAxis[3] {}, uAxis[3] {}, vAxis[3] {};
	if (!readUnitAxis(meshComp, thinAxis, nAxis)
		|| !readUnitAxis(meshComp, uAxisIdx, uAxis)
		|| !readUnitAxis(meshComp, vAxisIdx, vAxis))
		return false;

	uint8_t* fnCompLoc = getFnSceneComp(cachedFnGetCompLocation, fnNameGetCompLocation);
	uint8_t* fnCompScale = getFnSceneComp(cachedFnGetCompScale, fnNameGetCompScale);
	if (!fnCompLoc)
		return false;

	float planeScale[3] { 1.0f, 1.0f, 1.0f };
	if (fnCompScale)
	{
		float s[3] {};
		if (readVec3(meshComp, fnCompScale, s))
		{
			planeScale[0] = std::fabs(s[0]) > 1e-3f ? std::fabs(s[0]) : 1.0f;
			planeScale[1] = std::fabs(s[1]) > 1e-3f ? std::fabs(s[1]) : 1.0f;
			planeScale[2] = std::fabs(s[2]) > 1e-3f ? std::fabs(s[2]) : 1.0f;
		}
	}

	const float halfU = 0.5f * (boundsP.maxV[uAxisIdx] - boundsP.minV[uAxisIdx]) * planeScale[uAxisIdx];
	const float halfV = 0.5f * (boundsP.maxV[vAxisIdx] - boundsP.minV[vAxisIdx]) * planeScale[vAxisIdx];
	const float centerN = 0.5f * (boundsP.maxV[thinAxis] + boundsP.minV[thinAxis]) * planeScale[thinAxis];
	const float centerU = 0.5f * (boundsP.maxV[uAxisIdx] + boundsP.minV[uAxisIdx]) * planeScale[uAxisIdx];
	const float centerV = 0.5f * (boundsP.maxV[vAxisIdx] + boundsP.minV[vAxisIdx]) * planeScale[vAxisIdx];

	// GTA SA meters -> UE4 cm (Y-flipped, matching gtaToUeTransform).
	const float baseUe[3] {
		basePosGta[0] * 100.0f + nAxis[0] * centerN + uAxis[0] * centerU + vAxis[0] * centerV,
		-basePosGta[1] * 100.0f + nAxis[1] * centerN + uAxis[1] * centerU + vAxis[1] * centerV,
		basePosGta[2] * 100.0f + nAxis[2] * centerN + uAxis[2] * centerU + vAxis[2] * centerV
	};

	// GTA SA DE spawns CObject UStaticMeshComponents with UE4 PhysX collision disabled and cooks
	// many vanilla static meshes (e.g. highway gantries) with only coarse convex hulls (no complex
	// PhysX TriMeshes), so UE4 LineTraceSingle / K2_LineTraceComponent cannot measure extruded DE
	// panel faces. Instead, project each nearby live UStaticMesh's CPU-resident PositionVertexBuffer
	// into the planar text object's (u, v, n) frame: if a single mesh has vertices straddling both
	// sides of the text plane within its (u, v) footprint (minS < -0.5 cm && maxS > +0.5 cm), the
	// text plane is buried inside that extruded DE slab and is nudged just outside the nearest face.
	constexpr float FootprintPadCm = 50.0f;
	constexpr float SlabWindowCm = 25.0f;
	constexpr float BurialEpsCm = 0.5f;
	constexpr float MaxBurialCm = 12.0f;
	constexpr float MarginCm = 1.5f;
	constexpr float MaxShiftCm = 12.0f;

	const float maxU = std::max(halfU, 20.0f) + FootprintPadCm;
	const float maxV = std::max(halfV, 20.0f) + FootprintPadCm;

	float bestDepthCm = 1e9f;
	float bestDirSign = 0.0f;
	bool found = false;
	bool anyCandidateUnreadable = false;

	if (nearbyObjPtrs && nearbyCount > 0)
	{
		for (size_t i = 0; i < nearbyCount; ++i)
		{
			uint8_t* candObj = nearbyObjPtrs[i];
			if (!candObj || candObj == objPtr)
				continue;
			uint8_t* candActor = *reinterpret_cast<uint8_t**>(candObj + 0x20);
			if (!isLiveUObject(candActor) || !isA(candActor, actorCls)
				|| (*reinterpret_cast<const uint8_t*>(candActor + 0x5C) & 8u) != 0)
				continue;
			uint8_t* candComp = findStaticMeshComp(candActor);
			if (!candComp || candComp == meshComp || !isLiveUObject(candComp))
				continue;
			uint8_t* sm = staticMeshOfComp(candComp);
			std::shared_ptr<const std::vector<float>> vertsBuf;
			uint32_t numVerts = 0;
			if (!extractStaticMeshPositions(sm, vertsBuf, numVerts) || !vertsBuf)
			{
				if (sm)
				{
					anyCandidateUnreadable = true;
					if (loggedUnreadableClearanceMeshes.insert(sm).second)
					{
						const uint64_t smName = isReadableMemory(sm + 0x18, sizeof(uint64_t))
							? *reinterpret_cast<const uint64_t*>(sm + 0x18) : 0;
						log("materials: planar clearance candidate mesh %p (%s) has unreadable CPU VB (cache miss)",
							sm, smName ? fnameStr(smName).c_str() : "?");
					}
				}
				continue;
			}
			const float* verts = vertsBuf->data();

			float cLoc[3] {}, cFwd[3] {}, cRgt[3] {}, cUp[3] {};
			if (!readVec3(candComp, fnCompLoc, cLoc)
				|| !readUnitAxis(candComp, 0, cFwd)
				|| !readUnitAxis(candComp, 1, cRgt)
				|| !readUnitAxis(candComp, 2, cUp))
				continue;

			float cScale[3] { 1.0f, 1.0f, 1.0f };
			if (fnCompScale)
			{
				float s[3] {};
				if (readVec3(candComp, fnCompScale, s))
				{
					cScale[0] = std::fabs(s[0]) > 1e-3f ? s[0] : 1.0f;
					cScale[1] = std::fabs(s[1]) > 1e-3f ? s[1] : 1.0f;
					cScale[2] = std::fabs(s[2]) > 1e-3f ? s[2] : 1.0f;
				}
			}

			float minS = 1e9f;
			float maxS = -1e9f;
			uint32_t hits = 0;
			for (uint32_t vi = 0; vi < numVerts; ++vi)
			{
				const float lx = verts[vi * 3 + 0] * cScale[0];
				const float ly = verts[vi * 3 + 1] * cScale[1];
				const float lz = verts[vi * 3 + 2] * cScale[2];
				const float dx = (cLoc[0] + cFwd[0] * lx + cRgt[0] * ly + cUp[0] * lz) - baseUe[0];
				const float dy = (cLoc[1] + cFwd[1] * lx + cRgt[1] * ly + cUp[1] * lz) - baseUe[1];
				const float dz = (cLoc[2] + cFwd[2] * lx + cRgt[2] * ly + cUp[2] * lz) - baseUe[2];

				const float s = dx * nAxis[0] + dy * nAxis[1] + dz * nAxis[2];
				if (!std::isfinite(s) || s < -SlabWindowCm || s > SlabWindowCm)
					continue;
				const float u = dx * uAxis[0] + dy * uAxis[1] + dz * uAxis[2];
				if (!std::isfinite(u) || u < -maxU || u > maxU)
					continue;
				const float v = dx * vAxis[0] + dy * vAxis[1] + dz * vAxis[2];
				if (!std::isfinite(v) || v < -maxV || v > maxV)
					continue;

				if (s < minS)
					minS = s;
				if (s > maxS)
					maxS = s;
				++hits;
			}

			if (hits >= 2 && minS < -BurialEpsCm && maxS > BurialEpsCm)
			{
				const float depthNeg = -minS;
				const float depthPos = maxS;
				const float depth = depthPos <= depthNeg ? depthPos : depthNeg;
				const float dirSign = depthPos <= depthNeg ? 1.0f : -1.0f;
				if (depth <= MaxBurialCm && depth < bestDepthCm)
				{
					bestDepthCm = depth;
					bestDirSign = dirSign;
					found = true;
				}
			}
		}
	}

	if (!found)
		return !anyCandidateUnreadable; // Keep existing offset if a nearby mesh had already freed its CPU VB.

	const float shiftCm = std::min(bestDepthCm + MarginCm, MaxShiftCm);
	const float dxUe = nAxis[0] * bestDirSign * shiftCm;
	const float dyUe = nAxis[1] * bestDirSign * shiftCm;
	const float dzUe = nAxis[2] * bestDirSign * shiftCm;
	outOffsetGta[0] = dxUe * 0.01f;
	outOffsetGta[1] = -dyUe * 0.01f;
	outOffsetGta[2] = dzUe * 0.01f;
	log("materials: planar clearance nudge pos=(%.2f,%.2f,%.2f) depth=%.2fcm shift=%.2fcm off=(%.3f,%.3f,%.3f)",
		basePosGta[0], basePosGta[1], basePosGta[2], bestDepthCm, shiftCm,
		outOffsetGta[0], outOffsetGta[1], outOffsetGta[2]);
	return true;
}

void cacheActorMeshPositions(void* actorPtr)
{
	if (!ready || !actorPtr)
		return;
	uint8_t* actor = static_cast<uint8_t*>(actorPtr);
	uint8_t* actorCls = getBaseAsset(BaseAsset::ActorClass);
	if (!isLiveUObject(actor) || !actorCls || !isA(actor, actorCls) || (*reinterpret_cast<const uint8_t*>(actor + 0x5C) & 8u) != 0)
		return;
	uint8_t* meshComp = findStaticMeshComp(actor);
	if (!meshComp || !isLiveUObject(meshComp))
		return;
	uint8_t* sm = staticMeshOfComp(meshComp);
	if (!sm)
		return;
	std::shared_ptr<const std::vector<float>> verts;
	uint32_t numVerts = 0;
	extractStaticMeshPositions(sm, verts, numVerts);
}
}

namespace sampde::encoding
{
std::wstring utf8ToWide(std::string_view s)
{
	if (s.empty())
		return {};
	const int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
	if (len <= 0)
		return {};
	std::wstring out(size_t(len), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), len);
	return out;
}

std::string wideToUtf8(std::wstring_view w)
{
	if (w.empty())
		return {};
	const int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
	if (len <= 0)
		return {};
	std::string out(size_t(len), '\0');
	WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), out.data(), len, nullptr, nullptr);
	return out;
}
}
