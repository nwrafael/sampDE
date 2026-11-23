#include "loadscreen.hpp"

#include "log.hpp"
#include "session.hpp"

#include <imgui.h>
#include <imgui_internal.h>
#include <shellapi.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace sampde::loadscreen
{
namespace
{
	// Recreation of samp.saa's "title" texture, pre-stretched to 16:9 at 4K (SA stretches its splash over the screen).
	constexpr unsigned char ClassicPng[] = {
#embed "res/classic-loading.png"
	};
	// Barlow (OFL), the launcher's Modern type.
	constexpr unsigned char NarrowTtf[] = {
#embed "../launcher/ui/modern/fonts/BarlowCondensed-SemiBold.ttf"
	};
	constexpr unsigned char SemiTtf[] = {
#embed "../launcher/ui/modern/fonts/Barlow-SemiBold.ttf"
	};
	constexpr unsigned char MediumTtf[] = {
#embed "../launcher/ui/modern/fonts/Barlow-Medium.ttf"
	};

	bool classic, started, done;
	ImTextureData* texture;
	ImFont *narrow, *semi, *medium;
	std::string nick, address;
	double hiddenAt = -1;

	std::mutex progressMutex;
	float reachedPct, nextPct;
	double reachedAt;

	double now()
	{
		static const double period = [] {
			LARGE_INTEGER f;
			QueryPerformanceFrequency(&f);
			return 1.0 / double(f.QuadPart);
		}();
		LARGE_INTEGER t;
		QueryPerformanceCounter(&t);
		return double(t.QuadPart) * period;
	}

	float currentProgress()
	{
		std::lock_guard lock(progressMutex);
		return reachedPct + (nextPct - reachedPct) * float(1.0 - std::exp(-(now() - reachedAt) / 3.0));
	}

	bool decodePng(const unsigned char* data, size_t size, std::vector<uint8_t>& out, UINT& w, UINT& h)
	{
		const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		if (FAILED(co) && co != RPC_E_CHANGED_MODE)
			return false;
		IWICImagingFactory* factory = nullptr;
		IWICStream* stream = nullptr;
		IWICBitmapDecoder* decoder = nullptr;
		IWICBitmapFrameDecode* frame = nullptr;
		IWICFormatConverter* converter = nullptr;
		bool ok = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory1, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))
			&& SUCCEEDED(factory->CreateStream(&stream))
			&& SUCCEEDED(stream->InitializeFromMemory(const_cast<BYTE*>(data), DWORD(size)))
			&& SUCCEEDED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder))
			&& SUCCEEDED(decoder->GetFrame(0, &frame))
			&& SUCCEEDED(factory->CreateFormatConverter(&converter))
			&& SUCCEEDED(converter->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))
			&& SUCCEEDED(converter->GetSize(&w, &h));
		if (ok)
		{
			out.resize(size_t(w) * h * 4);
			ok = SUCCEEDED(converter->CopyPixels(nullptr, w * 4, UINT(out.size()), out.data()));
		}
		for (IUnknown* p : std::initializer_list<IUnknown*> { converter, frame, decoder, stream, factory })
			if (p)
				p->Release();
		if (co == S_OK || co == S_FALSE)
			CoUninitialize();
		return ok;
	}

	// Area-average downscale (Wine's WIC scaler is nearest-neighbour only; the GPU samples bilinear without mips).
	std::vector<uint8_t> shrink(const std::vector<uint8_t>& src, int sw, int sh, int dw, int dh)
	{
		const float fx = float(sw) / float(dw), fy = float(sh) / float(dh);
		std::vector<float> mid(size_t(dw) * sh * 4);
		for (int y = 0; y < sh; ++y)
			for (int x = 0; x < dw; ++x)
			{
				const float a = float(x) * fx, b = a + fx;
				float* d = &mid[(size_t(y) * dw + x) * 4];
				for (int i = int(a); i < std::min(sw, int(std::ceil(b))); ++i)
				{
					const float k = (std::min(b, float(i + 1)) - std::max(a, float(i))) / fx;
					const uint8_t* s = &src[(size_t(y) * sw + i) * 4];
					d[0] += s[0] * k, d[1] += s[1] * k, d[2] += s[2] * k, d[3] += s[3] * k;
				}
			}
		std::vector<float> row(size_t(dw) * 4);
		std::vector<uint8_t> out(size_t(dw) * dh * 4);
		for (int y = 0; y < dh; ++y)
		{
			std::fill(row.begin(), row.end(), 0.0f);
			const float a = float(y) * fy, b = a + fy;
			for (int i = int(a); i < std::min(sh, int(std::ceil(b))); ++i)
			{
				const float k = (std::min(b, float(i + 1)) - std::max(a, float(i))) / fy;
				const float* s = &mid[size_t(i) * dw * 4];
				for (size_t n = 0; n < row.size(); ++n)
					row[n] += s[n] * k;
			}
			for (size_t n = 0; n < row.size(); ++n)
				out[size_t(y) * dw * 4 + n] = uint8_t(std::clamp(row[n] + 0.5f, 0.0f, 255.0f));
		}
		return out;
	}

	ImTextureData* loadClassic(int width, int height)
	{
		std::vector<uint8_t> pixels;
		UINT w = 0, h = 0;
		if (!decodePng(ClassicPng, sizeof(ClassicPng), pixels, w, h))
		{
			log("loadscreen: classic image decode failed");
			return nullptr;
		}
		if (width > 0 && height > 0 && UINT(width) <= w && UINT(height) <= h)
			pixels = shrink(pixels, int(w), int(h), width, height), w = UINT(width), h = UINT(height);
		auto* tex = IM_NEW(ImTextureData)();
		tex->Create(ImTextureFormat_RGBA32, int(w), int(h));
		std::memcpy(tex->Pixels, pixels.data(), pixels.size());
		ImGui::RegisterUserTexture(tex);
		return tex;
	}

	void releaseTexture()
	{
		if (!texture)
			return;
		if (!texture->WantDestroyNextFrame)
			texture->WantDestroyNextFrame = true;
		else if (texture->Status == ImTextureStatus_Destroyed)
			ImGui::UnregisterUserTexture(texture), IM_DELETE(texture), texture = nullptr;
	}

	// CLoadingScreen::RenderLoadingBar -> CSprite2d::DrawBarChart (SA 1.0) on SA's 640x448 canvas: HUD colour 4
	// (225,225,225), unfilled part at half that, 2-unit black border inside the bar. Drawn only while 0 < p < 100.
	void drawClassic(ImDrawList* dl, ImVec2 size)
	{
		dl->AddRectFilled({ 0, 0 }, size, IM_COL32_BLACK);
		if (texture)
			dl->AddImage(texture->GetTexRef(), { 0, 0 }, size);
		const float p = currentProgress();
		if (p <= 0.0f || p >= 100.0f)
			return;
		const float sx = size.x / 640.0f, sy = size.y / 448.0f;
		const float x = 50.0f * sx, y = size.y - 40.0f * sy, w = std::floor(180.0f * sx), h = std::floor(10.0f * sy);
		const float fill = x + w * p / 100.0f, bx = 2.0f * sx, by = 2.0f * sy;
		dl->AddRectFilled({ x, y }, { fill, y + h }, IM_COL32(225, 225, 225, 255));
		dl->AddRectFilled({ fill, y }, { x + w, y + h }, IM_COL32(112, 112, 112, 255));
		dl->AddRectFilled({ x, y }, { x + w, y + by }, IM_COL32_BLACK);
		dl->AddRectFilled({ x, y + h - by }, { x + w, y + h }, IM_COL32_BLACK);
		dl->AddRectFilled({ x, y }, { x + bx, y + h }, IM_COL32_BLACK);
		dl->AddRectFilled({ x + w - bx, y }, { x + w, y + h }, IM_COL32_BLACK);
	}

	ImU32 col(uint32_t rgb, float a)
	{
		return IM_COL32(rgb >> 16, (rgb >> 8) & 0xFF, rgb & 0xFF, int(std::clamp(a, 0.0f, 1.0f) * 255.0f + 0.5f));
	}

	ImU32 mix(uint32_t from, uint32_t to, float t, float a)
	{
		auto ch = [&](int s) { return uint32_t(std::lround(((from >> s) & 0xFF) + (float(int((to >> s) & 0xFF) - int((from >> s) & 0xFF))) * t)) << s; };
		return col(ch(16) | ch(8) | ch(0), a);
	}

	float easeOut(float t)
	{
		t = std::clamp(t, 0.0f, 1.0f);
		return 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
	}

	void centerText(ImDrawList* dl, ImFont* font, float px, float cx, float y, ImU32 color, const char* text)
	{
		const float w = font->CalcTextSizeA(px, FLT_MAX, 0.0f, text).x;
		dl->AddText(font, px, { std::round(cx - w * 0.5f), std::round(y) }, color, text);
	}

	// Los Santos asphalt at night; the nickname's San Andreas plate (the launcher's) passes under sodium streetlights.
	void drawModern(ImDrawList* dl, ImVec2 size, float alpha, double t)
	{
		constexpr uint32_t Ground = 0x151514, Sodium = 0xF0A33C, Text3 = 0x85837B;
		const float s = size.y / 1080.0f;
		dl->AddRectFilled({ 0, 0 }, size, col(Ground, alpha));

		// Streetlight pool sliding past at a constant speed, brighter overhead.
		constexpr double Period = 2.8;
		const float lightX = (-0.35f + 1.7f * float(std::fmod(t, Period) / Period)) * size.x, reach = 0.42f * size.x;
		constexpr int Steps = 12;
		for (int side : { -1, 1 })
			for (int i = 0; i < Steps; ++i)
			{
				// Cosine falloff from the lamp outwards; fine steps avoid visible banding.
				const float d0 = float(i) / Steps, d1 = float(i + 1) / Steps;
				const float k0 = (0.5f + 0.5f * std::cos(d0 * 3.14159265f)) * alpha, k1 = (0.5f + 0.5f * std::cos(d1 * 3.14159265f)) * alpha;
				const float x0 = lightX + side * d0 * reach, x1 = lightX + side * d1 * reach;
				const ImU32 top0 = col(Sodium, 0.11f * k0), top1 = col(Sodium, 0.11f * k1), bot0 = col(Sodium, 0.025f * k0), bot1 = col(Sodium, 0.025f * k1);
				if (side < 0)
					dl->AddRectFilledMultiColor({ x1, 0 }, { x0, size.y }, top1, top0, bot0, bot1);
				else
					dl->AddRectFilledMultiColor({ x0, 0 }, { x1, size.y }, top0, top1, bot1, bot0);
			}

		// The plate: launcher geometry (188x52) scaled up. No entrance: the game stops presenting for a long
		// stretch right after the first frame, so that frame must already be complete.
		const float a = alpha, k = 2.4f * s;
		const float cx = size.x * 0.5f, top = size.y * 0.44f - 26.0f * k;
		const float left = std::round(cx - 94.0f * k);
		const float lit = std::exp(-std::pow((cx - lightX) / (0.3f * size.x), 2.0f));
		dl->AddRectFilled({ left, top }, { left + 188.0f * k, top + 52.0f * k }, mix(0xC9C5B9, 0xF1EFE7, 0.45f + 0.55f * lit, a), 6.0f * k);
		dl->AddRect({ left + 3.0f * k, top + 3.0f * k }, { left + 185.0f * k, top + 49.0f * k }, col(0xC8C4B8, a), 4.0f * k, 0, std::max(1.0f, k));
		for (float bx : { 22.0f, 166.0f })
			dl->AddCircleFilled({ left + bx * k, top + 9.0f * k }, 2.0f * k, col(0xBDB9AD, a));
		centerText(dl, semi, 11.0f * k, cx, top + 4.0f * k, col(0xB3392F, a), "San Andreas");
		if (!nick.empty())
		{
			float px = 25.0f * k;
			const float room = 164.0f * k, width = narrow->CalcTextSizeA(px, FLT_MAX, 0.0f, nick.c_str()).x;
			if (width > room)
				px *= room / width;
			centerText(dl, narrow, px, cx, top + 32.0f * k - px * 0.5f, col(0x1D2D5E, a), nick.c_str());
		}
		if (!address.empty())
			centerText(dl, medium, 17.0f * s, cx, top + 52.0f * k + 32.0f * s, col(Text3, a), address.c_str());

		dl->AddText(narrow, 20.0f * s, { std::round(48.0f * s), std::round(size.y - 48.0f * s - 20.0f * s) }, col(Text3, alpha), "sampDE");

		// Progress along the bottom edge; full while fading out.
		const float p = hiddenAt >= 0 ? 100.0f : std::clamp(currentProgress(), 0.0f, 100.0f);
		const float barTop = size.y - std::max(2.0f, std::round(3.0f * s));
		dl->AddRectFilled({ 0, barTop }, { size.x, size.y }, col(0xECEBE6, 0.08f * alpha));
		dl->AddRectFilled({ 0, barTop }, { size.x * p / 100.0f, size.y }, col(Sodium, alpha));
	}
}

void init()
{
	int argc = 0;
	wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	for (int i = 1; i + 1 < argc; ++i)
		if (std::wstring_view(argv[i]) == L"-t")
			classic = std::wstring_view(argv[i + 1]) == L"classic";
	LocalFree(argv);
	log("loadscreen: %s theme", classic ? "classic" : "modern");
	if (classic)
		return;
	std::string password;
	uint16_t port = 7777;
	if (session::launchArgs(nick, address, port, password))
		address += ':' + std::to_string(port);
	ImFontConfig cfg;
	cfg.FontDataOwnedByAtlas = false;
	auto& fonts = *ImGui::GetIO().Fonts;
	narrow = fonts.AddFontFromMemoryTTF(const_cast<unsigned char*>(NarrowTtf), int(sizeof(NarrowTtf)), 25.0f, &cfg);
	semi = fonts.AddFontFromMemoryTTF(const_cast<unsigned char*>(SemiTtf), int(sizeof(SemiTtf)), 11.0f, &cfg);
	medium = fonts.AddFontFromMemoryTTF(const_cast<unsigned char*>(MediumTtf), int(sizeof(MediumTtf)), 17.0f, &cfg);
}

void progress(float reached, float next)
{
	const float shown = currentProgress();
	std::lock_guard lock(progressMutex);
	reachedPct = std::max(reached, shown);
	nextPct = std::max(next, reachedPct);
	reachedAt = now();
}

void draw(bool covered)
{
	if (done)
		return;
	const ImVec2 size = ImGui::GetIO().DisplaySize;
	auto* dl = ImGui::GetForegroundDrawList();
	const double t = now();
	if (!started)
	{
		started = true;
		progress(1.0f, 45.0f);
		if (classic)
		{
			texture = loadClassic(int(size.x), int(size.y));
			log("loadscreen: classic image %dx%d in %.0f ms", texture ? texture->Width : 0, texture ? texture->Height : 0, (now() - t) * 1000.0);
		}
	}
	if (texture && texture->Status == ImTextureStatus_OK && texture->Pixels)
		texture->DestroyPixels();
	if (covered)
		hiddenAt = -1;
	else if (hiddenAt < 0)
		hiddenAt = t;

	if (classic)
	{
		if (covered)
			drawClassic(dl, size);
		else
			releaseTexture(), done = !texture;
		return;
	}
	const float alpha = covered ? 1.0f : 1.0f - easeOut(float((t - hiddenAt) / 0.45));
	if (alpha > 0.0f)
		drawModern(dl, size, alpha, t);
	else
		done = true;
}
}
