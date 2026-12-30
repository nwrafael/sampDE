#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace sampde::encoding
{
// Windows-1252 0x80..0x9F to Unicode codepoints (undefined slots map to themselves for lossless round-trip).
inline constexpr std::array<uint16_t, 32> Cp1252High = {
	0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
	0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
	0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
	0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178,
};

inline bool isAscii(std::string_view s)
{
	for (const unsigned char c : s)
		if (c >= 0x80)
			return false;
	return true;
}

inline bool isValidUtf8(std::string_view s)
{
	size_t i = 0;
	while (i < s.size())
	{
		const uint8_t b0 = uint8_t(s[i]);
		if (b0 < 0x80)
		{
			++i;
			continue;
		}
		if (b0 >= 0xC2 && b0 <= 0xDF)
		{
			if (i + 1 >= s.size() || (uint8_t(s[i + 1]) & 0xC0) != 0x80)
				return false;
			i += 2;
		}
		else if (b0 >= 0xE0 && b0 <= 0xEF)
		{
			if (i + 2 >= s.size())
				return false;
			const uint8_t b1 = uint8_t(s[i + 1]);
			const uint8_t b2 = uint8_t(s[i + 2]);
			if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80)
				return false;
			if (b0 == 0xE0 && b1 < 0xA0)
				return false;
			if (b0 == 0xED && b1 >= 0xA0)
				return false;
			i += 3;
		}
		else if (b0 >= 0xF0 && b0 <= 0xF4)
		{
			if (i + 3 >= s.size())
				return false;
			const uint8_t b1 = uint8_t(s[i + 1]);
			const uint8_t b2 = uint8_t(s[i + 2]);
			const uint8_t b3 = uint8_t(s[i + 3]);
			if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80)
				return false;
			if (b0 == 0xF0 && b1 < 0x90)
				return false;
			if (b0 == 0xF4 && b1 >= 0x90)
				return false;
			i += 4;
		}
		else
			return false;
	}
	return true;
}

inline size_t encodeUtf8(uint32_t cp, char out[4])
{
	if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
		cp = 0xFFFD;
	if (cp < 0x80)
	{
		out[0] = char(cp);
		return 1;
	}
	if (cp < 0x800)
	{
		out[0] = char(0xC0 | (cp >> 6));
		out[1] = char(0x80 | (cp & 0x3F));
		return 2;
	}
	if (cp < 0x10000)
	{
		out[0] = char(0xE0 | (cp >> 12));
		out[1] = char(0x80 | ((cp >> 6) & 0x3F));
		out[2] = char(0x80 | (cp & 0x3F));
		return 3;
	}
	out[0] = char(0xF0 | (cp >> 18));
	out[1] = char(0x80 | ((cp >> 12) & 0x3F));
	out[2] = char(0x80 | ((cp >> 6) & 0x3F));
	out[3] = char(0x80 | (cp & 0x3F));
	return 4;
}

inline std::string cp1252ToUtf8(std::string_view s)
{
	if (isAscii(s) || isValidUtf8(s))
		return std::string(s);
	std::string out;
	out.reserve(s.size() + s.size() / 4);
	char buf[4];
	for (const unsigned char b : s)
	{
		if (b < 0x80)
			out.push_back(char(b));
		else if (b < 0xA0)
		{
			const size_t n = encodeUtf8(Cp1252High[b - 0x80], buf);
			out.append(buf, n);
		}
		else
		{
			out.push_back(char(0xC0 | (b >> 6)));
			out.push_back(char(0x80 | (b & 0x3F)));
		}
	}
	return out;
}

// Allocation-free variant for hot paths; never splits a UTF-8 sequence at the buffer end.
inline size_t cp1252ToUtf8(std::string_view s, char* dst, size_t dstSize)
{
	if (!dst || dstSize == 0)
		return 0;
	const size_t limit = dstSize - 1;
	if (isAscii(s) || isValidUtf8(s))
	{
		size_t n = std::min(s.size(), limit);
		if (n < s.size())
			while (n > 0 && (uint8_t(s[n]) & 0xC0) == 0x80)
				--n;
		if (n > 0)
			std::memcpy(dst, s.data(), n);
		dst[n] = '\0';
		return n;
	}
	size_t pos = 0;
	char buf[4];
	for (const unsigned char b : s)
	{
		const uint32_t cp = b < 0x80 ? b : b < 0xA0 ? Cp1252High[b - 0x80] : b;
		const size_t n = encodeUtf8(cp, buf);
		if (pos + n > limit)
			break;
		std::memcpy(dst + pos, buf, n);
		pos += n;
	}
	dst[pos] = '\0';
	return pos;
}

inline std::string utf8ToCp1252(std::string_view s)
{
	if (isAscii(s))
		return std::string(s);
	std::string out;
	out.reserve(s.size());
	size_t i = 0;
	while (i < s.size())
	{
		const uint8_t b0 = uint8_t(s[i]);
		if (b0 < 0x80)
		{
			out.push_back(char(b0));
			++i;
			continue;
		}
		uint32_t cp = 0;
		size_t len = 0;
		if (b0 >= 0xC2 && b0 <= 0xDF && i + 1 < s.size())
		{
			const uint8_t b1 = uint8_t(s[i + 1]);
			if ((b1 & 0xC0) == 0x80)
				cp = ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu), len = 2;
		}
		else if (b0 >= 0xE0 && b0 <= 0xEF && i + 2 < s.size())
		{
			const uint8_t b1 = uint8_t(s[i + 1]);
			const uint8_t b2 = uint8_t(s[i + 2]);
			if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 && !(b0 == 0xE0 && b1 < 0xA0) && !(b0 == 0xED && b1 >= 0xA0))
				cp = ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu), len = 3;
		}
		else if (b0 >= 0xF0 && b0 <= 0xF4 && i + 3 < s.size())
		{
			const uint8_t b1 = uint8_t(s[i + 1]);
			const uint8_t b2 = uint8_t(s[i + 2]);
			const uint8_t b3 = uint8_t(s[i + 3]);
			if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 && (b3 & 0xC0) == 0x80 && !(b0 == 0xF0 && b1 < 0x90) && !(b0 == 0xF4 && b1 >= 0x90))
				cp = ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) | ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu), len = 4;
		}
		if (len == 0)
		{
			out.push_back('?');
			++i;
			continue;
		}
		i += len;
		if (cp >= 0xA0 && cp <= 0xFF)
		{
			out.push_back(char(cp));
			continue;
		}
		char mapped = '?';
		if (cp <= 0xFFFF)
		{
			for (size_t k = 0; k < Cp1252High.size(); ++k)
			{
				if (Cp1252High[k] == cp)
				{
					mapped = char(0x80 + k);
					break;
				}
			}
		}
		out.push_back(mapped);
	}
	return out;
}

inline constexpr int hexNibble(char c) noexcept
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return 10 + (c - 'a');
	if (c >= 'A' && c <= 'F')
		return 10 + (c - 'A');
	return -1;
}

// Strict SA-MP {RRGGBB} color tag parser: requires exact '{' + 6 ASCII hex digits + '}'.
// Rejects leading spaces, '+', '-', '0x', and non-hex tokens like "{player}".
inline constexpr bool parseHexColor6(std::string_view s, size_t at, uint32_t& outRgb) noexcept
{
	if (at + 8 > s.size() || s[at] != '{' || s[at + 7] != '}')
		return false;
	uint32_t rgb = 0;
	for (size_t i = 1; i <= 6; ++i)
	{
		const int n = hexNibble(s[at + i]);
		if (n < 0)
			return false;
		rgb = (rgb << 4) | static_cast<uint32_t>(n);
	}
	outRgb = rgb;
	return true;
}

inline std::string stripHexColors(std::string_view s)
{
	std::string out;
	out.reserve(s.size());
	uint32_t rgb = 0;
	for (size_t i = 0; i < s.size(); ++i)
	{
		if (parseHexColor6(s, i, rgb))
		{
			i += 7;
			continue;
		}
		out.push_back(s[i]);
	}
	return out;
}

#ifdef _WIN32
std::wstring utf8ToWide(std::string_view s);
std::string wideToUtf8(std::wstring_view ws);
#endif
}
