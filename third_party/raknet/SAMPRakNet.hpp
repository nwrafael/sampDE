// sampDE: client-side replacement for open.mp's server SAMPRakNet.
#pragma once

#include <cstdint>
#include <climits>
#include <string_view>
#include <utility>

#if defined _WIN32 || defined WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netinet/in.h>
typedef int SOCKET;
#define INVALID_SOCKET -1
#define SOCKET_ERROR -1
#endif

#ifndef MAXIMUM_MTU_SIZE
#define MAXIMUM_MTU_SIZE 1500
#endif

#define MAX_AUTH_RESPONSE_LEN (64)
#define MAX_UNVERIFIED_RPCS (5)
#define LOCALHOST (0x0100007fu)

#include "Include/raknet/NetworkTypes.h"
#include "Include/raknet/GetTime.h"

using StringView = std::string_view;

enum class LogLevel
{
	Debug,
	Message,
	Warning,
	Error
};

class SAMPRakNet
{
public:
	static constexpr uint16_t SAMP_PETARDED = 0x6969;

	enum AuthType
	{
		AuthType_Invalid,
		AuthType_Player,
		AuthType_NPC
	};

	struct RemoteSystemData
	{
		uint8_t authIndex = 0;
		AuthType authType = AuthType_Invalid;
		uint8_t unverifiedRPCs = 0;
	};

	struct Core
	{
		void printLn(const char* fmt, ...);
		void logLn(LogLevel level, const char* fmt, ...);
	};

	static Core* GetCore() { return &core_; }

	static uint16_t GetPort() { return port_; }
	static void SetPort(uint16_t value) { port_ = value; }

	static uint16_t GetCookie() { return cookie_; }
	static void SetCookie(uint16_t value) { cookie_ = value; }

	// Output is len + 1 bytes.
	static uint8_t* Encrypt(uint8_t const* src, int len);

	static StringView AuthResponse(StringView challenge);

	static unsigned int GetTimeout() { return 10000; }
	static float GetMinimumSendBitsPerSecond() { return 96000.0f; }
	static unsigned int GetMessagesLimit() { return UINT_MAX; }
	static unsigned int GetMessageHoleLimit() { return UINT_MAX; }
	static unsigned int GetAcksLimit() { return UINT_MAX; }
	static unsigned int GetNetworkLimitsBanTime() { return 0; }
	static RakNet::RakNetTime GetGracePeriod() { return (RakNet::RakNetTime)-1; }

	// Server-only paths, inert on the client.
	static uint32_t GetToken() { return 0; }
	static std::pair<uint8_t, StringView> GenerateAuth() { return { 0, {} }; }
	static bool CheckAuth(uint8_t, StringView) { return false; }
	static void SetRequestingConnection(unsigned int, bool) { }
	static void ResetOmpPlayerConfiguration(const RakNet::PlayerID&) { }
	static bool OnConnectionRequest(SOCKET, RakNet::PlayerID&, const char*, RakNet::RakNetTime&, RakNet::RakNetTime&) { return false; }

private:
	static inline Core core_;
	static inline uint16_t port_ = 7777;
	static inline uint16_t cookie_ = 0;
	static inline thread_local uint8_t encryptBuffer_[MAXIMUM_MTU_SIZE + 1];
	static inline thread_local char authBuffer_[41];
};
