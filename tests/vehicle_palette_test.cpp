#include "vehicle_palette.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>

using namespace sampde::vehicle_palette;

namespace
{
void check(bool ok, const char* expr, int line)
{
	if (!ok)
	{
		std::fprintf(stderr, "vehicle_palette_test.cpp:%d: FAIL: %s\n", line, expr);
		std::exit(1);
	}
}
#define CHECK(x) check(bool(x), #x, __LINE__)
}

int main()
{
	// Range checks
	CHECK(!isExtendedColor(-1));
	CHECK(!isExtendedColor(0));
	CHECK(!isExtendedColor(127));
	CHECK(isExtendedColor(128));
	CHECK(isExtendedColor(200));
	CHECK(isExtendedColor(255));
	CHECK(!isExtendedColor(256));

	// Exact SA-MP 0.3.7-R5 RGBA entries verified against samp.dll (0x101169C8)
	CHECK((extendedRgba(128) == Rgba { 0x17, 0x75, 0x17, 0xFF }));
	CHECK((extendedRgba(129) == Rgba { 0x21, 0x06, 0x06, 0xFF }));
	CHECK((extendedRgba(130) == Rgba { 0x12, 0x54, 0x78, 0xFF }));
	CHECK((extendedRgba(138) == Rgba { 0xB7, 0xB7, 0xB7, 0xFF }));
	CHECK((extendedRgba(152) == Rgba { 0x1E, 0x4C, 0x99, 0xFF }));
	CHECK((extendedRgba(175) == Rgba { 0x99, 0x1E, 0x1E, 0xFF }));
	CHECK((extendedRgba(200) == Rgba { 0x8A, 0x79, 0x4E, 0xFF }));
	CHECK((extendedRgba(226) == Rgba { 0x4C, 0x99, 0x1E, 0xFF }));
	CHECK((extendedRgba(250) == Rgba { 0x70, 0x6C, 0x67, 0xFF }));
	CHECK((extendedRgba(255) == Rgba { 0x28, 0x34, 0x4E, 0xFF }));

	// All 128 entries are opaque (alpha == 0xFF)
	for (int id = 128; id <= 255; ++id)
		CHECK(extendedRgba(uint8_t(id)).a == 0xFF);

	// sRGB -> linear conversion endpoints & monotonicity
	CHECK(srgbByteToLinear(0) == 0.0f);
	CHECK(std::abs(srgbByteToLinear(255) - 1.0f) < 1e-6f);
	CHECK(std::abs(srgbByteToLinear(128) - 0.2158605f) < 1e-4f);
	for (int v = 0; v < 255; ++v)
		CHECK(srgbByteToLinear(uint8_t(v)) < srgbByteToLinear(uint8_t(v + 1)));

	// extendedLinear matches srgbByteToLinear for all 128..255
	for (int id = 128; id <= 255; ++id)
	{
		const Rgba c = extendedRgba(uint8_t(id));
		const LinearColor lin = extendedLinear(uint8_t(id));
		CHECK(std::abs(lin.r - srgbByteToLinear(c.r)) < 1e-6f);
		CHECK(std::abs(lin.g - srgbByteToLinear(c.g)) < 1e-6f);
		CHECK(std::abs(lin.b - srgbByteToLinear(c.b)) < 1e-6f);
		CHECK(std::abs(lin.a - 1.0f) < 1e-6f);
	}

	return 0;
}
