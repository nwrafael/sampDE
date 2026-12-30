#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// SA-MP 0.3.7-R5 compatible sa-mp.cfg persistence.
namespace sampde::config
{
constexpr int MinPageSize = 10;
constexpr int MaxPageSize = 20;
constexpr int DefaultPageSize = 10;

constexpr int MinFontSize = -3;
constexpr int MaxFontSize = 5;
constexpr int DefaultFontSize = 0;

constexpr int MinFpsLimit = 20;
constexpr int MaxFpsLimit = 90;

constexpr int MinMapCacheTtlDays = 1;
constexpr int MaxMapCacheTtlDays = 90;
constexpr int DefaultMapCacheTtlDays = 21;

constexpr int MinFarObjectsDist = 300;
constexpr int MaxFarObjectsDist = 2000;
constexpr int DefaultFarObjectsDist = 900;

constexpr int32_t MinSkinId = 0;
constexpr int32_t MaxSkinId = 311;
constexpr int32_t InvalidSkinId = 74;
constexpr int32_t MaxSkinVariationIndex = 31;

constexpr int DefaultFontWeight = 0; // 0 = bold (FW_BOLD), 1 = normal (FW_NORMAL)
constexpr const char* DefaultFontFace = "Arial";

struct Settings
{
	int pageSize = DefaultPageSize;
	int fontSize = DefaultFontSize;
	int fpsLimit = 0; // 0 = unset/uncapped; non-zero clamped to [20, 90]
	bool timestamp = false;
	bool disableHeadMove = false;
	bool audioMsgOff = false;
	bool noNameTagStatus = false;
	bool audioProxyOff = false;
	std::string fontFace = DefaultFontFace;
	int fontWeight = DefaultFontWeight;
	bool ime = false;
	bool multicore = true;
	bool directMode = false;
	bool noHudScaleFix = false;
	bool logUrls = false;
	bool customMap = true;
	bool mapCache = true;
	int mapCacheTtlDays = DefaultMapCacheTtlDays;
	bool farObjects = true;
	int farObjectsDist = DefaultFarObjectsDist;
	std::map<int32_t, int32_t> skinVariations;
};

// In-memory representation of a sa-mp.cfg file preserving key order, unknown keys, and non-KV lines.
class File
{
public:
	static File parse(std::string_view text);
	std::string serialize() const;

	bool loadFromFile(const std::filesystem::path& path);
	bool saveToFile(const std::filesystem::path& path) const;

	bool has(std::string_view key) const;
	std::optional<std::string> getRaw(std::string_view key) const;
	std::optional<int> getInt(std::string_view key) const;
	std::optional<std::string> getString(std::string_view key) const;

	void setInt(std::string_view key, int value);
	void setBool(std::string_view key, bool value);
	void setString(std::string_view key, std::string_view value);
	void remove(std::string_view key);

	std::optional<int32_t> skinVariation(int32_t skinId) const;
	bool setSkinVariation(int32_t skinId, int32_t varIdx);
	bool clearSkinVariation(int32_t skinId);
	void clearAllSkinVariations();

	Settings settings() const;

private:
	struct Entry
	{
		bool isKeyValue = false;
		bool quoted = false;
		std::string key;
		std::string value;
		std::string raw; // used when !isKeyValue
	};

	std::vector<Entry> entries;

	Entry* findLast(std::string_view key);
	const Entry* findLast(std::string_view key) const;
};

// Thread-safe active client config store. Call load() once at startup; setters persist immediately.
Settings load(const std::filesystem::path& path);
Settings current();
bool setInt(std::string_view key, int value);
bool setBool(std::string_view key, bool value);
bool setString(std::string_view key, std::string_view value);
std::optional<int32_t> skinVariation(int32_t skinId);
bool setSkinVariation(int32_t skinId, int32_t varIdx);
bool clearSkinVariation(int32_t skinId);
bool clearAllSkinVariations();
bool save();
}
