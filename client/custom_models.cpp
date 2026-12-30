#include "custom_models.hpp"

#include "dangling_vanilla_models.hpp"
#include "log.hpp"
#include "memory.hpp"

#include <safetyhook.hpp>

#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <unordered_set>
#include <vector>

namespace sampde::custom_models
{
namespace
{
	constexpr int32_t MaxModelId = 20000;
	constexpr int32_t BaseSpecialCount = 288; // 18631..18918 in vanilla GTASA_ModelData
	constexpr int32_t RelocatedSpecialStart = 20000;
	constexpr int32_t NewEntriesCount = RelocatedSpecialStart + BaseSpecialCount; // 20288
	constexpr size_t ModelDataStride = 0xA0;
	constexpr int32_t AtomicStoreCap = 14020;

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
	std::vector<uint8_t> vanillaFallbackBytes;
	std::vector<SidecarModel> vanillaFallbackModels;
	std::vector<std::array<uint8_t, 0x60>> atomicOverflow;
	std::vector<std::array<uint8_t, 0x60>> shadowAtomicOverflow;
	std::vector<std::array<uint8_t, 0x70>> clumpOverflow;
	std::vector<std::array<uint8_t, 0x98>> pedOverflow;
	std::deque<std::array<uint8_t, 0x38>> colOverflow;
	std::unordered_set<const uint8_t*> colOverflowPtrs;
	std::vector<uint8_t*> colFreeList;
	size_t colOverflowUsed = 0;
	std::array<uint16_t, BaseSpecialStart> objectShadowMap {};
	bool allocatingCustomCol = false;
	bool modelInfosRegistered = false;
	bool vanillaFallbackColRegistered = false;
	bool modelDataPatched = false;
	bool vanillaModelsPatched = false;
	bool objectShadowsRegistered = false;
	bool hooksReady = false;

	struct VanillaAssetFix
	{
		int32_t id;
		const wchar_t* path;
	};

	// 67 relocated vanilla GTASA_ModelData entries (53 Foliage_Copy/ -> Foliage/Originals/,
	// 6 LA/LAHills/ -> Country/countryE/, 8 individual moves) + 2 unlinked existing meshes
	// (2895 fun_flower_law, 17946 Carter_GROUND) + 1 broken ped skin (288 dsher -> SK_lapdm1),
	// verified against GTASA_ModelData.uexp & pakchunk0.
	constexpr VanillaAssetFix kVanillaAssetFixes[] = {
		{ 288, L"/Game/SanAndreas/Characters/Peds/SK_lapdm1.SK_lapdm1" },
		{ 2895, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_fun_flower_law.SM_fun_flower_law" },
		{ 4334, L"/Game/SanAndreas/Environment/Seabed/SM_sbvgseseafloor03.SM_sbvgseseafloor03" },
		{ 6947, L"/Game/SanAndreas/Environment/Vegas/vegasN/Buildings/SM_vgnmall258.SM_vgnmall258" },
		{ 6969, L"/Game/SanAndreas/Environment/Vegas/vegasN/SM_vgnsqrefnce3.SM_vgnsqrefnce3" },
		{ 9438, L"/Game/SanAndreas/Environment/SA/SFn/SM_sbedsfn1_sfn.SM_sbedsfn1_sfn" },
		{ 9588, L"/Game/SanAndreas/Environment/SA/SFw/SM_freightbox_insfw.SM_freightbox_insfw" },
		{ 10397, L"/Game/SanAndreas/Environment/Props/SM_hc_stadlight1_sfs.SM_hc_stadlight1_sfs" },
		{ 11498, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp2_27.SM_des_rockgp2_27" },
		{ 11500, L"/Game/SanAndreas/Environment/Foliage/SM_des_skelsignbush_.SM_des_skelsignbush_" },
		{ 11556, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_adrocks.SM_des_adrocks" },
		{ 12823, L"/Game/SanAndreas/Environment/Country/countryE/SM_cunteground02.SM_cunteground02" },
		{ 12870, L"/Game/SanAndreas/Environment/Country/countryE/SM_ce_grndpalcst06.SM_ce_grndpalcst06" },
		{ 13122, L"/Game/SanAndreas/Environment/Country/countryE/SM_ce_grndpalcst01.SM_ce_grndpalcst01" },
		{ 13144, L"/Game/SanAndreas/Environment/Country/countryE/SM_cunteground04.SM_cunteground04" },
		{ 13147, L"/Game/SanAndreas/Environment/Country/countryE/SM_cunteground09.SM_cunteground09" },
		{ 13175, L"/Game/SanAndreas/Environment/Country/countryE/SM_cunteground18.SM_cunteground18" },
		{ 16110, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp1_01.SM_des_rockgp1_01" },
		{ 16111, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp1_02.SM_des_rockgp1_02" },
		{ 16112, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockfl1_.SM_des_rockfl1_" },
		{ 16113, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp2_03.SM_des_rockgp2_03" },
		{ 16114, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp2_.SM_des_rockgp2_" },
		{ 16115, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp1_03.SM_des_rockgp1_03" },
		{ 16116, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp2_04.SM_des_rockgp2_04" },
		{ 16117, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp1_04.SM_des_rockgp1_04" },
		{ 16118, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp2_05.SM_des_rockgp2_05" },
		{ 16119, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp2_06.SM_des_rockgp2_06" },
		{ 16120, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp2_07.SM_des_rockgp2_07" },
		{ 16121, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp2_09.SM_des_rockgp2_09" },
		{ 16122, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp2_11.SM_des_rockgp2_11" },
		{ 16123, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp2_13.SM_des_rockgp2_13" },
		{ 16124, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp1_06.SM_des_rockgp1_06" },
		{ 16125, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp1_07.SM_des_rockgp1_07" },
		{ 16126, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp2_15.SM_des_rockgp2_15" },
		{ 16127, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp1_08.SM_des_rockgp1_08" },
		{ 16128, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp1_09.SM_des_rockgp1_09" },
		{ 16129, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp1_12.SM_des_rockgp1_12" },
		{ 16130, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp2_16.SM_des_rockgp2_16" },
		{ 16131, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp2_17.SM_des_rockgp2_17" },
		{ 16133, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp2_18.SM_des_rockgp2_18" },
		{ 16134, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockfl1_01.SM_des_rockfl1_01" },
		{ 16139, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp2_19.SM_des_rockgp2_19" },
		{ 16140, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp2_20.SM_des_rockgp2_20" },
		{ 16141, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp2_21.SM_des_rockgp2_21" },
		{ 16142, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp2_22.SM_des_rockgp2_22" },
		{ 16145, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp2_23.SM_des_rockgp2_23" },
		{ 16667, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp2_14.SM_des_rockgp2_14" },
		{ 16692, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_des_rockgp1_05.SM_des_rockgp1_05" },
		{ 17025, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_cunt_rockgp1_.SM_cunt_rockgp1_" },
		{ 17026, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_cunt_rockgp2_.SM_cunt_rockgp2_" },
		{ 17027, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_cunt_rockgp1_03.SM_cunt_rockgp1_03" },
		{ 17028, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_cunt_rockgp2_04.SM_cunt_rockgp2_04" },
		{ 17029, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_cunt_rockgp2_09.SM_cunt_rockgp2_09" },
		{ 17030, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_cunt_rockgp2_11.SM_cunt_rockgp2_11" },
		{ 17031, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_cunt_rockgp2_13.SM_cunt_rockgp2_13" },
		{ 17032, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_cunt_rockgp2_14.SM_cunt_rockgp2_14" },
		{ 17033, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_cunt_rockgp2_15.SM_cunt_rockgp2_15" },
		{ 17034, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_cunt_rockgp2_16.SM_cunt_rockgp2_16" },
		{ 17035, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_cunt_rockgp2_17.SM_cunt_rockgp2_17" },
		{ 17069, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_cunt_rockgp2_24.SM_cunt_rockgp2_24" },
		{ 17071, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_cunt_rockgp2_25.SM_cunt_rockgp2_25" },
		{ 17076, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_cunt_rockgp2_26.SM_cunt_rockgp2_26" },
		{ 17299, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_cunt_rockgp2_27.SM_cunt_rockgp2_27" },
		{ 17472, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_cunt_rocgxp2_04.SM_cunt_rocgxp2_04" },
		{ 17946, L"/Game/SanAndreas/Environment/LA/LAe/SM_carter_ground.SM_carter_ground" },
		{ 18225, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_cunt_rockgp2_18.SM_cunt_rockgp2_18" },
		{ 18226, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_cunt_rockgp2_19.SM_cunt_rockgp2_19" },
		{ 18227, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_cunt_rockgp2_20.SM_cunt_rockgp2_20" },
		{ 18228, L"/Game/SanAndreas/Environment/Foliage/Originals/SM_cunt_rockgp2_21.SM_cunt_rockgp2_21" },
		{ 18276, L"/Game/SanAndreas/Environment/Country/CountryS/SM_mtb2_barrier1.SM_mtb2_barrier1" },
	};

	uint8_t* streamingModelFlags = nullptr; // CStreaming::ms_aInfoForModel[0].flags (stride 16, bit 0x80 = disabled)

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

	std::wstring toWideAscii(const char* s, size_t maxLen = SIZE_MAX)
	{
		std::wstring out;
		if (!s)
			return out;
		size_t len = 0;
		while (len < maxLen && s[len])
			++len;
		out.reserve(len);
		for (size_t i = 0; i < len; ++i)
			out.push_back(wchar_t(uint8_t(s[i])));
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

	std::filesystem::path findSidecarPath(const wchar_t* filename)
	{
		wchar_t exePath[MAX_PATH] {};
		if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0)
		{
			const auto p = std::filesystem::path(exePath).parent_path() / ".." / ".." / "Content" / "Paks" / "~mods" / filename;
			if (std::filesystem::exists(p))
				return p;
		}
		return {};
	}

	bool loadSidecarFile(const std::filesystem::path& path, std::vector<uint8_t>& outBytes,
		std::vector<SidecarModel>& outModels, std::vector<SidecarAnim>* outAnims = nullptr)
	{
		std::ifstream f(path, std::ios::binary | std::ios::ate);
		if (!f)
		{
			log("custom_models: failed to open %ls", path.c_str());
			return false;
		}
		const auto pos = f.tellg();
		if (pos < 0)
			return false;
		const auto sz = size_t(pos);
		if (sz < sizeof(SidecarHeader))
			return false;
		outBytes.resize(sz);
		f.seekg(0);
		if (!f.read(reinterpret_cast<char*>(outBytes.data()), std::streamsize(sz)))
		{
			outBytes.clear();
			return false;
		}

		SidecarHeader hdr {};
		if (!validateSidecarBuffer(outBytes.data(), outBytes.size(), &hdr))
		{
			log("custom_models: invalid sidecar header in %ls", path.c_str());
			outBytes.clear();
			return false;
		}
		const size_t modelsOff = sizeof(SidecarHeader);
		outModels.resize(hdr.modelCount);
		if (hdr.modelCount > 0)
			std::memcpy(outModels.data(), outBytes.data() + modelsOff, size_t(hdr.modelCount) * sizeof(SidecarModel));
		if (outAnims)
		{
			const size_t animsOff = modelsOff + size_t(hdr.modelCount) * sizeof(SidecarModel);
			outAnims->resize(hdr.animCount);
			if (hdr.animCount > 0)
				std::memcpy(outAnims->data(), outBytes.data() + animsOff, size_t(hdr.animCount) * sizeof(SidecarAnim));
		}
		return true;
	}

	bool loadSidecar()
	{
		const auto path = findSidecarPath(L"sampde_models.dat");
		if (path.empty())
		{
			log("custom_models: sampde_models.dat not found in ~mods; custom models disabled");
			return false;
		}
		if (!loadSidecarFile(path, sidecarBytes, sidecarModels))
			return false;
		const auto* hdr = reinterpret_cast<const SidecarHeader*>(sidecarBytes.data());
		log("custom_models: loaded %ls (%zu models, %u anims, col=%llu B)", path.c_str(), sidecarModels.size(),
			hdr->animCount, static_cast<unsigned long long>(hdr->colSize));
		return true;
	}

	bool loadVanillaFallbackSidecar()
	{
		const auto path = findSidecarPath(L"sampde_vanilla_fallback.dat");
		if (path.empty())
			return false;
		if (!loadSidecarFile(path, vanillaFallbackBytes, vanillaFallbackModels))
			return false;
		const auto* hdr = reinterpret_cast<const SidecarHeader*>(vanillaFallbackBytes.data());
		log("custom_models: loaded %ls (%zu vanilla fallback models, col=%u B)", path.c_str(),
			vanillaFallbackModels.size(), static_cast<unsigned>(hdr->colSize));
		return true;
	}

	void registerModelInfos()
	{
		if (!modelInfoPtrs || !modelInfoPtrs[1775])
			return; // Base GTA.DAT not loaded yet.

		if (!modelInfosRegistered && !sidecarModels.empty() && atomicStoreArray && getUppercaseKey)
		{
			modelInfosRegistered = true;

			uint8_t* refPed = modelInfoPtrs[280] ? modelInfoPtrs[280] : modelInfoPtrs[1];

			size_t nAtomics = 0, nClumps = 0, nPeds = 0;
			for (const auto& m : sidecarModels)
			{
				if (m.id < 0 || m.id >= MaxModelId || (modelInfoPtrs[m.id] && m.kind != 2))
					continue;
				if (m.kind == 1 && clumpStoreArray)
					++nClumps;
				else if (m.kind == 2 && (pedStoreArray || refPed))
					++nPeds;
				else
					++nAtomics;
			}
			atomicOverflow.reserve(nAtomics);
			clumpOverflow.reserve(nClumps);
			pedOverflow.reserve(nPeds);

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
					{
						char animBuf[sizeof(m.animName) + 1] {};
						std::memcpy(animBuf, m.animName, sizeof(m.animName));
						reinterpret_cast<void (*)(uint8_t*, const char*)>(vtbl[0x68 / sizeof(void*)])(mi, animBuf); // SetAnimFile
					}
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

				char nameBuf[sizeof(m.name) + 1] {};
				std::memcpy(nameBuf, m.name, sizeof(m.name));
				*reinterpret_cast<float*>(mi + 0x38) = m.drawDist;
				*reinterpret_cast<uint32_t*>(mi + 0x08) = getUppercaseKey(nameBuf);
				char* dstName = reinterpret_cast<char*>(mi + 0x0C);
				const size_t n = std::min<size_t>(std::strlen(nameBuf), 21);
				std::memcpy(dstName, nameBuf, n);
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
					if (anims[i].offset > sidecarBytes.size() || anims[i].size > sidecarBytes.size() - anims[i].offset)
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

		// Optional classic-only COL3 registration for vanilla fallback models.
		// All 5,282 vanilla fallback models already have native CBaseModelInfo from DE's gta.dat,
		// so no synthetic atomicOverflow/clumpOverflow entries are created.
		if (!vanillaFallbackColRegistered && vanillaFallbackBytes.size() >= sizeof(SidecarHeader) && loadCollisionFileMem)
		{
			vanillaFallbackColRegistered = true;
			const auto* hdr = reinterpret_cast<const SidecarHeader*>(vanillaFallbackBytes.data());
			if (hdr->colSize > 0)
			{
				const size_t beforeCol = colOverflowUsed;
				allocatingCustomCol = true;
				loadCollisionFileMem(vanillaFallbackBytes.data() + hdr->colOffset, int32_t(hdr->colSize), 0);
				allocatingCustomCol = false;
				log("custom_models: registered vanilla fallback col3 (%zu new slots, pool=%zu/%zu)",
					colOverflowUsed - beforeCol, colOverflowUsed, colOverflow.size());
			}
		}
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
			if (void* oldName = *reinterpret_cast<void**>(e + 0x00))
				fmemoryRealloc(oldName, 0, 16);
			if (void* oldFrames = *reinterpret_cast<void**>(e + 0x88))
				fmemoryRealloc(oldFrames, 0, 16);
			std::memset(e, 0, ModelDataStride);
			const std::wstring wname = toWideAscii(m.name, sizeof(m.name));
			const std::wstring wpath = toWideAscii(m.ueAssetPath, sizeof(m.ueAssetPath));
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

	void patchVanillaModels()
	{
		if (vanillaModelsPatched || !sanAndreasInterface || !*sanAndreasInterface || !fnameInit || !fnameNumber)
			return;
		uint8_t* modelData = *reinterpret_cast<uint8_t**>(*sanAndreasInterface + 0x170);
		if (!modelData)
			return;
		uint8_t* entries = *reinterpret_cast<uint8_t**>(modelData + 0x30);
		const int32_t count = *reinterpret_cast<int32_t*>(modelData + 0x38);
		if (!entries || count < BaseSpecialStart + BaseSpecialCount)
			return;
		vanillaModelsPatched = true;

		std::array<bool, BaseSpecialStart> vanillaPatched {};
		size_t nativeRecovered = 0;
		size_t fallbackPatched = 0;
		size_t unblocked = 0;

		// Step 1: Apply native DE remastered relocated/unlinked meshes first.
		for (const auto& fix : kVanillaAssetFixes)
		{
			if (fix.id < 0 || fix.id >= BaseSpecialStart || fix.id >= count)
				continue;
			uint8_t* e = entries + size_t(fix.id) * ModelDataStride;
			*reinterpret_cast<int32_t*>(e + 0x18) = -1; // Asset FWeakObjectPtr::ObjectIndex
			*reinterpret_cast<int32_t*>(e + 0x1C) = 0;  // Asset FWeakObjectPtr::ObjectSerialNumber
			*reinterpret_cast<uint64_t*>(e + 0x28) = makeFName(fix.path);
			if (streamingModelFlags && (streamingModelFlags[size_t(fix.id) * 16] & 0x80u))
			{
				streamingModelFlags[size_t(fix.id) * 16] &= uint8_t(~0x80u);
				++unblocked;
			}
			vanillaPatched[size_t(fix.id)] = true;
			++nativeRecovered;
		}

		// Step 2: Apply optional classic vanilla fallback sidecar entries (only where not natively fixed).
		// Skip SidecarKindObjectShadow (kind == 3): those models (e.g. 1000..1193 vehicle upgrades, 3131 parachute)
		// must NEVER mutate GTASA_ModelData[m.id]; they receive dedicated shadow static slots in registerObjectShadows().
		for (const auto& m : vanillaFallbackModels)
		{
			if (m.kind == SidecarKindObjectShadow)
				continue;
			if (m.id < 0 || m.id >= BaseSpecialStart || m.id >= count)
				continue;
			if (vanillaPatched[size_t(m.id)] || m.ueAssetPath[0] == '\0')
				continue;
			uint8_t* e = entries + size_t(m.id) * ModelDataStride;
			*reinterpret_cast<int32_t*>(e + 0x18) = -1; // Asset FWeakObjectPtr::ObjectIndex
			*reinterpret_cast<int32_t*>(e + 0x1C) = 0;  // Asset FWeakObjectPtr::ObjectSerialNumber
			*reinterpret_cast<uint64_t*>(e + 0x28) = makeFName(toWideAscii(m.ueAssetPath, sizeof(m.ueAssetPath)).c_str());
			if (streamingModelFlags && (streamingModelFlags[size_t(m.id) * 16] & 0x80u))
			{
				streamingModelFlags[size_t(m.id) * 16] &= uint8_t(~0x80u);
				++unblocked;
			}
			vanillaPatched[size_t(m.id)] = true;
			++fallbackPatched;
		}

		// Step 3: Unlink remaining dangling vanilla entries not covered by native fixes or fallback sidecar.
		size_t unlinked = 0;
		for (uint16_t id : kDanglingVanillaModels)
		{
			if (id >= count)
				continue;
			if (id < BaseSpecialStart && vanillaPatched[id])
				continue;
			uint8_t* e = entries + size_t(id) * ModelDataStride;
			if (*reinterpret_cast<const uint32_t*>(e + 0x50) != 0) // Blueprint-backed: keep
				continue;
			if (*reinterpret_cast<const uint64_t*>(e + 0x28) != 0)
			{
				*reinterpret_cast<uint32_t*>(e + 0x28) = 0; // assetNameIdx
				*reinterpret_cast<uint32_t*>(e + 0x2C) = 0; // assetNameNum
				++unlinked;
			}
		}
		log("custom_models: recovered %zu native, patched %zu vanilla fallback, unlinked %zu dangling (unblocked=%zu, flags=%p)",
			nativeRecovered, fallbackPatched, unlinked, unblocked, streamingModelFlags);
	}

	void registerObjectShadows()
	{
		if (objectShadowsRegistered || vanillaFallbackModels.empty())
			return;
		if (!modelInfoPtrs || !modelInfoPtrs[1775] || !atomicStoreArray || !getUppercaseKey)
			return;
		if (!sanAndreasInterface || !*sanAndreasInterface || !fnameInit || !fnameNumber)
			return;
		uint8_t* modelData = *reinterpret_cast<uint8_t**>(*sanAndreasInterface + 0x170);
		if (!modelData)
			return;
		uint8_t* entries = *reinterpret_cast<uint8_t**>(modelData + 0x30);
		const int32_t count = *reinterpret_cast<int32_t*>(modelData + 0x38);
		if (!entries || count < BaseSpecialStart)
			return;

		objectShadowsRegistered = true;

		size_t nShadows = 0;
		for (const auto& m : vanillaFallbackModels)
		{
			if (m.kind == SidecarKindObjectShadow && m.id > 0 && m.id < BaseSpecialStart && m.ueAssetPath[0] != '\0')
				++nShadows;
		}
		if (nShadows == 0)
			return;

		std::array<bool, BaseSpecialStart> reservedBySidecar {};
		for (const auto& m : sidecarModels)
		{
			if (m.id >= 0 && m.id < BaseSpecialStart)
				reservedBySidecar[size_t(m.id)] = true;
		}

		// Reserve up front so CAtomicModelInfo pointers bound into modelInfoPtrs[] are never invalidated.
		shadowAtomicOverflow.reserve(nShadows);

		int32_t scanSlot = BaseSpecialStart - 1;
		size_t registered = 0;
		size_t unblocked = 0;
		for (const auto& m : vanillaFallbackModels)
		{
			if (m.kind != SidecarKindObjectShadow || m.id <= 0 || m.id >= BaseSpecialStart || m.ueAssetPath[0] == '\0')
				continue;
			if (objectShadowMap[size_t(m.id)] != 0)
				continue;

			int32_t shadowId = -1;
			while (scanSlot > 0)
			{
				const int32_t cand = scanSlot--;
				if (modelInfoPtrs[cand] != nullptr || reservedBySidecar[size_t(cand)])
					continue;
				const uint8_t* ce = entries + size_t(cand) * ModelDataStride;
				const uint32_t assetNameIdx = *reinterpret_cast<const uint32_t*>(ce + 0x28);
				const uint32_t bpNameIdx = *reinterpret_cast<const uint32_t*>(ce + 0x50);
				if (assetNameIdx != 0 || bpNameIdx != 0)
					continue;
				shadowId = cand;
				break;
			}
			if (shadowId <= 0)
			{
				log("custom_models: ran out of unused 1..%d slots for object shadow model %d", BaseSpecialStart - 1, m.id);
				break;
			}

			auto& slot = shadowAtomicOverflow.emplace_back();
			slot.fill(0);
			std::memcpy(slot.data(), atomicStoreArray, sizeof(void*));
			uint8_t* mi = slot.data();
			auto* vtbl = *reinterpret_cast<void***>(mi);
			reinterpret_cast<void (*)(uint8_t*)>(vtbl[0x40 / sizeof(void*)])(mi); // Init
			if (setAtomicModelInfoFlags)
				setAtomicModelInfoFlags(mi, m.ideFlags);

			uint8_t* origMi = modelInfoPtrs[m.id];
			float drawDist = m.drawDist;
			if (origMi)
			{
				if (drawDist <= 0.0f)
					drawDist = *reinterpret_cast<const float*>(origMi + 0x38);
				// SidecarKindObjectShadow only aliases permanently resident COL models (bOwnsColModel == 0).
				if (void* origCol = *reinterpret_cast<void* const*>(origMi + 0x30))
					*reinterpret_cast<void**>(mi + 0x30) = origCol;
			}
			if (drawDist <= 0.0f)
				drawDist = 300.0f;
			*reinterpret_cast<float*>(mi + 0x38) = drawDist;

			char nameBuf[sizeof(m.name) + 1] {};
			std::memcpy(nameBuf, m.name, sizeof(m.name));
			*reinterpret_cast<uint32_t*>(mi + 0x08) = getUppercaseKey(nameBuf);
			char* dstName = reinterpret_cast<char*>(mi + 0x0C);
			const size_t n = std::min<size_t>(std::strlen(nameBuf), 21);
			std::memcpy(dstName, nameBuf, n);
			dstName[n] = '\0';
			modelInfoPtrs[shadowId] = mi;

			uint8_t* se = entries + size_t(shadowId) * ModelDataStride;
			if (fmemoryRealloc)
			{
				if (void* oldName = *reinterpret_cast<void**>(se + 0x00))
					fmemoryRealloc(oldName, 0, 16);
				if (void* oldFrames = *reinterpret_cast<void**>(se + 0x88))
					fmemoryRealloc(oldFrames, 0, 16);
			}
			std::memset(se, 0, ModelDataStride);
			const std::wstring wname = toWideAscii(m.name, sizeof(m.name));
			const std::wstring wpath = toWideAscii(m.ueAssetPath, sizeof(m.ueAssetPath));
			if (fmemoryRealloc)
				setFString(se + 0x00, wname.c_str());
			*reinterpret_cast<int32_t*>(se + 0x10) = shadowId;
			*reinterpret_cast<int32_t*>(se + 0x18) = -1; // Asset FWeakObjectPtr::ObjectIndex
			*reinterpret_cast<uint64_t*>(se + 0x28) = makeFName(wpath.c_str());
			*reinterpret_cast<int32_t*>(se + 0x40) = -1; // Blueprint FWeakObjectPtr::ObjectIndex (None)

			if (streamingModelFlags && (streamingModelFlags[size_t(shadowId) * 16] & 0x80u))
			{
				streamingModelFlags[size_t(shadowId) * 16] &= uint8_t(~0x80u);
				++unblocked;
			}
			objectShadowMap[size_t(m.id)] = static_cast<uint16_t>(shadowId);
			++registered;
		}
		log("custom_models: registered %zu skeletal object shadow slots (unblocked=%zu)", registered, unblocked);
	}

	void* hookColNew(size_t sz)
	{
		if (allocatingCustomCol)
		{
			if (!colFreeList.empty())
			{
				uint8_t* ptr = colFreeList.back();
				colFreeList.pop_back();
				std::memset(ptr, 0, 0x38);
				++colOverflowUsed;
				return ptr;
			}
			auto& slot = colOverflow.emplace_back();
			slot.fill(0);
			colOverflowPtrs.insert(slot.data());
			++colOverflowUsed;
			return slot.data();
		}
		return colNewHook.call<void*>(sz);
	}

	void hookColDel(uint8_t* ptr)
	{
		if (ptr && colOverflowPtrs.contains(ptr))
		{
			if (colRemoveVolumes)
				colRemoveVolumes(ptr);
			colFreeList.push_back(ptr);
			if (colOverflowUsed > 0)
				--colOverflowUsed;
			return;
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
				if (objs)
					p->objects = objs;
				auto* flags = static_cast<int8_t*>(fmemoryRealloc(p->flags, size_t(NewSize), 16));
				if (flags)
					p->flags = flags;
				if (objs && flags)
				{
					const int32_t oldSize = p->size;
					std::memset(flags + oldSize, -128, size_t(NewSize - oldSize));
					p->size = NewSize;
					if (oldSize == 0)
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

	loadSidecar();
	loadVanillaFallbackSidecar();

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
	if (auto* requestModelFn = mem::find("40 55 53 56 41 54 41 55 41 57 48 8D AC 24 68"))
	{
		// +0x2D: 4C 8D 25 disp32 (lea r12, [rip + disp] -> imageBase)
		// +0x40: 49 8D 84 24 rva32 (lea rax, [r12 + rva] -> &CStreaming::ms_aInfoForModel[0].flags)
		if (requestModelFn[0x2D] == 0x4C && requestModelFn[0x2E] == 0x8D && requestModelFn[0x2F] == 0x25
			&& requestModelFn[0x40] == 0x49 && requestModelFn[0x41] == 0x8D && requestModelFn[0x42] == 0x84
			&& requestModelFn[0x43] == 0x24)
		{
			auto* imageBase = mem::rip(requestModelFn + 0x30);
			uint32_t rva = 0;
			std::memcpy(&rva, requestModelFn + 0x44, sizeof(rva));
			streamingModelFlags = imageBase + rva;
		}
	}

	log("custom_models: init ll=%d mi=%p sai=%p realloc=%p fn=%p col=%p anim=%p clump=%p ped=%p sflags=%p",
		bool(loadLevelHook) ? 1 : 0, modelInfoPtrs, sanAndreasInterface, fmemoryRealloc, fnameInit,
		loadCollisionFileMem, loadAnimFile, clumpStoreArray, pedStoreArray, streamingModelFlags);

	ensureRegistered();
}

void ensureRegistered()
{
	registerModelInfos();
	patchModelData();
	patchVanillaModels();
	registerObjectShadows();
}

int32_t objectSpawnModel(int32_t model)
{
	if (!vanillaModelsPatched)
		patchVanillaModels();
	if (!objectShadowsRegistered)
		registerObjectShadows();
	if (model >= 0 && model < BaseSpecialStart)
	{
		const uint16_t shadow = objectShadowMap[size_t(model)];
		if (shadow != 0)
			return int32_t(shadow);
	}
	return model;
}

bool hasModelAsset(int32_t model)
{
	if (model < 0 || model >= MaxModelId)
		return false;
	if (!vanillaModelsPatched)
		patchVanillaModels();
	if (streamingModelFlags && (streamingModelFlags[size_t(model) * 16] & 0x80u) != 0)
		return false;
	if (!sanAndreasInterface || !*sanAndreasInterface)
		return true;
	const uint8_t* modelData = *reinterpret_cast<const uint8_t* const*>(*sanAndreasInterface + 0x170);
	if (!modelData)
		return true;
	const uint8_t* entries = *reinterpret_cast<const uint8_t* const*>(modelData + 0x30);
	const int32_t count = *reinterpret_cast<const int32_t*>(modelData + 0x38);
	if (!entries || count <= 0)
		return true;
	if (model >= count)
		return false;
	const uint8_t* e = entries + size_t(model) * ModelDataStride;
	const uint32_t assetNameIdx = *reinterpret_cast<const uint32_t*>(e + 0x28);
	const uint32_t bpNameIdx = *reinterpret_cast<const uint32_t*>(e + 0x50);
	return assetNameIdx != 0 || bpNameIdx != 0;
}

bool isValidModel(int32_t model)
{
	if (model < 0 || model >= MaxModelId)
		return false;
	if (modelInfoPtrs)
		return modelInfoPtrs[model] != nullptr;
	return model <= 18630;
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
		if (inVec(atomicOverflow, 0x60) || inVec(shadowAtomicOverflow, 0x60))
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

std::string modelName(int32_t model)
{
	if (model < 0 || model >= MaxModelId || !sanAndreasInterface || !*sanAndreasInterface)
		return {};
	const uint8_t* modelData = *reinterpret_cast<const uint8_t* const*>(*sanAndreasInterface + 0x170);
	if (!modelData)
		return {};
	const uint8_t* entries = *reinterpret_cast<const uint8_t* const*>(modelData + 0x30);
	const int32_t count = *reinterpret_cast<const int32_t*>(modelData + 0x38);
	if (!entries || count <= 0 || model >= count)
		return {};
	const uint8_t* e = entries + size_t(model) * ModelDataStride;
	const wchar_t* wdata = *reinterpret_cast<const wchar_t* const*>(e + 0x00);
	const int32_t wnum = *reinterpret_cast<const int32_t*>(e + 0x08);
	if (!wdata || wnum <= 0)
		return {};
	const int32_t limit = std::min<int32_t>(wnum, 256);
	std::string out;
	out.reserve(static_cast<size_t>(limit));
	for (int32_t i = 0; i < limit; ++i)
	{
		const wchar_t wc = wdata[i];
		if (wc == 0)
			break;
		if (wc >= 0 && wc < 128)
			out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(wc))));
	}
	return out;
}
}
