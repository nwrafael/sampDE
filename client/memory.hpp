#pragma once

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

namespace sampde::mem
{
inline std::span<uint8_t> section(const char* name)
{
	auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
	auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
	auto* sec = IMAGE_FIRST_SECTION(nt);
	for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec)
		if (std::strncmp(reinterpret_cast<const char*>(sec->Name), name, IMAGE_SIZEOF_SHORT_NAME) == 0)
			return { base + sec->VirtualAddress, sec->Misc.VirtualSize };
	return {};
}

// IDA-style pattern ("48 8B ? 20"), searched in .text. Returns nullptr unless exactly one match.
inline uint8_t* find(std::string_view pattern)
{
	std::vector<int> bytes;
	for (size_t i = 0; i < pattern.size(); ++i)
	{
		if (pattern[i] == ' ')
			continue;
		bytes.push_back(pattern[i] == '?' ? -1 : int(std::strtoul(pattern.substr(i, 2).data(), nullptr, 16)));
		i += pattern[i] == '?' ? 0 : 1;
	}
	const auto text = section(".text");
	uint8_t* found = nullptr;
	for (size_t i = 0; i + bytes.size() <= text.size(); ++i)
	{
		size_t j = 0;
		while (j < bytes.size() && (bytes[j] < 0 || text[i + j] == bytes[j]))
			++j;
		if (j != bytes.size())
			continue;
		if (found)
			return nullptr;
		found = text.data() + i;
	}
	return found;
}

// Resolves a rip-relative disp32 located at `disp`; `tail` = bytes after the disp in the instruction.
inline uint8_t* rip(uint8_t* disp, int tail = 0)
{
	return disp ? disp + 4 + tail + *reinterpret_cast<int32_t*>(disp) : nullptr;
}

inline uint8_t* findBytes(std::span<uint8_t> where, const void* needle, size_t size)
{
	for (size_t i = 0; i + size <= where.size(); ++i)
		if (std::memcmp(where.data() + i, needle, size) == 0)
			return where.data() + i;
	return nullptr;
}

// Native exec thunk of a UE4 UFunction, from the class's {name, FNativeFuncPtr} table.
inline void** nativeSlot(const char* name)
{
	auto* str = findBytes(section(".rdata"), name, std::strlen(name) + 1);
	if (!str)
		return nullptr;
	const auto text = section(".text");
	const auto rdata = section(".rdata");
	for (auto* p = rdata.data(); p + 16 <= rdata.data() + rdata.size(); p += 8)
	{
		if (*reinterpret_cast<uint8_t**>(p) != str)
			continue;
		auto* fn = *reinterpret_cast<uint8_t**>(p + 8);
		if (fn < text.data() || fn >= text.data() + text.size())
			continue;
		// Exec thunks advance Stack.Code (mov rax,[rdx+20h]) right away; UFunction constructors don't.
		static constexpr uint8_t stackCode[] = { 0x48, 0x8B, 0x42, 0x20 };
		if (findBytes({ fn, 12 }, stackCode, sizeof(stackCode)))
			return reinterpret_cast<void**>(p + 8);
	}
	return nullptr;
}
}
