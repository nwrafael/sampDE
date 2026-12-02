#include "custom_models.hpp"

#include "log.hpp"
#include "memory.hpp"
#include "world_rules.hpp"

#include <safetyhook.hpp>

#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#include <vector>

namespace sampde::custom_models
{
namespace
{
	constexpr uint32_t SidecarMagic = 0x54444D53; // "SMDT"
	constexpr uint32_t SidecarVersion = 1;
	constexpr int32_t MaxModelId = 20000;
	constexpr int32_t BaseSpecialStart = 18631;
	constexpr int32_t BaseSpecialCount = 288; // 18631..18918 in vanilla GTASA_ModelData
	constexpr int32_t RelocatedSpecialStart = 20000;
	constexpr int32_t NewEntriesCount = RelocatedSpecialStart + BaseSpecialCount; // 20288
	constexpr size_t ModelDataStride = 0xA0;
	constexpr int32_t AtomicStoreCap = 14020;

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
		uint8_t kind; // 0=objs, 1=anim, 2=peds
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

	struct FStringView
	{
		const wchar_t* data;
		int32_t len;
		uint8_t isWide;
	};

	struct RwMemoryDesc
	{
		uint32_t size;
		uint32_t pad;
		const uint8_t* ptr;
	};

	struct RwStreamMem
	{
		const RwMemoryDesc* mem;
		void* fp;
		int32_t type;
		int32_t pos;
		uint8_t ownFlag;
		uint8_t pad[7];
	};
	static_assert(sizeof(RwStreamMem) == 0x20);

	std::vector<uint8_t> sidecarBytes;
	std::vector<SidecarModel> sidecarModels;
	std::vector<std::array<uint8_t, 0x60>> atomicOverflow;
	std::vector<std::array<uint8_t, 0x70>> clumpOverflow;
	std::vector<std::array<uint8_t, 0x98>> pedOverflow;
	std::vector<std::array<uint8_t, 0x38>> colOverflow(2048);
	size_t colOverflowUsed = 0;
	bool allocatingCustomCol = false;
	bool modelInfosRegistered = false;
	bool modelDataPatched = false;
	bool hooksReady = false;
	world::DrawDistanceOverrides drawDistanceOverrides;

	SafetyHookInline loadLevelHook, colNewHook, colDelHook, poolsInitHook;
	void (*colRemoveVolumes)(uint8_t* col) = nullptr;

	struct EntryInfoPool
	{
		uint8_t* objects;
		int8_t* flags;
		int32_t size;
		int32_t top;
	};
	EntryInfoPool** entryInfoPool = nullptr;

	int32_t* atomicStoreCount = nullptr;
	uint8_t* atomicStoreArray = nullptr;
	uint8_t* clumpStoreArray = nullptr;
	uint8_t* pedStoreArray = nullptr;
	uint8_t* pedColModel = nullptr;
	uint8_t** modelInfoPtrs = nullptr;
	uint8_t** sanAndreasInterface = nullptr;

	uint32_t (*getUppercaseKey)(const char* str) = nullptr;
	void (*setAtomicModelInfoFlags)(uint8_t* mi, uint32_t flags) = nullptr;
	void (*loadCollisionFileMem)(const uint8_t* buf, int32_t size, uint8_t colId) = nullptr;
	void (*loadAnimFile)(RwStreamMem* stream, bool loadCompressed, const char* name) = nullptr;
	void* (*fmemoryRealloc)(void* ptr, size_t newSize, uint32_t alignment) = nullptr;
	void (*fnameInit)(uint64_t* out, const FStringView* view, int32_t findType, int32_t number) = nullptr;
	int32_t (*fnameNumber)(const wchar_t* str, int32_t* inOutLen) = nullptr;

	bool icontains(const char* haystack, const char* needle)
	{
		if (!haystack || !needle)
			return false;
		const size_t nlen = std::strlen(needle);
		for (const char* p = haystack; *p; ++p)
		{
			size_t i = 0;
			while (i < nlen && p[i] && std::tolower(uint8_t(p[i])) == std::tolower(uint8_t(needle[i])))
				++i;
			if (i == nlen)
				return true;
		}
		return false;
	}

	std::wstring toWideAscii(const char* s)
	{
		std::wstring out;
		if (!s)
			return out;
		out.reserve(std::strlen(s));
		for (const char* p = s; *p; ++p)
			out.push_back(wchar_t(uint8_t(*p)));
		return out;
	}

	uint64_t makeFName(const wchar_t* s)
	{
		if (!fnameInit || !fnameNumber || !s)
			return 0;
		FStringView view { s, int32_t(std::wcslen(s)), 0 };
		for (int32_t i = 0; i < view.len; ++i)
		{
			if (s[i] > 127)
			{
				view.isWide = 1;
				break;
			}
		}
		const int32_t num = fnameNumber(s, &view.len);
		uint64_t fn = 0;
		fnameInit(&fn, &view, 1, num);
		return fn;
	}

	void setFString(uint8_t* dst, const wchar_t* s)
	{
		const int32_t len = s ? int32_t(std::wcslen(s)) : 0;
		const int32_t num = len + 1;
		wchar_t* buf = static_cast<wchar_t*>(fmemoryRealloc(nullptr, size_t(num) * sizeof(wchar_t), 2));
		if (len > 0)
			std::memcpy(buf, s, size_t(len) * sizeof(wchar_t));
		buf[len] = L'\0';
		*reinterpret_cast<wchar_t**>(dst + 0x00) = buf;
		*reinterpret_cast<int32_t*>(dst + 0x08) = num;
		*reinterpret_cast<int32_t*>(dst + 0x0C) = num;
	}

	std::filesystem::path findSidecarPath()
	{
		wchar_t exePath[MAX_PATH] {};
		if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0)
		{
			const auto p = std::filesystem::path(exePath).parent_path() / ".." / ".." / "Content" / "Paks" / "~mods" / "sampde_models.dat";
			if (std::filesystem::exists(p))
				return p;
		}
		return {};
	}

	bool loadSidecar()
	{
		const auto path = findSidecarPath();
		if (path.empty())
		{
			log("custom_models: sampde_models.dat not found in ~mods; custom models disabled");
			return false;
		}
		std::ifstream f(path, std::ios::binary | std::ios::ate);
		if (!f)
		{
			log("custom_models: failed to open %ls", path.c_str());
			return false;
		}
		const auto sz = size_t(f.tellg());
		if (sz < sizeof(SidecarHeader))
			return false;
		sidecarBytes.resize(sz);
		f.seekg(0);
		f.read(reinterpret_cast<char*>(sidecarBytes.data()), std::streamsize(sz));

		const auto* hdr = reinterpret_cast<const SidecarHeader*>(sidecarBytes.data());
		if (hdr->magic != SidecarMagic || hdr->version != SidecarVersion)
		{
			log("custom_models: invalid sidecar header");
			sidecarBytes.clear();
			return false;
		}
		const size_t modelsOff = sizeof(SidecarHeader);
		const size_t animsOff = modelsOff + size_t(hdr->modelCount) * sizeof(SidecarModel);
		if (animsOff + size_t(hdr->animCount) * sizeof(SidecarAnim) > sz || hdr->colOffset + hdr->colSize > sz)
		{
			sidecarBytes.clear();
			return false;
		}
		sidecarModels.resize(hdr->modelCount);
		if (hdr->modelCount > 0)
			std::memcpy(sidecarModels.data(), sidecarBytes.data() + modelsOff, size_t(hdr->modelCount) * sizeof(SidecarModel));
		log("custom_models: loaded %ls (%zu models, %u anims, col=%llu B)", path.c_str(), sidecarModels.size(),
			hdr->animCount, static_cast<unsigned long long>(hdr->colSize));
		return true;
	}

	void registerModelInfos()
	{
		if (modelInfosRegistered || sidecarModels.empty() || !modelInfoPtrs || !atomicStoreArray || !getUppercaseKey)
			return;
		if (!modelInfoPtrs[1775])
			return; // Base GTA.DAT not loaded yet.
		modelInfosRegistered = true;

		size_t nAtomics = 0, nClumps = 0, nPeds = 0;
		for (const auto& m : sidecarModels)
		{
			if (m.id < 0 || m.id >= MaxModelId || (modelInfoPtrs[m.id] && m.kind != 2))
				continue;
			if (m.kind == 1)
				++nClumps;
			else if (m.kind == 2)
				++nPeds;
			else
				++nAtomics;
		}
		atomicOverflow.reserve(nAtomics);
		clumpOverflow.reserve(nClumps);
		pedOverflow.reserve(nPeds);

		uint8_t* refPed = modelInfoPtrs[280] ? modelInfoPtrs[280] : modelInfoPtrs[1];

		int regAtomics = 0, regClumps = 0, regPeds = 0, skipped = 0;
		for (const auto& m : sidecarModels)
		{
			if (m.id < 0 || m.id >= MaxModelId)
				continue;
			if (modelInfoPtrs[m.id] && m.kind != 2)
			{
				++skipped;
				continue;
			}
			uint8_t* mi = nullptr;
			if (m.kind == 1 && clumpStoreArray)
			{
				auto& slot = clumpOverflow.emplace_back();
				slot.fill(0);
				std::memcpy(slot.data(), clumpStoreArray, sizeof(void*));
				mi = slot.data();
				auto* vtbl = *reinterpret_cast<void***>(mi);
				reinterpret_cast<void (*)(uint8_t*)>(vtbl[0x40 / sizeof(void*)])(mi); // Init
				if (m.animName[0])
					reinterpret_cast<void (*)(uint8_t*, const char*)>(vtbl[0x68 / sizeof(void*)])(mi, m.animName); // SetAnimFile
				++regClumps;
			}
			else if (m.kind == 2 && (pedStoreArray || refPed))
			{
				auto& slot = pedOverflow.emplace_back();
				slot.fill(0);
				std::memcpy(slot.data(), pedStoreArray ? pedStoreArray : refPed, sizeof(void*));
				mi = slot.data();
				auto* vtbl = *reinterpret_cast<void***>(mi);
				reinterpret_cast<void (*)(uint8_t*)>(vtbl[0x40 / sizeof(void*)])(mi); // Init
				if (refPed)
				{
					std::memcpy(mi + 0x70, refPed + 0x70, 0x98 - 0x70); // animGroup, pedType, radio, driveMask
					*reinterpret_cast<void**>(mi + 0x80) = nullptr;     // m_pHitColModel (never alias refPed's pointer)
				}
				if (pedColModel)
					*reinterpret_cast<void**>(mi + 0x30) = pedColModel;
				else if (refPed)
					*reinterpret_cast<void**>(mi + 0x30) = *reinterpret_cast<void**>(refPed + 0x30);
				++regPeds;
			}
			else
			{
				auto& slot = atomicOverflow.emplace_back();
				slot.fill(0);
				std::memcpy(slot.data(), atomicStoreArray, sizeof(void*));
				mi = slot.data();
				auto* vtbl = *reinterpret_cast<void***>(mi);
				reinterpret_cast<void (*)(uint8_t*)>(vtbl[0x40 / sizeof(void*)])(mi); // Init
				if (setAtomicModelInfoFlags)
					setAtomicModelInfoFlags(mi, m.ideFlags);
				++regAtomics;
			}

			*reinterpret_cast<float*>(mi + 0x38) = m.drawDist;
			*reinterpret_cast<uint32_t*>(mi + 0x08) = getUppercaseKey(m.name);
			char* dstName = reinterpret_cast<char*>(mi + 0x0C);
			const size_t n = std::min<size_t>(std::strlen(m.name), 21);
			std::memcpy(dstName, m.name, n);
			dstName[n] = '\0';
			modelInfoPtrs[m.id] = mi;
		}

		const auto* hdr = reinterpret_cast<const SidecarHeader*>(sidecarBytes.data());
		if (loadCollisionFileMem && hdr->colSize > 0)
		{
			allocatingCustomCol = true;
			loadCollisionFileMem(sidecarBytes.data() + hdr->colOffset, int32_t(hdr->colSize), 0);
			allocatingCustomCol = false;
		}

		int animsLoaded = 0;
		if (loadAnimFile && hdr->animCount > 0)
		{
			const auto* anims = reinterpret_cast<const SidecarAnim*>(
				sidecarBytes.data() + sizeof(SidecarHeader) + size_t(hdr->modelCount) * sizeof(SidecarModel));
			for (uint32_t i = 0; i < hdr->animCount; ++i)
			{
				if (anims[i].offset + anims[i].size > sidecarBytes.size())
					continue;
				RwMemoryDesc desc { uint32_t(anims[i].size), 0, sidecarBytes.data() + anims[i].offset };
				RwStreamMem stream { &desc, nullptr, 3, 0, 0, {} };
				loadAnimFile(&stream, true, nullptr);
				++animsLoaded;
			}
			for (size_t i = 0; i < clumpOverflow.size(); ++i)
			{
				uint8_t* mi = clumpOverflow[i].data();
				auto* vtbl = *reinterpret_cast<void***>(mi);
				reinterpret_cast<void (*)(uint8_t*)>(vtbl[0x70 / sizeof(void*)])(mi); // ConvertAnimFileIndex
			}
		}

		int withCol = 0;
		for (const auto& m : sidecarModels)
			if (m.id >= 0 && m.id < MaxModelId && modelInfoPtrs[m.id] && *reinterpret_cast<void**>(modelInfoPtrs[m.id] + 0x30))
				++withCol;

		log("custom_models: registered atomic=%d clump=%d ped=%d skipped=%d withCol=%d anims=%d (atomicStore=%d)",
			regAtomics, regClumps, regPeds, skipped, withCol, animsLoaded,
			atomicStoreCount ? *atomicStoreCount : -1);
	}

	void patchModelData()
	{
		if (modelDataPatched || sidecarModels.empty() || !sanAndreasInterface || !*sanAndreasInterface || !fmemoryRealloc || !fnameInit)
			return;
		uint8_t* modelData = *reinterpret_cast<uint8_t**>(*sanAndreasInterface + 0x170);
		if (!modelData)
			return;

		uint8_t* entries = *reinterpret_cast<uint8_t**>(modelData + 0x30);
		const int32_t count = *reinterpret_cast<int32_t*>(modelData + 0x38);
		if (!entries || count < BaseSpecialStart + BaseSpecialCount)
			return;
		if (count >= NewEntriesCount)
		{
			modelDataPatched = true;
			return;
		}
		modelDataPatched = true;

		uint8_t* grown = static_cast<uint8_t*>(fmemoryRealloc(entries, size_t(NewEntriesCount) * ModelDataStride, 16));
		if (!grown)
			return;

		// Preserve DE's trailing 18631..18918 special cutscene models (truth, cesar, etc. for skins 290..299).
		std::memcpy(grown + size_t(RelocatedSpecialStart) * ModelDataStride,
			grown + size_t(BaseSpecialStart) * ModelDataStride, size_t(BaseSpecialCount) * ModelDataStride);
		std::memset(grown + size_t(BaseSpecialStart) * ModelDataStride, 0,
			size_t(RelocatedSpecialStart - BaseSpecialStart) * ModelDataStride);

		*reinterpret_cast<uint8_t**>(modelData + 0x30) = grown;
		*reinterpret_cast<int32_t*>(modelData + 0x38) = NewEntriesCount;
		*reinterpret_cast<int32_t*>(modelData + 0x3C) = NewEntriesCount;

		// Reference ped frames (model 280 = lapd1) for 300..311 skeletal bone mapping.
		const uint8_t* refEntry = grown + 280 * ModelDataStride;
		const uint8_t* refFramesData = *reinterpret_cast<const uint8_t* const*>(refEntry + 0x88);
		const int32_t refFramesNum = *reinterpret_cast<const int32_t*>(refEntry + 0x90);

		int populated = 0;
		for (const auto& m : sidecarModels)
		{
			if (m.id < 0 || m.id >= MaxModelId)
				continue;
			uint8_t* e = grown + size_t(m.id) * ModelDataStride;
			std::memset(e, 0, ModelDataStride);
			const std::wstring wname = toWideAscii(m.name);
			const std::wstring wpath = toWideAscii(m.ueAssetPath);
			setFString(e + 0x00, wname.c_str());
			*reinterpret_cast<int32_t*>(e + 0x10) = m.id;
			*reinterpret_cast<int32_t*>(e + 0x18) = -1; // asset FWeakObjectPtr::ObjectIndex
			*reinterpret_cast<uint64_t*>(e + 0x28) = makeFName(wpath.c_str());
			*reinterpret_cast<int32_t*>(e + 0x40) = -1; // blueprint FWeakObjectPtr::ObjectIndex
			if (m.kind == 2 && refFramesData && refFramesNum > 0)
			{
				const size_t bytes = size_t(refFramesNum) * 0x20;
				void* copy = fmemoryRealloc(nullptr, bytes, 16);
				std::memcpy(copy, refFramesData, bytes);
				*reinterpret_cast<void**>(e + 0x88) = copy;
				*reinterpret_cast<int32_t*>(e + 0x90) = refFramesNum;
				*reinterpret_cast<int32_t*>(e + 0x94) = refFramesNum;
			}
			++populated;
		}
		log("custom_models: patched UGTAModelData (%d -> %d entries, relocated %d specials, populated %d)",
			count, NewEntriesCount, BaseSpecialCount, populated);
	}

	void* hookColNew(size_t sz)
	{
		if (allocatingCustomCol && colOverflowUsed < colOverflow.size())
		{
			auto& slot = colOverflow[colOverflowUsed++];
			slot.fill(0);
			return slot.data();
		}
		return colNewHook.call<void*>(sz);
	}

	void hookColDel(uint8_t* ptr)
	{
		if (!colOverflow.empty())
		{
			const auto* base = reinterpret_cast<const uint8_t*>(colOverflow.data());
			const auto* end = base + colOverflow.size() * sizeof(colOverflow[0]);
			if (ptr >= base && ptr < end)
			{
				if (colRemoveVolumes)
					colRemoveVolumes(ptr);
				return;
			}
		}
		colDelHook.call(ptr);
	}

	void hookLoadLevel(const char* path)
	{
		loadLevelHook.call(path);
		if (icontains(path, "gta.dat"))
			ensureRegistered();
	}

	void hookPoolsInit()
	{
		poolsInitHook.call();
		if (entryInfoPool && *entryInfoPool && fmemoryRealloc)
		{
			EntryInfoPool* p = *entryInfoPool;
			constexpr int32_t NewSize = 8192; // DE defaults to 600; expand for SA-MP object density
			if (p->size < NewSize)
			{
				auto* objs = static_cast<uint8_t*>(fmemoryRealloc(p->objects, size_t(NewSize) * 40, 16));
				auto* flags = static_cast<int8_t*>(fmemoryRealloc(p->flags, size_t(NewSize), 16));
				if (objs && flags)
				{
					std::memset(flags + p->size, -128, size_t(NewSize - p->size));
					p->objects = objs;
					p->flags = flags;
					p->size = NewSize;
					p->top = -1;
					log("custom_models: expanded EntryInfoNode pool -> %d", NewSize);
				}
			}
		}
	}
}

void init()
{
	if (hooksReady)
		return;
	hooksReady = true;

	if (!loadSidecar())
		return;

	auto* loadLevelFn = mem::find(
		"48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 55 41 54 41 55 41 56 41 57 48 8D 6C 24 C9 48 81 EC 00 01 00 00 48 8B 05 ? ? ? ? 48 33 C4 48 89 45 17");
	auto* addAtomicFn = mem::find("48 89 5C 24 08 57 48 83 EC 20 48 63 15 ? ? ? ? 48 8D 05 ? ? ? ?");
	auto* loadClumpFn = mem::find(
		"4C 8B DC 48 81 EC A8 00 00 00 48 8B 05 ? ? ? ? 48 33 C4 48 89 84 24 90 00 00 00 8B 05 ? ? ? ?");
	auto* loadPedFn = mem::find(
		"48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 55 41 56 41 57 48 8D AC 24 40 FF FF FF 48 81 EC C0 01 00 00 48 8B 05 ? ? ? ? 48 33 C4 48 89 85 B8 00 00 00");

	getUppercaseKey = reinterpret_cast<decltype(getUppercaseKey)>(
		mem::find("48 89 5C 24 20 55 56 57 48 8B EC 48 83 EC 40 0F B6 01"));
	setAtomicModelInfoFlags = reinterpret_cast<decltype(setAtomicModelInfoFlags)>(mem::find("44 0F B7 49 2A 4C 8B D1"));
	loadCollisionFileMem = reinterpret_cast<decltype(loadCollisionFileMem)>(
		mem::find("4C 8B DC 55 41 54 41 56 41 57 49 8D AB 28 FF FF FF"));
	loadAnimFile = reinterpret_cast<decltype(loadAnimFile)>(
		mem::find("40 55 53 57 48 8D AC 24 00 FE FF FF"));
	sanAndreasInterface = reinterpret_cast<uint8_t**>(mem::global("48 8B 05 ? ? ? ? 45 33 F6 48 8B 88 70 01 00 00", 3));
	fmemoryRealloc = reinterpret_cast<decltype(fmemoryRealloc)>(
		mem::find("48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B F1 49 8B D8 48 8B 0D ? ? ? ? 48 8B FA 48 85 C9 75 0C E8 ? ? ? ? 48 8B 0D ? ? ? ? 48 8B 01 44 8B CB"));
	fnameInit = reinterpret_cast<decltype(fnameInit)>(
		mem::find("48 89 5C 24 18 48 89 74 24 20 55 57 41 57 48 8D AC 24 60 FC FF FF"));
	fnameNumber = reinterpret_cast<decltype(fnameNumber)>(mem::find("48 89 5C 24 08 48 89 7C 24 10 4C 63 1A"));

	if (addAtomicFn)
	{
		atomicStoreCount = reinterpret_cast<int32_t*>(mem::rip(addAtomicFn + 0x0D));
		atomicStoreArray = mem::rip(addAtomicFn + 0x14);
		modelInfoPtrs = reinterpret_cast<uint8_t**>(mem::rip(addAtomicFn + 0x3A));
	}
	if (loadClumpFn)
		clumpStoreArray = mem::rip(loadClumpFn + 0xB7);
	if (loadPedFn)
	{
		pedStoreArray = mem::rip(loadPedFn + 0xCE);
		pedColModel = mem::rip(loadPedFn + 0x13E);
	}
	auto* colNewFn = mem::find("40 53 48 83 EC 50 4C 8B 05 ? ? ? ? 32 C9 33 DB");
	auto* colDelFn = mem::find("40 53 48 83 EC 20 48 8B D9 E8 ? ? ? ? 4C 8B 05 ? ? ? ? 48 8B D3 48 B8 25 49 92 24 49 92 24 49");
	if (colNewFn)
		colNewHook = safetyhook::create_inline(colNewFn, hookColNew);
	if (colDelFn)
	{
		colRemoveVolumes = reinterpret_cast<decltype(colRemoveVolumes)>(mem::rip(colDelFn + 0x0A));
		colDelHook = safetyhook::create_inline(colDelFn, hookColDel);
	}
	if (loadLevelFn)
		loadLevelHook = safetyhook::create_inline(loadLevelFn, hookLoadLevel);
	auto* poolsInitFn = mem::find(
		"40 57 48 83 EC 20 48 8B 0D ? ? ? ? 48 85 C9 75 0C E8 ? ? ? ? 48 8B 0D ? ? ? ? 48 8B 01 45 33 C0 41 8D 50 20 FF 50 10 48 89 5C 24 30 48 8B F8 48 85 C0 0F 84 92 00 00 00");
	if (poolsInitFn)
	{
		entryInfoPool = reinterpret_cast<EntryInfoPool**>(mem::rip(poolsInitFn + 0x27B));
		poolsInitHook = safetyhook::create_inline(poolsInitFn, hookPoolsInit);
	}

	log("custom_models: init ll=%d mi=%p sai=%p realloc=%p fn=%p col=%p anim=%p clump=%p ped=%p",
		bool(loadLevelHook) ? 1 : 0, modelInfoPtrs, sanAndreasInterface, fmemoryRealloc, fnameInit,
		loadCollisionFileMem, loadAnimFile, clumpStoreArray, pedStoreArray);

	ensureRegistered();
}

void ensureRegistered()
{
	registerModelInfos();
	patchModelData();
}

bool isValidModel(int32_t model)
{
	if (model < 0 || model >= MaxModelId)
		return false;
	if (modelInfoPtrs)
		return modelInfoPtrs[model] != nullptr;
	return model <= 18630;
}

void ensureDrawDistance(int32_t model, float drawDist)
{
	if (drawDist <= 0.0f || model < 0 || model >= MaxModelId || !modelInfoPtrs)
		return;
	uint8_t* mi = modelInfoPtrs[model];
	if (!mi)
		return;
	auto* field = reinterpret_cast<float*>(mi + 0x38); // CBaseModelInfo::m_fDrawDistance
	*field = drawDistanceOverrides.apply(model, *field, drawDist);
}

void restoreDrawDistances()
{
	if (!modelInfoPtrs)
		return;
	drawDistanceOverrides.restoreAll([](int32_t model, float orig) {
		if (model >= 0 && model < MaxModelId && modelInfoPtrs[model])
			*reinterpret_cast<float*>(modelInfoPtrs[model] + 0x38) = orig;
	});
}

const uint8_t* modelInfo(uint32_t model, size_t* maxSize)
{
	if (model >= uint32_t(MaxModelId) || !modelInfoPtrs)
		return nullptr;
	const uint8_t* mi = modelInfoPtrs[model];
	if (!mi)
		return nullptr;
	if (maxSize)
	{
		auto inVec = [&](const auto& vec, size_t stride) {
			if (vec.empty())
				return false;
			const auto* start = vec.front().data();
			const auto* end = start + vec.size() * stride;
			return mi >= start && mi < end;
		};
		if (inVec(atomicOverflow, 0x60))
			*maxSize = 0x60;
		else if (inVec(clumpOverflow, 0x70))
			*maxSize = 0x70;
		else if (inVec(pedOverflow, 0x98))
			*maxSize = 0x98;
		else
			*maxSize = 256;
	}
	return mi;
}

const uint8_t* colModel(uint32_t model, size_t* maxSize)
{
	const uint8_t* mi = modelInfo(model);
	if (!mi)
		return nullptr;
	const uint8_t* col = *reinterpret_cast<const uint8_t* const*>(mi + 0x30);
	if (col && maxSize)
		*maxSize = 0x38;
	return col;
}
}
