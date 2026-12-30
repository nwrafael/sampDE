#include "config.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace
{
int failures = 0;

#define CHECK(expr)                                                                                      \
	do                                                                                                   \
	{                                                                                                    \
		if (!(expr))                                                                                     \
		{                                                                                                \
			std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);                         \
			++failures;                                                                                  \
		}                                                                                                \
	} while (false)

void testDefaultsOnEmpty()
{
	const auto file = sampde::config::File::parse("");
	const auto s = file.settings();
	CHECK(s.pageSize == 10);
	CHECK(s.fontSize == 0);
	CHECK(s.fpsLimit == 0);
	CHECK(!s.timestamp);
	CHECK(!s.disableHeadMove);
	CHECK(!s.audioMsgOff);
	CHECK(!s.noNameTagStatus);
	CHECK(!s.audioProxyOff);
	CHECK(s.fontFace == "Arial");
	CHECK(s.fontWeight == 0);
	CHECK(!s.ime);
	CHECK(s.multicore);
	CHECK(!s.directMode);
	CHECK(!s.noHudScaleFix);
	CHECK(!s.logUrls);
	CHECK(s.customMap);
}

void testParseValidCrlfWhitespaceBomAndMalformed()
{
	const std::string raw =
		"\xEF\xBB\xBF"
		"# user comment\r\n"
		"; another comment\r\n"
		"\r\n"
		"  pagesize = 16  \r\n"
		"FONTSIZE=-2\r\n"
		"fpslimit=75\n"
		"timestamp = 1\r\n"
		"disableheadmove=1\r\n"
		"audiomsgoff=1\n"
		"nonametagstatus=1\r\n"
		"audioproxyoff=1\n"
		"fontface=\"Verdana\"\r\n"
		"fontweight=1\r\n"
		"ime=1\n"
		"multicore=0\n"
		"directmode=1\n"
		"nohudscalefix=1\n"
		"logurls=1\n"
		"malformed line without equals\r\n"
		"=missing_key\r\n"
		"unknown_custom_key=hello world\r\n";

	const auto file = sampde::config::File::parse(raw);
	const auto s = file.settings();
	CHECK(s.pageSize == 16);
	CHECK(s.fontSize == -2);
	CHECK(s.fpsLimit == 75);
	CHECK(s.timestamp);
	CHECK(s.disableHeadMove);
	CHECK(s.audioMsgOff);
	CHECK(s.noNameTagStatus);
	CHECK(s.audioProxyOff);
	CHECK(s.fontFace == "Verdana");
	CHECK(s.fontWeight == 1);
	CHECK(s.ime);
	CHECK(!s.multicore);
	CHECK(s.directMode);
	CHECK(s.noHudScaleFix);
	CHECK(s.logUrls);
	CHECK(file.getString("unknown_custom_key") == std::optional<std::string>("hello world"));
}

void testClampingAndInvalidValues()
{
	{
		const auto f = sampde::config::File::parse(
			"pagesize=3\n"
			"fontsize=-99\n"
			"fpslimit=5\n"
			"fontweight=7\n");
		const auto s = f.settings();
		CHECK(s.pageSize == 10);
		CHECK(s.fontSize == -3);
		CHECK(s.fpsLimit == 20);
		CHECK(s.fontWeight == 0);
	}
	{
		const auto f = sampde::config::File::parse(
			"pagesize=99\n"
			"fontsize=42\n"
			"fpslimit=240\n");
		const auto s = f.settings();
		CHECK(s.pageSize == 20);
		CHECK(s.fontSize == 5);
		CHECK(s.fpsLimit == 90);
	}
	{
		const auto f = sampde::config::File::parse(
			"pagesize=abc\n"
			"fontsize=1.5\n"
			"fpslimit=0\n"
			"timestamp=notanint\n"
			"fontface=\"\"\n");
		const auto s = f.settings();
		CHECK(s.pageSize == 10);
		CHECK(s.fontSize == 0);
		CHECK(s.fpsLimit == 0);
		CHECK(!s.timestamp);
		CHECK(s.fontFace == "Arial");
	}
}

void testPreserveUnknownKeysAndOrdering()
{
	auto f = sampde::config::File::parse(
		"# keep comment\n"
		"custom_first=foo\n"
		"fontsize=0\n"
		"custom_mid=\"bar baz\"\n"
		"pagesize=10\n"
		"custom_last=42\n");

	f.setInt("fontsize", 3);
	f.setInt("pagesize", 18);
	f.setBool("timestamp", true);
	f.setString("fontface", "Tahoma");

	const std::string expected =
		"# keep comment\n"
		"custom_first=foo\n"
		"fontsize=3\n"
		"custom_mid=\"bar baz\"\n"
		"pagesize=18\n"
		"custom_last=42\n"
		"timestamp=1\n"
		"fontface=\"Tahoma\"\n";
	CHECK(f.serialize() == expected);
}

void testRoundTripFileAndActiveStore()
{
	const auto dir = std::filesystem::temp_directory_path() / "sampde_config_test_dir" / "nested";
	const auto cfgPath = dir / "sa-mp.cfg";
	std::error_code ec;
	std::filesystem::remove_all(dir.parent_path(), ec);

	// Load missing file -> defaults, then persist changes (auto-creating parent dirs).
	const auto initial = sampde::config::load(cfgPath);
	CHECK(initial.pageSize == 10);
	CHECK(initial.fontSize == 0);

	CHECK(sampde::config::setInt("fontsize", 2));
	CHECK(sampde::config::setInt("pagesize", 15));
	CHECK(sampde::config::setBool("timestamp", true));
	CHECK(sampde::config::setInt("fpslimit", 60));
	CHECK(sampde::config::setBool("disableheadmove", true));
	CHECK(sampde::config::setBool("audiomsgoff", true));
	CHECK(sampde::config::setBool("nonametagstatus", true));
	CHECK(std::filesystem::exists(cfgPath));

	// Append a custom user key directly on disk to verify preservation on next reload + save.
	{
		std::ofstream append(cfgPath, std::ios::app);
		append << "user_mod_setting=999\n";
	}

	const auto reloaded = sampde::config::load(cfgPath);
	CHECK(reloaded.fontSize == 2);
	CHECK(reloaded.pageSize == 15);
	CHECK(reloaded.timestamp);
	CHECK(reloaded.fpsLimit == 60);
	CHECK(reloaded.disableHeadMove);
	CHECK(reloaded.audioMsgOff);
	CHECK(reloaded.noNameTagStatus);

	// Update one key and verify user_mod_setting is still intact on disk.
	CHECK(sampde::config::setInt("fontsize", -1));
	{
		std::ifstream in(cfgPath);
		std::ostringstream ss;
		ss << in.rdbuf();
		const std::string content = ss.str();
		CHECK(content.find("fontsize=-1\n") != std::string::npos);
		CHECK(content.find("user_mod_setting=999\n") != std::string::npos);
	}

	std::filesystem::remove_all(dir.parent_path(), ec);
}

void testSetStringSanitizesNewlines()
{
	auto f = sampde::config::File::parse("fpslimit=60\n");
	f.setString("fontface", "Arial\r\nfpslimit=20\nmulticore=0");
	const std::string serialized = f.serialize();
	CHECK(serialized == "fpslimit=60\nfontface=\"Arialfpslimit=20multicore=0\"\n");

	const auto reparsed = sampde::config::File::parse(serialized);
	const auto s = reparsed.settings();
	CHECK(s.fpsLimit == 60);
	CHECK(s.multicore);
	CHECK(s.fontFace == "Arialfpslimit=20multicore=0");
}

void testBoundaryEdgeCases()
{
	// 1. Double-sign / sign-only integer inputs.
	{
		const auto f = sampde::config::File::parse(
			"pagesize=++15\n"
			"fpslimit=--60\n"
			"fontweight=-+1\n"
			"timestamp=+\n"
			"multicore=-\n"
			"fontsize=+3\n");
		CHECK(!f.getInt("pagesize").has_value());
		CHECK(!f.getInt("fpslimit").has_value());
		CHECK(!f.getInt("fontweight").has_value());
		CHECK(!f.getInt("timestamp").has_value());
		CHECK(!f.getInt("multicore").has_value());
		CHECK(f.getInt("fontsize") == std::optional<int>(3));
		const auto s = f.settings();
		CHECK(s.pageSize == 10);
		CHECK(s.fpsLimit == 0);
		CHECK(s.fontWeight == 0);
		CHECK(!s.timestamp);
		CHECK(s.multicore);
		CHECK(s.fontSize == 3);
	}
	// Known B12 edge case: "+-5" strips leading '+' in parseIntStrict, still clamps safely.
	{
		const auto f = sampde::config::File::parse("fontsize=+-5\n");
		const auto s = f.settings();
		CHECK(s.fontSize >= sampde::config::MinFontSize && s.fontSize <= sampde::config::MaxFontSize);
	}

	// 2. Negative fpslimit (non-zero clamps to MinFpsLimit = 20).
	{
		const auto f = sampde::config::File::parse("fpslimit=-10\n");
		CHECK(f.getInt("fpslimit") == std::optional<int>(-10));
		CHECK(f.settings().fpsLimit == sampde::config::MinFpsLimit);
	}

	// 3. Embedded and unclosed quotes.
	{
		const auto f = sampde::config::File::parse(
			"fontface=\"A\"B\"\n"
			"custom_unclosed=\"hello\n"
			"custom_mid=A\"B\n"
			"pagesize=\" 15 \"\n");
		CHECK(f.getString("fontface") == std::optional<std::string>("A\"B"));
		CHECK(f.settings().fontFace == "A\"B");
		CHECK(f.getString("custom_unclosed") == std::optional<std::string>("\"hello"));
		CHECK(f.getString("custom_mid") == std::optional<std::string>("A\"B"));
		CHECK(f.getInt("pagesize") == std::optional<int>(15));
	}

	// 4. Duplicate keys (case-insensitive, last wins; setInt updates last entry).
	{
		auto f = sampde::config::File::parse(
			"pagesize=12\n"
			"PAGESIZE=18\n"
			"fontface=\"Arial\"\n"
			"FontFace=\"Consolas\"\n");
		CHECK(f.settings().pageSize == 18);
		CHECK(f.settings().fontFace == "Consolas");
		f.setInt("pagesize", 14);
		CHECK(f.settings().pageSize == 14);
		CHECK(f.serialize().find("pagesize=12\nPAGESIZE=14\n") != std::string::npos);
	}

	// 5. Empty values fall back to defaults.
	{
		const auto f = sampde::config::File::parse(
			"pagesize=\n"
			"fontsize=\n"
			"fpslimit=\n"
			"fontface=\n"
			"timestamp=\n"
			"multicore=\n");
		CHECK(f.has("pagesize"));
		CHECK(f.getRaw("pagesize") == std::optional<std::string>(""));
		CHECK(!f.getInt("pagesize").has_value());
		const auto s = f.settings();
		CHECK(s.pageSize == sampde::config::DefaultPageSize);
		CHECK(s.fontSize == sampde::config::DefaultFontSize);
		CHECK(s.fpsLimit == 0);
		CHECK(s.fontFace == sampde::config::DefaultFontFace);
		CHECK(!s.timestamp);
		CHECK(s.multicore);
	}

	// 6. Huge integer clamping (INT_MAX / INT_MIN) and overflow rejection.
	{
		const auto f = sampde::config::File::parse(
			"pagesize=2147483647\n"
			"fontsize=-2147483648\n"
			"fpslimit=2147483647\n"
			"mapcache_ttl_days=2147483647\n"
			"farobjects_dist=-2147483648\n");
		const auto s = f.settings();
		CHECK(s.pageSize == sampde::config::MaxPageSize);
		CHECK(s.fontSize == sampde::config::MinFontSize);
		CHECK(s.fpsLimit == sampde::config::MaxFpsLimit);
		CHECK(s.mapCacheTtlDays == sampde::config::MaxMapCacheTtlDays);
		CHECK(s.farObjectsDist == sampde::config::MinFarObjectsDist);
	}
	{
		const auto f = sampde::config::File::parse(
			"pagesize=99999999999999999999\n"
			"fontsize=-99999999999999999999\n"
			"fpslimit=99999999999999999999\n");
		CHECK(!f.getInt("pagesize").has_value());
		CHECK(!f.getInt("fontsize").has_value());
		CHECK(!f.getInt("fpslimit").has_value());
		const auto s = f.settings();
		CHECK(s.pageSize == sampde::config::DefaultPageSize);
		CHECK(s.fontSize == sampde::config::DefaultFontSize);
		CHECK(s.fpsLimit == 0);
	}
}

void testSkinVariations()
{
	// 1. Parse valid, unsorted, duplicate, and malformed entries.
	{
		const auto f = sampde::config::File::parse(
			"skinvar=288:1, 105:2, bad, -1:2, 74:1, 312:1, 105:3, 280:-1, 280:99, 14:0, 1:2:3, , 0:1\n");
		const auto s = f.settings();
		CHECK(s.skinVariations.size() == 4);
		CHECK(f.skinVariation(0) == std::optional<int32_t>(1));
		CHECK(f.skinVariation(14) == std::optional<int32_t>(0));
		CHECK(f.skinVariation(105) == std::optional<int32_t>(3));
		CHECK(f.skinVariation(288) == std::optional<int32_t>(1));
		CHECK(!f.skinVariation(74).has_value());
		CHECK(!f.skinVariation(280).has_value());
		CHECK(!f.skinVariation(312).has_value());
		CHECK(!f.skinVariation(-1).has_value());
	}

	// 2. Sorting, deduplication, rejection of invalid IDs/indices, clear single, and key omission when empty.
	{
		auto f = sampde::config::File::parse("fontsize=1\n");
		CHECK(!f.setSkinVariation(-1, 1));
		CHECK(!f.setSkinVariation(74, 1));
		CHECK(!f.setSkinVariation(312, 1));
		CHECK(!f.setSkinVariation(288, -1));
		CHECK(!f.setSkinVariation(288, 32));
		CHECK(!f.has("skinvar"));

		CHECK(f.setSkinVariation(288, 1));
		CHECK(f.setSkinVariation(105, 2));
		CHECK(f.setSkinVariation(288, 3));
		CHECK(f.serialize() == "fontsize=1\nskinvar=105:2,288:3\n");
		CHECK(f.skinVariation(105) == std::optional<int32_t>(2));
		CHECK(f.skinVariation(288) == std::optional<int32_t>(3));

		CHECK(!f.clearSkinVariation(14));
		CHECK(f.clearSkinVariation(105));
		CHECK(f.serialize() == "fontsize=1\nskinvar=288:3\n");
		CHECK(!f.skinVariation(105).has_value());
		CHECK(f.skinVariation(288) == std::optional<int32_t>(3));

		CHECK(f.clearSkinVariation(288));
		CHECK(!f.has("skinvar"));
		CHECK(f.serialize() == "fontsize=1\n");
	}

	// 3. Active store round-trip and clearAllSkinVariations.
	{
		const auto dir = std::filesystem::temp_directory_path() / "sampde_config_skinvar_test";
		const auto cfgPath = dir / "sa-mp.cfg";
		std::error_code ec;
		std::filesystem::remove_all(dir, ec);

		sampde::config::load(cfgPath);
		CHECK(sampde::config::setSkinVariation(288, 2));
		CHECK(sampde::config::setSkinVariation(105, 1));
		CHECK(sampde::config::skinVariation(105) == std::optional<int32_t>(1));
		CHECK(sampde::config::skinVariation(288) == std::optional<int32_t>(2));

		const auto reloaded = sampde::config::load(cfgPath);
		CHECK(reloaded.skinVariations.size() == 2);
		CHECK(reloaded.skinVariations.at(105) == 1);
		CHECK(reloaded.skinVariations.at(288) == 2);

		CHECK(sampde::config::clearAllSkinVariations());
		CHECK(!sampde::config::skinVariation(105).has_value());
		CHECK(!sampde::config::skinVariation(288).has_value());
		const auto reloadedEmpty = sampde::config::load(cfgPath);
		CHECK(reloadedEmpty.skinVariations.empty());
		{
			std::ifstream in(cfgPath);
			std::ostringstream ss;
			ss << in.rdbuf();
			CHECK(ss.str().find("skinvar=") == std::string::npos);
		}
		std::filesystem::remove_all(dir, ec);
	}
}
}

int main()
{
	testDefaultsOnEmpty();
	testParseValidCrlfWhitespaceBomAndMalformed();
	testClampingAndInvalidValues();
	testPreserveUnknownKeysAndOrdering();
	testRoundTripFileAndActiveStore();
	testSetStringSanitizesNewlines();
	testBoundaryEdgeCases();
	testSkinVariations();
	if (failures != 0)
	{
		std::fprintf(stderr, "config_test: %d failure(s)\n", failures);
		return 1;
	}
	std::puts("config_test: ok");
	return 0;
}
