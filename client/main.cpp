#include <windows.h>

#include <cstdarg>
#include <cstdio>

namespace
{
FILE* logFile;

void log(const char* fmt, ...)
{
	if (!logFile)
		return;
	va_list args;
	va_start(args, fmt);
	std::vfprintf(logFile, fmt, args);
	va_end(args);
	std::fputc('\n', logFile);
	std::fflush(logFile);
}

void attach(HMODULE self)
{
	wchar_t path[MAX_PATH];
	const DWORD len = GetModuleFileNameW(self, path, MAX_PATH);
	wcscpy_s(path + len - 3, 4, L"log");
	_wfopen_s(&logFile, path, L"w");
	log("sampDE loaded into %ls", GetCommandLineW());
	log("game base %p", GetModuleHandleW(nullptr));
}
}

BOOL WINAPI DllMain(HMODULE self, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH)
	{
		DisableThreadLibraryCalls(self);
		attach(self);
	}
	return TRUE;
}
