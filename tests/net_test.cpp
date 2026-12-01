#include <SAMPRakNet.hpp>
#include <client.hpp>

#include <cstdio>
#include <cstring>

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
	return 0;
}
