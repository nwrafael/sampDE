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
}

int main()
{
	testDefaultsOnEmpty();
	testParseValidCrlfWhitespaceBomAndMalformed();
	testClampingAndInvalidValues();
	testPreserveUnknownKeysAndOrdering();
	testRoundTripFileAndActiveStore();
	testSetStringSanitizesNewlines();
	if (failures != 0)
	{
		std::fprintf(stderr, "config_test: %d failure(s)\n", failures);
		return 1;
	}
	std::puts("config_test: ok");
	return 0;
}
