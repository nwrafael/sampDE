#include "GetTime.h"

#include <chrono>

using namespace RakNet;

namespace
{
	const auto kStartTime = std::chrono::steady_clock::now();
}

RakNetTime RakNet::GetTime( void )
{
	const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now() - kStartTime);
	return static_cast<RakNetTime>(elapsed.count());
}

RakNetTimeNS RakNet::GetTimeNS( void )
{
	const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
		std::chrono::steady_clock::now() - kStartTime);
	return static_cast<RakNetTimeNS>(elapsed.count());
}
