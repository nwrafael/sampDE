#pragma once

#include "protocol.hpp"

#include <raknet/PacketPriority.h>

#include <functional>
#include <string>

namespace RakNet
{
class RakClientInterface;
}

namespace sampde::net
{
enum class Event
{
	Joined,
	Failed,
	Full,
	Banned,
	BadPassword,
	Kicked,
	Lost,
	EncryptionFailed,
};

class Client
{
public:
	using Handler = std::function<void(BitStream&)>;

	Client();
	~Client();
	Client(const Client&) = delete;
	Client& operator=(const Client&) = delete;

	bool connect(const std::string& host, uint16_t port, std::string name, std::string serial, const std::string& password = {});
	void disconnect();
	// Dispatches received packets and RPCs on the calling thread.
	void poll();

	void on(Rpc id, Handler handler);
	void on(Packet id, Handler handler);
	std::function<void(Event)> onEvent;

	bool rpc(Rpc id, BitStream* bs = nullptr);
	// Stable gpci-style serial (hex, divisible by 1001) derived from seed.
	static std::string makeSerial(std::string_view seed);
	bool send(BitStream& bs, RakNet::PacketReliability reliability = RakNet::UNRELIABLE_SEQUENCED);
	bool sendRconCommand(std::string_view cmd);

	struct NetStats
	{
		uint32_t packetsSent = 0;
		uint32_t packetsReceived = 0;
		uint32_t messagesSent = 0;
		uint32_t messagesReceived = 0;
		uint32_t messageResends = 0;
		uint32_t messagesOnResendQueue = 0;
		uint64_t bytesSent = 0;
		uint64_t bytesReceived = 0;
		double bitsPerSecond = 0.0;
	};
	bool stats(NetStats& out) const;
	static bool parseNetStats(BitStream& bs, NetStats& out);
	static bool unwrapTimestamp(const uint8_t* data, unsigned length, uint8_t& outId, const uint8_t*& outPayload, unsigned& outPayloadLen);

private:
	RakNet::RakClientInterface* rak_;
	std::string name_, serial_;
	Handler rpcs_[256];
	Handler packets_[256];
};
}
