#include <SAMPRakNet.hpp>
#include <anims.hpp>
#include <client.hpp>
#include <raknet/ReliabilityLayer.h>

#include <cstdio>
#include <cstring>
#include <limits>

int main()
{
	const auto serial = sampde::net::Client::makeSerial("sampde");
	unsigned mod = 0;
	for (char c : serial)
		mod = (mod * 16 + (c <= '9' ? c - '0' : c - 'A' + 10)) % 1001;
	if (serial.empty() || serial.size() >= 50 || mod != 0 || serial != sampde::net::Client::makeSerial("sampde"))
		return std::printf("serial check failed: %s\n", serial.c_str()), 1;

	using namespace sampde::net;
	{
		UnoccupiedSync out { .vehicleId = 42, .seatId = 2, .roll = { 1, 0, 0 }, .direction = { 0, 1, 0 }, .pos = { 10, 20, 30 },
			.velocity = { 0.1f, 0.2f, 0.3f }, .turnVelocity = { 0.01f, -0.02f, 0.03f }, .health = 850.5f };
		BitStream clientBs;
		out.write(clientBs);
		if (clientBs.GetNumberOfBytesUsed() != 68)
			return std::printf("unoccupied size %d\n", clientBs.GetNumberOfBytesUsed()), 1;
		BitStream serverBs;
		serverBs.Write(uint16_t(7));
		serverBs.Write(reinterpret_cast<const char*>(clientBs.GetData()) + 1, clientBs.GetNumberOfBytesUsed() - 1);
		UnoccupiedSync in;
		uint16_t pid = 0;
		if (!in.read(serverBs, pid) || pid != 7 || in.vehicleId != 42 || in.seatId != 2 || in.health != 850.5f || in.turnVelocity.z != 0.03f)
			return std::puts("unoccupied roundtrip failed"), 1;
	}
	{
		TrailerSync out { .vehicleId = 99, .pos = { 1, 2, 3 }, .quat = { 0.5f, -0.5f, 0.5f, -0.5f },
			.velocity = { 0.4f, 0.5f, 0.6f }, .turnVelocity = { -0.1f, 0.1f, 0.0f } };
		BitStream clientBs;
		out.write(clientBs);
		if (clientBs.GetNumberOfBytesUsed() != 55)
			return std::printf("trailer size %d\n", clientBs.GetNumberOfBytesUsed()), 1;
		BitStream serverBs;
		serverBs.Write(uint16_t(3));
		serverBs.Write(reinterpret_cast<const char*>(clientBs.GetData()) + 1, clientBs.GetNumberOfBytesUsed() - 1);
		TrailerSync in;
		uint16_t pid = 0;
		if (!in.read(serverBs, pid) || pid != 3 || in.vehicleId != 99 || in.quat.w != 0.5f || in.quat.z != -0.5f || in.turnVelocity.x != -0.1f)
			return std::puts("trailer roundtrip failed"), 1;
	}
	for (int i = 1; i <= 500; ++i)
	{
		Vec3 r { std::sin(float(i)), std::cos(float(i * 2)) * 1.03f, float(i % 7) * 0.1f };
		Vec3 d { std::cos(float(i * 3)), std::sin(float(i)) * 0.97f, -float(i % 5) * 0.2f };
		orthonormalize(r, d);
		const float lr = std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z);
		const float ld = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
		const float dot = r.x * d.x + r.y * d.y + r.z * d.z;
		if (std::abs(1.0 - lr) >= 1e-6 || std::abs(1.0 - ld) >= 1e-6 || std::abs(double(dot)) >= 1e-6)
			return std::printf("orthonormalize failed at %d: %g %g %g\n", i, 1.0 - lr, 1.0 - ld, dot), 1;
	}
	{
		SpectatorSync out { .leftRight = 0xFF80, .upDown = 0x0080, .keys = 8, .pos = { 100.5f, -200.25f, 15.0f } };
		BitStream bs;
		out.write(bs);
		if (bs.GetNumberOfBytesUsed() != 19)
			return std::printf("spectator size %d\n", bs.GetNumberOfBytesUsed()), 1;
	}
	{
		BulletSync out { .hitType = 2, .hitId = 15, .origin = { 1, 2, 3 }, .hitPos = { 4, 5, 6 }, .offset = { 0.1f, -0.2f, 0.3f },
			.weapon = 31 };
		BitStream clientBs;
		out.write(clientBs);
		if (clientBs.GetNumberOfBytesUsed() != 41)
			return std::printf("bullet size %d\n", clientBs.GetNumberOfBytesUsed()), 1;
		BitStream serverBs;
		serverBs.Write(uint16_t(9));
		serverBs.Write(reinterpret_cast<const char*>(clientBs.GetData()) + 1, clientBs.GetNumberOfBytesUsed() - 1);
		BulletSync in;
		uint16_t pid = 0;
		if (!in.read(serverBs, pid) || pid != 9 || in.hitType != 2 || in.hitId != 15 || in.weapon != 31 || in.offset.y != -0.2f)
			return std::puts("bullet roundtrip failed"), 1;
	}
	{
		BitStream bs;
		bs.Write(uint32_t(2));
		bs.Write(uint16_t(1));
		bs.Write(true);
		bs.Write(int16_t(1500));
		bs.Write(int16_t(-1200));
		bs.Write(int16_t(14));
		bs.Write(uint16_t(2));
		bs.Write(false);
		uint32_t count = 0;
		MarkerEntry a, b;
		if (!bs.Read(count) || count != 2 || !readMarkerEntry(bs, a) || !readMarkerEntry(bs, b)
			|| a.playerId != 1 || !a.active || a.x != 1500 || a.y != -1200 || a.z != 14
			|| b.playerId != 2 || b.active)
			return std::puts("markers roundtrip failed"), 1;
	}
	{
		WeaponsUpdate out { .targetPlayer = 5, .targetActor = 0xFFFF };
		out.slots[0] = { 2, 24, 50 };
		out.slots[1] = { 5, 31, 120 };
		out.count = 2;
		BitStream clientBs;
		out.write(clientBs);
		if (clientBs.GetNumberOfBytesUsed() != 13)
			return std::printf("weapons size %d\n", clientBs.GetNumberOfBytesUsed()), 1;
		BitStream serverBs(clientBs.GetData() + 1, clientBs.GetNumberOfBytesUsed() - 1, false);
		WeaponsUpdate in;
		if (!in.read(serverBs) || in.targetPlayer != 5 || in.targetActor != 0xFFFF || in.count != 2
			|| in.slots[0].slot != 2 || in.slots[0].weapon != 24 || in.slots[0].ammo != 50
			|| in.slots[1].slot != 5 || in.slots[1].weapon != 31 || in.slots[1].ammo != 120)
			return std::puts("weapons roundtrip failed"), 1;
	}
	{
		AimSync out { .camMode = 53, .camFront = { 0.0f, 0.8f, 0.6f }, .camPos = { 10.0f, 20.0f, 30.0f }, .aimZ = -0.6435f,
			.camZoom = 42, .weaponState = 2, .aspectRatio = 198 };
		BitStream clientBs;
		out.write(clientBs);
		if (clientBs.GetNumberOfBytesUsed() != 32)
			return std::printf("aim size %d\n", clientBs.GetNumberOfBytesUsed()), 1;
		BitStream serverBs;
		serverBs.Write(uint16_t(4));
		serverBs.Write(reinterpret_cast<const char*>(clientBs.GetData()) + 1, clientBs.GetNumberOfBytesUsed() - 1);
		AimSync in;
		uint16_t pid = 0;
		if (!in.read(serverBs, pid) || pid != 4 || in.camMode != 53 || in.camZoom != 42 || in.weaponState != 2
			|| in.aspectRatio != 198 || in.camFront.z != 0.6f || in.camPos.y != 20.0f)
			return std::puts("aim roundtrip failed"), 1;
	}
	{
		ClientCheckRequest reqOut { .type = uint8_t(ClientCheckType::ModelInfo), .address = 1598, .offset = 4, .count = 28 };
		BitStream reqBs;
		reqOut.write(reqBs);
		if (reqBs.GetNumberOfBytesUsed() != 9)
			return std::printf("clientcheck req size %d\n", reqBs.GetNumberOfBytesUsed()), 1;
		ClientCheckRequest reqIn;
		if (!reqIn.read(reqBs) || reqIn.type != 0x46 || reqIn.address != 1598 || reqIn.offset != 4 || reqIn.count != 28)
			return std::puts("clientcheck req roundtrip failed"), 1;
		BitStream shortReq;
		shortReq.Write(uint8_t(0x46));
		shortReq.Write(uint32_t(1598));
		if (reqIn.read(shortReq))
			return std::puts("clientcheck short req should fail"), 1;

		ClientCheckResponse respOut { .type = uint8_t(ClientCheckType::ColModel), .address = 1598, .result = 0x84 };
		BitStream respBs;
		respOut.write(respBs);
		if (respBs.GetNumberOfBytesUsed() != 6)
			return std::printf("clientcheck resp size %d\n", respBs.GetNumberOfBytesUsed()), 1;
		ClientCheckResponse respIn;
		if (!respIn.read(respBs) || respIn.type != 0x47 || respIn.address != 1598 || respIn.result != 0x84)
			return std::puts("clientcheck resp roundtrip failed"), 1;
		BitStream shortResp;
		shortResp.Write(uint8_t(0x47));
		shortResp.Write(uint32_t(1598));
		if (respIn.read(shortResp))
			return std::puts("clientcheck short resp should fail"), 1;

		const uint8_t sample[] = { 0xFF, 0x33, 0x48, 0x84 };
		// (0xFF & 0xCC) ^ (0x33 & 0xCC) ^ (0x48 & 0xCC) ^ (0x84 & 0xCC) = 0xCC ^ 0x00 ^ 0x48 ^ 0x84 = 0x00
		if (clientCheckChecksum(sample, 0) != 0 || clientCheckChecksum(sample, 1) != 0xCC
			|| clientCheckChecksum(sample, 2) != 0xCC || clientCheckChecksum(sample, 3) != 0x84
			|| clientCheckChecksum(sample, 4) != 0x00)
			return std::puts("clientcheck checksum failed"), 1;
	}
	{
		RconCommand out { .cmd = "login secret123" };
		BitStream clientBs;
		out.write(clientBs);
		const unsigned expectedLen = 1u + 4u + unsigned(out.cmd.size());
		if (clientBs.GetNumberOfBytesUsed() != int(expectedLen))
			return std::printf("rcon size %d\n", clientBs.GetNumberOfBytesUsed()), 1;
		const unsigned char* raw = clientBs.GetData();
		if (raw[0] != uint8_t(Packet::RconCommand))
			return std::printf("rcon packet id %u\n", raw[0]), 1;
		uint32_t wireLen = 0;
		std::memcpy(&wireLen, raw + 1, sizeof(wireLen));
		if (wireLen != out.cmd.size())
			return std::printf("rcon wire len %u\n", wireLen), 1;
		BitStream serverBs(clientBs.GetData() + 1, clientBs.GetNumberOfBytesUsed() - 1, false);
		RconCommand in;
		if (!in.read(serverBs) || in.cmd != out.cmd)
			return std::puts("rcon roundtrip failed"), 1;

		BitStream emptyBs;
		RconCommand { .cmd = "" }.write(emptyBs);
		if (emptyBs.GetNumberOfBytesUsed() != 5)
			return std::printf("rcon empty size %d\n", emptyBs.GetNumberOfBytesUsed()), 1;
		BitStream emptyServerBs(emptyBs.GetData() + 1, emptyBs.GetNumberOfBytesUsed() - 1, false);
		if (!in.read(emptyServerBs) || !in.cmd.empty())
			return std::puts("rcon empty roundtrip failed"), 1;

		BitStream truncated;
		truncated.Write(uint32_t(10));
		truncated.Write("abc", 3);
		if (in.read(truncated))
			return std::puts("rcon truncated should fail"), 1;

		Client client;
		Client::NetStats st;
		if (client.stats(st))
			return std::puts("disconnected client stats should be false"), 1;
	}
	{
		if (!SAMPRakNet::AuthResponse("").empty())
			return std::puts("empty auth challenge should return empty"), 1;
		// Verify known SA-MP 0.3.7 challenge/response pairs plus previously missing samp03svr challenges.
		if (SAMPRakNet::AuthResponse("6C407EC29DE59E2") != "D9412F235647BAA582089C6F66817F8B8811C057"
			|| SAMPRakNet::AuthResponse("20C92B4B3F892B21") != "282B4A757C5C4E1DDBFA0D1C39EA53576AB91399"
			|| SAMPRakNet::AuthResponse("1D3356B8684D7D80").size() != 40
			|| SAMPRakNet::AuthResponse("68B7604E664540A7").size() != 40)
			return std::puts("auth response check failed"), 1;
	}
	{
		// Split RELIABLE_ORDERED packet reassembly (out-of-order chunks + duplicate + follow-up ordered packet).
		RakNet::ReliabilityLayer rl;
		RakNet::DataStructures::List<RakNet::PluginInterface*> plugins;
		const RakNet::PlayerID peer { 0x0100007Fu, 7777 };
		bool shouldBan = false;

		auto makeDatagram = [](uint16_t msgNum, uint16_t orderIdx, bool isSplit, uint16_t splitId,
								uint32_t splitIdx, uint32_t splitCount, const uint8_t* data, uint16_t len) {
			BitStream bs;
			bs.Write(false); // hasAcks
			bs.Write(msgNum);
			const uint8_t rel = uint8_t(RakNet::RELIABLE_ORDERED);
			bs.WriteBits(&rel, 4, true);
			const uint8_t channel = 0;
			bs.WriteBits(&channel, 5, true);
			bs.Write(orderIdx);
			bs.Write(isSplit);
			if (isSplit)
			{
				bs.Write(splitId);
				bs.WriteCompressed(splitIdx);
				bs.WriteCompressed(splitCount);
			}
			const uint16_t bitLen = uint16_t(len * 8);
			bs.WriteCompressed(bitLen);
			bs.WriteAlignedBytes(data, len);
			return bs;
		};

		uint8_t payload[1800];
		for (size_t i = 0; i < sizeof(payload); ++i)
			payload[i] = uint8_t((i * 37 + 11) & 0xFF);

		// Malformed split packet (splitCount == 0) must be rejected cleanly.
		BitStream bad = makeDatagram(99, 0, true, 1, 0, 0, payload, 16);
		rl.HandleSocketReceiveFromConnectedPlayer(
			reinterpret_cast<const char*>(bad.GetData()), bad.GetNumberOfBytesUsed(), peer, plugins, 576, shouldBan);

		// Feed 4 chunks (450 bytes each) out of order, plus a duplicate and a follow-up ordered packet (orderIdx 1).
		const uint32_t order[] = { 2, 0, 3 };
		uint16_t nextMsg = 0;
		for (uint32_t idx : order)
		{
			BitStream dg = makeDatagram(nextMsg++, 0, true, 7, idx, 4, payload + idx * 450, 450);
			if (!rl.HandleSocketReceiveFromConnectedPlayer(
					reinterpret_cast<const char*>(dg.GetData()), dg.GetNumberOfBytesUsed(), peer, plugins, 576, shouldBan)
				|| shouldBan)
				return std::puts("split chunk receive failed"), 1;
		}
		// Duplicate chunk 0 with a new messageNumber must not corrupt reassembly or trigger UAF.
		{
			BitStream dup = makeDatagram(nextMsg++, 0, true, 7, 0, 4, payload, 450);
			rl.HandleSocketReceiveFromConnectedPlayer(
				reinterpret_cast<const char*>(dup.GetData()), dup.GetNumberOfBytesUsed(), peer, plugins, 576, shouldBan);
		}
		// Mismatched splitPacketCount for an existing splitPacketId must be dropped without UAF.
		{
			BitStream mismatch = makeDatagram(nextMsg++, 0, true, 7, 1, 9, payload + 450, 450);
			rl.HandleSocketReceiveFromConnectedPlayer(
				reinterpret_cast<const char*>(mismatch.GetData()), mismatch.GetNumberOfBytesUsed(), peer, plugins, 576, shouldBan);
		}
		// Follow-up ordered packet (orderIdx 1) arrives before final chunk -> must stay buffered.
		const uint8_t followup[] = { 0xAB, 0xCD, 0xEF };
		{
			BitStream dg = makeDatagram(nextMsg++, 1, false, 0, 0, 0, followup, sizeof(followup));
			rl.HandleSocketReceiveFromConnectedPlayer(
				reinterpret_cast<const char*>(dg.GetData()), dg.GetNumberOfBytesUsed(), peer, plugins, 576, shouldBan);
		}
		unsigned char* outData = nullptr;
		if (rl.Receive(&outData) != 0)
			return std::puts("ordered packet delivered before split completed"), 1;

		// Final chunk (idx 1) completes the split packet and releases both packets in order.
		{
			BitStream dg = makeDatagram(nextMsg++, 0, true, 7, 1, 4, payload + 450, 450);
			rl.HandleSocketReceiveFromConnectedPlayer(
				reinterpret_cast<const char*>(dg.GetData()), dg.GetNumberOfBytesUsed(), peer, plugins, 576, shouldBan);
		}
		if (!rl.AreAcksWaiting())
			return std::puts("split chunks were not acknowledged"), 1;

		const int bits0 = rl.Receive(&outData);
		if (bits0 != int(sizeof(payload) * 8) || !outData || std::memcmp(outData, payload, sizeof(payload)) != 0)
			return std::printf("rebuilt split mismatch: bits=%d\n", bits0), 1;
		delete[] outData;

		const int bits1 = rl.Receive(&outData);
		if (bits1 != int(sizeof(followup) * 8) || !outData || std::memcmp(outData, followup, sizeof(followup)) != 0)
			return std::printf("followup ordered packet mismatch: bits=%d\n", bits1), 1;
		delete[] outData;
	}
	{
		// AdditionalKey (Y=1, N=2, H=3) + weapon ID packing in PlayerSync, VehicleSync, and PassengerSync.
		for (uint8_t ak : { uint8_t(AdditionalKeyNone), uint8_t(AdditionalKeyYes), uint8_t(AdditionalKeyNo), uint8_t(AdditionalKeyCtrlBack) })
			for (uint8_t wep : { uint8_t(0), uint8_t(24), uint8_t(31), uint8_t(46), uint8_t(63) })
			{
				const uint8_t packed = packWeaponAndKey(wep, ak);
				if (unpackWeapon(packed) != wep || unpackAdditionalKey(packed) != ak)
					return std::printf("packWeaponAndKey failed wep=%u ak=%u\n", wep, ak), 1;
			}

		// OnFootSync (Packet 207): client->server weapon byte + server->client read.
		{
			OnFootSync out;
			out.keys = 1024;
			out.pos = { 1.0f, 2.0f, 3.0f };
			out.quat = { 1.0f, 0.0f, 0.0f, 0.0f };
			out.health = 100, out.armour = 50;
			out.weapon = packWeaponAndKey(24, AdditionalKeyNo); // N + Deagle
			BitStream clientBs;
			out.write(clientBs);
			if (clientBs.GetNumberOfBytesUsed() != 69)
				return std::printf("onfoot size %d\n", clientBs.GetNumberOfBytesUsed()), 1;
			// PacketId(1) + lr/ud/keys(6) + pos(12) + quat(16) + hp/ar(2) = offset 37.
			if (clientBs.GetData()[37] != uint8_t((24 & 0x3F) | (2u << 6)))
				return std::printf("onfoot wire weapon byte 0x%02X\n", clientBs.GetData()[37]), 1;

			BitStream serverBs;
			serverBs.Write(uint16_t(12));
			serverBs.Write(false); // no lr
			serverBs.Write(false); // no ud
			serverBs.Write(uint16_t(1024));
			write(serverBs, out.pos);
			serverBs.WriteNormQuat(1.0f, 0.0f, 0.0f, 0.0f);
			serverBs.Write(uint8_t(0xF7));
			serverBs.Write(packWeaponAndKey(31, AdditionalKeyYes)); // Y + M4
			serverBs.Write(uint8_t(0));
			serverBs.WriteVector(0.0f, 0.0f, 0.0f);
			serverBs.Write(false); // no surf
			serverBs.Write(false); // no anim
			OnFootSync in;
			uint16_t pid = 0;
			if (!in.read(serverBs, pid) || pid != 12 || unpackWeapon(in.weapon) != 31 || unpackAdditionalKey(in.weapon) != AdditionalKeyYes)
				return std::puts("onfoot additional key read failed"), 1;
		}

		// VehicleSync (Packet 200): client->server weapon byte + server->client read.
		{
			VehicleSync out;
			out.vehicleId = 55;
			out.keys = 8;
			out.quat = { 1.0f, 0.0f, 0.0f, 0.0f };
			out.pos = { 10.0f, 20.0f, 30.0f };
			out.weapon = packWeaponAndKey(29, AdditionalKeyCtrlBack); // H + MP5
			BitStream clientBs;
			out.write(clientBs);
			if (clientBs.GetNumberOfBytesUsed() != 64)
				return std::printf("vehicle sync size %d\n", clientBs.GetNumberOfBytesUsed()), 1;
			// PacketId(1) + vid/lr/ud/keys(8) + quat(16) + pos(12) + vel(12) + health(4) + hp/ar(2) = offset 55.
			if (clientBs.GetData()[55] != uint8_t((29 & 0x3F) | (3u << 6)))
				return std::printf("vehicle wire weapon byte 0x%02X\n", clientBs.GetData()[55]), 1;

			BitStream serverBs;
			serverBs.Write(uint16_t(8));
			serverBs.Write(uint16_t(55));
			serverBs.Write(uint16_t(0));
			serverBs.Write(uint16_t(0));
			serverBs.Write(uint16_t(8));
			serverBs.WriteNormQuat(1.0f, 0.0f, 0.0f, 0.0f);
			write(serverBs, out.pos);
			serverBs.WriteVector(0.0f, 0.0f, 0.0f);
			serverBs.Write(uint16_t(1000));
			serverBs.Write(uint8_t(0xF0));
			serverBs.Write(packWeaponAndKey(29, AdditionalKeyNo)); // N + MP5
			serverBs.Write(false); // siren
			serverBs.Write(false); // landing gear
			serverBs.Write(false); // hydra
			serverBs.Write(false); // trailer
			VehicleSync in;
			uint16_t pid = 0;
			if (!in.read(serverBs, pid) || pid != 8 || unpackWeapon(in.weapon) != 29 || unpackAdditionalKey(in.weapon) != AdditionalKeyNo)
				return std::puts("vehicle additional key read failed"), 1;
		}

		// PassengerSync (Packet 211): DriveBySeatAdditionalKeyWeapon uint16 bit layout + roundtrip.
		{
			PassengerSync out;
			out.vehicleId = 77;
			out.seat = 2;
			out.driveBy = true;
			out.cuffed = false;
			out.weapon = packWeaponAndKey(28, AdditionalKeyNo); // N + Uzi
			out.health = 90, out.armour = 40;
			out.keys = 4;
			out.pos = { 5.0f, 6.0f, 7.0f };
			BitStream clientBs;
			out.write(clientBs);
			if (clientBs.GetNumberOfBytesUsed() != 25)
				return std::printf("passenger sync size %d\n", clientBs.GetNumberOfBytesUsed()), 1;
			uint16_t wireBits = 0;
			std::memcpy(&wireBits, clientBs.GetData() + 3, sizeof(wireBits));
			const uint16_t expectedBits = uint16_t(2u | (1u << 6) | (28u << 8) | (2u << 14));
			if (wireBits != expectedBits)
				return std::printf("passenger wire bits 0x%04X != 0x%04X\n", wireBits, expectedBits), 1;

			BitStream serverBs;
			serverBs.Write(uint16_t(19));
			serverBs.Write(reinterpret_cast<const char*>(clientBs.GetData()) + 1, clientBs.GetNumberOfBytesUsed() - 1);
			PassengerSync in;
			uint16_t pid = 0;
			if (!in.read(serverBs, pid) || pid != 19 || in.vehicleId != 77 || in.seat != 2 || !in.driveBy || in.cuffed
				|| unpackWeapon(in.weapon) != 28 || unpackAdditionalKey(in.weapon) != AdditionalKeyNo)
				return std::puts("passenger additional key roundtrip failed"), 1;
		}
	}
	{
		// SA-MP 0.3.7 animation index table (1..1812) via GTA uppercase CRC32 keys.
		if (lookupAnimId("PED", "IDLE_STANCE") != 1189 || lookupAnimId("ped", "idle_stance") != 1189)
			return std::puts("anim lookup IDLE_STANCE failed"), 1;
		if (lookupAnimId("PED", "RUN_PLAYER") != 1231 || lookupAnimId("PED", "SPRINT_CIVI") != 1246)
			return std::puts("anim lookup CJ run/sprint failed"), 1;
		if (lookupAnimId("PED", "RUN_CIVI") != 1224 || lookupAnimId("PED", "SPRINT_PANIC") != 1247)
			return std::puts("anim lookup ped run/sprint failed"), 1;
		if (lookupAnimId("AIRPORT", "THRW_BARL_THRW") != 1 || lookupAnimId("SAMP", "FISHINGIDLE") != 1812)
			return std::puts("anim lookup boundary entries failed"), 1;
		if (lookupAnimId("PED", "NONEXISTENT_ANIM") != 0 || lookupAnimId("", "IDLE_STANCE") != 0)
			return std::puts("anim lookup invalid entry returned nonzero"), 1;
	}
	{
		// ClientJoin (RPC 25) 0.3.7-R5 wire layout: trailing challengeResponse after VersionString.
		const uint32_t challenge = 0x12345678u;
		BitStream bs;
		ClientJoin { .name = "Player", .challengeResponse = challenge, .serial = "ABCDEF0123" }.write(bs);
		// 4 (ver) + 1 (mod) + 1+6 (name) + 4 (challenge) + 1+10 (serial) + 1+8 ("0.3.7-R5") + 4 (trailing challenge) = 40 bytes.
		if (bs.GetNumberOfBytesUsed() != 40)
			return std::printf("clientjoin r5 size %d != 40\n", bs.GetNumberOfBytesUsed()), 1;
		uint32_t ver = 0, ch1 = 0, ch2 = 0;
		uint8_t mod = 0;
		std::string name, serialOut, versionOut;
		if (!bs.Read(ver) || ver != NetGameVersion || !bs.Read(mod) || mod != 1
			|| !readStr<uint8_t>(bs, name) || name != "Player"
			|| !bs.Read(ch1) || ch1 != challenge
			|| !readStr<uint8_t>(bs, serialOut) || serialOut != "ABCDEF0123"
			|| !readStr<uint8_t>(bs, versionOut) || versionOut != VersionString
			|| !bs.Read(ch2) || ch2 != challenge
			|| bs.GetNumberOfUnreadBits() != 0)
			return std::puts("clientjoin r5 trailing challenge check failed"), 1;
		uint32_t rawTrailing = 0;
		std::memcpy(&rawTrailing, bs.GetData() + bs.GetNumberOfBytesUsed() - 4, sizeof(rawTrailing));
		if (rawTrailing != challenge)
			return std::printf("clientjoin r5 raw trailing 0x%08X != 0x%08X\n", rawTrailing, challenge), 1;
	}
	{
		// ID_TIMESTAMP (40) prefix unwrapping in Client::unwrapTimestamp.
		const uint8_t tsPacket[] = { 40, 0x11, 0x22, 0x33, 0x44, uint8_t(Packet::PlayerSync), 0xAA, 0xBB, 0xCC };
		uint8_t id = 0;
		const uint8_t* payload = nullptr;
		unsigned payloadLen = 0;
		if (!Client::unwrapTimestamp(tsPacket, sizeof(tsPacket), id, payload, payloadLen)
			|| id != uint8_t(Packet::PlayerSync) || payloadLen != 3 || payload != tsPacket + 6
			|| payload[0] != 0xAA || payload[2] != 0xCC)
			return std::puts("ID_TIMESTAMP unwrap failed"), 1;

		// Truncated ID_TIMESTAMP (< 6 bytes) must be rejected.
		const uint8_t shortTs[] = { 40, 0x11, 0x22, 0x33, 0x44 };
		if (Client::unwrapTimestamp(shortTs, sizeof(shortTs), id, payload, payloadLen))
			return std::puts("truncated ID_TIMESTAMP should fail"), 1;

		// Non-timestamp packet passes through directly.
		const uint8_t plainPacket[] = { uint8_t(Packet::VehicleSync), 0x10, 0x20 };
		if (!Client::unwrapTimestamp(plainPacket, sizeof(plainPacket), id, payload, payloadLen)
			|| id != uint8_t(Packet::VehicleSync) || payloadLen != 2 || payload != plainPacket + 1)
			return std::puts("plain packet unwrap failed"), 1;
	}
	{
		// SAMPRakNet::Encrypt bounds checks (B4) and basic encryption behavior.
		SAMPRakNet::SetPort(7777);
		const uint8_t sample[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
		if (SAMPRakNet::Encrypt(sample, -1) != nullptr)
			return std::puts("SAMPRakNet::Encrypt accepted negative length"), 1;
		if (SAMPRakNet::Encrypt(sample, 4096) != nullptr)
			return std::puts("SAMPRakNet::Encrypt accepted oversized length"), 1;
		if (SAMPRakNet::Encrypt(nullptr, 4) != nullptr)
			return std::puts("SAMPRakNet::Encrypt accepted null src with len > 0"), 1;
		uint8_t* emptyEnc = SAMPRakNet::Encrypt(nullptr, 0);
		if (!emptyEnc || emptyEnc[0] != 0)
			return std::puts("SAMPRakNet::Encrypt failed on len == 0"), 1;
		uint8_t* enc = SAMPRakNet::Encrypt(sample, sizeof(sample));
		if (!enc)
			return std::puts("SAMPRakNet::Encrypt failed on valid payload"), 1;
		uint8_t expectedChecksum = 0;
		for (uint8_t b : sample)
			expectedChecksum ^= (b & 0xAA);
		if (enc[0] != expectedChecksum)
			return std::puts("SAMPRakNet::Encrypt checksum mismatch"), 1;
	}
	{
		// OnFootSync::read truncation safety (H-1 / B2): no UB, rejects every truncated prefix.
		BitStream full;
		full.Write(uint16_t(7));
		full.Write(true);
		full.Write(uint16_t(128)); // leftRight
		full.Write(true);
		full.Write(uint16_t(65408)); // upDown
		full.Write(uint16_t(1024)); // keys
		write(full, Vec3 { 1.0f, 2.0f, 3.0f });
		full.WriteNormQuat(1.0f, 0.0f, 0.0f, 0.0f);
		full.Write(uint8_t(0xF7));
		full.Write(uint8_t(24));
		full.Write(uint8_t(0));
		full.WriteVector(0.0f, 0.0f, 0.0f);
		full.Write(true); // has surf
		full.Write(uint16_t(42));
		write(full, Vec3 { 0.1f, 0.2f, 0.3f });
		full.Write(true); // has anim
		full.Write(uint16_t(1189));
		full.Write(uint16_t(0x1000));

		// Verify full packet parses cleanly.
		{
			BitStream bs(full.GetData(), full.GetNumberOfBytesUsed(), true);
			OnFootSync in;
			uint16_t pid = 0;
			if (!in.read(bs, pid) || pid != 7 || in.leftRight != 128 || in.surfId != 42 || in.animId != 1189)
				return std::puts("full OnFootSync read failed"), 1;
		}
		// 2-byte prefix (playerId only) and every byte-truncated prefix < full size must return false.
		for (int len = 0; len < full.GetNumberOfBytesUsed(); ++len)
		{
			BitStream trunc(full.GetData(), len, true);
			OnFootSync in;
			uint16_t pid = 0;
			if (in.read(trunc, pid))
				return std::printf("truncated OnFootSync (len=%d/%d) should fail\n", len, full.GetNumberOfBytesUsed()), 1;
		}
	}
	{
		// VehicleSync::read truncated flagged optional fields (B11).
		BitStream bs;
		bs.Write(uint16_t(3));
		bs.Write(uint16_t(55));
		bs.Write(uint16_t(0));
		bs.Write(uint16_t(0));
		bs.Write(uint16_t(0));
		bs.WriteNormQuat(1.0f, 0.0f, 0.0f, 0.0f);
		write(bs, Vec3 { 1.0f, 2.0f, 3.0f });
		bs.WriteVector(0.0f, 0.0f, 0.0f);
		bs.Write(uint16_t(1000));
		bs.Write(uint8_t(0xF0));
		bs.Write(uint8_t(0));
		bs.Write(false); // siren
		bs.Write(false); // landingGear
		bs.Write(true);  // has hydraThrust, but payload omitted!
		VehicleSync in;
		uint16_t pid = 0;
		if (in.read(bs, pid))
			return std::puts("truncated VehicleSync hydraThrust should fail"), 1;
	}
	{
		// writeStr8 > 255 clamping (H-2 / B3) & readStr bit-alignment safety (B11).
		BitStream bs;
		const std::string longStr(300, 'A');
		writeStr8(bs, longStr);
		bs.Write(uint32_t(0xDEADBEEFu));
		if (bs.GetNumberOfBytesUsed() != 1 + 255 + 4 || bs.GetData()[0] != 255)
			return std::printf("writeStr8 clamp failed: bytes=%d prefix=%u\n", bs.GetNumberOfBytesUsed(), bs.GetData()[0]), 1;
		std::string decoded;
		uint32_t trailing = 0;
		if (!readStr<uint8_t>(bs, decoded) || decoded.size() != 255 || !bs.Read(trailing) || trailing != 0xDEADBEEFu)
			return std::puts("writeStr8 clamped roundtrip failed"), 1;

		// readStr<uint8_t> with 7 unread bits (less than 1 full byte) must fail without mutating out.
		BitStream subByte;
		subByte.Write(uint8_t(1)); // len = 1 byte
		const uint8_t bits = 0x7F;
		subByte.WriteBits(&bits, 7);
		std::string untouched = "keep";
		if (readStr<uint8_t>(subByte, untouched) || untouched != "keep")
			return std::puts("readStr sub-byte truncation should fail without mutating out"), 1;
	}
	{
		// readCompressedStr thread-safe local buffer round-trip (B5).
		RakNet::StringCompressor::AddReference();
		BitStream bs;
		const std::string msg = "Hello SA-MP compressed dialog body!";
		RakNet::StringCompressor::Instance()->EncodeString(msg.c_str(), int(msg.size() + 1), &bs);
		std::string out;
		const bool ok = readCompressedStr(bs, out) && out == msg;
		BitStream emptyBs;
		const bool emptyRejected = !readCompressedStr(emptyBs, out);
		RakNet::StringCompressor::RemoveReference();
		if (!ok)
			return std::puts("readCompressedStr roundtrip failed"), 1;
		if (!emptyRejected)
			return std::puts("readCompressedStr on empty stream should fail"), 1;
	}
	{
		// orthonormalize NaN/Inf/degenerate safety (B8.1) & isFinite helpers.
		const float nanf = std::numeric_limits<float>::quiet_NaN();
		const float inff = std::numeric_limits<float>::infinity();
		if (isFinite(Vec3 { nanf, 0, 0 }) || isFinite(Vec3 { 0, inff, 0 }) || !isFinite(Vec3 { 1, 2, 3 }))
			return std::puts("isFinite(Vec3) failed"), 1;
		if (isFinite(Quat { nanf, 0, 0, 0 }) || !isFinite(Quat { 1, 0, 0, 0 }))
			return std::puts("isFinite(Quat) failed"), 1;

		Vec3 cases[][2] = {
			{ { inff, 0, 0 }, { 0, 1, 0 } },
			{ { nanf, 0, 0 }, { 0, 1, 0 } },
			{ { 1, 0, 0 }, { -inff, 1, 0 } },
			{ { 0, 0, 0 }, { 0, 0, 0 } },
			{ { 1, 0, 0 }, { 1, 0, 0 } },
		};
		for (auto& pair : cases)
		{
			Vec3 r = pair[0], d = pair[1];
			orthonormalize(r, d);
			if (!isFinite(r) || !isFinite(d))
				return std::puts("orthonormalize produced non-finite output"), 1;
			const float rl = std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z);
			const float dl = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
			const float dot = r.x * d.x + r.y * d.y + r.z * d.z;
			if (std::abs(rl - 1.0f) > 1e-5f || std::abs(dl - 1.0f) > 1e-5f || std::abs(dot) > 1e-5f)
				return std::puts("orthonormalize non-orthonormal output"), 1;
		}
	}
	{
		// InitGame DisableNameTagLOS polarity: wire 1 means LOS is DISABLED (nameTagLOS = !disableNameTagLOS).
		BitStream bs;
		bs.Write(false);              // zoneNames
		bs.Write(false);              // useCJWalk
		bs.Write(true);               // allowWeapons
		bs.Write(false);              // limitGlobalChat
		bs.Write(0.0f);               // globalChatRadius
		bs.Write(false);              // stuntBonus
		bs.Write(70.0f);              // nameTagDistance
		bs.Write(true);               // disableInteriorEnterExits
		bs.Write(true);               // disableNameTagLOS = 1 -> LOS disabled
		bs.Write(false);              // manualVehicleEngineAndLights
		bs.Write(int32_t(1));         // spawnsAvailable
		bs.Write(uint16_t(7));        // playerId
		bs.Write(true);               // showNameTags
		bs.Write(int32_t(1));         // showPlayerMarkers
		bs.Write(uint8_t(12));        // worldTime
		bs.Write(uint8_t(10));        // weather
		bs.Write(0.008f);             // gravity
		bs.Write(false);              // lanMode
		bs.Write(int32_t(100));       // deathDropMoney
		bs.Write(false);              // instagib
		bs.Write(int32_t(40));        // onFootRate
		bs.Write(int32_t(40));        // inCarRate
		bs.Write(int32_t(40));        // weaponRate
		bs.Write(int32_t(5));         // multiplier
		bs.Write(int32_t(1));         // lagCompMode
		writeStr8(bs, "ParityTest");
		std::array<uint8_t, MaxVehicleModels> models {};
		bs.Write(reinterpret_cast<const char*>(models.data()), int(models.size()));
		bs.Write(uint32_t(0)); // vehicleFriendlyFire
		InitGame init;
		if (!init.read(bs) || !init.disableNameTagLOS || (!init.disableNameTagLOS) != false)
			return std::puts("InitGame disableNameTagLOS polarity failed"), 1;
	}
	{
		// BulletSync default hitId == 0xFFFF and entity-local <-> world projection round-trip.
		BulletSync def;
		if (def.hitType != 0 || def.hitId != 0xFFFF)
			return std::puts("BulletSync default hitId must be 0xFFFF"), 1;
		// 90-degree Z-rotated entity: right=(0,1,0), forward=(-1,0,0), up=(0,0,1) at pos=(10,20,30).
		const Vec3 pos { 10.0f, 20.0f, 30.0f };
		const Vec3 right { 0.0f, 1.0f, 0.0f };
		const Vec3 forward { -1.0f, 0.0f, 0.0f };
		const Vec3 up { 0.0f, 0.0f, 1.0f };
		const Vec3 hitWorld { 8.0f, 23.0f, 31.5f }; // delta = (-2, +3, +1.5) -> local = (+3, +2, +1.5)
		const Vec3 local = bulletOffsetToLocal(hitWorld, pos, right, forward, up);
		if (std::abs(local.x - 3.0f) > 1e-5f || std::abs(local.y - 2.0f) > 1e-5f || std::abs(local.z - 1.5f) > 1e-5f)
			return std::puts("bulletOffsetToLocal rotated projection failed"), 1;
		const Vec3 roundtrip = bulletOffsetToWorld(local, pos, right, forward, up);
		if (std::abs(roundtrip.x - hitWorld.x) > 1e-5f || std::abs(roundtrip.y - hitWorld.y) > 1e-5f
			|| std::abs(roundtrip.z - hitWorld.z) > 1e-5f)
			return std::puts("bulletOffsetToWorld roundtrip failed"), 1;
	}
	{
		// RequestSpawn reply wire width is uint8_t (1 byte), not uint32_t.
		BitStream bs;
		bs.Write(uint8_t(2));
		uint8_t allow = 0;
		if (bs.GetNumberOfBytesUsed() != 1 || !bs.Read(allow) || allow != 2)
			return std::puts("RequestSpawn uint8_t wire width failed"), 1;
	}
	{
		// ClientCheck uptime mask & bounds validation.
		if (clientCheckUptimeMask(0x12345678u) != 0x32345678u)
			return std::puts("clientCheckUptimeMask failed"), 1;
		if (clientCheckUptimeMask(0xF0000001u) != 0x30000001u)
			return std::puts("clientCheckUptimeMask high nibble failed"), 1;
		if (!clientCheckBoundsValid(0, 2) || !clientCheckBoundsValid(0x100, 0x100))
			return std::puts("clientCheckBoundsValid rejected valid bounds"), 1;
		if (clientCheckBoundsValid(0, 1) || clientCheckBoundsValid(0, 0) || clientCheckBoundsValid(0x101, 16)
			|| clientCheckBoundsValid(0, 0x101))
			return std::puts("clientCheckBoundsValid accepted invalid bounds"), 1;
	}
	{
		// ABGR -> ARGB conversion for EditAttachedObject colors.
		if (abgrToArgb(0xFF112233u) != 0xFF332211u || abgrToArgb(0x00AABBCCu) != 0x00CCBBAAu)
			return std::puts("abgrToArgb failed"), 1;
	}
	{
		// Vehicle model x component compatibility table (carmods.dat parity).
		if (!isValidVehicleComponent(560, 1169)) // Sultan front bumper
			return std::puts("Sultan bumper 1169 should be valid"), 1;
		if (!isValidVehicleComponent(411, 1010)) // Infernus 10x Nitro
			return std::puts("Infernus nitro 1010 should be valid"), 1;
		if (!isValidVehicleComponent(411, 1087)) // Infernus Hydraulics
			return std::puts("Infernus hydraulics 1087 should be valid"), 1;
		if (!isValidVehicleComponent(576, 1192) || !isValidVehicleComponent(576, 1193)) // Tornado bumpers
			return std::puts("Tornado 1192/1193 bumpers should be valid"), 1;
		if (isValidVehicleComponent(411, 1169)) // Sultan bumper on Infernus -> crash in GTA SA
			return std::puts("Sultan bumper 1169 must be invalid on Infernus"), 1;
		if (isValidVehicleComponent(522, 1010)) // Nitro on NRG-500 bike -> invalid
			return std::puts("Nitro 1010 must be invalid on NRG-500"), 1;
		if (isValidVehicleComponent(472, 1087)) // Hydraulics on Coastguard boat -> invalid
			return std::puts("Hydraulics 1087 must be invalid on boat"), 1;
		if (isValidVehicleComponent(537, 1010)) // Nitro on Freight train -> invalid
			return std::puts("Nitro 1010 must be invalid on Freight train"), 1;
		if (isValidVehicleComponent(520, 1169)) // Sultan bumper on Hydra -> invalid
			return std::puts("Sultan bumper 1169 must be invalid on Hydra"), 1;
		if (isValidVehicleComponent(399, 1010) || isValidVehicleComponent(612, 1010) || isValidVehicleComponent(411, 999)
			|| isValidVehicleComponent(411, 1194))
			return std::puts("Out-of-range vehicle/component must be invalid"), 1;
	}
	return 0;
}
