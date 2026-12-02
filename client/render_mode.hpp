#pragma once

#include <string_view>

namespace sampde::render
{
namespace detail
{
	template <typename CharT>
	constexpr bool eqIgnoreAsciiCase(std::basic_string_view<CharT> a, std::string_view b)
	{
		if (a.size() != b.size())
			return false;
		for (size_t i = 0; i < a.size(); ++i)
		{
			auto ca = a[i];
			if (ca >= CharT('A') && ca <= CharT('Z'))
				ca = CharT(ca + (CharT('a') - CharT('A')));
			if (ca != CharT(b[i]))
				return false;
		}
		return true;
	}

	template <typename CharT>
	constexpr bool isSpace(CharT c)
	{
		return c == CharT(' ') || c == CharT('\t') || c == CharT('\r') || c == CharT('\n');
	}
}

// Parses a Windows-style command line for Unreal Engine RHI selection flags (-dx12 / -d3d12 vs -dx11 / -d3d11).
// Tokens inside double quotes (such as executable paths) are ignored; if multiple flags appear, the last one wins.
template <typename CharT>
constexpr bool isDx12CommandLine(std::basic_string_view<CharT> cmdLine)
{
	bool dx12 = false;
	size_t i = 0;
	while (i < cmdLine.size())
	{
		while (i < cmdLine.size() && detail::isSpace(cmdLine[i]))
			++i;
		if (i >= cmdLine.size())
			break;
		if (cmdLine[i] == CharT('"'))
		{
			++i;
			while (i < cmdLine.size() && cmdLine[i] != CharT('"'))
				++i;
			if (i < cmdLine.size())
				++i;
			continue;
		}
		const size_t start = i;
		while (i < cmdLine.size() && !detail::isSpace(cmdLine[i]))
			++i;
		const auto token = cmdLine.substr(start, i - start);
		if (detail::eqIgnoreAsciiCase(token, "-dx12") || detail::eqIgnoreAsciiCase(token, "-d3d12"))
			dx12 = true;
		else if (detail::eqIgnoreAsciiCase(token, "-dx11") || detail::eqIgnoreAsciiCase(token, "-d3d11"))
			dx12 = false;
	}
	return dx12;
}
}
