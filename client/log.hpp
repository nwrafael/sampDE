#pragma once

#include <cstdarg>
#include <cstdio>

namespace sampde
{
inline FILE* logFile;

inline void log(const char* fmt, ...)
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
}
