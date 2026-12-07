#pragma once

// Keyframed curves. A curve with no keys returns its constant value; with
// keys it holds the first and last values outside their range.

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace fx {

enum class Interp : uint8_t { Step, Linear, Smooth };

template <class T>
struct Key {
	float time = 0.f;
	T value{};
	/// How the curve goes from this key to the next one.
	Interp interp = Interp::Linear;

	bool operator==(const Key&) const = default;
};

namespace detail {
	inline float lerp(float a, float b, float t) { return a + (b - a) * t; }
	template <class T> T lerp(const T& a, const T& b, float t) { return a + (b - a) * t; }

	// Cubic Hermite between p1 and p2 with Catmull-Rom tangents built from
	// the neighbours (p0, p3); times make the tangents work on uneven keys.
	template <class T>
	T hermite(const T& p0, const T& p1, const T& p2, const T& p3,
		float t0, float t1, float t2, float t3, float s)
	{
		const float dt = t2 - t1;
		T m1 = (t2 - t0) > 0.f ? (p2 - p0) * (dt / (t2 - t0)) : T(p2 - p1);
		T m2 = (t3 - t1) > 0.f ? (p3 - p1) * (dt / (t3 - t1)) : T(p2 - p1);
		const float s2 = s * s, s3 = s2 * s;
		const float h00 = 2 * s3 - 3 * s2 + 1;
		const float h10 = s3 - 2 * s2 + s;
		const float h01 = -2 * s3 + 3 * s2;
		const float h11 = s3 - s2;
		return p1 * h00 + m1 * h10 + p2 * h01 + m2 * h11;
	}
}

template <class T>
class Curve {
public:
	Curve() = default;
	explicit Curve(const T& constant) : constant(constant) {}

	std::vector<Key<T>> keys;	///< sorted by time
	T constant{};				///< the value when there are no keys

	bool animated() const { return !keys.empty(); }

	T eval(float t) const
	{
		if (keys.empty()) return constant;
		if (t <= keys.front().time) return keys.front().value;
		if (t >= keys.back().time) return keys.back().value;
		auto it = std::upper_bound(keys.begin(), keys.end(), t,
			[](float v, const Key<T>& k) { return v < k.time; });
		const size_t i1 = size_t(it - keys.begin());
		const size_t i0 = i1 - 1;
		const float span = keys[i1].time - keys[i0].time;
		return segment(i0, span > 0.f ? (t - keys[i0].time) / span : 1.f);
	}

	/// The area under the curve from time 0 to t: for a curve that is a rate,
	/// how far it got. Exact, since a segment is at most a cubic.
	T integral(float t) const
	{
		if (keys.empty()) return constant * t;
		return area(t) - area(0.f);
	}

	/// Sets the value at time t: replaces a key within `epsilon` of t or adds
	/// one. Returns the key's index.
	size_t setKey(float t, const T& v, Interp interp = Interp::Linear, float epsilon = 1e-4f)
	{
		for (size_t i = 0; i < keys.size(); ++i) {
			if (std::abs(keys[i].time - t) <= epsilon) {
				keys[i].value = v;
				return i;
			}
		}
		Key<T> k{ t, v, interp };
		auto it = std::upper_bound(keys.begin(), keys.end(), t,
			[](float v, const Key<T>& key) { return v < key.time; });
		it = keys.insert(it, k);
		return size_t(it - keys.begin());
	}

	/// Re-sorts after keys were moved; returns the new index of `follow`.
	size_t sort(size_t follow = 0)
	{
		if (keys.empty()) return 0;
		Key<T> tracked = keys[std::min(follow, keys.size() - 1)];
		std::stable_sort(keys.begin(), keys.end(), [](const Key<T>& a, const Key<T>& b) { return a.time < b.time; });
		for (size_t i = 0; i < keys.size(); ++i)
			if (keys[i] == tracked) return i;
		return 0;
	}

	/// The value now, made constant: drops the keys.
	void flatten(float t)
	{
		constant = eval(t);
		keys.clear();
	}

	bool operator==(const Curve&) const = default;

private:
	/// The value at s (0..1) of the way from key i0 to the next.
	T segment(size_t i0, float s) const
	{
		const size_t i1 = i0 + 1;
		const Key<T>& a = keys[i0];
		const Key<T>& b = keys[i1];
		switch (a.interp) {
		case Interp::Step: return a.value;
		case Interp::Linear: return detail::lerp(a.value, b.value, s);
		case Interp::Smooth: {
			const Key<T>& p = i0 > 0 ? keys[i0 - 1] : a;
			const Key<T>& n = i1 + 1 < keys.size() ? keys[i1 + 1] : b;
			return detail::hermite(p.value, a.value, b.value, n.value, p.time, a.time, b.time, n.time, s);
		}
		}
		return a.value;
	}

	/// The area from the first key's time to t (negative before it).
	T area(float t) const
	{
		const Key<T>& first = keys.front();
		if (t <= first.time) return first.value * (t - first.time);
		T sum = first.value * 0.f;
		for (size_t i = 0; i + 1 < keys.size() && t > keys[i].time; ++i) {
			const float span = keys[i + 1].time - keys[i].time;
			if (span <= 0.f) continue;
			const float width = std::min(t, keys[i + 1].time) - keys[i].time;
			const float s = width / span;
			// Simpson's rule
			sum += (segment(i, 0.f) + segment(i, 0.5f * s) * 4.f + segment(i, s)) * (width / 6.f);
		}
		if (t > keys.back().time) sum += keys.back().value * (t - keys.back().time);
		return sum;
	}
};

using FloatCurve = Curve<float>;
using Vec3Curve = Curve<glm::vec3>;
using ColorCurve = Curve<glm::vec4>;

} // namespace fx
