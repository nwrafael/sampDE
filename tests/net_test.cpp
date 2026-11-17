#include <client.hpp>

#include <cstdio>

int main()
{
	const auto serial = sampde::net::Client::makeSerial("sampde");
	unsigned mod = 0;
	for (char c : serial)
		mod = (mod * 16 + (c <= '9' ? c - '0' : c - 'A' + 10)) % 1001;
	if (serial.empty() || serial.size() >= 50 || mod != 0 || serial != sampde::net::Client::makeSerial("sampde"))
		return std::printf("serial check failed: %s\n", serial.c_str()), 1;
	return 0;
}
