#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

// Clang and GCC, WebAssembly included, turn their vector type into the
// processor's own four-lane instructions. Loops over four floats give the same
// numbers elsewhere (MSVC); left to those alone, Clang made two-lane and
// scalar code of the solver.
#if defined(__GNUC__) || defined(__clang__)
#define FX_FOUR_LANES 1
#endif

namespace fx {

/// Four floats at a time, for the loops that every frame spends its time in.
/// The lanes stay apart up to sum(), so results do not depend on the compiler's
/// choice of instructions.
struct Four {
#if FX_FOUR_LANES
	typedef float Lanes __attribute__((vector_size(16)));
	Lanes v;
#else
	float v[4];
#endif

	Four() = default;
	Four(float all) : v{ all, all, all, all } {}
	Four(float a, float b, float c, float d) : v{ a, b, c, d } {}

	static Four load(const float* p) { return { p[0], p[1], p[2], p[3] }; }
	/// The four values `at` names.
	static Four pick(const float* p, const uint32_t* at) { return { p[at[0]], p[at[1]], p[at[2]], p[at[3]] }; }
	void store(float* p) const { std::memcpy(p, &v, sizeof v); }
	float operator[](int i) const { return v[i]; }
	void set(int i, float f) { v[i] = f; }

	float sum() const { return (v[0] + v[1]) + (v[2] + v[3]); }
	float least() const { return std::min(std::min(v[0], v[1]), std::min(v[2], v[3])); }
	float most() const { return std::max(std::max(v[0], v[1]), std::max(v[2], v[3])); }
};

#if FX_FOUR_LANES
inline Four operator+(Four a, Four b) { a.v = a.v + b.v; return a; }
inline Four operator-(Four a, Four b) { a.v = a.v - b.v; return a; }
inline Four operator*(Four a, Four b) { a.v = a.v * b.v; return a; }
inline Four operator/(Four a, Four b) { a.v = a.v / b.v; return a; }
inline Four max(Four a, Four b) { a.v = a.v > b.v ? a.v : b.v; return a; }
/// v where a < b, zero elsewhere.
inline Four whereLess(Four a, Four b, Four v) { v.v = a.v < b.v ? v.v : Four(0.f).v; return v; }
#else
inline Four operator+(Four a, Four b) { for (int i = 0; i < 4; ++i) a.v[i] += b.v[i]; return a; }
inline Four operator-(Four a, Four b) { for (int i = 0; i < 4; ++i) a.v[i] -= b.v[i]; return a; }
inline Four operator*(Four a, Four b) { for (int i = 0; i < 4; ++i) a.v[i] *= b.v[i]; return a; }
inline Four operator/(Four a, Four b) { for (int i = 0; i < 4; ++i) a.v[i] /= b.v[i]; return a; }
inline Four max(Four a, Four b) { for (int i = 0; i < 4; ++i) a.v[i] = a.v[i] > b.v[i] ? a.v[i] : b.v[i]; return a; }
inline Four whereLess(Four a, Four b, Four v) { for (int i = 0; i < 4; ++i) v.v[i] = a.v[i] < b.v[i] ? v.v[i] : 0.f; return v; }
#endif

inline Four sqrt(Four a)
{
#if defined(__has_builtin)
#if __has_builtin(__builtin_elementwise_sqrt)
	a.v = __builtin_elementwise_sqrt(a.v);
	return a;
#endif
#endif
	return { std::sqrt(a[0]), std::sqrt(a[1]), std::sqrt(a[2]), std::sqrt(a[3]) };
}

} // namespace fx
