#include "commands.hpp"

#include "chat.hpp"
#include "game.hpp"
#include "labels.hpp"
#include "log.hpp"
#include "render.hpp"

#include <windows.h>

#include <cctype>
#include <charconv>
#include <cstdio>
#include <filesystem>
#include <string_view>

namespace sampde::commands
{
namespace
{
	constexpr uint32_t InfoColor = 0xA9C4E4FF;

	bool audioMessages = true;

	std::string lowerAscii(std::string_view s)
	{
		std::string out(s);
		for (char& c : out)
			c = char(std::tolower(static_cast<unsigned char>(c)));
		return out;
	}

	std::string_view trimSpaces(std::string_view s)
	{
		while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
			s.remove_prefix(1);
		while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
			s.remove_suffix(1);
		return s;
	}

	bool parseInt(std::string_view s, int& out)
	{
		s = trimSpaces(s);
		if (s.empty())
			return false;
		const char* begin = s.data();
		const char* end = begin + s.size();
		auto [ptr, ec] = std::from_chars(begin, end, out);
		return ec == std::errc {} && ptr == end;
	}

	bool appendLine(const wchar_t* filename, const char* line)
	{
		const auto dir = chat::userDir();
		if (dir.empty())
			return false;
		FILE* f = nullptr;
		if (_wfopen_s(&f, (dir / filename).c_str(), L"at") != 0 || !f)
			return false;
		std::fputs(line, f);
		std::fputc('\n', f);
		std::fclose(f);
		return true;
	}

	bool readPose(bool& inVehicle, int32_t& model, float& x, float& y, float& z, float& angle, int32_t& color1, int32_t& color2)
	{
		const int32_t ped = game::localPed();
		if (ped == -1 || !game::pedPtr(ped))
			return false;
		if (game::command(0x00DF, { ped })) // IS_CHAR_IN_ANY_CAR
		{
			int32_t car = -1;
			game::command(0x03C0, { ped, &car }); // STORE_CAR_CHAR_IS_IN_NO_SAVE
			if (car == -1 || !game::vehiclePtr(car))
				return false;
			inVehicle = true;
			game::command(0x0441, { car, &model });          // GET_CAR_MODEL
			game::command(0x00AA, { car, &x, &y, &z });      // GET_CAR_COORDINATES
			game::command(0x0174, { car, &angle });          // GET_CAR_HEADING
			game::command(0x03F3, { car, &color1, &color2 }); // GET_CAR_COLOURS
			return true;
		}
		inVehicle = false;
		game::command(0x0665, { ped, &model });    // GET_CHAR_MODEL
		game::command(0x00A0, { ped, &x, &y, &z }); // GET_CHAR_COORDINATES
		game::command(0x0172, { ped, &angle });    // GET_CHAR_HEADING
		return true;
	}

	void savePosition(std::string_view comment)
	{
		bool inVehicle = false;
		int32_t model = 0, c1 = 0, c2 = 0;
		float x = 0, y = 0, z = 0, angle = 0;
		if (!readPose(inVehicle, model, x, y, z, angle, c1, c2))
			return;
		char line[512];
		const std::string_view c = trimSpaces(comment);
		if (inVehicle)
			std::snprintf(line, sizeof(line), "AddStaticVehicle(%d, %.4f, %.4f, %.4f, %.4f, %d, %d); // %.*s", model, x, y, z, angle, c1, c2,
				int(c.size()), c.data());
		else
			std::snprintf(line, sizeof(line), "AddPlayerClass(%d, %.4f, %.4f, %.4f, %.4f, 0, 0, 0, 0, 0, 0); // %.*s", model, x, y, z, angle,
				int(c.size()), c.data());
		if (appendLine(L"savedpositions.txt", line))
			chat::add(inVehicle ? "-> InVehicle position saved" : "-> OnFoot position saved", InfoColor);
		else
			chat::add("-> Failed to save position", InfoColor);
	}

	void saveRaw(std::string_view comment)
	{
		bool inVehicle = false;
		int32_t model = 0, c1 = 0, c2 = 0;
		float x = 0, y = 0, z = 0, angle = 0;
		if (!readPose(inVehicle, model, x, y, z, angle, c1, c2))
			return;
		char line[512];
		const std::string_view c = trimSpaces(comment);
		if (c.empty())
			std::snprintf(line, sizeof(line), "%.4f, %.4f, %.4f, %.4f", x, y, z, angle);
		else
			std::snprintf(line, sizeof(line), "%.4f, %.4f, %.4f, %.4f ; %.*s", x, y, z, angle, int(c.size()), c.data());
		if (appendLine(L"rawpositions.txt", line))
			chat::add("-> Raw position saved", InfoColor);
		else
			chat::add("-> Failed to save raw position", InfoColor);
	}
}

bool handle(const std::string& text, net::Client& client)
{
	if (text.empty() || text[0] != '/')
		return false;

	const std::string_view sv(text);
	const size_t sep = sv.find(' ');
	const std::string cmd = lowerAscii(sv.substr(0, sep));
	const std::string_view arg = sep == std::string_view::npos ? std::string_view {} : sv.substr(sep + 1);

	if (cmd == "/q" || cmd == "/quit")
	{
		client.disconnect();
		TerminateProcess(GetCurrentProcess(), 0);
		return true;
	}
	if (cmd == "/save")
	{
		savePosition(arg);
		return true;
	}
	if (cmd == "/rs")
	{
		saveRaw(arg);
		return true;
	}
	if (cmd == "/pagesize")
	{
		int n = 0;
		if (!parseInt(arg, n) || n < 10 || n > 20)
			chat::add("-> Valid pagesize: 10-20", InfoColor);
		else
		{
			chat::setPageSize(n);
			chat::add("-> Pagesize: " + std::to_string(n), InfoColor);
		}
		return true;
	}
	if (cmd == "/fontsize")
	{
		int n = 0;
		if (!parseInt(arg, n) || n < -3 || n > 5)
			chat::add("-> Valid fontsize: -3 to 5", InfoColor);
		else
		{
			chat::setFontSize(n);
			chat::add("-> Fontsize: " + std::to_string(n), InfoColor);
		}
		return true;
	}
	if (cmd == "/timestamp")
	{
		const bool on = chat::toggleTimestamp();
		chat::add(on ? "-> Timestamp enabled" : "-> Timestamp disabled", InfoColor);
		return true;
	}
	if (cmd == "/fpslimit")
	{
		int n = 0;
		if (!parseInt(arg, n) || n < 20 || n > 90)
			chat::add("-> FrameLimiter: Valid values are 20-90", InfoColor);
		else
		{
			render::setFpsLimit(n);
			chat::add("-> FrameLimiter: " + std::to_string(n), InfoColor);
		}
		return true;
	}
	if (cmd == "/dl")
	{
		const bool on = labels::toggleVehicleDebug();
		log("commands: /dl %s", on ? "on" : "off");
		return true;
	}
	if (cmd == "/audiomsg")
	{
		audioMessages = !audioMessages;
		chat::add(audioMessages ? "-> Audio stream messages enabled" : "-> Audio stream messages disabled", InfoColor);
		return true;
	}
	return false;
}

bool audioMessagesEnabled()
{
	return audioMessages;
}
}
