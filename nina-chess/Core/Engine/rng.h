#pragma once
#include "Core/Engine/utils.h"
#include <cstdint>
#include <limits>

struct Xorshift64
{
	using result_type = uint64_t;

	uint64_t State;
	forceinline static uint64_t GenerateSeed()
	{
		uint64_t rdseed;
		_rdseed64_step(&rdseed);

		uint64_t rdrand;
		_rdrand64_step(&rdrand);

		uint64_t addressOfSosiska = reinterpret_cast<uint64_t>("sosiska");

		uint64_t addressOfAddressOfSosiska = reinterpret_cast<uint64_t>(&addressOfSosiska);

		uint64_t weirdNumber = 0x420DAB1337CAFE * addressOfSosiska;

		uint64_t cpuTimeStampCounter = __rdtsc();

		uint64_t cpuNonsense = _pext_u64(weirdNumber, addressOfSosiska);

		uint64_t seed = rdseed ^
			rdrand ^
			addressOfSosiska ^
			addressOfAddressOfSosiska ^
			weirdNumber ^
			cpuTimeStampCounter ^
			cpuNonsense;

		return seed;
	}

	forceinline Xorshift64(const uint64_t seed=0) : State(seed ? seed : GenerateSeed()) {}

	forceinline constexpr uint64_t operator()()
	{
		State ^= State << 13;
		State ^= State >> 7;
		State ^= State << 17;
		return State;
	}

	static constexpr uint64_t min() { return 1; }
	static constexpr uint64_t max() { return std::numeric_limits<uint64_t>::max(); }
};
