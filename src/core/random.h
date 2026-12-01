#pragma once

// A small deterministic random generator (PCG32), so that a seed always gives
// the same particles on every platform.

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace fx {

class Random {
public:
	explicit Random(uint64_t seed = 1) { reseed(seed); }

	void reseed(uint64_t seed)
	{
		m_state = 0;
		next();
		m_state += seed + 0x853c49e6748fea9bULL;
		next();
	}

	uint32_t next()
	{
		const uint64_t old = m_state;
		m_state = old * 6364136223846793005ULL + 1442695040888963407ULL;
		const uint32_t xorshifted = uint32_t(((old >> 18u) ^ old) >> 27u);
		const uint32_t rot = uint32_t(old >> 59u);
		return (xorshifted >> rot) | (xorshifted << ((32u - rot) & 31u));
	}

	/// [0, 1)
	float unit() { return float(next() >> 8) * (1.f / 16777216.f); }
	float range(float a, float b) { return a + (b - a) * unit(); }
	/// A uniformly distributed direction.
	glm::vec3 direction()
	{
		const float z = range(-1.f, 1.f);
		const float a = range(0.f, 6.2831853f);
		const float r = std::sqrt(std::max(0.f, 1.f - z * z));
		return { r * std::cos(a), z, r * std::sin(a) };
	}

private:
	uint64_t m_state = 0;
};

} // namespace fx
