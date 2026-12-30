#include "custom_models.hpp"
#include "dangling_vanilla_models.hpp"
#include "encoding.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace
{
int failures = 0;

void check(bool cond, const char* expr, int line)
{
	if (!cond)
	{
		std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, line, expr);
		++failures;
	}
}

#define CHECK(x) check((x), #x, __LINE__)

void testIsAscii()
{
	using sampde::encoding::isAscii;

	CHECK(isAscii(std::string_view {}));
	CHECK(isAscii(""));
	CHECK(isAscii("Hello, SA-MP 0.3.7-R5!"));

	// All 128 ASCII bytes including embedded NUL (0x00) and DEL (0x7F).
	std::string allAscii;
	allAscii.reserve(128);
	for (int b = 0; b < 128; ++b)
		allAscii.push_back(char(b));
	CHECK(isAscii(allAscii));

	// Every non-ASCII byte 0x80..0xFF must return false.
	for (int b = 0x80; b <= 0xFF; ++b)
	{
		std::string s = "abc";
		s.push_back(char(b));
		s.append("def");
		CHECK(!isAscii(s));
	}
}

void testIsValidUtf8()
{
	using sampde::encoding::isValidUtf8;

	// Empty and ASCII (including embedded NUL).
	CHECK(isValidUtf8(std::string_view {}));
	CHECK(isValidUtf8(""));
	CHECK(isValidUtf8(std::string_view("a\0b", 3)));

	// Valid 1/2/3/4-byte boundary codepoints.
	CHECK(isValidUtf8("\x00"));                              // U+0000
	CHECK(isValidUtf8("\x7F"));                              // U+007F
	CHECK(isValidUtf8("\xC2\x80"));                          // U+0080 (min 2-byte)
	CHECK(isValidUtf8("\xDF\xBF"));                          // U+07FF (max 2-byte)
	CHECK(isValidUtf8("\xE0\xA0\x80"));                      // U+0800 (min 3-byte)
	CHECK(isValidUtf8("\xED\x9F\xBF"));                      // U+D7FF (before surrogates)
	CHECK(isValidUtf8("\xEE\x80\x80"));                      // U+E000 (after surrogates)
	CHECK(isValidUtf8("\xEF\xBF\xBF"));                      // U+FFFF (max 3-byte)
	CHECK(isValidUtf8("\xF0\x90\x80\x80"));                  // U+10000 (min 4-byte)
	CHECK(isValidUtf8("\xF4\x8F\xBF\xBF"));                  // U+10FFFF (max Unicode)
	CHECK(isValidUtf8("S\xC3\xA3o Paulo \xE2\x82\xAC \xF0\x9F\x94\xA5"));

	// Overlong encodings must be rejected.
	CHECK(!isValidUtf8("\xC0\x80"));                         // overlong NUL
	CHECK(!isValidUtf8("\xC0\xAF"));                         // overlong '/'
	CHECK(!isValidUtf8("\xC1\xBF"));                         // overlong 0x7F
	CHECK(!isValidUtf8("\xE0\x80\x80"));                     // 3-byte overlong NUL
	CHECK(!isValidUtf8("\xE0\x9F\xBF"));                     // 3-byte overlong U+07FF
	CHECK(!isValidUtf8("\xF0\x80\x80\x80"));                 // 4-byte overlong NUL
	CHECK(!isValidUtf8("\xF0\x8F\xBF\xBF"));                 // 4-byte overlong U+FFFF

	// UTF-16 surrogates U+D800..U+DFFF must be rejected.
	CHECK(!isValidUtf8("\xED\xA0\x80"));                     // U+D800
	CHECK(!isValidUtf8("\xED\xAD\xBF"));                     // U+DB7F
	CHECK(!isValidUtf8("\xED\xAE\x80"));                     // U+DB80
	CHECK(!isValidUtf8("\xED\xAF\xBF"));                     // U+DBFF
	CHECK(!isValidUtf8("\xED\xB0\x80"));                     // U+DC00
	CHECK(!isValidUtf8("\xED\xBF\xBF"));                     // U+DFFF

	// Above U+10FFFF and invalid lead bytes must be rejected.
	CHECK(!isValidUtf8("\xF4\x90\x80\x80"));                 // U+110000
	CHECK(!isValidUtf8("\xF4\xBF\xBF\xBF"));
	CHECK(!isValidUtf8("\xF5\x80\x80\x80"));
	CHECK(!isValidUtf8("\xF8\x88\x80\x80\x80"));
	CHECK(!isValidUtf8("\xFE"));
	CHECK(!isValidUtf8("\xFF"));

	// Lone continuation bytes and non-continuation trailing bytes.
	CHECK(!isValidUtf8("\x80"));
	CHECK(!isValidUtf8("\xBF"));
	CHECK(!isValidUtf8("\xC2\x20"));
	CHECK(!isValidUtf8("\xE2\x82\x20"));
	CHECK(!isValidUtf8("\xF0\x90\x80\x20"));

	// Truncated sequences.
	CHECK(!isValidUtf8("\xC2"));
	CHECK(!isValidUtf8("\xE2"));
	CHECK(!isValidUtf8("\xE2\x82"));
	CHECK(!isValidUtf8("\xF0"));
	CHECK(!isValidUtf8("\xF0\x90"));
	CHECK(!isValidUtf8("\xF0\x90\x80"));
	CHECK(!isValidUtf8("ok\xE2\x82"));
}

void testEncodeUtf8()
{
	using sampde::encoding::encodeUtf8;
	using sampde::encoding::isValidUtf8;

	char buf[4] = {};

	// 1-byte boundaries.
	CHECK(encodeUtf8(0x00, buf) == 1 && buf[0] == '\0');
	CHECK(encodeUtf8('A', buf) == 1 && buf[0] == 'A');
	CHECK(encodeUtf8(0x7F, buf) == 1 && uint8_t(buf[0]) == 0x7F);

	// 2-byte boundaries.
	CHECK(encodeUtf8(0x80, buf) == 2 && std::string_view(buf, 2) == "\xC2\x80");
	CHECK(encodeUtf8(0xE3, buf) == 2 && std::string_view(buf, 2) == "\xC3\xA3"); // 'ã'
	CHECK(encodeUtf8(0x7FF, buf) == 2 && std::string_view(buf, 2) == "\xDF\xBF");

	// 3-byte boundaries.
	CHECK(encodeUtf8(0x800, buf) == 3 && std::string_view(buf, 3) == "\xE0\xA0\x80");
	CHECK(encodeUtf8(0x20AC, buf) == 3 && std::string_view(buf, 3) == "\xE2\x82\xAC"); // '€'
	CHECK(encodeUtf8(0xD7FF, buf) == 3 && std::string_view(buf, 3) == "\xED\x9F\xBF");
	CHECK(encodeUtf8(0xE000, buf) == 3 && std::string_view(buf, 3) == "\xEE\x80\x80");
	CHECK(encodeUtf8(0xFFFF, buf) == 3 && std::string_view(buf, 3) == "\xEF\xBF\xBF");

	// 4-byte boundaries.
	CHECK(encodeUtf8(0x10000, buf) == 4 && std::string_view(buf, 4) == "\xF0\x90\x80\x80");
	CHECK(encodeUtf8(0x1F525, buf) == 4 && std::string_view(buf, 4) == "\xF0\x9F\x94\xA5"); // '🔥'
	CHECK(encodeUtf8(0x10FFFF, buf) == 4 && std::string_view(buf, 4) == "\xF4\x8F\xBF\xBF");

	// Invalid Unicode scalar values (surrogates & > U+10FFFF) must emit U+FFFD (EF BF BD).
	for (const uint32_t bad : { 0xD800u, 0xDBFFu, 0xDC00u, 0xDFFFu, 0x110000u, 0x1FFFFFu, 0xFFFFFFFFu })
	{
		const size_t n = encodeUtf8(bad, buf);
		CHECK(n == 3);
		CHECK(std::string_view(buf, n) == "\xEF\xBF\xBD");
		CHECK(isValidUtf8(std::string_view(buf, n)));
	}
}

void testCp1252ToUtf8()
{
	using sampde::encoding::Cp1252High;
	using sampde::encoding::cp1252ToUtf8;
	using sampde::encoding::encodeUtf8;
	using sampde::encoding::isValidUtf8;

	// Empty strings and default-constructed string_view (null data pointer).
	CHECK(cp1252ToUtf8(std::string_view {}).empty());
	CHECK(cp1252ToUtf8("").empty());

	char small[8] = { 'X', 'X', 'X', 'X', 'X', 'X', 'X', 'X' };
	CHECK(cp1252ToUtf8(std::string_view {}, small, sizeof(small)) == 0);
	CHECK(small[0] == '\0');
	CHECK(cp1252ToUtf8("abc", small, 0) == 0);
	CHECK(cp1252ToUtf8("abc", nullptr, 8) == 0);
	CHECK(cp1252ToUtf8("abc", small, 1) == 0 && small[0] == '\0');

	// Full 0x80..0x9F Windows-1252 table (each single byte is invalid UTF-8, so it decodes as CP1252).
	for (size_t k = 0; k < Cp1252High.size(); ++k)
	{
		const char b = char(0x80 + k);
		const std::string_view in(&b, 1);
		char expectedBuf[4] = {};
		const size_t expectedLen = encodeUtf8(Cp1252High[k], expectedBuf);
		const std::string_view expected(expectedBuf, expectedLen);

		const std::string got = cp1252ToUtf8(in);
		CHECK(got == expected);
		CHECK(isValidUtf8(got));

		char dst[8] = {};
		const size_t n = cp1252ToUtf8(in, dst, sizeof(dst));
		CHECK(n == expectedLen);
		CHECK(std::string_view(dst, n) == expected);
		CHECK(dst[n] == '\0');
	}

	// Spot-check notable Windows-1252 characters: €, „, …, •, –, —, ™.
	CHECK(cp1252ToUtf8("\x80") == "\xE2\x82\xAC"); // €
	CHECK(cp1252ToUtf8("\x84") == "\xE2\x80\x9E"); // „
	CHECK(cp1252ToUtf8("\x85") == "\xE2\x80\xA6"); // …
	CHECK(cp1252ToUtf8("\x95") == "\xE2\x80\xA2"); // •
	CHECK(cp1252ToUtf8("\x96") == "\xE2\x80\x93"); // –
	CHECK(cp1252ToUtf8("\x97") == "\xE2\x80\x94"); // —
	CHECK(cp1252ToUtf8("\x99") == "\xE2\x84\xA2"); // ™

	// Full 0xA0..0xFF Latin-1 supplement range.
	for (int b = 0xA0; b <= 0xFF; ++b)
	{
		const char c = char(b);
		char expectedBuf[4] = {};
		const size_t expectedLen = encodeUtf8(uint32_t(b), expectedBuf);
		CHECK(cp1252ToUtf8(std::string_view(&c, 1)) == std::string_view(expectedBuf, expectedLen));
	}

	// Accented PT-BR CP1252 sentence -> UTF-8.
	const std::string_view ptbrCp1252 = "S\xE3o Paulo, a\xE7\xE3o, cora\xE7\xE3o, caf\xE9 \x80 \x99";
	const std::string_view ptbrUtf8 = "S\xC3\xA3o Paulo, a\xC3\xA7\xC3\xA3o, cora\xC3\xA7\xC3\xA3o, caf\xC3\xA9 \xE2\x82\xAC \xE2\x84\xA2";
	CHECK(cp1252ToUtf8(ptbrCp1252) == ptbrUtf8);
	// Already valid UTF-8 passes through unchanged.
	CHECK(cp1252ToUtf8(ptbrUtf8) == ptbrUtf8);

	// Embedded NUL preservation in ASCII, UTF-8, and CP1252 inputs.
	const std::string_view nulAscii("hi\0there", 8);
	CHECK(cp1252ToUtf8(nulAscii) == nulAscii);
	const std::string_view nulCp1252("a\0\x80", 3);
	const std::string nulCp1252Expected = std::string("a\0\xE2\x82\xAC", 5);
	CHECK(cp1252ToUtf8(nulCp1252) == nulCp1252Expected);

	// Buffer overload must never split a 2/3/4-byte UTF-8 sequence and must always NUL-terminate.
	const std::array<std::string_view, 4> truncCases = {
		"a\xC3\xA3z",                  // 2-byte UTF-8
		"a\xE2\x82\xACz",              // 3-byte UTF-8
		"a\xF0\x9F\x94\xA5z",          // 4-byte UTF-8
		"a\x80\xE3z",                  // CP1252 -> 1 + 3 + 2 + 1 = 7 UTF-8 bytes
	};
	for (const std::string_view input : truncCases)
	{
		const std::string full = cp1252ToUtf8(input);
		for (size_t dstSize = 1; dstSize <= full.size() + 2; ++dstSize)
		{
			std::string buf(dstSize + 1, char(0xCC)); // trailing canary byte
			const size_t n = cp1252ToUtf8(input, buf.data(), dstSize);
			CHECK(n < dstSize);
			CHECK(buf[n] == '\0');
			CHECK(uint8_t(buf[dstSize]) == 0xCC);
			CHECK(isValidUtf8(std::string_view(buf.data(), n)));
			CHECK(full.substr(0, n) == std::string_view(buf.data(), n));
		}
	}
}

void testUtf8ToCp1252AndRoundTrip()
{
	using sampde::encoding::Cp1252High;
	using sampde::encoding::cp1252ToUtf8;
	using sampde::encoding::encodeUtf8;
	using sampde::encoding::utf8ToCp1252;

	CHECK(utf8ToCp1252(std::string_view {}).empty());
	CHECK(utf8ToCp1252("").empty());
	CHECK(utf8ToCp1252("ASCII 123") == "ASCII 123");
	CHECK(utf8ToCp1252(std::string_view("a\0b", 3)) == std::string_view("a\0b", 3));

	// Lossless round-trip for every single byte 0x00..0xFF.
	for (int b = 0; b <= 0xFF; ++b)
	{
		const uint32_t cp = b < 0x80 ? uint32_t(b) : b < 0xA0 ? uint32_t(Cp1252High[b - 0x80]) : uint32_t(b);
		char utf8Buf[4] = {};
		const size_t len = encodeUtf8(cp, utf8Buf);
		const std::string back = utf8ToCp1252(std::string_view(utf8Buf, len));
		CHECK(back.size() == 1);
		CHECK(uint8_t(back[0]) == uint8_t(b));
	}

	// PT-BR round-trip.
	const std::string_view ptbrUtf8 = "S\xC3\xA3o Paulo, a\xC3\xA7\xC3\xA3o, cora\xC3\xA7\xC3\xA3o, caf\xC3\xA9 \xE2\x82\xAC \xE2\x84\xA2";
	const std::string_view ptbrCp1252 = "S\xE3o Paulo, a\xE7\xE3o, cora\xE7\xE3o, caf\xE9 \x80 \x99";
	CHECK(utf8ToCp1252(ptbrUtf8) == ptbrCp1252);
	CHECK(cp1252ToUtf8(utf8ToCp1252(ptbrUtf8)) == ptbrUtf8);

	// Unrepresentable Unicode codepoints (emoji, CJK, Cyrillic) fall back to '?'.
	CHECK(utf8ToCp1252("Hi \xF0\x9F\x94\xA5!") == "Hi ?!");           // 🔥
	CHECK(utf8ToCp1252("\xE4\xB8\xAD\xE6\x96\x87") == "??");           // 中文
	CHECK(utf8ToCp1252("\xD0\x96") == "?");                            // Ж

	// Malformed UTF-8 sequences fall back to '?' without crashing.
	CHECK(utf8ToCp1252("\xC0\x80") == "??");                           // overlong
	CHECK(utf8ToCp1252("\xED\xA0\x80") == "???");                      // surrogate
	CHECK(utf8ToCp1252("\xF4\x90\x80\x80") == "????");                 // > U+10FFFF
	CHECK(utf8ToCp1252("a\xE2\x82") == "a??");                         // truncated
	CHECK(utf8ToCp1252("\x80\xBF") == "??");                           // lone continuations
}

void testEncodingDeterministicFuzz()
{
	using sampde::encoding::cp1252ToUtf8;
	using sampde::encoding::isValidUtf8;
	using sampde::encoding::utf8ToCp1252;

	uint32_t rng = 0xDEADBEEFu;
	auto next = [&]() {
		rng ^= rng << 13;
		rng ^= rng >> 17;
		rng ^= rng << 5;
		return rng;
	};

	for (int iter = 0; iter < 500; ++iter)
	{
		const size_t len = next() % 65;
		std::string s(len, '\0');
		for (size_t i = 0; i < len; ++i)
			s[i] = char(next() & 0xFFu);

		const std::string utf8 = cp1252ToUtf8(s);
		CHECK(isValidUtf8(utf8));

		const size_t bufSize = (next() % 32) + 1;
		std::string buf(bufSize, '\0');
		const size_t written = cp1252ToUtf8(s, buf.data(), bufSize);
		CHECK(written < bufSize);
		CHECK(buf[written] == '\0');
		CHECK(isValidUtf8(std::string_view(buf.data(), written)));

		const std::string cp1252 = utf8ToCp1252(s);
		CHECK(cp1252.size() <= s.size());
	}
}

void testDanglingVanillaModelsInvariants()
{
	using sampde::custom_models::kDanglingVanillaModels;

	constexpr size_t count = std::size(kDanglingVanillaModels);
	const auto* begin = std::begin(kDanglingVanillaModels);
	const auto* end = std::end(kDanglingVanillaModels);

	CHECK(count == 964);
	CHECK(std::is_sorted(begin, end));

	// Strictly increasing (zero duplicates) and within documented vanilla bounds [290, 18630].
	for (size_t i = 0; i < count; ++i)
	{
		CHECK(kDanglingVanillaModels[i] >= 290);
		CHECK(kDanglingVanillaModels[i] <= 18630);
		if (i + 1 < count)
			CHECK(kDanglingVanillaModels[i] < kDanglingVanillaModels[i + 1]);
	}

	// Exhaustive binary_search lookup for every table member.
	for (const uint16_t id : kDanglingVanillaModels)
		CHECK(std::binary_search(begin, end, id));

	// Explicit boundary and gap checks.
	CHECK(kDanglingVanillaModels[0] == 812);
	CHECK(kDanglingVanillaModels[count - 1] == 18630);
	CHECK(std::binary_search(begin, end, uint16_t(812)));
	CHECK(std::binary_search(begin, end, uint16_t(4241)));
	CHECK(std::binary_search(begin, end, uint16_t(13500)));
	CHECK(std::binary_search(begin, end, uint16_t(18630)));

	for (const uint16_t missing : { uint16_t(0), uint16_t(289), uint16_t(290), uint16_t(811), uint16_t(813),
		     uint16_t(4245), uint16_t(13562), uint16_t(18620), uint16_t(18631), uint16_t(65535) })
	{
		CHECK(!std::binary_search(begin, end, missing));
	}
}

void testHexColorTags()
{
	using sampde::encoding::parseHexColor6;
	using sampde::encoding::stripHexColors;

	uint32_t rgb = 0;
	CHECK(parseHexColor6("{FF00AA}", 0, rgb) && rgb == 0xFF00AAu);
	CHECK(parseHexColor6("{00ff7f}", 0, rgb) && rgb == 0x00FF7Fu);
	CHECK(parseHexColor6("xx{123456}extra", 2, rgb) && rgb == 0x123456u);
	CHECK(!parseHexColor6("{12345}", 0, rgb));
	CHECK(!parseHexColor6("{12345G}", 0, rgb));
	CHECK(!parseHexColor6("{ 12345}", 0, rgb));
	CHECK(!parseHexColor6("123456", 0, rgb));

	CHECK(stripHexColors("plain text") == "plain text");
	CHECK(stripHexColors("{FF0000}Red {00ff00}Green") == "Red Green");
	CHECK(stripHexColors("{12345}not6 {ZZZZZZ}bad {123456") == "{12345}not6 {ZZZZZZ}bad {123456");
	CHECK(stripHexColors("{{AABBCC}}") == "{}");
}

void testObjectShadowSidecar()
{
	using namespace sampde::custom_models;
	CHECK(SidecarKindObjectShadow == 3);
	CHECK(sizeof(SidecarHeader) == 32);
	CHECK(sizeof(SidecarModel) == 152);

	// Build a minimal sidecar buffer with 2 ObjectShadow records (car mod 1000 + parachute 3131).
	SidecarHeader hdr {};
	hdr.magic = SidecarMagic;
	hdr.version = SidecarVersion;
	hdr.modelCount = 2;
	hdr.animCount = 0;
	hdr.colOffset = sizeof(SidecarHeader) + 2 * sizeof(SidecarModel);
	hdr.colSize = 0;

	SidecarModel m0 {};
	m0.id = 1000;
	m0.kind = SidecarKindObjectShadow;
	m0.drawDist = 100.0f;
	std::strncpy(m0.name, "spl_b_mar_m", sizeof(m0.name) - 1);
	std::strncpy(m0.ueAssetPath, "/Game/SampDE/Models/Vanilla/SM_1000.SM_1000", sizeof(m0.ueAssetPath) - 1);

	SidecarModel m1 {};
	m1.id = 3131;
	m1.kind = SidecarKindObjectShadow;
	m1.drawDist = 150.0f;
	std::strncpy(m1.name, "para_pack", sizeof(m1.name) - 1);
	std::strncpy(m1.ueAssetPath, "/Game/SampDE/Models/Vanilla/SM_3131.SM_3131", sizeof(m1.ueAssetPath) - 1);

	std::vector<uint8_t> buf(sizeof(SidecarHeader) + 2 * sizeof(SidecarModel));
	std::memcpy(buf.data(), &hdr, sizeof(hdr));
	std::memcpy(buf.data() + sizeof(hdr), &m0, sizeof(m0));
	std::memcpy(buf.data() + sizeof(hdr) + sizeof(m0), &m1, sizeof(m1));

	SidecarHeader parsed {};
	CHECK(validateSidecarBuffer(buf.data(), buf.size(), &parsed));
	CHECK(parsed.modelCount == 2);

	SidecarModel out0 {}, out1 {};
	std::memcpy(&out0, buf.data() + sizeof(SidecarHeader), sizeof(out0));
	std::memcpy(&out1, buf.data() + sizeof(SidecarHeader) + sizeof(SidecarModel), sizeof(out1));
	CHECK(out0.id == 1000 && out0.kind == SidecarKindObjectShadow);
	CHECK(out1.id == 3131 && out1.kind == SidecarKindObjectShadow);

	// Verify real cooked sampde_vanilla_fallback.dat if present on disk.
	const std::filesystem::path fallbackPath =
		"/home/sway/Documents/sampde/.dev/scratch/iter2-cook-out/sampde_vanilla_fallback.dat";
	std::error_code ec;
	if (std::filesystem::exists(fallbackPath, ec))
	{
		std::ifstream f(fallbackPath, std::ios::binary | std::ios::ate);
		CHECK(f.is_open());
		const auto sz = f.tellg();
		CHECK(sz > 0);
		std::vector<uint8_t> fbuf(static_cast<size_t>(sz));
		f.seekg(0);
		f.read(reinterpret_cast<char*>(fbuf.data()), sz);
		SidecarHeader fhdr {};
		CHECK(validateSidecarBuffer(fbuf.data(), fbuf.size(), &fhdr));
		size_t shadowCount = 0;
		bool saw1000 = false;
		bool saw3131 = false;
		for (uint32_t i = 0; i < fhdr.modelCount; ++i)
		{
			SidecarModel m {};
			std::memcpy(&m, fbuf.data() + sizeof(SidecarHeader) + size_t(i) * sizeof(SidecarModel), sizeof(m));
			if (m.kind == SidecarKindObjectShadow)
			{
				++shadowCount;
				if (m.id == 1000)
					saw1000 = true;
				if (m.id == 3131)
					saw3131 = true;
			}
		}
		CHECK(shadowCount > 0);
		CHECK(saw1000);
		CHECK(saw3131);
	}
}
}

int main()
{
	testIsAscii();
	testIsValidUtf8();
	testEncodeUtf8();
	testCp1252ToUtf8();
	testUtf8ToCp1252AndRoundTrip();
	testEncodingDeterministicFuzz();
	testDanglingVanillaModelsInvariants();
	testHexColorTags();
	testObjectShadowSidecar();

	if (failures != 0)
	{
		std::fprintf(stderr, "encoding_models_test: %d failure(s)\n", failures);
		return EXIT_FAILURE;
	}
	std::puts("encoding_models_test: ok");
	return EXIT_SUCCESS;
}
