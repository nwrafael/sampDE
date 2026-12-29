#include "render_mode.hpp"

#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace
{
int failures = 0;

void check(bool cond, const char* expr, int line)
{
	if (!cond)
	{
		std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
		++failures;
	}
}

#define CHECK(x) check((x), #x, __LINE__)
}

int main()
{
	using sampde::render::isDx12CommandLine;

	CHECK(!isDx12CommandLine(std::string_view("")));
	CHECK(!isDx12CommandLine(std::string_view("\"C:\\Games\\SanAndreas.exe\" -c -n CJ -h 127.0.0.1 -p 7777")));
	CHECK(!isDx12CommandLine(std::string_view("\"C:\\Games\\SanAndreas.exe\" -dx11")));
	CHECK(isDx12CommandLine(std::string_view("\"C:\\Games\\SanAndreas.exe\" -c -n SWay -h sbcsamp.com -p 7777 -dx12")));
	CHECK(isDx12CommandLine(std::string_view("SanAndreas.exe -DX12")));
	CHECK(isDx12CommandLine(std::string_view("SanAndreas.exe -d3d12")));
	CHECK(isDx12CommandLine(std::string_view("SanAndreas.exe -D3D12")));

	// Quoted executable paths containing -dx12 must not trigger DX12 mode.
	CHECK(!isDx12CommandLine(std::string_view("\"C:\\Games\\gta -dx12\\SanAndreas.exe\" -c -n CJ")));
	// Partial token suffixes must not match.
	CHECK(!isDx12CommandLine(std::string_view("SanAndreas.exe -dx120 -dx12_extra")));
	// Last explicit flag wins.
	CHECK(!isDx12CommandLine(std::string_view("SanAndreas.exe -dx12 -dx11")));
	CHECK(!isDx12CommandLine(std::string_view("SanAndreas.exe -d3d12 -d3d11")));
	CHECK(isDx12CommandLine(std::string_view("SanAndreas.exe -dx11 -dx12")));

	// Wide string overload (GetCommandLineW()).
	CHECK(isDx12CommandLine(std::wstring_view(L"\"C:\\Games\\SanAndreas.exe\" -c -n SWay -dx12")));
	CHECK(!isDx12CommandLine(std::wstring_view(L"\"C:\\Games\\SanAndreas.exe\" -c -n SWay -dx11")));

	// Empty and whitespace-only command lines.
	CHECK(!isDx12CommandLine(std::string_view {}));
	CHECK(!isDx12CommandLine(std::string_view("   \t\r\n  ")));
	CHECK(!isDx12CommandLine(std::wstring_view(L"\t \r\n")));

	// Tab and CRLF token separators.
	CHECK(isDx12CommandLine(std::string_view("SanAndreas.exe\t-dx12")));
	CHECK(isDx12CommandLine(std::string_view("SanAndreas.exe\r\n-d3d12\r\n")));
	CHECK(!isDx12CommandLine(std::string_view("SanAndreas.exe\t-dx12\r\n-dx11\t")));
	CHECK(isDx12CommandLine(std::wstring_view(L"SanAndreas.exe\t-dx11\r\n-D3D12")));

	// Unclosed quotes must not read past end or misparse interior flags.
	CHECK(!isDx12CommandLine(std::string_view("\"C:\\Games\\SanAndreas.exe -dx12")));
	CHECK(!isDx12CommandLine(std::string_view("\"")));
	CHECK(isDx12CommandLine(std::string_view("SanAndreas.exe -dx12 \"unclosed trailing")));

	// Multiple alternating -dx11 / -dx12 / -d3d11 / -d3d12 flags (last wins).
	CHECK(isDx12CommandLine(std::string_view("SanAndreas.exe -dx11 -dx12 -d3d11 -d3d12")));
	CHECK(!isDx12CommandLine(std::string_view("SanAndreas.exe -dx12 -d3d12 -dx11 -d3d11")));
	CHECK(isDx12CommandLine(std::string_view("SanAndreas.exe -d3d12 -dx11 -d3d11 -DX12")));
	CHECK(!isDx12CommandLine(std::string_view("SanAndreas.exe -dx11 -dx12 -d3d12 -D3D11")));

	if (failures)
		return EXIT_FAILURE;
	std::printf("render_mode_test: all passed\n");
	return EXIT_SUCCESS;
}
