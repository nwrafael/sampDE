// Textdraw font 5 (model preview): offscreen UE4 SceneCapture2D rendered into cached per-slot UTexture2D textures.
#include "preview.hpp"

#include "game.hpp"
#include "log.hpp"
#include "materials.hpp"
#include "memory.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace sampde::preview
{
namespace
{
	constexpr size_t MaxSlots = 2048 + 256;
	constexpr float StageZ = 50000.0f;
	constexpr int PreviewSize = 512;
	constexpr size_t MaxWheelActors = 12;
	constexpr size_t StageLightCount = 4;
	constexpr uint8_t MaxTransientRetries = 3;
	constexpr std::array<ULONGLONG, MaxTransientRetries> TransientRetryBackoffMs = { 2000, 4000, 8000 };

	struct alignas(16) FTransform
	{
		float rot[4] { 0.0f, 0.0f, 0.0f, 1.0f };
		float trans[4] { 0.0f, 0.0f, 0.0f, 0.0f };
		float scale[4] { 1.0f, 1.0f, 1.0f, 0.0f };
	};

	struct FRotator
	{
		float pitch, yaw, roll;
	};

	struct FVector
	{
		float x, y, z;
	};

	struct FLinearColor
	{
		float r, g, b, a;
	};
	static_assert(sizeof(FLinearColor) == 16 && alignof(FLinearColor) == 4);

	template <typename T>
	struct TArray
	{
		T* data = nullptr;
		int32_t num = 0;
		int32_t max = 0;
	};

	struct alignas(16) FReadSurfaceDataFlags
	{
		uint32_t cubeFace = 6;
		uint32_t rangeCompression = 0;
		uint8_t linearToGamma = 1;
		uint8_t pad[3] {};
		float maxDepth = 0.0f;
		uint16_t mipIndex = 0;
		uint8_t pad2[2] {};
		int32_t arrayIndex = 0;
		uint32_t gpuIndex = 0; // UE 4.26 FReadSurfaceDataFlags::GPUIndex (+0x18); read by FD3D12DynamicRHI::RHIReadSurfaceData
	};
	static_assert(sizeof(FReadSurfaceDataFlags) >= 0x1C && offsetof(FReadSurfaceDataFlags, gpuIndex) == 0x18 && alignof(FReadSurfaceDataFlags) == 16);

	struct alignas(16) FIntRect
	{
		int32_t minX = 0, minY = 0, maxX = 0, maxY = 0;
	};
	static_assert(sizeof(FIntRect) == 16 && alignof(FIntRect) == 16);

	struct CachedObj
	{
		uint8_t* ptr = nullptr;
		int32_t index = -1;
		uint64_t name = 0;

		explicit operator bool() const noexcept { return ptr != nullptr; }
	};

	struct SlotCache
	{
		bool valid = false;
		uint16_t model = 0;
		float rotX = 0.0f, rotY = 0.0f, rotZ = 0.0f, zoom = 1.0f;
		int16_t col1 = -1, col2 = -1;
		int texW = 0, texH = 0;
		CachedObj tex {};
		void* rwTex = nullptr;
		ULONGLONG retryAfterMs = 0;
		uint8_t failCount = 0;
		bool permanentlyFailed = false;
	};

	struct PendingJob
	{
		bool active = false;
		uint16_t slotId = 0;
		uint16_t model = 0;
		float rotX = 0.0f, rotY = 0.0f, rotZ = 0.0f, zoom = 1.0f;
		int16_t col1 = -1, col2 = -1;
		int texW = 0, texH = 0;
		int waitFrames = 0;
		CachedObj actor {};
		uint8_t* comp = nullptr;
		bool showWholeActor = false;
		std::array<CachedObj, MaxWheelActors> extraActors {};
	};

	std::array<SlotCache, MaxSlots> cache;
	PendingJob pending;

	uint8_t* (*findFunctionByName)(uint8_t* cls, uint64_t fname, int32_t includeSuper);
	uint8_t (*readRenderTargetPixels)(uint8_t* renderTarget, TArray<uint32_t>* out, FReadSurfaceDataFlags* flags, FIntRect* rect);
	int32_t* guobjNumElements;
	uint8_t*** guobjObjects;

	uint8_t* clsKismetRender;
	uint8_t* clsKismetSys;
	uint8_t* clsGameplay;
	uint8_t* clsActor;
	uint8_t* clsSceneCapActor;
	uint8_t* clsSceneCapComp;
	uint8_t* clsStaticMeshActor;
	uint8_t* clsSkeletalMeshActor;
	uint8_t* clsSkeletalMesh;
	uint8_t* clsSkeletalMeshComp;
	uint8_t* clsSkinnedMeshComp;
	uint8_t* clsPrimComp;
	uint8_t* clsPointLight;
	uint8_t* clsPointLightComp;

	uint8_t* cdoKismetRender;
	uint8_t* cdoKismetSys;
	uint8_t* cdoGameplay;

	uint8_t* fnCreateRT;
	uint8_t* fnBeginSpawn;
	uint8_t* fnFinishSpawn;
	uint8_t* fnGetCompByClass;
	uint8_t* fnGetCompsByClass;
	uint8_t* fnDestroyActor;
	uint8_t* fnSetActorRot;
	uint8_t* fnSetActorLoc;
	uint8_t* fnGetActorBounds;
	uint8_t* fnGetCompBounds;
	uint8_t* fnSetActorCollision;
	uint8_t* fnClearShowOnly;
	uint8_t* fnShowOnlyActor;
	uint8_t* fnShowOnlyComp;
	uint8_t* fnCaptureScene;
	uint8_t* fnSetStaticMesh;
	uint8_t* fnSetSkeletalMesh;
	uint8_t* fnGetNumBones;
	uint8_t* fnGetBoneName;
	uint8_t* fnHideBoneByName;
	uint8_t* fnDoesSocketExist;
	uint8_t* fnGetSocketTransform;
	uint8_t* fnGetNumMaterials;
	uint8_t* fnGetMaterial;
	uint8_t* fnSetScalarParamOnMats;
	uint8_t* fnSetMobility;
	uint8_t* fnSetLightIntensity;
	uint8_t* fnSetLightRadius;
	uint8_t* fnSetCastShadows;
	uint8_t* fnSetPrimCastShadow;

	uint8_t* stageWorld;
	CachedObj captureActor {};
	uint8_t* captureComp;
	std::array<CachedObj, StageLightCount> lightActors {};
	std::array<uint8_t*, StageLightCount> lightComps {};
	CachedObj sharedRt {};
	int sharedRtW;
	int sharedRtH;

	bool initTried;
	bool ready;

	void callFn(uint8_t* obj, uint8_t* fn, void* params)
	{
		if (!obj || !fn)
			return;
		auto* vtbl = *reinterpret_cast<uint8_t***>(obj);
		reinterpret_cast<void (*)(uint8_t*, uint8_t*, void*)>(vtbl[0x218 / sizeof(void*)])(obj, fn, params);
	}

	uint8_t* findCdo(uint8_t* cls)
	{
		if (!cls || !guobjObjects || !*guobjObjects || !guobjNumElements)
			return nullptr;
		const int32_t count = *guobjNumElements;
		uint8_t** chunks = *guobjObjects;
		for (int32_t i = 0; i < count; ++i)
		{
			uint8_t* chunk = chunks[i >> 16];
			if (!chunk)
				continue;
			uint8_t* item = chunk + size_t(i & 0xFFFF) * 0x18;
			if ((*reinterpret_cast<const uint32_t*>(item + 8) & ((1u << 28) | (1u << 29))) != 0) // Unreachable | PendingKill
				continue;
			uint8_t* obj = *reinterpret_cast<uint8_t**>(item);
			if (!obj)
				continue;
			const uint32_t objFlags = *reinterpret_cast<const uint32_t*>(obj + 0x08);
			if ((objFlags & 0x10u) && (objFlags & 0x00018000u) == 0 && *reinterpret_cast<uint8_t* const*>(obj + 0x10) == cls)
				return obj;
		}
		return nullptr;
	}

	constexpr uint32_t kInternalFlagsInvalid = (1u << 28) | (1u << 29); // Unreachable | PendingKill
	constexpr uint32_t kObjectFlagsDestroyed = 0x00008000u | 0x00010000u; // RF_BeginDestroyed | RF_FinishDestroyed

	bool isReadableMemory(const void* ptr, size_t size)
	{
		if (!ptr || uintptr_t(ptr) < 0x10000)
			return false;
		MEMORY_BASIC_INFORMATION mbi {};
		if (VirtualQuery(ptr, &mbi, sizeof(mbi)) != sizeof(mbi))
			return false;
		if (mbi.State != MEM_COMMIT)
			return false;
		const DWORD prot = mbi.Protect & 0xFFu;
		if (prot == PAGE_NOACCESS || (mbi.Protect & PAGE_GUARD) != 0)
			return false;
		const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
		const uintptr_t reqEnd = reinterpret_cast<uintptr_t>(ptr) + size;
		return reqEnd >= reinterpret_cast<uintptr_t>(ptr) && reqEnd <= regionEnd;
	}

	uint8_t* resolveCachedObj(const CachedObj& c, uint32_t** outInternalFlags = nullptr)
	{
		if (!c.ptr || uintptr_t(c.ptr) < 0x10000 || (uintptr_t(c.ptr) & 7u) != 0 || c.index < 0
			|| !guobjObjects || !*guobjObjects || !guobjNumElements)
			return nullptr;
		if (c.index >= *guobjNumElements)
			return nullptr;
		uint8_t* chunk = (*guobjObjects)[c.index >> 16];
		if (!chunk)
			return nullptr;
		uint8_t* item = chunk + size_t(c.index & 0xFFFF) * 0x18;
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

	CachedObj makeCachedObj(uint8_t* obj)
	{
		if (!obj || uintptr_t(obj) < 0x10000 || (uintptr_t(obj) & 7u) != 0
			|| !guobjObjects || !*guobjObjects || !guobjNumElements)
			return {};
		if (!isReadableMemory(obj, 0x20))
			return {};
		const int32_t idx = *reinterpret_cast<const int32_t*>(obj + 0x0C);
		if (idx < 0 || idx >= *guobjNumElements)
			return {};
		uint8_t* chunk = (*guobjObjects)[idx >> 16];
		if (!chunk)
			return {};
		const uint8_t* item = chunk + size_t(idx & 0xFFFF) * 0x18;
		if (*reinterpret_cast<uint8_t* const*>(item) != obj)
			return {};
		if ((*reinterpret_cast<const uint32_t*>(item + 8) & kInternalFlagsInvalid) != 0)
			return {};
		if ((*reinterpret_cast<const uint32_t*>(obj + 0x08) & kObjectFlagsDestroyed) != 0)
			return {};
		return { obj, idx, *reinterpret_cast<const uint64_t*>(obj + 0x18) };
	}

	void setRootSetInternal(const CachedObj& c, bool enable)
	{
		uint32_t* flags = nullptr;
		if (!resolveCachedObj(c, &flags) || !flags)
			return;
		if (enable)
			*flags |= (1u << 30);
		else
			*flags &= ~(1u << 30);
	}

	void setRootSetInternal(uint8_t* obj, bool enable)
	{
		setRootSetInternal(makeCachedObj(obj), enable);
	}

	struct RetiredObject
	{
		CachedObj obj {};
		int framesLeft = 0;
	};
	std::vector<RetiredObject> retiredRooted;

	void retireRooted(const CachedObj& obj)
	{
		if (obj.ptr)
			retiredRooted.push_back({ obj, 4 });
	}

	void tickRetiredRooted(bool forceAll = false)
	{
		size_t out = 0;
		for (size_t i = 0; i < retiredRooted.size(); ++i)
		{
			auto& r = retiredRooted[i];
			if (forceAll || --r.framesLeft <= 0)
				setRootSetInternal(r.obj, false);
			else
				retiredRooted[out++] = r;
		}
		retiredRooted.resize(out);
	}

	uint8_t* resolveValidActor(const CachedObj& c)
	{
		uint8_t* actor = resolveCachedObj(c);
		if (!actor)
			return nullptr;
		return (*reinterpret_cast<const uint8_t*>(actor + 0x5C) & 8u) == 0 ? actor : nullptr;
	}

	bool isValidActor(const CachedObj& c)
	{
		return resolveValidActor(c) != nullptr;
	}

	uint8_t* findFn(uint8_t* cls, const wchar_t* name)
	{
		if (!cls || !findFunctionByName)
			return nullptr;
		return findFunctionByName(cls, materials::makeName(name), 1);
	}

	bool ensureInit()
	{
		if (ready)
			return true;
		if (initTried || !materials::isReady())
			return false;
		initTried = true;

		findFunctionByName = reinterpret_cast<decltype(findFunctionByName)>(
			mem::find("44 89 44 24 18 53 55 57 41 55 48 83 EC 48 8B 81 38 01 00 00"));
		readRenderTargetPixels = reinterpret_cast<decltype(readRenderTargetPixels)>(mem::global(
			"4C 8B 37 4C 8D 45 F7 66 0F 7F 45 C7 48 8D 55 B7 F2 0F 10 45 E7 49 8B CC F2 0F 11 45 07 4C 89 6D B7 4C 89 6D BF 0F 29 4D F7 44 89 6D 0F E8 ? ? ? ?",
			46));
		if (uint8_t* gu = mem::find(
				"F6 41 5C 08 48 8B D9 75 62 8B 41 0C 3B 05 ? ? ? ? 7D 2A 99 0F B7 D2 03 C2 8B C8 0F B7 C0 2B C2 48 98 C1 F9 10 48 63 C9 48 8D 14 40 48 8B 05 ? ? ? ?"))
		{
			guobjNumElements = reinterpret_cast<int32_t*>(mem::rip(gu + 14));
			guobjObjects = reinterpret_cast<uint8_t***>(mem::rip(gu + 48));
		}

		clsKismetRender = materials::loadObject(L"/Script/Engine.KismetRenderingLibrary");
		clsKismetSys = materials::loadObject(L"/Script/Engine.KismetSystemLibrary");
		clsGameplay = materials::loadObject(L"/Script/Engine.GameplayStatics");
		clsActor = materials::loadObject(L"/Script/Engine.Actor");
		clsSceneCapActor = materials::loadObject(L"/Script/Engine.SceneCapture2D");
		clsSceneCapComp = materials::loadObject(L"/Script/Engine.SceneCaptureComponent2D");
		clsStaticMeshActor = materials::loadObject(L"/Script/Engine.StaticMeshActor");
		clsSkeletalMeshActor = materials::loadObject(L"/Script/Engine.SkeletalMeshActor");
		clsSkeletalMesh = materials::loadObject(L"/Script/Engine.SkeletalMesh");
		clsSkeletalMeshComp = materials::loadObject(L"/Script/Engine.SkeletalMeshComponent");
		clsSkinnedMeshComp = materials::loadObject(L"/Script/Engine.SkinnedMeshComponent");
		clsPrimComp = materials::loadObject(L"/Script/Engine.PrimitiveComponent");
		clsPointLight = materials::loadObject(L"/Script/Engine.PointLight");
		clsPointLightComp = materials::loadObject(L"/Script/Engine.PointLightComponent");

		cdoKismetRender = findCdo(clsKismetRender);
		cdoKismetSys = findCdo(clsKismetSys);
		cdoGameplay = findCdo(clsGameplay);

		fnCreateRT = findFn(clsKismetRender, L"CreateRenderTarget2D");
		fnBeginSpawn = findFn(clsGameplay, L"BeginDeferredActorSpawnFromClass");
		fnFinishSpawn = findFn(clsGameplay, L"FinishSpawningActor");
		fnGetCompByClass = findFn(clsActor, L"GetComponentByClass");
		fnGetCompsByClass = findFn(clsActor, L"K2_GetComponentsByClass");
		fnDestroyActor = findFn(clsActor, L"K2_DestroyActor");
		fnSetActorRot = findFn(clsActor, L"K2_SetActorRotation");
		fnSetActorLoc = findFn(clsActor, L"K2_TeleportTo");
		fnGetActorBounds = findFn(clsActor, L"GetActorBounds");
		fnGetCompBounds = findFn(clsKismetSys, L"GetComponentBounds");
		fnSetActorCollision = findFn(clsActor, L"SetActorEnableCollision");
		fnClearShowOnly = findFn(clsSceneCapComp, L"ClearShowOnlyComponents");
		fnShowOnlyActor = findFn(clsSceneCapComp, L"ShowOnlyActorComponents");
		fnShowOnlyComp = findFn(clsSceneCapComp, L"ShowOnlyComponent");
		fnCaptureScene = findFn(clsSceneCapComp, L"CaptureScene");
		fnSetStaticMesh = findFn(materials::staticMeshCompClass(), L"SetStaticMesh");
		fnSetSkeletalMesh = findFn(clsSkeletalMeshComp, L"SetSkeletalMesh");
		fnGetNumBones = findFn(clsSkeletalMeshComp, L"GetNumBones");
		fnGetBoneName = findFn(clsSkeletalMeshComp, L"GetBoneName");
		fnHideBoneByName = findFn(clsSkeletalMeshComp, L"HideBoneByName");
		fnDoesSocketExist = findFn(clsSkeletalMeshComp, L"DoesSocketExist");
		fnGetSocketTransform = findFn(clsSkeletalMeshComp, L"GetSocketTransform");
		fnGetNumMaterials = findFn(clsPrimComp, L"GetNumMaterials");
		fnGetMaterial = findFn(clsPrimComp, L"GetMaterial");
		fnSetScalarParamOnMats = findFn(clsSkeletalMeshComp, L"SetScalarParameterValueOnMaterials");
		fnSetMobility = findFn(materials::loadObject(L"/Script/Engine.SceneComponent"), L"SetMobility");
		fnSetLightIntensity = findFn(clsPointLightComp, L"SetIntensity");
		fnSetLightRadius = findFn(clsPointLightComp, L"SetAttenuationRadius");
		fnSetCastShadows = findFn(clsPointLightComp, L"SetCastShadows");
		fnSetPrimCastShadow = findFn(clsPrimComp, L"SetCastShadow");

		ready = findFunctionByName && readRenderTargetPixels && guobjObjects && guobjNumElements && cdoKismetRender
			&& cdoGameplay && clsSceneCapActor && clsSceneCapComp && clsStaticMeshActor && fnCreateRT
			&& fnBeginSpawn && fnFinishSpawn && fnGetCompByClass && fnDestroyActor && fnSetActorRot && fnSetActorLoc
			&& fnGetActorBounds && fnClearShowOnly && fnShowOnlyActor && fnCaptureScene && fnSetStaticMesh;

		log("preview: ready=%d readPixels=%p", ready ? 1 : 0, readRenderTargetPixels);
		return ready;
	}

	uint8_t* getComp(uint8_t* actor, uint8_t* compClass)
	{
		if (!actor || !compClass)
			return nullptr;
		alignas(16) struct
		{
			uint8_t* compClass;
			uint8_t* ret;
			uint8_t pad[64];
		} p { compClass, nullptr, {} };
		callFn(actor, fnGetCompByClass, &p);
		return p.ret;
	}

	void previewQuat(float rotX, float rotY, float rotZ, float out[4])
	{
		constexpr float Deg2Rad = 3.1415926535f / 180.0f;
		struct Q { float x, y, z, w; };
		auto mul = [](Q a, Q b) -> Q {
			return {
				a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
				a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
				a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
				a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
			};
		};
		const float hx = (-rotX) * 0.5f * Deg2Rad;
		const float hy = rotY * 0.5f * Deg2Rad;
		const float hz = (-rotZ) * 0.5f * Deg2Rad;
		const Q qx { std::sin(hx), 0.0f, 0.0f, std::cos(hx) };
		const Q qy { 0.0f, std::sin(hy), 0.0f, std::cos(hy) };
		const Q qz { 0.0f, 0.0f, std::sin(hz), std::cos(hz) };
		const Q q = mul(qy, mul(qx, qz));
		out[0] = q.x, out[1] = q.y, out[2] = q.z, out[3] = q.w;
	}

	uint8_t* spawnActorXf(uint8_t* world, uint8_t* actorClass, const FTransform& xf)
	{
		if (!world || !actorClass)
			return nullptr;
		alignas(16) struct
		{
			uint8_t* worldContext;
			uint8_t* actorClass;
			FTransform spawnTransform;
			uint8_t collisionHandling;
			uint8_t pad0[7];
			uint8_t* owner;
			uint8_t* ret;
			uint8_t pad1[64];
		} bp { world, actorClass, xf, 1 /*AlwaysSpawn*/, {}, nullptr, nullptr, {} };
		callFn(cdoGameplay, fnBeginSpawn, &bp);
		if (!bp.ret)
			return nullptr;

		alignas(16) struct
		{
			uint8_t* actor;
			uint8_t pad0[8];
			FTransform spawnTransform;
			uint8_t* ret;
			uint8_t pad1[64];
		} fp { bp.ret, {}, xf, nullptr, {} };
		callFn(cdoGameplay, fnFinishSpawn, &fp);
		uint8_t* actor = fp.ret ? fp.ret : bp.ret;
		if (actor && fnSetActorCollision)
		{
			alignas(16) struct { uint8_t enable; uint8_t pad[31]; } cp { 0, {} };
			callFn(actor, fnSetActorCollision, &cp);
		}
		return actor;
	}

	uint8_t* spawnActor(uint8_t* world, uint8_t* actorClass, FVector pos, const float* quat = nullptr)
	{
		FTransform xf {};
		if (quat)
			std::memcpy(xf.rot, quat, sizeof(float) * 4);
		xf.trans[0] = pos.x;
		xf.trans[1] = pos.y;
		xf.trans[2] = pos.z;
		return spawnActorXf(world, actorClass, xf);
	}

	void destroyActor(CachedObj& actor)
	{
		if (uint8_t* ptr = resolveValidActor(actor))
		{
			uint8_t buf[64] {};
			callFn(ptr, fnDestroyActor, buf);
		}
		actor = {};
	}

	void setActorRot(uint8_t* actor, FRotator rot)
	{
		alignas(16) struct
		{
			FRotator rot;
			uint8_t teleport;
			uint8_t ret;
			uint8_t pad[32];
		} p { rot, 1, 0, {} };
		callFn(actor, fnSetActorRot, &p);
	}

	void teleportActor(uint8_t* actor, FVector loc, FRotator rot)
	{
		alignas(16) struct
		{
			FVector loc;
			FRotator rot;
			uint8_t ret;
			uint8_t pad[32];
		} p { loc, rot, 0, {} };
		callFn(actor, fnSetActorLoc, &p);
		setActorRot(actor, rot);
	}

	void getActorBounds(uint8_t* actor, FVector& origin, FVector& extent)
	{
		alignas(16) struct
		{
			uint8_t onlyColliding;
			uint8_t pad0[3];
			FVector origin;
			FVector extent;
			uint8_t includeChildren;
			uint8_t pad1[32];
		} p { 0, {}, {}, {}, 1, {} };
		callFn(actor, fnGetActorBounds, &p);
		origin = p.origin;
		extent = p.extent;
	}

	void disablePreviewShadows(uint8_t* primComp)
	{
		if (primComp && fnSetPrimCastShadow)
		{
			alignas(16) struct { uint8_t v; uint8_t pad[31]; } p { 0, {} };
			callFn(primComp, fnSetPrimCastShadow, &p);
		}
	}

	void disablePreviewActorShadows(uint8_t* actor)
	{
		if (!actor || !fnGetCompsByClass || !clsPrimComp)
			return;
		alignas(16) struct { uint8_t* cls; TArray<uint8_t*> ret; uint8_t pad[32]; } cp { clsPrimComp, {}, {} };
		callFn(actor, fnGetCompsByClass, &cp);
		for (int32_t i = 0; i < cp.ret.num; ++i)
			disablePreviewShadows(cp.ret.data[i]);
		if (cp.ret.data)
			materials::freeMem(cp.ret.data);
	}

	void configureStageLight(uint8_t* comp)
	{
		if (!comp)
			return;
		if (fnSetMobility)
		{
			alignas(16) struct { uint8_t m; uint8_t pad[31]; } p { 2 /*Movable*/, {} };
			callFn(comp, fnSetMobility, &p);
		}
		if (fnSetCastShadows)
		{
			alignas(16) struct { uint8_t v; uint8_t pad[31]; } p { 0, {} };
			callFn(comp, fnSetCastShadows, &p);
		}
	}

	bool ensureStage(uint8_t* world)
	{
		if (stageWorld == world && isValidActor(captureActor) && captureComp)
			return true;
		destroyActor(captureActor);
		for (size_t i = 0; i < StageLightCount; ++i)
		{
			destroyActor(lightActors[i]);
			lightComps[i] = nullptr;
		}
		retireRooted(sharedRt);
		sharedRt = {};
		sharedRtW = sharedRtH = 0;
		captureComp = nullptr;
		stageWorld = world;

		uint8_t* capPtr = spawnActor(world, clsSceneCapActor, { 0.0f, 0.0f, StageZ });
		captureActor = makeCachedObj(capPtr);
		captureComp = getComp(captureActor.ptr, clsSceneCapComp);
		if (!captureActor || !captureComp)
		{
			log("preview: failed to spawn SceneCapture2D (%p/%p)", captureActor.ptr, captureComp);
			destroyActor(captureActor);
			return false;
		}
		*reinterpret_cast<uint8_t*>(captureComp + 0x1F8) = 2;     // PRM_UseShowOnlyList
		*reinterpret_cast<uint8_t*>(captureComp + 0x1FA) &= ~3u;  // !bCaptureEveryFrame, !bCaptureOnMovement
		*reinterpret_cast<uint8_t*>(captureComp + 0x2B8) = 0;     // Perspective
		*reinterpret_cast<float*>(captureComp + 0x2BC) = 32.0f;   // Narrow telephoto FOV matching SA-MP's flat, distortion-free model previews
		*reinterpret_cast<void**>(captureComp + 0x2C8) = nullptr;

		// Lock auto-exposure and disable bloom/vignette on the SceneCapture2D so models over a black void never blow out white.
		*reinterpret_cast<float*>(captureComp + 0x830) = 1.0f; // PostProcessBlendWeight
		uint8_t* pp = captureComp + 0x2E0;                     // FPostProcessSettings
		pp[0x06] |= 0x04u;                                     // bOverride_BloomIntensity
		*reinterpret_cast<float*>(pp + 0x21C) = 0.0f;          // BloomIntensity
		pp[0x09] |= 0x40u;                                     // bOverride_AutoExposureMethod
		pp[0x22] = 1;                                          // AEM_Basic
		pp[0x0A] |= 0x02u | 0x04u | 0x40u;                     // bOverride_AutoExposure{MinBrightness,MaxBrightness,Bias}
		*reinterpret_cast<float*>(pp + 0x314) = 0.0f;          // AutoExposureBias
		*reinterpret_cast<float*>(pp + 0x340) = 1.0f;          // AutoExposureMinBrightness
		*reinterpret_cast<float*>(pp + 0x344) = 1.0f;          // AutoExposureMaxBrightness
		pp[0x0B] |= 0x02u;                                     // bOverride_AutoExposureApplyPhysicalCameraExposure
		*reinterpret_cast<uint32_t*>(pp + 0x320) &= ~1u;       // AutoExposureApplyPhysicalCameraExposure = false
		pp[0x0C] |= 0x04u;                                     // bOverride_VignetteIntensity
		*reinterpret_cast<float*>(pp + 0x400) = 0.0f;          // VignetteIntensity

		if (clsPointLight && clsPointLightComp)
		{
			for (size_t i = 0; i < StageLightCount; ++i)
			{
				lightActors[i] = makeCachedObj(spawnActor(world, clsPointLight, { 0.0f, 0.0f, StageZ }));
				lightComps[i] = getComp(lightActors[i].ptr, clsPointLightComp);
				configureStageLight(lightComps[i]);
			}
		}
		return true;
	}

	uint8_t* ensureSharedRt(uint8_t* world, int w, int h)
	{
		if (uint8_t* rt = resolveCachedObj(sharedRt); rt && sharedRtW == w && sharedRtH == h)
			return rt;
		retireRooted(sharedRt);
		sharedRt = {};
		sharedRtW = sharedRtH = 0;

		struct alignas(16) CreateRtParams
		{
			uint8_t* worldContext;
			int32_t width;
			int32_t height;
			uint8_t format;
			uint8_t pad0[3];
			FLinearColor clearColor;
			uint8_t autoMips;
			uint8_t pad1[3];
			uint8_t* ret;
			uint8_t pad2[64];
		};
		static_assert(offsetof(CreateRtParams, clearColor) == 0x14);
		static_assert(offsetof(CreateRtParams, autoMips) == 0x24);
		static_assert(offsetof(CreateRtParams, ret) == 0x28);
		CreateRtParams p { world, w, h, 2 /*RTF_RGBA8*/, {}, { 0.0f, 0.0f, 0.0f, 0.0f }, 0, {}, nullptr, {} };
		callFn(cdoKismetRender, fnCreateRT, &p);
		if (!p.ret)
			return nullptr;
		CachedObj cachedRt = makeCachedObj(p.ret);
		if (!cachedRt)
			return nullptr;
		setRootSetInternal(cachedRt, true);
		sharedRt = cachedRt;
		sharedRtW = w;
		sharedRtH = h;
		return sharedRt.ptr;
	}

	bool readRtPixels(uint8_t* rt, std::vector<uint32_t>& out, bool linearToGamma)
	{
		if (!rt || !readRenderTargetPixels)
			return false;
		uint8_t* res = *reinterpret_cast<uint8_t**>(rt + 0x98);
		if (!res)
			return false;
		TArray<uint32_t> arr {};
		FReadSurfaceDataFlags flags {};
		flags.linearToGamma = linearToGamma ? 1 : 0;
		FIntRect rect {};
		const bool ok = readRenderTargetPixels(res + 0x50, &arr, &flags, &rect) != 0;
		if (ok && arr.data && arr.num > 0)
			out.assign(arr.data, arr.data + arr.num);
		if (arr.data)
			materials::freeMem(arr.data);
		return ok && !out.empty();
	}

	void hideDamagedBones(uint8_t* skelComp)
	{
		if (!skelComp || !fnGetNumBones || !fnGetBoneName || !fnHideBoneByName)
			return;
		alignas(16) struct { int32_t ret; uint8_t pad[32]; } np { 0, {} };
		callFn(skelComp, fnGetNumBones, &np);
		for (int32_t i = 0; i < np.ret && i < 256; ++i)
		{
			alignas(16) struct { int32_t idx; uint32_t fnLo, fnHi; uint8_t pad[32]; } bp { i, 0, 0, {} };
			callFn(skelComp, fnGetBoneName, &bp);
			const uint64_t fname = uint64_t(bp.fnLo) | (uint64_t(bp.fnHi) << 32);
			const std::string bname = materials::nameStr(fname);
			if (bname.find("_dam") != std::string::npos || bname.find("_Dam") != std::string::npos)
			{
				alignas(16) struct { uint64_t name; uint8_t physOp; uint8_t pad[31]; } hp { fname, 0, {} };
				callFn(skelComp, fnHideBoneByName, &hp);
			}
		}
	}

	uint8_t* resolveSpecialSkinMesh(uint16_t model)
	{
		if (model < 290 || model > 299)
			return nullptr;
		static constexpr const wchar_t* Paths[10] = {
			L"/Game/SanAndreas/Characters/SpecialPeds/SK_rose.SK_rose",
			L"/Game/SanAndreas/Characters/SpecialPeds/SK_paul.SK_paul",
			L"/Game/SanAndreas/Characters/SpecialPeds/SK_cesar.SK_cesar",
			L"/Game/SanAndreas/Characters/Peds/SK_ogloc.SK_ogloc",
			L"/Game/SanAndreas/Characters/SpecialPeds/SK_wuzimu.SK_wuzimu",
			L"/Game/SanAndreas/Characters/SpecialPeds/SK_torino.SK_torino",
			L"/Game/SanAndreas/Characters/SpecialPeds/SK_jizzy.SK_jizzy",
			L"/Game/SanAndreas/Characters/Peds/SK_maddogg.SK_maddogg",
			L"/Game/SanAndreas/Characters/SpecialPeds/SK_cat.SK_cat",
			L"/Game/SanAndreas/Cutscene/Characters/SK_csclaude.SK_csclaude",
		};
		return materials::loadObject(Paths[model - 290]);
	}

	uint8_t* resolveVehicleWheelMesh(uint8_t* vehicleAsset)
	{
		if (vehicleAsset)
		{
			const std::string assetName = materials::nameStr(*reinterpret_cast<const uint64_t*>(vehicleAsset + 0x18));
			if (assetName.size() > 4 && (assetName.rfind("SKR_", 0) == 0 || assetName.rfind("skr_", 0) == 0))
			{
				std::wstring base;
				base.reserve(assetName.size() - 4);
				for (size_t k = 4; k < assetName.size(); ++k)
					base.push_back(wchar_t(uint8_t(assetName[k])));
				const std::wstring wpath = L"/Game/SanAndreas/Vehicles/SM_" + base + L"_wheel.SM_" + base + L"_wheel";
				if (uint8_t* m = materials::loadObject(wpath.c_str()); m && materials::isStaticMesh(m))
					return m;
			}
		}
		uint8_t* fallback = materials::resolveModelAsset(1079); // Cutter fallback for wheeled models without SM_<name>_wheel
		return (fallback && materials::isStaticMesh(fallback)) ? fallback : nullptr;
	}

	void spawnVehicleWheels(uint8_t* world, uint8_t* vehicleAsset, uint8_t* skelComp, std::array<CachedObj, MaxWheelActors>& outWheels)
	{
		if (!skelComp || !fnDoesSocketExist || !fnGetSocketTransform)
			return;
		static constexpr const wchar_t* Sockets[MaxWheelActors] = {
			L"wheel_lf", L"wheel_rf", L"wheel_lm", L"wheel_rm", L"wheel_lb", L"wheel_rb",
			L"wheel_lm2", L"wheel_rm2", L"wheel_lm3", L"wheel_rm3", L"wheel_lm4", L"wheel_rm4",
		};
		uint8_t* wheelMesh = nullptr;
		bool wheelLookedUp = false;
		for (size_t i = 0; i < MaxWheelActors; ++i)
		{
			const uint64_t sname = materials::makeName(Sockets[i]);
			alignas(16) struct { uint64_t name; uint8_t ret; uint8_t pad[31]; } dp { sname, 0, {} };
			callFn(skelComp, fnDoesSocketExist, &dp);
			if (!dp.ret)
				continue;
			if (!wheelLookedUp)
			{
				wheelLookedUp = true;
				wheelMesh = resolveVehicleWheelMesh(vehicleAsset);
				if (!wheelMesh)
					return;
			}
			alignas(16) struct
			{
				uint64_t name;
				uint8_t space;
				uint8_t pad0[7];
				FTransform ret;
				uint8_t pad1[32];
			} tp { sname, 0 /*RTS_World*/, {}, {}, {} };
			callFn(skelComp, fnGetSocketTransform, &tp);
			uint8_t* wa = spawnActorXf(world, clsStaticMeshActor, tp.ret);
			if (uint8_t* wc = getComp(wa, materials::staticMeshCompClass()))
			{
				if (fnSetMobility)
				{
					alignas(16) struct { uint8_t m; uint8_t pad[31]; } mp { 2, {} };
					callFn(wc, fnSetMobility, &mp);
				}
				alignas(16) struct { uint8_t* mesh; uint8_t ret; uint8_t pad[31]; } sp { wheelMesh, 0, {} };
				callFn(wc, fnSetStaticMesh, &sp);
				disablePreviewShadows(wc);
			}
			outWheels[i] = makeCachedObj(wa);
		}
	}

	void applyVehicleColors(uint8_t* meshComp, int16_t col1, int16_t col2)
	{
		if (!meshComp || !fnGetNumMaterials || !fnGetMaterial)
			return;
		float rgba1[4] {}, rgba2[4] {};
		const bool has1 = col1 >= 0 && materials::vehicleColor(col1, rgba1);
		const bool has2 = col2 >= 0 && materials::vehicleColor(col2, rgba2);
		if (!has1 && !has2)
			return;
		alignas(16) struct { int32_t ret; uint8_t pad[32]; } np { 0, {} };
		callFn(meshComp, fnGetNumMaterials, &np);
		for (int32_t i = 0; i < np.ret && i < 32; ++i)
		{
			alignas(16) struct { int32_t idx; uint8_t pad[4]; uint8_t* ret; uint8_t pad2[32]; } gp { i, {}, nullptr, {} };
			callFn(meshComp, fnGetMaterial, &gp);
			if (!gp.ret)
				continue;
			const std::string mname = materials::nameStr(*reinterpret_cast<const uint64_t*>(gp.ret + 0x18));
			const bool isSec = mname.find("sec") != std::string::npos || mname.find("Sec") != std::string::npos
				|| mname.find("col2") != std::string::npos || mname.find("Col2") != std::string::npos
				|| mname.find("Color2") != std::string::npos || mname.find("Grunge2") != std::string::npos
				|| mname.find("grunge2") != std::string::npos;
			const bool isPrim = !isSec && (mname.find("prim") != std::string::npos || mname.find("Prim") != std::string::npos
				|| mname.find("body") != std::string::npos || mname.find("Body") != std::string::npos
				|| mname.find("col1") != std::string::npos || mname.find("Col1") != std::string::npos
				|| mname.find("Color1") != std::string::npos || mname.find("Grunge") != std::string::npos
				|| mname.find("grunge") != std::string::npos
				|| mname.find("paint") != std::string::npos || mname.find("Paint") != std::string::npos);
			if (!((isSec && has2) || (isPrim && has1)))
				continue;
			materials::applyMeshColorMult(meshComp, i, isSec ? rgba2 : rgba1);
			log("preview: applied ColorMult slot=%d (%s)", i, mname.c_str());
		}
	}

	void clearVehicleGrunge(uint8_t* meshComp)
	{
		if (!meshComp || !fnSetScalarParamOnMats)
			return;
		// AGTAVehicle::SetDirtiness sets Cleanliness = 1.0 - dirtiness on vehicle materials (MI_VehicleGrunge*).
		alignas(16) struct { uint64_t name; float value; uint8_t pad[36]; } p { materials::makeName(L"Cleanliness"), 1.0f, {} };
		callFn(meshComp, fnSetScalarParamOnMats, &p);
	}

	void freeSlotTex(SlotCache& sc)
	{
		retireRooted(sc.tex);
		sc.tex = {};
		sc.rwTex = nullptr;
		sc.texW = sc.texH = 0;
		sc.retryAfterMs = 0;
	}

	void cancelPending()
	{
		if (pending.active)
		{
			destroyActor(pending.actor);
			for (CachedObj& w : pending.extraActors)
				destroyActor(w);
			pending.comp = nullptr;
			pending.active = false;
		}
	}
}

void setRootSet(uint8_t* obj, bool enable)
{
	if (obj && ensureInit())
		setRootSetInternal(obj, enable);
}

void release(uint16_t slotId)
{
	if (slotId >= cache.size())
		return;
	if (pending.active && pending.slotId == slotId)
		cancelPending();
	freeSlotTex(cache[slotId]);
	cache[slotId].valid = false;
	cache[slotId].retryAfterMs = 0;
	cache[slotId].failCount = 0;
	cache[slotId].permanentlyFailed = false;
}

void reset()
{
	cancelPending();
	for (SlotCache& sc : cache)
	{
		freeSlotTex(sc);
		sc.valid = false;
		sc.retryAfterMs = 0;
		sc.failCount = 0;
		sc.permanentlyFailed = false;
	}
	retireRooted(sharedRt);
	sharedRt = {};
	sharedRtW = sharedRtH = 0;
	// Keep the 4-frame retireRooted safety window for in-flight RenderThread commands.
	destroyActor(captureActor);
	for (size_t i = 0; i < StageLightCount; ++i)
	{
		destroyActor(lightActors[i]);
		lightComps[i] = nullptr;
	}
	captureComp = nullptr;
	stageWorld = nullptr;
}

void tickFrame()
{
	if (!retiredRooted.empty())
		tickRetiredRooted();
}

void* getTexture(uint16_t slotId, uint16_t model, float rotX, float rotY, float rotZ, float zoom, int16_t col1, int16_t col2)
{
	if (slotId >= cache.size() || !ensureInit())
		return nullptr;

	uint8_t* world = static_cast<uint8_t*>(game::uiWorld());
	if (!world)
		return nullptr;

	// Original SA-MP renders Font 5 previews into a square 1:1 RT and stretches it to the TextDraw's box.
	const int texW = PreviewSize;
	const int texH = PreviewSize;

	SlotCache& sc = cache[slotId];
	const bool sameParams = sc.model == model && sc.rotX == rotX && sc.rotY == rotY && sc.rotZ == rotZ
		&& sc.zoom == zoom && sc.col1 == col1 && sc.col2 == col2 && sc.texW == texW && sc.texH == texH;
	if (sc.valid && sameParams)
		return sc.rwTex;
	if (!sameParams)
	{
		sc.failCount = 0;
		sc.permanentlyFailed = false;
		sc.retryAfterMs = 0;
	}
	const ULONGLONG now = GetTickCount64();
	if (!sc.valid && sameParams && (sc.permanentlyFailed || (sc.retryAfterMs && now < sc.retryAfterMs)))
		return nullptr;

	if (!ensureStage(world))
		return sc.valid ? sc.rwTex : nullptr;

	if (pending.active)
	{
		if (pending.slotId != slotId)
			return sc.valid ? sc.rwTex : nullptr;
		if (pending.model != model || pending.rotX != rotX || pending.rotY != rotY || pending.rotZ != rotZ
			|| pending.zoom != zoom || pending.col1 != col1 || pending.col2 != col2
			|| pending.texW != texW || pending.texH != texH)
		{
			cancelPending();
		}
	}

	if (!pending.active)
	{
		uint8_t* actorClass = nullptr;
		uint8_t* asset = materials::resolveModelAsset(model, &actorClass);
		if (!asset && !actorClass && model >= 290 && model <= 299)
			asset = resolveSpecialSkinMesh(model);
		uint8_t* previewActor = nullptr;
		uint8_t* previewComp = nullptr;
		bool showWholeActor = false;
		const FVector stagePos { 0.0f, 0.0f, StageZ };
		float quat[4];
		previewQuat(rotX, rotY, rotZ, quat);
		std::array<CachedObj, MaxWheelActors> extraActors {};
		if (asset && materials::isStaticMesh(asset))
		{
			previewActor = spawnActor(world, clsStaticMeshActor, stagePos, quat);
			if (uint8_t* comp = getComp(previewActor, materials::staticMeshCompClass()))
			{
				previewComp = comp;
				if (fnSetMobility)
				{
					alignas(16) struct { uint8_t m; uint8_t pad[31]; } mp { 2, {} };
					callFn(comp, fnSetMobility, &mp);
				}
				alignas(16) struct { uint8_t* mesh; uint8_t ret; uint8_t pad[31]; } p { asset, 0, {} };
				callFn(comp, fnSetStaticMesh, &p);
				disablePreviewShadows(comp);
			}
		}
		else if (asset && clsSkeletalMesh && clsSkeletalMeshActor && clsSkeletalMeshComp && materials::isA(asset, clsSkeletalMesh))
		{
			previewActor = spawnActor(world, clsSkeletalMeshActor, stagePos, quat);
			if (uint8_t* comp = getComp(previewActor, clsSkeletalMeshComp))
			{
				previewComp = comp;
				if (fnSetMobility)
				{
					alignas(16) struct { uint8_t m; uint8_t pad[31]; } mp { 2, {} };
					callFn(comp, fnSetMobility, &mp);
				}
				if (fnSetSkeletalMesh)
				{
					alignas(16) struct { uint8_t* mesh; uint8_t reinit; uint8_t pad[31]; } p { asset, 1, {} };
					callFn(comp, fnSetSkeletalMesh, &p);
				}
				disablePreviewShadows(comp);
				if (model >= 400 && model <= 611)
				{
					hideDamagedBones(comp);
					applyVehicleColors(comp, col1, col2);
					clearVehicleGrunge(comp);
					spawnVehicleWheels(world, asset, comp, extraActors);
				}
			}
		}
		else if (actorClass)
		{
			previewActor = spawnActor(world, actorClass, stagePos, quat);
			disablePreviewActorShadows(previewActor);
			showWholeActor = true;
		}

		if (!asset && !actorClass)
		{
			freeSlotTex(sc);
			sc.valid = true;
			sc.retryAfterMs = 0;
			sc.failCount = 0;
			sc.permanentlyFailed = false;
			sc.model = model;
			sc.rotX = rotX, sc.rotY = rotY, sc.rotZ = rotZ, sc.zoom = zoom;
			sc.col1 = col1, sc.col2 = col2;
			sc.texW = texW, sc.texH = texH;
			return nullptr;
		}
		if (!previewActor)
		{
			freeSlotTex(sc);
			sc.valid = false;
			if (sc.failCount == 0)
				log("preview: slot=%u model=%u failed (spawn_failed, asset=%p actorClass=%p)", slotId, model, asset, actorClass);
			if (sc.failCount < MaxTransientRetries)
			{
				sc.retryAfterMs = now + TransientRetryBackoffMs[sc.failCount];
				++sc.failCount;
			}
			else
			{
				sc.permanentlyFailed = true;
				sc.retryAfterMs = 0;
			}
			sc.model = model;
			sc.rotX = rotX, sc.rotY = rotY, sc.rotZ = rotZ, sc.zoom = zoom;
			sc.col1 = col1, sc.col2 = col2;
			sc.texW = texW, sc.texH = texH;
			return nullptr;
		}
		pending = { true, slotId, model, rotX, rotY, rotZ, zoom, col1, col2, texW, texH, 2, makeCachedObj(previewActor), previewComp,
			showWholeActor, extraActors };
		return sc.valid ? sc.rwTex : nullptr;
	}

	if (pending.waitFrames > 0)
	{
		if (pending.waitFrames == 2 && pending.comp && pending.model >= 400 && pending.model <= 611)
		{
			// Warm up SceneCapture once so USkeletalMeshComponent ticks/allocates BoneVisibilityStates.
			if (uint8_t* rt = ensureSharedRt(world, pending.texW, pending.texH))
			{
				uint8_t buf[64] {};
				callFn(captureComp, fnClearShowOnly, buf);
				if (fnShowOnlyComp)
				{
					alignas(16) struct { uint8_t* comp; uint8_t pad[32]; } sc_p { pending.comp, {} };
					callFn(captureComp, fnShowOnlyComp, &sc_p);
				}
				*reinterpret_cast<void**>(captureComp + 0x2C8) = rt;
				callFn(captureComp, fnCaptureScene, buf);
				*reinterpret_cast<void**>(captureComp + 0x2C8) = nullptr;
			}
		}
		if (pending.waitFrames == 1 && pending.comp && pending.model >= 400 && pending.model <= 611)
			hideDamagedBones(pending.comp);
		--pending.waitFrames;
		return sc.valid ? sc.rwTex : nullptr;
	}

	CachedObj previewActorObj = pending.actor;
	uint8_t* previewComp = pending.comp;
	const bool showWholeActor = pending.showWholeActor;
	std::array<CachedObj, MaxWheelActors> extraActors = pending.extraActors;
	pending.actor = {};
	pending.comp = nullptr;
	pending.extraActors = {};
	pending.active = false;

	bool updated = false;
	const char* failReason = nullptr;
	size_t colorCount = 0;
	size_t alphaCount = 0;
	uint8_t* rt = ensureSharedRt(world, texW, texH);
	uint8_t* previewActor = resolveValidActor(previewActorObj);
	const bool actorValid = previewActor != nullptr;
	if (!previewActorObj)
		failReason = "null_actor";
	else if (!actorValid)
		failReason = "invalid_actor";
	else if (!rt)
		failReason = "null_rt";
	if (actorValid && rt)
	{
		FVector origin {}, extent {};
		float sphereRadius = 0.0f;
		bool tightBounds = false;
		if (previewComp && cdoKismetSys && fnGetCompBounds)
		{
			alignas(16) struct
			{
				uint8_t* comp;
				FVector origin;
				FVector extent;
				float radius;
				uint8_t pad[32];
			} bp { previewComp, {}, {}, 0.0f, {} };
			callFn(cdoKismetSys, fnGetCompBounds, &bp);
			origin = bp.origin;
			extent = bp.extent;
			sphereRadius = bp.radius;
			tightBounds = (extent.x + extent.y + extent.z) > 1.0f;
		}
		else if (fnGetCompsByClass && clsSkinnedMeshComp && cdoKismetSys && fnGetCompBounds)
		{
			alignas(16) struct { uint8_t* cls; TArray<uint8_t*> ret; uint8_t pad[32]; } cp { clsSkinnedMeshComp, {}, {} };
			callFn(previewActor, fnGetCompsByClass, &cp);
			float minX = 1e9f, minY = 1e9f, minZ = 1e9f, maxX = -1e9f, maxY = -1e9f, maxZ = -1e9f;
			for (int32_t ci = 0; ci < cp.ret.num; ++ci)
			{
				if (!cp.ret.data[ci])
					continue;
				alignas(16) struct
				{
					uint8_t* comp;
					FVector origin;
					FVector extent;
					float radius;
					uint8_t pad[32];
				} bp { cp.ret.data[ci], {}, {}, 0.0f, {} };
				callFn(cdoKismetSys, fnGetCompBounds, &bp);
				if (bp.extent.x + bp.extent.y + bp.extent.z <= 1.0f)
					continue;
				minX = std::min(minX, bp.origin.x - bp.extent.x);
				minY = std::min(minY, bp.origin.y - bp.extent.y);
				minZ = std::min(minZ, bp.origin.z - bp.extent.z);
				maxX = std::max(maxX, bp.origin.x + bp.extent.x);
				maxY = std::max(maxY, bp.origin.y + bp.extent.y);
				maxZ = std::max(maxZ, bp.origin.z + bp.extent.z);
				tightBounds = true;
			}
			if (cp.ret.data)
				materials::freeMem(cp.ret.data);
			if (tightBounds)
			{
				origin = { (minX + maxX) * 0.5f, (minY + maxY) * 0.5f, (minZ + maxZ) * 0.5f };
				extent = { (maxX - minX) * 0.5f, (maxY - minY) * 0.5f, (maxZ - minZ) * 0.5f };
			}
		}
		if (!tightBounds)
			getActorBounds(previewActor, origin, extent);
		if (!previewComp && extent.z > 150.0f)
			origin.z = StageZ;
		const float aabbRadius = std::sqrt(extent.x * extent.x + extent.y * extent.y + extent.z * extent.z);
		const float radius = std::max(15.0f, (tightBounds && sphereRadius > 1.0f) ? sphereRadius : aabbRadius);
		const float safeZoom = zoom > 0.05f ? zoom : 1.0f;
		const float scale = !previewComp ? 0.37f : (tightBounds ? 0.88f : 0.55f);
		const float halfTan = std::tan(16.0f * (3.14159265f / 180.0f)); // tan(32 deg / 2)
		const float dist = (radius / halfTan) * scale * safeZoom;

		if (uint8_t* capActor = resolveValidActor(captureActor))
			teleportActor(capActor, { origin.x, origin.y - dist, origin.z }, { 0.0f, 90.0f, 0.0f });
		auto placeLight = [&](size_t idx, const FVector& pos, float irradiance) {
			uint8_t* actor = resolveValidActor(lightActors[idx]);
			uint8_t* comp = lightComps[idx];
			if (!actor || !comp)
				return;
			teleportActor(actor, pos, { 0.0f, 0.0f, 0.0f });
			const float dx = pos.x - origin.x, dy = pos.y - origin.y, dz = pos.z - origin.z;
			const float lightDistSq = std::max(100.0f, dx * dx + dy * dy + dz * dz);
			if (fnSetLightRadius)
			{
				alignas(16) struct { float r; uint8_t pad[28]; } p { dist * 4.0f, {} };
				callFn(comp, fnSetLightRadius, &p);
			}
			if (fnSetLightIntensity)
			{
				// UE4 Unitless PointLight inverse-squared irradiance at distance d_cm is (Intensity * 16) / d_cm^2.
				alignas(16) struct { float v; uint8_t pad[28]; } p { (lightDistSq / 16.0f) * irradiance, {} };
				callFn(comp, fnSetLightIntensity, &p);
			}
		};
		// Symmetric 4-light omnidirectional studio rig (RenderWare-style soft ambient + front-upper key, no pitch-black sides).
		placeLight(0, { origin.x, origin.y - dist * 0.85f, origin.z + dist * 0.55f }, 0.85f);               // front-upper key
		placeLight(1, { origin.x - dist * 0.90f, origin.y - dist * 0.35f, origin.z + dist * 0.10f }, 0.70f); // left side fill
		placeLight(2, { origin.x + dist * 0.90f, origin.y - dist * 0.35f, origin.z + dist * 0.10f }, 0.70f); // right side fill
		placeLight(3, { origin.x, origin.y - dist * 0.75f, origin.z - dist * 0.65f }, 0.55f);               // lower-front bounce fill

		uint8_t buf[64] {};
		callFn(captureComp, fnClearShowOnly, buf);
		if (!showWholeActor && previewComp && fnShowOnlyComp)
		{
			alignas(16) struct { uint8_t* comp; uint8_t pad[32]; } sc_p { previewComp, {} };
			callFn(captureComp, fnShowOnlyComp, &sc_p);
		}
		else
		{
			alignas(16) struct { uint8_t* actor; uint8_t includeChildren; uint8_t pad[31]; } sp { previewActor, 1, {} };
			callFn(captureComp, fnShowOnlyActor, &sp);
		}
		for (const CachedObj& waObj : extraActors)
		{
			if (uint8_t* wa = resolveValidActor(waObj))
			{
				alignas(16) struct { uint8_t* actor; uint8_t includeChildren; uint8_t pad[31]; } sp { wa, 1, {} };
				callFn(captureComp, fnShowOnlyActor, &sp);
			}
		}

		static std::vector<uint32_t> colorPx, alphaPx, outPx;
		colorPx.clear();
		alphaPx.clear();

		*reinterpret_cast<void**>(captureComp + 0x2C8) = rt;
		*reinterpret_cast<uint8_t*>(captureComp + 0x1F9) = 2; // SCS_FinalColorLDR
		callFn(captureComp, fnCaptureScene, buf);
		readRtPixels(rt, colorPx, false);

		*reinterpret_cast<uint8_t*>(captureComp + 0x1F9) = 0; // SCS_SceneColorHDR (InvOpacity in A)
		callFn(captureComp, fnCaptureScene, buf);
		readRtPixels(rt, alphaPx, false);

		*reinterpret_cast<void**>(captureComp + 0x2C8) = nullptr;
		callFn(captureComp, fnClearShowOnly, buf);
		destroyActor(previewActorObj);
		for (CachedObj& wa : extraActors)
			destroyActor(wa);

		colorCount = colorPx.size();
		alphaCount = alphaPx.size();
		const size_t n = size_t(texW) * size_t(texH);
		if (colorPx.size() == n && alphaPx.size() == n)
		{
			outPx.resize(n);
			for (size_t i = 0; i < n; ++i)
			{
				const uint32_t invA = (alphaPx[i] >> 24) & 0xFFu;
				const uint32_t a = 255u - invA;
				outPx[i] = (colorPx[i] & 0x00FFFFFFu) | (a << 24);
			}
			// Allocate a fresh UTexture2D and upload once before exposing it via RwTexture,
			// never calling UTexture::UpdateResource on a texture already in-flight on RenderThread.
			if (uint8_t* newTex = materials::createBgTexture(texW, texH))
			{
				materials::updateBgTexture(newTex, texW, texH, outPx.data());
				char texName[40];
				std::snprintf(texName, sizeof(texName), "sampde_preview_%u_%p", slotId, static_cast<void*>(newTex));
				if (void* newRwTex = game::createRwTexture(newTex, texName))
				{
					CachedObj cachedTex = makeCachedObj(newTex);
					setRootSetInternal(cachedTex, true);
					freeSlotTex(sc);
					sc.tex = cachedTex;
					sc.rwTex = newRwTex;
					sc.texW = texW;
					sc.texH = texH;
					updated = true;
				}
				else
				{
					failReason = "create_rwtex_failed";
				}
			}
			else
			{
				failReason = "create_tex_failed";
			}
		}
		else
		{
			failReason = "readback_mismatch";
		}
		log("preview: model=%u orig=(%.1f,%.1f,%.1f) ext=(%.1f,%.1f,%.1f) sr=%.1f d=%.1f c=%zu a=%zu",
			model, origin.x, origin.y, origin.z, extent.x, extent.y, extent.z, sphereRadius, dist, colorPx.size(), alphaPx.size());
	}

	if (updated)
	{
		sc.valid = true;
		sc.retryAfterMs = 0;
		sc.failCount = 0;
		sc.permanentlyFailed = false;
	}
	else
	{
		freeSlotTex(sc);
		sc.valid = false;
		if (sc.failCount == 0)
			log("preview: slot=%u model=%u failed (%s, actor=%p valid=%d rt=%p c=%zu a=%zu)",
				slotId, model, failReason ? failReason : "unknown", previewActor, actorValid ? 1 : 0, rt, colorCount, alphaCount);
		if (sc.failCount < MaxTransientRetries)
		{
			sc.retryAfterMs = GetTickCount64() + TransientRetryBackoffMs[sc.failCount];
			++sc.failCount;
		}
		else
		{
			sc.permanentlyFailed = true;
			sc.retryAfterMs = 0;
		}
	}
	sc.model = model;
	sc.rotX = rotX, sc.rotY = rotY, sc.rotZ = rotZ, sc.zoom = zoom;
	sc.col1 = col1, sc.col2 = col2;
	sc.texW = texW, sc.texH = texH;
	return sc.rwTex;
}
}
