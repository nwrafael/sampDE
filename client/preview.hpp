#pragma once

#include <cmath>
#include <cstdint>
#include <string_view>

namespace sampde::preview
{
// Pure-logic helpers (shared with unit tests).

// Hide damaged sub-part bones (*_dam) and mutually-exclusive vehicle extra variants (extra1..extra9)
// so UE4 vehicle previews match original SA-MP CPreviewModel (intact base body without overlapping extras).
inline bool shouldHidePreviewVehicleBone(std::string_view boneName) noexcept
{
	auto lower = [](char c) -> char {
		return (c >= 'A' && c <= 'Z') ? char(c + ('a' - 'A')) : c;
	};
	for (size_t i = 0; i + 4 <= boneName.size(); ++i)
	{
		if (boneName[i] == '_' && lower(boneName[i + 1]) == 'd' && lower(boneName[i + 2]) == 'a' && lower(boneName[i + 3]) == 'm')
			return true;
	}
	if (boneName.size() >= 6 && lower(boneName[0]) == 'e' && lower(boneName[1]) == 'x'
		&& lower(boneName[2]) == 't' && lower(boneName[3]) == 'r' && lower(boneName[4]) == 'a'
		&& boneName[5] >= '0' && boneName[5] <= '9')
	{
		return true;
	}
	return false;
}

// Parses a trailing "_RRGGBBAA" sRGB hex tint suffix from UE4 DE vehicle material names
// (e.g. "MI_vehiclegrunge256_827364FF" on Patriot) into linear RGBA for ColorMult.
inline bool parseMaterialHexSuffixLinear(std::string_view matName, float outLinearRgba[4]) noexcept
{
	if (!outLinearRgba || matName.size() < 10 || matName[matName.size() - 9] != '_')
		return false;
	auto hexVal = [](char c) -> int {
		if (c >= '0' && c <= '9')
			return c - '0';
		if (c >= 'a' && c <= 'f')
			return 10 + (c - 'a');
		if (c >= 'A' && c <= 'F')
			return 10 + (c - 'A');
		return -1;
	};
	uint8_t bytes[4] {};
	const size_t base = matName.size() - 8;
	for (size_t i = 0; i < 4; ++i)
	{
		const int hi = hexVal(matName[base + i * 2]);
		const int lo = hexVal(matName[base + i * 2 + 1]);
		if (hi < 0 || lo < 0)
			return false;
		bytes[i] = uint8_t((hi << 4) | lo);
	}
	auto srgbToLinear = [](uint8_t c) -> float {
		const float s = float(c) / 255.0f;
		return s <= 0.04045f ? (s / 12.92f) : std::pow((s + 0.055f) / 1.055f, 2.4f);
	};
	outLinearRgba[0] = srgbToLinear(bytes[0]);
	outLinearRgba[1] = srgbToLinear(bytes[1]);
	outLinearRgba[2] = srgbToLinear(bytes[2]);
	outLinearRgba[3] = 1.0f;
	return true;
}

// Game thread.
void reset();
void tickFrame();
void release(uint16_t slotId);
void setRootSet(uint8_t* obj, bool enable);
void* getTexture(uint16_t slotId, uint16_t model, float rotX, float rotY, float rotZ, float zoom, int16_t col1, int16_t col2);
}
