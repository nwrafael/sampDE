#pragma once

#include <windows.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string_view>

namespace sampde::mem
{
inline std::span<uint8_t> section(const char* name)
{
	auto lookup = [](const char* secName) -> std::span<uint8_t> {
		auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
		auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
		auto* sec = IMAGE_FIRST_SECTION(nt);
		for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec)
			if (std::strncmp(reinterpret_cast<const char*>(sec->Name), secName, IMAGE_SIZEOF_SHORT_NAME) == 0)
				return { base + sec->VirtualAddress, sec->Misc.VirtualSize };
		return {};
	};
	if (std::strcmp(name, ".text") == 0)
	{
		static const std::span<uint8_t> cached = lookup(".text");
		return cached;
	}
	if (std::strcmp(name, ".rdata") == 0)
	{
		static const std::span<uint8_t> cached = lookup(".rdata");
		return cached;
	}
	return lookup(name);
}

// Calls f(match) for each match of an IDA-style pattern ("48 8B ? 20") in .text.
template <typename F>
inline void scan(std::string_view pattern, F f)
{
	int16_t bytes[128];
	size_t n = 0;
	for (size_t i = 0; i < pattern.size() && n < std::size(bytes); ++i)
	{
		if (pattern[i] == ' ')
			continue;
		if (pattern[i] == '?')
		{
			bytes[n++] = -1;
			if (i + 1 < pattern.size() && pattern[i + 1] == '?')
				++i;
		}
		else if (i + 1 < pattern.size())
		{
			char hex[3] = { pattern[i], pattern[i + 1], '\0' };
			bytes[n++] = static_cast<int16_t>(std::strtoul(hex, nullptr, 16));
			++i;
		}
	}
	if (n == 0)
		return;
	const auto text = section(".text");
	if (n > text.size())
		return;
	// Find first non-wildcard byte to accelerate scanning via std::memchr (SIMD).
	size_t anchor = 0;
	while (anchor < n && bytes[anchor] < 0)
		++anchor;
	const size_t limit = text.size() - n;
	if (anchor == n)
	{
		for (size_t i = 0; i <= limit; ++i)
			f(text.data() + i);
		return;
	}
	const uint8_t anchorByte = static_cast<uint8_t>(bytes[anchor]);
	size_t i = 0;
	while (i <= limit)
	{
		const void* hit = std::memchr(text.data() + i + anchor, anchorByte, (limit - i) + 1);
		if (!hit)
			break;
		i = static_cast<size_t>(static_cast<const uint8_t*>(hit) - text.data()) - anchor;
		size_t j = 0;
		while (j < n && (bytes[j] < 0 || text[i + j] == bytes[j]))
			++j;
		if (j == n)
			f(text.data() + i);
		++i;
	}
}

// Returns nullptr unless the pattern matches exactly once.
inline uint8_t* find(std::string_view pattern)
{
	uint8_t* found = nullptr;
	int count = 0;
	scan(pattern, [&](uint8_t* p) { found = p, ++count; });
	return count == 1 ? found : nullptr;
}

// Resolves a rip-relative disp32 located at `disp`; `tail` = bytes after the disp in the instruction.
inline uint8_t* rip(uint8_t* disp, int tail = 0)
{
	return disp ? disp + 4 + tail + *reinterpret_cast<int32_t*>(disp) : nullptr;
}

// The rip-relative global (disp32 at match + `at`) that every match references; nullptr if they disagree.
inline uint8_t* global(std::string_view pattern, size_t at)
{
	uint8_t* found = nullptr;
	bool agree = true;
	scan(pattern, [&](uint8_t* p) {
		uint8_t* g = rip(p + at);
		agree &= !found || found == g;
		found = g;
	});
	return agree ? found : nullptr;
}

inline uint8_t* findBytes(std::span<uint8_t> where, const void* needle, size_t size)
{
	for (size_t i = 0; i + size <= where.size(); ++i)
		if (std::memcmp(where.data() + i, needle, size) == 0)
			return where.data() + i;
	return nullptr;
}

inline bool patch(void* addr, const void* bytes, size_t size)
{
	DWORD oldProtect = 0;
	if (!VirtualProtect(addr, size, PAGE_EXECUTE_READWRITE, &oldProtect))
		return false;
	std::memcpy(addr, bytes, size);
	DWORD dummy = 0;
	VirtualProtect(addr, size, oldProtect, &dummy);
	FlushInstructionCache(GetCurrentProcess(), addr, size);
	return true;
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
