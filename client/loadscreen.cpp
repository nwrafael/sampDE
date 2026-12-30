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
	// The sampDE lockup for dark grounds (assets/logo).
	constexpr unsigned char LogoPng[] = {
#embed "../assets/logo/png/logo-1600.png"
	};
	// Barlow (OFL), the launcher's Modern type.
	constexpr unsigned char MediumTtf[] = {
#embed "../launcher/ui/modern/fonts/Barlow-Medium.ttf"
	};

	bool classic;
	std::string address;

	// Per ImGui context: the loading window's and the game overlay's.
	struct View
	{
		ImGuiContext* ctx = nullptr;
		bool started = false, done = false;
		ImTextureData* texture = nullptr;
		std::vector<ImTextureData*> retiring;
		ImFont* medium = nullptr;
		double hiddenAt = -1;
		int texTargetW = 0, texTargetH = 0;
	};
	View views[2];

	View& view()
	{
		ImGuiContext* ctx = ImGui::GetCurrentContext();
		for (View& v : views)
			if (v.ctx == ctx)
				return v;
		for (View& v : views)
			if (!v.ctx)
				return v.ctx = ctx, v;
		return views[1];
	}

	std::mutex progressMutex;
	float fromPct, reachedPct, nextPct;
	double reachedAt, creepTau = 1;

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

	float currentProgressLocked(double tNow)
	{
		// Creeps toward `next`; a milestone's jump eases in over ~0.3 s instead of snapping.
		const double t = tNow - reachedAt;
		return nextPct - (nextPct - reachedPct) * float(std::exp(-t / creepTau)) - (reachedPct - fromPct) * float(std::exp(-t / 0.3));
	}

	float currentProgress()
	{
		std::lock_guard lock(progressMutex);
		return currentProgressLocked(now());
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

	ImTextureData* loadPng(const unsigned char* png, size_t bytes, int width, int height)
	{
		std::vector<uint8_t> pixels;
		UINT w = 0, h = 0;
		if (!decodePng(png, bytes, pixels, w, h))
		{
			log("loadscreen: image decode failed");
			return nullptr;
		}
		if (width <= 0 && height > 0)
			width = int(std::round(float(height) * float(w) / float(h)));
		if (width > 0 && height > 0 && UINT(width) <= w && UINT(height) <= h)
			pixels = shrink(pixels, int(w), int(h), width, height), w = UINT(width), h = UINT(height);
		auto* tex = IM_NEW(ImTextureData)();
		tex->Create(ImTextureFormat_RGBA32, int(w), int(h));
		std::memcpy(tex->Pixels, pixels.data(), pixels.size());
		ImGui::RegisterUserTexture(tex);
		return tex;
	}

	void releaseTexture(ImTextureData*& texture)
	{
		if (!texture)
			return;
		if (!texture->WantDestroyNextFrame)
			texture->WantDestroyNextFrame = true;
		else if (texture->Status == ImTextureStatus_Destroyed)
			ImGui::UnregisterUserTexture(texture), IM_DELETE(texture), texture = nullptr;
	}

	void retireTexture(View& v)
	{
		if (!v.texture)
			return;
		v.texture->WantDestroyNextFrame = true;
		v.retiring.push_back(v.texture);
		v.texture = nullptr;
	}

	void sweepRetiring(View& v)
	{
		for (auto it = v.retiring.begin(); it != v.retiring.end();)
		{
			ImTextureData* tex = *it;
			if (!tex || tex->Status == ImTextureStatus_Destroyed)
			{
				if (tex)
					ImGui::UnregisterUserTexture(tex), IM_DELETE(tex);
				it = v.retiring.erase(it);
			}
			else
			{
				tex->WantDestroyNextFrame = true;
				++it;
			}
		}
	}

	bool textureReady(const ImTextureData* tex)
	{
		if (!tex || tex->Status == ImTextureStatus_Destroyed)
			return false;
		return tex->Status == ImTextureStatus_WantCreate || tex->GetTexID() != ImTextureID_Invalid;
	}

	// CLoadingScreen::RenderLoadingBar -> CSprite2d::DrawBarChart (SA 1.0) on SA's 640x448 canvas: HUD colour 4
	// (225,225,225), unfilled part at half that, 2-unit black border inside the bar. Drawn only while 0 < p < 100.
	void drawClassic(ImDrawList* dl, ImVec2 size, ImTextureData* texture)
	{
		dl->AddRectFilled({ 0, 0 }, size, IM_COL32_BLACK);
		if (textureReady(texture))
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

	// cubic-bezier(0.23, 1, 0.32, 1): the launcher's ease-out.
	float easeOut(float x)
	{
		x = std::clamp(x, 0.0f, 1.0f);
		auto bez = [](float t, float p1, float p2) { const float u = 1.0f - t; return 3.0f * u * u * t * p1 + 3.0f * u * t * t * p2 + t * t * t; };
		float t = x;
		for (int i = 0; i < 8; ++i)
		{
			const float dx = bez(t, 0.23f, 0.32f) - x;
			const float d = 3.0f * (1.0f - t) * (1.0f - t) * 0.23f + 6.0f * (1.0f - t) * t * (0.32f - 0.23f) + 3.0f * t * t * (1.0f - 0.32f);
			if (std::fabs(dx) < 1e-4f || d < 1e-5f)
				break;
			t = std::clamp(t - dx / d, 0.0f, 1.0f);
		}
		return bez(t, 1.0f, 1.0f);
	}

	void centerText(ImDrawList* dl, ImFont* font, float px, float cx, float y, float fbX, ImU32 color, const char* text)
	{
		if (!font)
			font = ImGui::GetFont();
		if (!font || !text || !*text)
			return;
		const float scaleX = fbX > 0.0f ? fbX : 1.0f;
		const float w = font->CalcTextSizeA(px, FLT_MAX, 0.0f, text).x;
		const float x = std::round((cx - w * 0.5f) * scaleX) / scaleX;
		dl->AddText(font, px, { x, std::round(y) }, color, text);
	}

	// Soft elliptical light fading from `rgb` at the centre to nothing at the edge.
	void lightPool(ImDrawList* dl, ImVec2 c, float rx, float ry, uint32_t rgb, float peak)
	{
		constexpr int N = 72, R = 12;
		const ImVec2 uv = dl->_Data->TexUvWhitePixel;
		dl->PrimReserve((R - 1) * N * 6, R * N);
		const auto base = ImDrawIdx(dl->_VtxCurrentIdx);
		for (int r = 0; r < R; ++r)
		{
			// Smooth (1 - r^2)^2 falloff; enough rings that the linear steps between them don't band.
			const float f = float(r) / (R - 1), q = 1.0f - f * f;
			for (int i = 0; i < N; ++i)
			{
				const float a = float(i) * 6.2831853f / N;
				dl->PrimWriteVtx({ c.x + std::cos(a) * rx * f, c.y + std::sin(a) * ry * f }, uv, col(rgb, peak * q * q));
			}
		}
		for (int r = 0; r + 1 < R; ++r)
			for (int i = 0; i < N; ++i)
			{
				const auto a = ImDrawIdx(base + r * N + i), b = ImDrawIdx(base + r * N + (i + 1) % N);
				const auto c2 = ImDrawIdx(a + N), d = ImDrawIdx(b + N);
				dl->PrimWriteIdx(a), dl->PrimWriteIdx(b), dl->PrimWriteIdx(d);
				dl->PrimWriteIdx(a), dl->PrimWriteIdx(d), dl->PrimWriteIdx(c2);
			}
	}

	float logoHeight(ImVec2 size)
	{
		return std::round(132.0f * size.y / 1080.0f);
	}

	// Night street under one sodium lamp. The game presents only a handful of frames while it loads, so the
	// composition is static; motion lives in the exit, which runs at full frame rate.
	void drawModern(const View& v, ImDrawList* dl, ImVec2 size, float alpha, float exit)
	{
		ImFont* medium = v.medium;
		constexpr uint32_t Ground = 0x151514, Sodium = 0xF0A33C, Text2 = 0xA6A49C, Text3 = 0x85837B;
		const ImGuiIO& io = ImGui::GetIO();
		const float fbX = io.DisplayFramebufferScale.x > 0.0f ? io.DisplayFramebufferScale.x : 1.0f;
		const float fbY = io.DisplayFramebufferScale.y > 0.0f ? io.DisplayFramebufferScale.y : 1.0f;
		const float s = size.y / 1080.0f, cx = size.x * 0.5f;
		dl->AddRectFilled({ 0, 0 }, size, col(Ground, alpha));

		// The logo settles back slightly as the screen leaves.
		const float a = alpha, h = logoHeight(size), top = std::round(size.y * 0.42f - h * 0.5f);

		// Sodium lamp overhead: scene light from above, not a halo behind the mark.
		lightPool(dl, { cx, top - 0.38f * size.y }, 0.55f * size.y * (fbY / fbX), 0.75f * size.y, Sodium, 0.10f * a);
		if (textureReady(v.texture) && v.texture->Height > 0)
		{
			const LogoRect rect = computeModernLogoRect(size.x, size.y, fbX, fbY, v.texture->Width, v.texture->Height, exit);
			dl->AddImage(v.texture->GetTexRef(), { rect.x, rect.y }, { rect.x + rect.w, rect.y + rect.h }, { 0, 0 }, { 1, 1 }, col(0xFFFFFF, a));
		}

		// What is happening, then where to.
		const float p = v.hiddenAt >= 0 ? 100.0f : std::clamp(currentProgress(), 0.0f, 100.0f);
		const char* status = p < 50.0f ? "Starting the game" : "Loading the world";
		const float statusY = top + h + 28.0f * s;
		centerText(dl, medium, 20.0f * s, cx, statusY, fbX, col(Text2, a), status);
		if (!address.empty())
			centerText(dl, medium, 16.0f * s, cx, statusY + 28.0f * s, fbX, col(Text3, a), address.c_str());

		// Progress on the bottom edge; full while the screen leaves.
		const float barTop = size.y - std::max(2.0f, std::round(3.0f * s));
		dl->AddRectFilled({ 0, barTop }, { size.x, size.y }, col(0xECEBE6, 0.08f * alpha));
		dl->AddRectFilled({ 0, barTop }, { size.x * p / 100.0f, size.y }, col(Sodium, alpha));
	}
}

void ensureConfig()
{
	static std::once_flag once;
	std::call_once(once, [] {
		int argc = 0;
		wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
		for (int i = 1; i + 1 < argc; ++i)
			if (std::wstring_view(argv[i]) == L"-t")
				classic = std::wstring_view(argv[i + 1]) == L"classic";
		LocalFree(argv);
		log("loadscreen: %s theme", classic ? "classic" : "modern");
		std::string nick, password;
		uint16_t port = 7777;
		if (!classic && session::launchArgs(nick, address, port, password))
			address += ':' + std::to_string(port);
	});
}

bool isClassic()
{
	ensureConfig();
	return classic;
}

std::string serverAddress()
{
	ensureConfig();
	return address;
}

Art decodeArt(int targetW, int targetH)
{
	ensureConfig();
	Art art;
	if (targetW <= 0 || targetH <= 0)
		return art;
	std::vector<uint8_t> pixels;
	UINT w = 0, h = 0;
	const unsigned char* png = classic ? ClassicPng : LogoPng;
	const size_t bytes = classic ? sizeof(ClassicPng) : sizeof(LogoPng);
	if (!decodePng(png, bytes, pixels, w, h) || w == 0 || h == 0)
		return art;
	int dw = classic ? targetW : 0;
	int dh = classic ? targetH : std::max(1, int(logoHeight({ float(targetW), float(targetH) })));
	if (dw <= 0)
		dw = std::max(1, int(std::round(float(dh) * float(w) / float(h))));
	if (UINT(dw) <= w && UINT(dh) <= h)
		pixels = shrink(pixels, int(w), int(h), dw, dh), w = UINT(dw), h = UINT(dh);
	art.rgba = std::move(pixels);
	art.width = int(w);
	art.height = int(h);
	return art;
}

const unsigned char* fontData(size_t& bytes)
{
	bytes = sizeof(MediumTtf);
	return MediumTtf;
}

void init(float screenHeight)
{
	ensureConfig();
	if (classic)
		return;
	View& v = view();
	ImFontConfig cfg;
	cfg.FontDataOwnedByAtlas = false;
	auto& io = ImGui::GetIO();
	const float screenH = screenHeight > 0.0f
		? screenHeight
		: (io.DisplaySize.y > 0.0f ? io.DisplaySize.y : float(GetSystemMetrics(SM_CYSCREEN)));
	const float fontPx = std::clamp(std::round(24.0f * (screenH > 0.0f ? screenH : 1080.0f) / 1080.0f), 17.0f, 48.0f);
	v.medium = io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(MediumTtf), int(sizeof(MediumTtf)), fontPx, &cfg);
}

void progress(float reached, float next, float seconds)
{
	std::lock_guard lock(progressMutex);
	const double tNow = now();
	const float shown = currentProgressLocked(tNow);
	fromPct = shown;
	reachedPct = std::max(reached, shown);
	nextPct = std::max(next, reachedPct);
	reachedAt = tNow;
	creepTau = std::max(0.1, seconds / 2.5);
}

float percent()
{
	return std::clamp(currentProgress(), 0.0f, 100.0f);
}

void draw(bool covered)
{
	View& v = view();
	sweepRetiring(v);
	if (v.done)
		return;
	const ImGuiIO& io = ImGui::GetIO();
	const ImVec2 size = io.DisplaySize;
	if (size.x <= 0.0f || size.y <= 0.0f)
		return;
	auto* dl = ImGui::GetForegroundDrawList();
	const double t = now();
	if (v.texture && v.texture->Status == ImTextureStatus_Destroyed && !v.texture->WantDestroyNextFrame)
	{
		ImGui::UnregisterUserTexture(v.texture);
		IM_DELETE(v.texture);
		v.texture = nullptr;
		v.started = false;
		v.texTargetW = 0;
		v.texTargetH = 0;
	}
	const float fbX = io.DisplayFramebufferScale.x > 0.0f ? io.DisplayFramebufferScale.x : 1.0f;
	const float fbY = io.DisplayFramebufferScale.y > 0.0f ? io.DisplayFramebufferScale.y : 1.0f;
	const int targetW = std::max(1, int(std::round(size.x * fbX)));
	const int targetH = std::max(1, int(std::round(size.y * fbY)));
	if (!v.started || (covered && (targetW != v.texTargetW || targetH != v.texTargetH)))
	{
		retireTexture(v);
		v.started = true;
		v.texTargetW = targetW;
		v.texTargetH = targetH;
		if (classic)
			v.texture = loadPng(ClassicPng, sizeof(ClassicPng), targetW, targetH);
		else
			v.texture = loadPng(LogoPng, sizeof(LogoPng), 0, std::max(1, int(logoHeight({ float(targetW), float(targetH) }))));
		log("loadscreen: image %dx%d in %.0f ms", v.texture ? v.texture->Width : 0, v.texture ? v.texture->Height : 0, (now() - t) * 1000.0);
	}
	if (v.texture && v.texture->Status == ImTextureStatus_OK && v.texture->Pixels)
		v.texture->DestroyPixels();
	if (covered)
		v.hiddenAt = -1;
	else if (v.hiddenAt < 0)
		v.hiddenAt = t;

	if (classic)
	{
		if (covered)
			drawClassic(dl, size, v.texture);
		else
			releaseTexture(v.texture), v.done = !v.texture && v.retiring.empty();
		return;
	}
	// Exit: 400 ms ease-out fade while the mark settles back, revealing the connecting camera.
	const float exit = covered ? 0.0f : easeOut(float((t - v.hiddenAt) / 0.4));
	if (exit < 1.0f)
		drawModern(v, dl, size, 1.0f - exit, exit);
	else
		releaseTexture(v.texture), v.done = !v.texture && v.retiring.empty();
}

void forget()
{
	View& v = view();
	if (v.texture)
		ImGui::UnregisterUserTexture(v.texture), IM_DELETE(v.texture);
	for (ImTextureData* tex : v.retiring)
		if (tex)
			ImGui::UnregisterUserTexture(tex), IM_DELETE(tex);
	v = {};
}
}
