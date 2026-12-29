#include "client.hpp"

#include <SAMPRakNet.hpp>

#include <raknet/PacketEnumerations.h>
#include <raknet/RakClientInterface.h>
#include <raknet/RakNetworkFactory.h>
#include <raknet/SHA1.h>

#include <algorithm>
#include <cstddef>

namespace sampde::net
{
namespace
{
	constexpr char OrderingSyncPacket = 1;
	constexpr char OrderingSyncRpc = 2;

	void dispatchRpc(RakNet::RPCParameters* params, void* extra)
	{
		auto& handler = *static_cast<Client::Handler*>(extra);
		BitStream bs(params->input, BITS_TO_BYTES(params->numberOfBitsOfData), false);
		handler(bs);
	}
}

Client::Client()
	: rak_(RakNet::RakNetworkFactory::GetRakClientInterface())
{
	rak_->SetMTUSize(576);
	rak_->StartOccasionalPing();
}

Client::~Client()
{
	disconnect();
	RakNet::RakNetworkFactory::DestroyRakClientInterface(rak_);
}

bool Client::connect(const std::string& host, uint16_t port, std::string name, std::string serial, const std::string& password)
{
	name_ = std::move(name);
	serial_ = std::move(serial);
	SAMPRakNet::SetPort(port);
	SAMPRakNet::SetCookie(0);
	rak_->SetPassword(password.c_str());
	return rak_->Connect(host.c_str(), port, 0, 0, 5);
}

void Client::disconnect()
{
	rak_->Disconnect(300);
}

void Client::on(Rpc id, Handler handler)
{
	auto& slot = rpcs_[uint8_t(id)];
	slot = std::move(handler);
	rak_->RegisterAsRemoteProcedureCall(uint8_t(id), dispatchRpc, &slot);
}

void Client::on(Packet id, Handler handler)
{
	packets_[uint8_t(id)] = std::move(handler);
}

bool Client::rpc(Rpc id, BitStream* bs)
{
	BitStream empty;
	return rak_->RPC(uint8_t(id), bs ? bs : &empty, RakNet::HIGH_PRIORITY, RakNet::RELIABLE_ORDERED, OrderingSyncRpc, false, RakNet::UNASSIGNED_NETWORK_ID, nullptr);
}

std::string Client::makeSerial(std::string_view seed)
{
	RakNet::CSHA1 sha;
	sha.Update((unsigned char*)seed.data(), unsigned(seed.size()));
	sha.Final();
	uint8_t n[22] {};
	sha.GetHash(n + 2);
	unsigned carry = 0;
	for (int i = 21; i >= 0; --i)
	{
		const unsigned v = n[i] * 1001u + carry;
		n[i] = uint8_t(v);
		carry = v >> 8;
	}
	static constexpr char hex[] = "0123456789ABCDEF";
	std::string out;
	for (uint8_t b : n)
		out += hex[b >> 4], out += hex[b & 15];
	return out.substr(std::min(out.find_first_not_of('0'), out.size() - 1));
}

bool Client::send(BitStream& bs, RakNet::PacketReliability reliability)
{
	return rak_->Send(&bs, RakNet::HIGH_PRIORITY, reliability, OrderingSyncPacket);
}

bool Client::sendRconCommand(std::string_view cmd)
{
	BitStream bs;
	bs.Write(uint8_t(Packet::RconCommand));
	writeStr32(bs, cmd);
	return rak_->Send(&bs, RakNet::HIGH_PRIORITY, RakNet::RELIABLE, 0);
}

bool Client::stats(NetStats& out) const
{
	if (!rak_->IsConnected())
		return false;
	const RakNet::RakNetStatisticsStruct* s = rak_->GetStatistics();
	if (!s)
		return false;
	out = {};
	out.packetsSent = s->packetsSent;
	out.packetsReceived = s->packetsReceived;
	for (unsigned n : s->messagesSent)
		out.messagesSent += n;
	out.messagesReceived = s->messagesReceived;
	out.messageResends = s->messageResends;
	out.messagesOnResendQueue = s->messagesOnResendQueue;
	out.bytesSent = s->totalBitsSent / 8;
	out.bytesReceived = uint64_t(s->bitsReceived) / 8;
	out.bitsPerSecond = s->bitsPerSecond;
	return true;
}

bool Client::parseNetStats(BitStream& bs, NetStats& out)
{
	const unsigned avail = unsigned(BITS_TO_BYTES(bs.GetNumberOfUnreadBits()));
	if (avail < offsetof(RakNet::RakNetStatisticsStruct, connectionStartTime))
		return false;
	RakNet::RakNetStatisticsStruct s {};
	const unsigned toRead = std::min<unsigned>(avail, unsigned(sizeof(s)));
	if (!bs.Read(reinterpret_cast<char*>(&s), toRead))
		return false;
	out = {};
	out.packetsSent = s.packetsSent;
	out.packetsReceived = s.packetsReceived;
	for (unsigned n : s.messagesSent)
		out.messagesSent += n;
	out.messagesReceived = s.messagesReceived;
	out.messageResends = s.messageResends;
	out.messagesOnResendQueue = s.messagesOnResendQueue;
	out.bytesSent = s.totalBitsSent / 8;
	out.bytesReceived = uint64_t(s.bitsReceived) / 8;
	out.bitsPerSecond = s.bitsPerSecond;
	return true;
}

bool Client::unwrapTimestamp(const uint8_t* data, unsigned length, uint8_t& outId, const uint8_t*& outPayload, unsigned& outPayloadLen)
{
	if (!data || length == 0)
		return false;
	if (data[0] == RakNet::ID_TIMESTAMP)
	{
		if (length < 6)
			return false;
		outId = data[5];
		outPayload = data + 6;
		outPayloadLen = length - 6;
		return true;
	}
	outId = data[0];
	outPayload = data + 1;
	outPayloadLen = length - 1;
	return true;
}

void Client::poll()
{
	const auto emit = [this](Event e) {
		if (onEvent)
			onEvent(e);
	};

	while (RakNet::Packet* p = rak_->Receive())
	{
		uint8_t id = 0;
		const uint8_t* payload = nullptr;
		unsigned payloadLen = 0;
		if (!unwrapTimestamp(p->data, p->length, id, payload, payloadLen))
		{
			rak_->DeallocatePacket(p);
			continue;
		}
		switch (id)
		{
		case RakNet::ID_CONNECTION_REQUEST_ACCEPTED:
		{
			BitStream bs(const_cast<uint8_t*>(payload), payloadLen, false);
			uint32_t token = 0;
			bs.IgnoreBits(32 + 16 + 16);
			if (!bs.Read(token))
				break;
			BitStream join;
			ClientJoin { name_, token ^ NetGameVersion, serial_ }.write(join);
			rpc(Rpc::ClientJoin, &join);
			emit(Event::Joined);
			break;
		}
		case RakNet::ID_CONNECTION_ATTEMPT_FAILED: emit(Event::Failed); break;
		case RakNet::ID_NO_FREE_INCOMING_CONNECTIONS: emit(Event::Full); break;
		case RakNet::ID_CONNECTION_BANNED: emit(Event::Banned); break;
		case RakNet::ID_INVALID_PASSWORD: emit(Event::BadPassword); break;
		case RakNet::ID_DISCONNECTION_NOTIFICATION: emit(Event::Kicked); break;
		case RakNet::ID_CONNECTION_LOST: emit(Event::Lost); break;
		case RakNet::ID_INITIALIZE_ENCRYPTION:
		case RakNet::ID_MODIFIED_PACKET: emit(Event::EncryptionFailed); break;
		default:
			if (packets_[id])
			{
				BitStream bs(const_cast<uint8_t*>(payload), payloadLen, false);
				packets_[id](bs);
			}
		}
		rak_->DeallocatePacket(p);
	}
}
}
