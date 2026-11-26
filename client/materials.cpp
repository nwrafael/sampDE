#include "materials.hpp"

#include "game.hpp"
#include "log.hpp"
#include "memory.hpp"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <cwchar>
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

	struct FLinearColor
	{
		float r, g, b, a;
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

	bool ready;
	uint64_t fnBaseColor;
	uint64_t fnColorMult;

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
		if (clsIdx > objMax)
			return false;
		const auto* const* chain = *reinterpret_cast<const uint8_t* const* const*>(objCls + 0x30);
		return chain[clsIdx] == cls + 0x30;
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

	uint8_t* resolveMaterial(uint16_t model, std::string_view texName)
	{
		if (model > 18630 || !sanAndreasInterface || !*sanAndreasInterface)
			return nullptr;
		game::loadModel(model);
		uint8_t* modelData = *reinterpret_cast<uint8_t**>(*sanAndreasInterface + 0x170);
		if (!modelData)
			return nullptr;
		uint8_t* entries = *reinterpret_cast<uint8_t**>(modelData + 0x30);
		const int32_t count = *reinterpret_cast<int32_t*>(modelData + 0x38);
		if (!entries || model >= count)
			return nullptr;

		uint8_t* asset = softObjectTryLoad(entries + size_t(model) * 0xA0 + 0x28);
		if (!asset || !isObjA(asset, staticMeshStaticClass()))
			return nullptr;

		const uint8_t* slots = *reinterpret_cast<uint8_t* const*>(asset + 0x88);
		const int32_t numSlots = *reinterpret_cast<const int32_t*>(asset + 0x90);
		if (!slots || numSlots <= 0)
			return nullptr;

		const std::string targetNorm = normKey(texName);
		uint8_t* fuzzyMatch = nullptr;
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
			if (iequals(stem, texName))
				return mat;
			std::string slotName = fnameStr(*reinterpret_cast<const uint64_t*>(slot + 0x08));
			if (iequals(slotName, texName))
				return mat;
			if (!fuzzyMatch && (normKey(stem) == targetNorm || normKey(slotName) == targetNorm))
				fuzzyMatch = mat;
		}
		return fuzzyMatch;
	}

	void writeTexturePixels(uint8_t* tex, int w, int h, const uint32_t* bgraPixels)
	{
		if (!tex || !bgraPixels)
			return;
		uint8_t* platformData = *reinterpret_cast<uint8_t**>(tex + 0xF0);
		if (!platformData)
			return;
		uint8_t** mips = *reinterpret_cast<uint8_t***>(platformData + 0x18);
		if (!mips || !mips[0])
			return;
		uint8_t* mip0 = mips[0];
		if (void* dst = bulkLock(mip0 + 0x10, 2))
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

	struct TextSpan
	{
		std::wstring text;
		uint32_t argb;
	};

	std::vector<std::vector<TextSpan>> parseTextLines(std::string_view src, uint32_t baseArgb)
	{
		std::vector<std::vector<TextSpan>> lines(1);
		uint32_t cur = baseArgb;
		std::string buf;
		auto flush = [&] {
			if (!buf.empty())
			{
				lines.back().push_back({ toWide(buf), cur });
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
			if (src[i] == '{' && i + 7 < src.size() && src[i + 7] == '}')
			{
				uint32_t rgb = 0;
				bool valid = true;
				for (size_t j = 1; j <= 6; ++j)
				{
					const unsigned char c = static_cast<unsigned char>(src[i + j]);
					if (!std::isxdigit(c))
					{
						valid = false;
						break;
					}
					rgb = (rgb << 4) | uint32_t(c <= '9' ? c - '0' : (std::tolower(c) - 'a' + 10));
				}
				if (valid)
				{
					flush();
					cur = (baseArgb & 0xFF000000u) | rgb;
					i += 7;
					continue;
				}
			}
			buf.push_back(src[i]);
		}
		flush();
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

	uint8_t* renderMaterialText(const Slot& slot, int w, int h)
	{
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

		const std::wstring wfont = toWide(slot.font);
		const int heightPx = -std::max(1, int(slot.fontSize));
		HFONT font = CreateFontW(heightPx, 0, 0, 0, slot.bold ? FW_BOLD : FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
			OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
			wfont.empty() ? L"Arial" : wfont.c_str());
		HGDIOBJ oldFont = SelectObject(hdc, font);

		TEXTMETRICW tm {};
		GetTextMetricsW(hdc, &tm);
		const int lineHeight = std::max<int>(1, tm.tmHeight + tm.tmExternalLeading);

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

		std::vector<uint32_t> out(size_t(w) * size_t(h), slot.bgArgb);
		const uint32_t* scratch = static_cast<const uint32_t*>(dibBits);

		SetBkMode(hdc, TRANSPARENT);
		SetTextColor(hdc, RGB(255, 255, 255));

		const int totalH = int(lines.size()) * lineHeight;
		int y = (h - totalH) / 2;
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
				std::memset(dibBits, 0, size_t(w) * size_t(h) * 4);
				TextOutW(hdc, x, y, sp.text.c_str(), int(sp.text.size()));

				const float sa = ((sp.argb >> 24) & 0xFF) / 255.0f;
				const float sr = float((sp.argb >> 16) & 0xFF);
				const float sg = float((sp.argb >> 8) & 0xFF);
				const float sb = float(sp.argb & 0xFF);

				const int x0 = std::max(0, x - 2), x1 = std::min(w, x + int(sz.cx) + 4);
				const int y0 = std::max(0, y), y1 = std::min(h, y + lineHeight);
				for (int py = y0; py < y1; ++py)
				{
					for (int px = x0; px < x1; ++px)
					{
						const uint32_t g = scratch[size_t(py) * size_t(w) + size_t(px)];
						const uint8_t cov = std::max({ uint8_t(g & 0xFF), uint8_t((g >> 8) & 0xFF), uint8_t((g >> 16) & 0xFF) });
						if (!cov)
							continue;
						const float a = sa * (cov / 255.0f);
						uint32_t& dst = out[size_t(py) * size_t(w) + size_t(px)];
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
				x += sz.cx;
			}
		}

		SelectObject(hdc, oldFont);
		DeleteObject(font);
		SelectObject(hdc, oldBmp);
		DeleteObject(bmp);
		DeleteDC(hdc);

		return buildTexture(w, h, out.data());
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

	ready = sanAndreasInterface && uobjectStaticClass && staticMeshStaticClass && staticMeshCompStaticClass
		&& staticLoadObject && softObjectTryLoad && fnameToString && fmemoryFree && fnameInit && fnameNumber
		&& createTransientTex && bulkLock && umidCreate && umidSetTexture && umidSetVector;
	if (ready)
	{
		fnBaseColor = makeFName(L"BaseColor");
		fnColorMult = makeFName(L"ColorMult");
	}
	log("materials: ready=%d iface=%p staticLoad=%p umid=%p", ready ? 1 : 0, sanAndreasInterface, staticLoadObject, umidCreate);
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
	game::loadModel(model);
	uint8_t* modelData = *reinterpret_cast<uint8_t**>(*sanAndreasInterface + 0x170);
	if (!modelData)
		return nullptr;
	uint8_t* entries = *reinterpret_cast<uint8_t**>(modelData + 0x30);
	const int32_t count = *reinterpret_cast<int32_t*>(modelData + 0x38);
	if (!entries || model >= count)
		return nullptr;
	uint8_t* entry = entries + size_t(model) * 0xA0;
	if (outActorClass)
		*outActorClass = softObjectTryLoad(entry + 0x50);
	return softObjectTryLoad(entry + 0x28);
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
	if (!ready || !meshComp)
		return;
	uint8_t* srcMat = vfunc<uint8_t* (*)(uint8_t*, int32_t)>(meshComp, 0x560)(meshComp, index);
	if (!srcMat)
		return;
	uint8_t* mid = vfunc<uint8_t* (*)(uint8_t*, int32_t, uint8_t*, uint64_t)>(meshComp, 0x588)(meshComp, index, srcMat, 0);
	if (!mid)
		return;
	const FMaterialParameterInfo info { fnColorMult, 2, {}, -1 };
	const FLinearColor col { linearRgba[0], linearRgba[1], linearRgba[2], linearRgba[3] };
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

bool apply(uint8_t* objPtr, uint8_t index, const Slot& slot)
{
	if (!ready || slot.type == Slot::Type::None)
		return true;
	if (!objPtr)
		return false;
	uint8_t* actor = *reinterpret_cast<uint8_t**>(objPtr + 0x20);
	if (!actor)
		return false;
	uint8_t* meshComp = *reinterpret_cast<uint8_t**>(actor + 0x130);
	if (!meshComp || !isA(meshComp, staticMeshCompStaticClass()))
		return false;
	const int32_t numMats = vfunc<int32_t (*)(uint8_t*)>(meshComp, 0x6B8)(meshComp); // GetNumMaterials
	if (numMats <= 0)
		return false;
	if (index >= numMats)
	{
		log("object material: slot %u >= numMats %d", index, numMats);
		return true;
	}

	const auto setMaterial = vfunc<void (*)(uint8_t*, int32_t, uint8_t*)>(meshComp, 0x568);

	if (slot.type == Slot::Type::Texture)
	{
		const bool noneTex = (slot.txd.empty() || iequals(slot.txd, "none")) && (slot.tex.empty() || iequals(slot.tex, "none"));
		if (noneTex)
		{
			if (slot.abgr == 0)
			{
				setMaterial(meshComp, index, nullptr);
				return true;
			}
			const uint8_t alpha = uint8_t((slot.abgr >> 24) & 0xFF);
			uint8_t* baseMat = loadAsset(alpha < 255 ? L"/Game/Common/Materials/MI_Env_Trans_Base.MI_Env_Trans_Base"
													 : L"/Game/Common/Materials/MI_Env_Base.MI_Env_Base");
			uint8_t* whiteTex = loadAsset(L"/Engine/EngineResources/WhiteSquareTexture.WhiteSquareTexture");
			uint8_t* mid = baseMat ? umidCreate(baseMat, meshComp, 0) : nullptr;
			if (!mid)
			{
				log("object material: umidCreate failed (baseMat=%p)", baseMat);
				return true;
			}
			if (whiteTex)
				umidSetTexture(mid, fnBaseColor, whiteTex);
			const FMaterialParameterInfo info { fnColorMult, 2, {}, -1 };
			const FLinearColor col = abgrToLinear(slot.abgr);
			umidSetVector(mid, &info, &col);
			setMaterial(meshComp, index, mid);
			return true;
		}

		uint8_t* srcMat = resolveMaterial(slot.model, slot.tex);
		if (!srcMat)
		{
			log("object material: model %u tex '%s' not resolved", slot.model, slot.tex.c_str());
			return true;
		}
		if (slot.abgr == 0)
		{
			setMaterial(meshComp, index, srcMat);
			return true;
		}

		uint8_t* baseTex = nullptr;
		const FHashedMaterialParameterInfo hashed {
			uint32_t(fnBaseColor), uint32_t(fnBaseColor), int32_t(fnBaseColor >> 32), -1, 2, {}
		};
		vfunc<bool (*)(uint8_t*, const FHashedMaterialParameterInfo*, uint8_t**, bool)>(srcMat, 0x3D8)(
			srcMat, &hashed, &baseTex, false);

		const uint8_t alpha = uint8_t((slot.abgr >> 24) & 0xFF);
		uint8_t* mid = nullptr;
		if (baseTex)
		{
			uint8_t* baseMat = loadAsset(alpha < 255 ? L"/Game/Common/Materials/MI_Env_Trans_Base.MI_Env_Trans_Base"
													 : L"/Game/Common/Materials/MI_Env_Base.MI_Env_Base");
			if (baseMat)
			{
				mid = umidCreate(baseMat, meshComp, 0);
				if (mid)
					umidSetTexture(mid, fnBaseColor, baseTex);
			}
		}
		if (!mid)
			mid = vfunc<uint8_t* (*)(uint8_t*, int32_t, uint8_t*, uint64_t)>(meshComp, 0x588)(meshComp, index, srcMat, 0);
		if (!mid)
			return true;
		const FMaterialParameterInfo info { fnColorMult, 2, {}, -1 };
		const FLinearColor col = abgrToLinear(slot.abgr);
		umidSetVector(mid, &info, &col);
		setMaterial(meshComp, index, mid);
		return true;
	}

	const auto [w, h] = materialDimensions(slot.materialSize);
	uint8_t* tex = renderMaterialText(slot, w, h);
	if (!tex)
		return true;
	const uint8_t bgAlpha = uint8_t((slot.bgArgb >> 24) & 0xFF);
	const wchar_t* matPath = bgAlpha == 0 ? L"/Game/Common/Materials/MI_Env_Masked_Base.MI_Env_Masked_Base"
		: bgAlpha < 255					  ? L"/Game/Common/Materials/MI_Env_Trans_Base.MI_Env_Trans_Base"
										  : L"/Game/Common/Materials/MI_Env_Base.MI_Env_Base";
	uint8_t* baseMat = loadAsset(matPath);
	uint8_t* mid = baseMat ? umidCreate(baseMat, meshComp, 0) : nullptr;
	if (!mid)
	{
		log("object material: text umidCreate failed (baseMat=%p)", baseMat);
		return true;
	}
	umidSetTexture(mid, fnBaseColor, tex);
	setMaterial(meshComp, index, mid);
	return true;
}
}
