#include "config.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <fstream>
#include <mutex>
#include <sstream>

namespace sampde::config
{
namespace
{
	std::string_view trimAscii(std::string_view s)
	{
		while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
			s.remove_prefix(1);
		while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
			s.remove_suffix(1);
		return s;
	}

	bool iequalsAscii(std::string_view a, std::string_view b)
	{
		if (a.size() != b.size())
			return false;
		for (size_t i = 0; i < a.size(); ++i)
			if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
				return false;
		return true;
	}

	bool parseIntStrict(std::string_view s, int& out)
	{
		s = trimAscii(s);
		if (s.size() >= 2 && s.front() == '"' && s.back() == '"')
			s = trimAscii(s.substr(1, s.size() - 2));
		if (s.empty())
			return false;
		if (s.front() == '+')
			s.remove_prefix(1);
		if (s.empty())
			return false;
		int v = 0;
		const char* begin = s.data();
		const char* end = begin + s.size();
		const auto [ptr, ec] = std::from_chars(begin, end, v);
		if (ec != std::errc {} || ptr != end)
			return false;
		out = v;
		return true;
	}

	bool isValidSkinVarId(int32_t skinId)
	{
		return skinId >= MinSkinId && skinId <= MaxSkinId && skinId != InvalidSkinId;
	}

	bool isValidSkinVarIdx(int32_t varIdx)
	{
		return varIdx >= 0 && varIdx <= MaxSkinVariationIndex;
	}

	std::map<int32_t, int32_t> parseSkinVariations(std::string_view raw)
	{
		std::map<int32_t, int32_t> out;
		size_t pos = 0;
		while (pos < raw.size())
		{
			const size_t comma = raw.find(',', pos);
			const std::string_view token = trimAscii(comma == std::string_view::npos ? raw.substr(pos) : raw.substr(pos, comma - pos));
			pos = comma == std::string_view::npos ? raw.size() : comma + 1;
			if (token.empty())
				continue;
			const size_t colon = token.find(':');
			if (colon == std::string_view::npos || token.find(':', colon + 1) != std::string_view::npos)
				continue;
			int skinId = 0;
			int varIdx = 0;
			if (!parseIntStrict(token.substr(0, colon), skinId) || !parseIntStrict(token.substr(colon + 1), varIdx))
				continue;
			if (!isValidSkinVarId(skinId) || !isValidSkinVarIdx(varIdx))
				continue;
			out[int32_t(skinId)] = int32_t(varIdx);
		}
		return out;
	}

	std::string formatSkinVariations(const std::map<int32_t, int32_t>& vars)
	{
		std::string out;
		for (const auto& [skinId, varIdx] : vars)
		{
			if (!out.empty())
				out.push_back(',');
			out.append(std::to_string(skinId));
			out.push_back(':');
			out.append(std::to_string(varIdx));
		}
		return out;
	}

	std::mutex storeMutex;
	std::filesystem::path activePath;
	File activeFile;
}

File::Entry* File::findLast(std::string_view key)
{
	for (auto it = entries.rbegin(); it != entries.rend(); ++it)
		if (it->isKeyValue && iequalsAscii(it->key, key))
			return &(*it);
	return nullptr;
}

const File::Entry* File::findLast(std::string_view key) const
{
	for (auto it = entries.rbegin(); it != entries.rend(); ++it)
		if (it->isKeyValue && iequalsAscii(it->key, key))
			return &(*it);
	return nullptr;
}

File File::parse(std::string_view text)
{
	File out;
	if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB
		&& static_cast<unsigned char>(text[2]) == 0xBF)
		text.remove_prefix(3);

	size_t pos = 0;
	while (pos < text.size())
	{
		const size_t nl = text.find('\n', pos);
		std::string_view line = nl == std::string_view::npos ? text.substr(pos) : text.substr(pos, nl - pos);
		pos = nl == std::string_view::npos ? text.size() : nl + 1;
		if (!line.empty() && line.back() == '\r')
			line.remove_suffix(1);

		const std::string_view trimmed = trimAscii(line);
		const size_t eq = line.find('=');
		if (trimmed.empty() || trimmed.front() == '#' || trimmed.front() == ';' || eq == std::string_view::npos)
		{
			out.entries.push_back(Entry { .isKeyValue = false, .quoted = false, .key = {}, .value = {}, .raw = std::string(line) });
			continue;
		}

		const std::string_view key = trimAscii(line.substr(0, eq));
		if (key.empty())
		{
			out.entries.push_back(Entry { .isKeyValue = false, .quoted = false, .key = {}, .value = {}, .raw = std::string(line) });
			continue;
		}

		std::string_view val = trimAscii(line.substr(eq + 1));
		bool quoted = false;
		if (val.size() >= 2 && val.front() == '"' && val.back() == '"')
		{
			quoted = true;
			val = val.substr(1, val.size() - 2);
		}

		out.entries.push_back(Entry {
			.isKeyValue = true,
			.quoted = quoted,
			.key = std::string(key),
			.value = std::string(val),
			.raw = {},
		});
	}
	return out;
}

std::string File::serialize() const
{
	std::string out;
	for (const Entry& e : entries)
	{
		if (!e.isKeyValue)
		{
			out.append(e.raw);
			out.push_back('\n');
			continue;
		}
		out.append(e.key);
		out.push_back('=');
		if (e.quoted)
		{
			out.push_back('"');
			out.append(e.value);
			out.push_back('"');
		}
		else
		{
			out.append(e.value);
		}
		out.push_back('\n');
	}
	return out;
}

bool File::loadFromFile(const std::filesystem::path& path)
{
	std::ifstream in(path, std::ios::binary);
	if (!in)
		return false;
	std::ostringstream ss;
	ss << in.rdbuf();
	*this = parse(ss.str());
	return true;
}

bool File::saveToFile(const std::filesystem::path& path) const
{
	if (path.empty())
		return false;
	std::error_code ec;
	if (const auto parent = path.parent_path(); !parent.empty())
		std::filesystem::create_directories(parent, ec);

	const std::string data = serialize();
	auto writeAll = [&](const std::filesystem::path& target) {
		std::ofstream out(target, std::ios::out | std::ios::trunc);
		if (!out)
			return false;
		out.write(data.data(), std::streamsize(data.size()));
		out.flush();
		return bool(out);
	};

	std::filesystem::path tmp = path;
	tmp += ".tmp";
	if (writeAll(tmp))
	{
		std::filesystem::rename(tmp, path, ec);
		if (!ec)
			return true;
		std::filesystem::remove(tmp, ec);
	}
	return writeAll(path);
}

bool File::has(std::string_view key) const
{
	return findLast(key) != nullptr;
}

std::optional<std::string> File::getRaw(std::string_view key) const
{
	const Entry* e = findLast(key);
	if (!e)
		return std::nullopt;
	return e->value;
}

std::optional<int> File::getInt(std::string_view key) const
{
	const Entry* e = findLast(key);
	if (!e)
		return std::nullopt;
	int out = 0;
	if (!parseIntStrict(e->value, out))
		return std::nullopt;
	return out;
}

std::optional<std::string> File::getString(std::string_view key) const
{
	const Entry* e = findLast(key);
	if (!e)
		return std::nullopt;
	return e->value;
}

void File::setInt(std::string_view key, int value)
{
	const std::string text = std::to_string(value);
	if (Entry* e = findLast(key))
	{
		e->quoted = false;
		e->value = text;
		return;
	}
	entries.push_back(Entry { .isKeyValue = true, .quoted = false, .key = std::string(key), .value = text, .raw = {} });
}

void File::setBool(std::string_view key, bool value)
{
	setInt(key, value ? 1 : 0);
}

void File::setString(std::string_view key, std::string_view value)
{
	std::string sanitized;
	sanitized.reserve(value.size());
	for (const char c : value)
	{
		if (c != '\r' && c != '\n')
			sanitized.push_back(c);
	}
	if (Entry* e = findLast(key))
	{
		e->quoted = true;
		e->value = std::move(sanitized);
		return;
	}
	entries.push_back(Entry { .isKeyValue = true, .quoted = true, .key = std::string(key), .value = std::move(sanitized), .raw = {} });
}

void File::remove(std::string_view key)
{
	entries.erase(
		std::remove_if(entries.begin(), entries.end(),
			[&](const Entry& e) { return e.isKeyValue && iequalsAscii(e.key, key); }),
		entries.end());
}

std::optional<int32_t> File::skinVariation(int32_t skinId) const
{
	if (!isValidSkinVarId(skinId))
		return std::nullopt;
	const auto raw = getRaw("skinvar");
	if (!raw)
		return std::nullopt;
	const auto map = parseSkinVariations(*raw);
	const auto it = map.find(skinId);
	if (it == map.end())
		return std::nullopt;
	return it->second;
}

bool File::setSkinVariation(int32_t skinId, int32_t varIdx)
{
	if (!isValidSkinVarId(skinId) || !isValidSkinVarIdx(varIdx))
		return false;
	std::map<int32_t, int32_t> map;
	if (const auto raw = getRaw("skinvar"))
		map = parseSkinVariations(*raw);
	map[skinId] = varIdx;
	const std::string formatted = formatSkinVariations(map);
	if (Entry* e = findLast("skinvar"))
	{
		e->quoted = false;
		e->value = formatted;
		return true;
	}
	entries.push_back(Entry { .isKeyValue = true, .quoted = false, .key = "skinvar", .value = formatted, .raw = {} });
	return true;
}

bool File::clearSkinVariation(int32_t skinId)
{
	const auto raw = getRaw("skinvar");
	if (!raw)
		return false;
	auto map = parseSkinVariations(*raw);
	const bool erased = map.erase(skinId) > 0;
	if (map.empty())
		remove("skinvar");
	else if (erased)
	{
		if (Entry* e = findLast("skinvar"))
		{
			e->quoted = false;
			e->value = formatSkinVariations(map);
		}
	}
	return erased;
}

void File::clearAllSkinVariations()
{
	remove("skinvar");
}

Settings File::settings() const
{
	Settings s;
	if (const auto v = getInt("pagesize"))
		s.pageSize = std::clamp(*v, MinPageSize, MaxPageSize);
	if (const auto v = getInt("fontsize"))
		s.fontSize = std::clamp(*v, MinFontSize, MaxFontSize);
	if (const auto v = getInt("fpslimit"); v && *v != 0)
		s.fpsLimit = std::clamp(*v, MinFpsLimit, MaxFpsLimit);
	if (const auto v = getInt("timestamp"))
		s.timestamp = *v != 0;
	if (const auto v = getInt("disableheadmove"))
		s.disableHeadMove = *v != 0;
	if (const auto v = getInt("audiomsgoff"))
		s.audioMsgOff = *v != 0;
	if (const auto v = getInt("nonametagstatus"))
		s.noNameTagStatus = *v != 0;
	if (const auto v = getInt("audioproxyoff"))
		s.audioProxyOff = *v != 0;
	if (const auto v = getString("fontface"); v && !v->empty())
		s.fontFace = *v;
	if (const auto v = getInt("fontweight"))
		s.fontWeight = (*v == 1) ? 1 : 0;
	if (const auto v = getInt("ime"))
		s.ime = *v != 0;
	if (const auto v = getInt("multicore"))
		s.multicore = *v != 0;
	if (const auto v = getInt("directmode"))
		s.directMode = *v != 0;
	if (const auto v = getInt("nohudscalefix"))
		s.noHudScaleFix = *v != 0;
	if (const auto v = getInt("logurls"))
		s.logUrls = *v != 0;
	if (const auto v = getInt("custommap"))
		s.customMap = *v != 0;
	if (const auto v = getInt("mapcache"))
		s.mapCache = *v != 0;
	if (const auto v = getInt("mapcache_ttl_days"))
		s.mapCacheTtlDays = std::clamp(*v, MinMapCacheTtlDays, MaxMapCacheTtlDays);
	if (const auto v = getInt("farobjects"))
		s.farObjects = *v != 0;
	if (const auto v = getInt("farobjects_dist"))
		s.farObjectsDist = std::clamp(*v, MinFarObjectsDist, MaxFarObjectsDist);
	if (const auto v = getRaw("skinvar"))
		s.skinVariations = parseSkinVariations(*v);
	return s;
}

Settings load(const std::filesystem::path& path)
{
	std::lock_guard lock(storeMutex);
	activePath = path;
	activeFile = File {};
	if (!path.empty())
		activeFile.loadFromFile(path);
	return activeFile.settings();
}

Settings current()
{
	std::lock_guard lock(storeMutex);
	return activeFile.settings();
}

bool setInt(std::string_view key, int value)
{
	std::lock_guard lock(storeMutex);
	activeFile.setInt(key, value);
	return activePath.empty() ? false : activeFile.saveToFile(activePath);
}

bool setBool(std::string_view key, bool value)
{
	return setInt(key, value ? 1 : 0);
}

bool setString(std::string_view key, std::string_view value)
{
	std::lock_guard lock(storeMutex);
	activeFile.setString(key, value);
	return activePath.empty() ? false : activeFile.saveToFile(activePath);
}

std::optional<int32_t> skinVariation(int32_t skinId)
{
	std::lock_guard lock(storeMutex);
	return activeFile.skinVariation(skinId);
}

bool setSkinVariation(int32_t skinId, int32_t varIdx)
{
	std::lock_guard lock(storeMutex);
	if (!activeFile.setSkinVariation(skinId, varIdx))
		return false;
	return activePath.empty() ? false : activeFile.saveToFile(activePath);
}

bool clearSkinVariation(int32_t skinId)
{
	std::lock_guard lock(storeMutex);
	activeFile.clearSkinVariation(skinId);
	return activePath.empty() ? false : activeFile.saveToFile(activePath);
}

bool clearAllSkinVariations()
{
	std::lock_guard lock(storeMutex);
	activeFile.clearAllSkinVariations();
	return activePath.empty() ? false : activeFile.saveToFile(activePath);
}

bool save()
{
	std::lock_guard lock(storeMutex);
	return activePath.empty() ? false : activeFile.saveToFile(activePath);
}
}
