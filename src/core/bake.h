#pragma once

// Prebaked particles: the frames of a simulation stored at a fixed rate.
// Playback needs no emitter parameters and costs no simulation.

#include "core/effect.h"
#include "core/particles.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace fx {

class BakeCache {
public:
	/// The forces and colliders at a track time; may be empty.
	using Environment = std::function<void(float trackTime, SimEnvironment& out)>;

	/// Simulates the emitter (moved by `transform`) for `duration` seconds and
	/// keeps a frame every 1/fps seconds, including both ends. `environment`
	/// and `surface` (for the mesh shape) are what the live simulation gets.
	static BakeCache bake(const EmitterParams& emitter, const TransformCurves& transform, float duration, float fps,
		const Environment& environment = {}, std::shared_ptr<const EmitSurface> surface = {});

	/// The particles at time t, interpolated between the two nearest frames
	/// (particles are matched by id). With `loop`, t wraps over the cache.
	void sample(float t, bool loop, std::vector<ParticleVisual>& out) const;

	bool save(const std::string& path, std::string& error) const;
	bool load(const std::string& path, std::string& error);

	float fps() const { return m_fps; }
	float duration() const { return m_frames.empty() ? 0.f : float(m_frames.size() - 1) / m_fps; }
	size_t frameCount() const { return m_frames.size(); }
	size_t particleCount() const;
	const std::vector<ParticleVisual>& frame(size_t i) const { return m_frames[i]; }
	bool empty() const { return m_frames.empty(); }

private:
	float m_fps = 30.f;
	std::vector<std::vector<ParticleVisual>> m_frames;	///< each sorted by id
};

} // namespace fx
