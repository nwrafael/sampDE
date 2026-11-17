#pragma once

#include <windows.h>

#include <cstdarg>
#include <cstdio>

namespace sampde
{
inline FILE* logFile;

inline void log(const char* fmt, ...)
{
	if (!logFile)
		return;
	SYSTEMTIME t;
	GetLocalTime(&t);
	std::fprintf(logFile, "[%02u:%02u:%02u.%03u] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
	va_list args;
	va_start(args, fmt);
	std::vfprintf(logFile, fmt, args);
	va_end(args);
	std::fputc('\n', logFile);
	std::fflush(logFile);
}
}
