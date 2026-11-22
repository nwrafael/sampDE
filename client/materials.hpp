#pragma once

#include <cstdint>
#include <string>

namespace sampde::materials
{
constexpr uint8_t MaxSlots = 16;

struct Slot
{
	enum class Type : uint8_t { None, Texture, Text };
	Type type = Type::None;
	uint16_t model = 0;
	std::string txd, tex;
	uint32_t abgr = 0;
	uint8_t materialSize = 90;
	std::string font = "Arial";
	uint8_t fontSize = 24;
	bool bold = false;
	uint32_t fontArgb = 0xFFFFFFFF;
	uint32_t bgArgb = 0;
	uint8_t align = 0;
	std::string text;
};

void init();
bool apply(uint8_t* objPtr, uint8_t index, const Slot& slot);
}
