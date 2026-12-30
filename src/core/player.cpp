#include "core/player.h"

#include "core/bake.h"

#include <glm/gtc/constants.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <ranges>

namespace fx {

struct EffectPlayer::TrackState {
	TrackType type = TrackType::Particles;
	// particles: the simulation and the inputs it ran with
	ParticleSystem sim;
	EmitterParams simParams;
	TransformCurves simTransform;
	float simStart = 0.f;	///< the clip start it ran at; affectors are in effect time
	bool simValid = false;
	uint64_t jumpSerial = 0;	///< the last playback jump it has taken
	// the lap fading in during a loop crossfade
	ParticleSystem head;
	bool headLive = false;
	uint64_t headFade = 0;
	bool motionCut = false;	///< a drive ended: no trail across the jump
	// sound, and the voice of the lap fading in
	SoundId sound = 0, headSound = 0;
	std::string soundPath, headSoundPath;
	// mesh scratch
	std::vector<NodePose> pose, poseB;
	std::vector<glm::mat4> globals, palette;
};

EffectPlayer::EffectPlayer() = default;
EffectPlayer::~EffectPlayer() { stopSounds(); }

void EffectPlayer::bind(const Effect* effect, AssetCache* assets, AudioEngine* audio)
{
	stopSounds();
	m_effect = effect;
	m_assets = assets;
	m_audio = audio;
	reset();
}

void EffectPlayer::reset()
{
	stopSounds();
	m_states.clear();
	m_problems.clear();
	m_jumps.clear();
	m_fade = {};
	m_time = std::max(0.f, m_time);
	m_drives.clear();
	m_sinceCollect = 0.f;
}

EffectPlayer::TrackState& EffectPlayer::state(const Track& t)
{
	auto& s = m_states[t.id];
	if (!s || s->type != t.type()) {
		if (s && s->sound && m_audio) m_audio->stop(s->sound);
		if (s && s->headSound && m_audio) m_audio->stop(s->headSound);
		s = std::make_unique<TrackState>();
		s->type = t.type();
	}
	return *s;
}

void EffectPlayer::play()
{
	if (!m_effect) return;
	if (!m_effect->loop && m_time >= m_effect->duration - 1e-4f) seek(0.f);
	m_playing = true;
	updateSounds();
}

void EffectPlayer::pause()
{
	m_playing = false;
	stopSounds();
}

void EffectPlayer::stop()
{
	pause();
	m_jumps.clear();
	dropHeads();
	m_time = 0.f;
	jumpDrives();
}

void EffectPlayer::seek(float t)
{
	stopSounds();
	m_jumps.clear();
	dropHeads();
	const float d = m_effect ? m_effect->duration : 0.f;
	m_time = std::clamp(t, 0.f, std::max(0.f, d));
	jumpDrives();
	if (m_playing) updateSounds();
}

void EffectPlayer::jumpDrives()
{
	m_sinceCollect = 0.f;
	for (auto& [id, dr] : m_drives) {
		dr.from = dr.to;
		dr.jump = true;
	}
}

bool growBounds(const RenderList& list, glm::vec3& mn, glm::vec3& mx)
{
	bool any = false;
	for (const ParticleVisual& p : list.particles) {
		mn = glm::min(mn, p.pos - glm::vec3(p.size));
		mx = glm::max(mx, p.pos + glm::vec3(p.size));
		any = true;
	}
	for (const MeshDraw& d : list.meshes) {
		if (!d.model) continue;
		for (const MeshNodeDraw& n : d.nodes) {
			for (int i = 0; i < 8; ++i) {
				const glm::vec3 c{ (i & 1) ? d.model->boundsMax.x : d.model->boundsMin.x,
					(i & 2) ? d.model->boundsMax.y : d.model->boundsMin.y,
					(i & 4) ? d.model->boundsMax.z : d.model->boundsMin.z };
				const glm::vec3 w = glm::vec3(n.world * glm::vec4(c, 1.f));
				mn = glm::min(mn, w);
				mx = glm::max(mx, w);
			}
			any = true;
		}
	}
	// a decal's picture, flat across the middle of its box
	for (const DecalDraw& d : list.decals) {
		for (int i = 0; i < 4; ++i) {
			const glm::vec3 w = glm::vec3(d.world * glm::vec4((i & 1) ? 0.5f : -0.5f, 0.f, (i & 2) ? 0.5f : -0.5f, 1.f));
			mn = glm::min(mn, w);
			mx = glm::max(mx, w);
		}
		any = true;
	}
	return any;
}

namespace {
	/// `name` itself, or `name`, a space and more.
	bool drivenBy(const std::string& track, const std::string& name)
	{
		return track.size() >= name.size() && track.compare(0, name.size(), name) == 0
			&& (track.size() == name.size() || track[name.size()] == ' ');
	}
}

bool EffectPlayer::drive(const std::string& track, const glm::mat4& transform)
{
	if (!m_effect) return false;
	bool any = false;
	for (const Track& t : m_effect->tracks) {
		if (!drivenBy(t.name, track)) continue;
		auto [it, added] = m_drives.try_emplace(t.id);
		if (it->second.jump) it->second.from = transform;	// new (no streak from the authored place) or seeked
		it->second.to = transform;
		it->second.name = track;
		any = true;
	}
	return any;
}

void EffectPlayer::undrive(const std::string& track)
{
	if (!m_effect) return;
	for (const Track& t : m_effect->tracks)
		if (drivenBy(t.name, track) && m_drives.erase(t.id)) state(t).motionCut = true;
}

bool EffectPlayer::driven(const std::string& track) const
{
	if (!m_effect) return false;
	for (const Track& t : m_effect->tracks)
		if (drivenBy(t.name, track) && m_drives.count(t.id)) return true;
	return false;
}

glm::mat4 EffectPlayer::transformAt(const Track& t, float local) const
{
	auto it = m_drives.find(t.id);
	return it != m_drives.end() ? it->second.to : t.transform.eval(local);
}

bool soundRunsThroughLoop(const Track& t, float loopStart, float loopEnd)
{
	const auto* snd = t.as<SoundTrackData>();
	constexpr float eps = 1e-4f;
	return snd && snd->loop && loopEnd > loopStart && t.start <= loopStart + eps && t.end >= loopEnd - eps;
}

void EffectPlayer::jump(float from, float to, float keepStart, float keepEnd)
{
	stopSounds(keepStart, keepEnd);	// the rest restart where the new time puts them
	m_time = to;
	m_jumps.push_back({ ++m_jumpSerial, from, to });
	if (m_jumps.size() > 64) m_jumps.erase(m_jumps.begin());
}

void EffectPlayer::dropHeads()
{
	m_fade = {};
	for (auto& [id, s] : m_states) {
		s->headLive = false;
		s->head = ParticleSystem();
	}
}

float EffectPlayer::fadeWeight() const
{
	if (!m_fade.active || m_fade.length <= 0.f) return 0.f;
	return std::clamp((m_time - m_fade.tail) / m_fade.length, 0.f, 1.f);
}

float EffectPlayer::headTime() const { return m_fade.head + std::max(0.f, m_time - m_fade.tail); }

void EffectPlayer::beginFade(float regionStart, float regionEnd, float length)
{
	m_fade.active = true;
	m_fade.tail = regionEnd - length;
	m_fade.end = regionEnd;
	m_fade.head = regionStart;
	m_fade.length = length;
	m_fade.id = ++m_fadeSerial;
}

void EffectPlayer::overlapJump()
{
	// The lap that faded in carries on: its voices take over, the ending
	// lap's stop.
	for (auto& [id, s] : m_states) {
		const Track* t = m_effect ? m_effect->find(id) : nullptr;
		if (t && soundRunsThroughLoop(*t, m_fade.head, m_fade.end)) continue;	// one voice throughout
		if (s->sound && m_audio) m_audio->stop(s->sound);
		s->sound = s->headSound;
		s->soundPath = s->headSoundPath;
		s->headSound = 0;
		s->headSoundPath.clear();
	}
	const float to = m_fade.head + m_fade.length;
	m_jumps.push_back({ ++m_jumpSerial, m_fade.end, to, m_fade.length, m_fade.head, m_fade.id });
	if (m_jumps.size() > 64) m_jumps.erase(m_jumps.begin());
	m_time = to;
	m_fade.active = false;
}

void EffectPlayer::fireLap(float from, float to)
{
	fireEvents(from, to);
	// The lap fading in fires its own start, so each event fires once a lap.
	if (m_fade.active) fireEvents(m_fade.head + (from - m_fade.tail), m_fade.head + (to - m_fade.tail));
}

bool EffectPlayer::nextStage()
{
	if (!m_effect) return false;
	const int next = m_effect->stageAt(m_time) + 1;
	if (next >= int(m_effect->stages.size())) return false;
	m_fade.active = false;	// what the fading-in lap has in the air carries on
	jump(m_time, m_effect->stages[size_t(next)].start);
	if (m_playing) updateSounds();
	return true;
}

bool EffectPlayer::shown(const Track& t) const
{
	if (!m_effect) return false;
	if (m_viewSolo.empty()) return m_effect->audible(t);
	return t.enabled && std::find(m_viewSolo.begin(), m_viewSolo.end(), t.id) != m_viewSolo.end();
}

void EffectPlayer::seekStage(int index)
{
	if (!m_effect || index < 0 || index >= int(m_effect->stages.size())) return;
	seek(m_effect->stages[size_t(index)].start);
}

void EffectPlayer::advanceOnce(float dt)
{
	if (m_playing && m_effect && dt > 0.f) {
		const int s = stage();
		if (s >= 0 && m_effect->stages[size_t(s)].loop && s + 1 < int(m_effect->stages.size())
			&& m_time + dt >= m_effect->stageEnd(s))
			nextStage();
	}
	advance(dt);
}

void EffectPlayer::advance(float dt)
{
	if (!m_playing || !m_effect || dt <= 0.f) return;
	m_sinceCollect += dt;
	const float d = std::max(1e-3f, m_effect->duration);
	float left = dt;
	// Each round reaches the next boundary: where a crossfade starts, a
	// looping stage's end, where it goes round, or the effect's end. The
	// guard bounds huge steps.
	for (int guard = 0; guard < 128 && left > 0.f; ++guard) {
		float boundary = d;
		// The loop the time is in: a looping stage, or the effect itself.
		float loopStart = -1.f, loopEnd = -1.f, crossfade = 0.f;
		bool stageLoop = false;
		const int si = m_effect->stageAt(m_time);
		if (si >= 0 && m_effect->stages[size_t(si)].loop) {
			const float s0 = m_effect->stages[size_t(si)].start;
			const float s1 = m_effect->stageEnd(si);
			if (s1 - s0 > 1e-3f && m_time < s1) {
				boundary = loopEnd = s1;
				loopStart = s0;
				crossfade = m_effect->stageCrossfade(si);
				stageLoop = true;
			}
		} else if (si + 1 < int(m_effect->stages.size())) {
			// Stop where the next stage starts, to see whether it holds.
			const float next = m_effect->stages[size_t(si) + 1].start;
			if (next > m_time && next < d) boundary = next;
		}
		if (!stageLoop && m_effect->loop) {
			loopStart = 0.f;
			loopEnd = d;
			crossfade = m_effect->effectCrossfade();
		}
		// A crossfade of another loop (the effect was edited) stops.
		if (m_fade.active && (loopEnd < 0.f || m_fade.end != loopEnd || m_fade.head != loopStart))
			m_fade.active = false;
		bool fadeStarts = false;
		if (loopEnd >= 0.f && crossfade > 0.f && !m_fade.active) {
			if (m_time >= loopEnd - crossfade) {
				beginFade(loopStart, loopEnd, crossfade);
			} else if (loopEnd - crossfade <= boundary) {
				boundary = loopEnd - crossfade;
				fadeStarts = true;
			}
		}
		const float to = m_time + left;
		if (to < boundary) {
			fireLap(m_time, to);
			m_time = to;
			left = 0.f;
			break;
		}
		fireLap(m_time, boundary);
		left = to - boundary;
		if (fadeStarts) {
			m_time = boundary;
			beginFade(loopStart, loopEnd, crossfade);
			continue;
		}
		if (m_fade.active && boundary >= loopEnd) {
			overlapJump();	// the lap that faded in plays on
			continue;
		}
		if (stageLoop) {
			jump(boundary, loopStart, loopStart, loopEnd);
			continue;
		}
		if (boundary < d) {
			m_time = boundary;
			continue;
		}
		if (!m_effect->loop) {
			m_time = d;
			m_sinceCollect -= left;	// playback stopped here
			m_playing = false;
			stopSounds();
			return;
		}
		stopSounds(0.f, d);	// they restart from their clip start on the next lap
		m_jumps.clear();	// the simulations start over anyway
		m_time = 0.f;
	}
	m_sinceCollect -= left;	// what the guard left unplayed
	updateSounds();
}

void EffectPlayer::fireEvents(float from, float to)
{
	if (!m_onEvent || !m_effect) return;
	for (const Track& t : m_effect->tracks) {
		const auto* ev = t.as<EventTrackData>();
		if (!ev || !shown(t)) continue;
		for (const EventKey& k : ev->events) {
			const float et = t.start + k.time;
			if (k.time < 0.f || et >= t.end) continue;
			if (et >= from && et < to) m_onEvent({ t.id, k.name, k.payload, et });
		}
	}
}

void EffectPlayer::updateSounds()
{
	if (!m_audio || !m_effect) return;
	const bool fading = m_fade.active;
	const float u = fadeWeight();
	const float h = fading ? headTime() : 0.f;
	for (const Track& t : m_effect->tracks) {
		const auto* snd = t.as<SoundTrackData>();
		if (!snd) continue;
		TrackState& s = state(t);
		const bool live = m_playing && shown(t) && !snd->file.empty();
		// A sound running through the loop keeps one voice: no second voice
		// fades in, and the one playing stays at full gain.
		const bool through = fading && soundRunsThroughLoop(t, m_fade.head, m_fade.end);
		const bool on = live && t.contains(m_time);
		const bool headOn = live && fading && !through && t.contains(h);
		const std::string path = (on || headOn) && m_assets ? m_assets->resolve(snd->file) : snd->file;
		// One voice: the lap playing, or the one fading in. Equal-power gains
		// keep the loudness through a crossfade.
		auto voice = [&](SoundId& id, std::string& voicePath, bool voiceOn, float at, float gain) {
			if (id && (!voiceOn || path != voicePath || !m_audio->playing(id))) {
				const bool ended = voiceOn && path == voicePath && !m_audio->playing(id);
				m_audio->stop(id);
				id = 0;
				if (ended) return;	// played to its end; do not restart this lap
			}
			if (!voiceOn) {
				voicePath.clear();
				return;
			}
			const float local = t.localTime(at);
			const float vol = std::max(0.f, snd->volume.eval(local)) * t.envelope(local) * gain;
			if (!id && voicePath != path) {
				id = m_audio->play(path, vol, snd->pitch, snd->loop, local * snd->pitch);
				voicePath = path;
			} else if (id) {
				m_audio->setVolume(id, vol);
				m_audio->setPitch(id, snd->pitch);
			}
		};
		const float halfPi = glm::half_pi<float>();
		voice(s.sound, s.soundPath, on, m_time, fading && !through ? std::cos(u * halfPi) : 1.f);
		voice(s.headSound, s.headSoundPath, headOn, h, std::sin(u * halfPi));
	}
}

void EffectPlayer::stopSounds(float keepStart, float keepEnd)
{
	for (auto& [id, s] : m_states) {
		if (s->headSound && m_audio) m_audio->stop(s->headSound);
		s->headSound = 0;
		s->headSoundPath.clear();
		const Track* t = keepEnd > keepStart && m_effect ? m_effect->find(id) : nullptr;
		if (t && soundRunsThroughLoop(*t, keepStart, keepEnd)) continue;
		if (s->sound && m_audio) m_audio->stop(s->sound);
		s->sound = 0;
		s->soundPath.clear();
	}
}

namespace {

// 0..1, with NaN as 0 (std::clamp lets NaN through)
float unitOrZero(float v) { return std::isnan(v) ? 0.f : std::clamp(v, 0.f, 1.f); }
	glm::vec3 transformPoint(const glm::mat4& m, const glm::vec3& p) { return glm::vec3(m * glm::vec4(p, 1.f)); }
	glm::vec3 transformDir(const glm::mat4& m, const glm::vec3& d) { return glm::vec3(m * glm::vec4(d, 0.f)); }

	glm::vec3 upOf(const glm::mat4& m)
	{
		const glm::vec3 up = transformDir(m, glm::vec3(0.f, 1.f, 0.f));
		const float len = glm::length(up);
		return len > 1e-6f ? up / len : glm::vec3(0.f, 1.f, 0.f);
	}

	/// Whether two versions of a force or collider track push particles the
	/// same way: what buildEnvironment reads, not the name, colour or solo.
	bool sameOnParticles(const Track& a, const Track& b)
	{
		return a.enabled == b.enabled && a.start == b.start && a.end == b.end && a.fadeIn == b.fadeIn
			&& a.fadeOut == b.fadeOut && a.weight == b.weight && a.transform == b.transform && a.data == b.data;
	}
}

void EffectPlayer::addParticles(RenderList& out, const Track& t, const std::vector<ParticleVisual>& particles,
	const EmitterParams& look, const std::string& texture, float stretch, const glm::vec4& tint, const glm::vec3& up,
	std::shared_ptr<const StreamedParticles> streamed)
{
	if (particles.empty() && !streamed) return;
	ParticleBatch b;
	b.trackId = t.id;
	b.texture = texture;
	if (!look.mesh.empty() && m_assets) {
		std::string err;
		b.mesh = m_assets->model(look.mesh, &err);
		if (!b.mesh) m_problems[t.id] = err;	// and draw sprites instead
	}
	b.blend = t.blend;
	b.tint = tint;
	b.orient = look.orient;
	b.stretch = stretch;
	b.up = up;
	b.shading = look.shading;
	b.emissive = look.emissive;
	b.tilesX = std::clamp(look.tilesX, 1, 64);
	b.tilesY = std::clamp(look.tilesY, 1, 64);
	b.softEdge = look.softEdge;
	b.surface = look.simulation == ParticleSimulation::Fluid && look.physics.surface && !b.mesh;
	b.smoothing = look.physics.smoothing;
	b.first = out.particles.size();
	b.count = particles.size();
	b.streamed = std::move(streamed);
	out.particles.insert(out.particles.end(), particles.begin(), particles.end());
	out.batches.push_back(std::move(b));
}

void EffectPlayer::setSolve(Solve s)
{
	if (s == m_solve) return;
	m_solve = s;
	for (auto& [id, st] : m_states) st->simValid = false;
}

void EffectPlayer::collect(RenderList& out, const glm::mat4& world)
{
	m_particleCount = 0;
	if (!m_effect) return;
	// Forget state of tracks that are gone.
	for (auto it = m_states.begin(); it != m_states.end();) {
		if (!m_effect->find(it->first)) {
			if (it->second->sound && m_audio) m_audio->stop(it->second->sound);
			if (it->second->headSound && m_audio) m_audio->stop(it->second->headSound);
			it = m_states.erase(it);
		} else {
			++it;
		}
	}
	m_problems.clear();
	// A deleted track leaves the view solo; the last one going ends it.
	std::erase_if(m_viewSolo, [&](uint32_t id) { return !m_effect->find(id); });
	// drives of tracks gone or renamed away from the driving name end
	for (auto it = m_drives.begin(); it != m_drives.end();) {
		const Track* t = m_effect->find(it->first);
		if (t && drivenBy(t->name, it->second.name)) { ++it; continue; }
		if (t) state(*t).motionCut = true;
		it = m_drives.erase(it);
	}

	// Simulations depend on the force and collider tracks: start them over
	// when one of those changes.
	{
		size_t n = 0;
		bool same = true;
		for (const Track& t : m_effect->tracks) {
			if (!t.affector() || !t.enabled) continue;
			same = same && n < m_affectors.size() && sameOnParticles(m_affectors[n], t);
			++n;
		}
		if (!same || n != m_affectors.size()) {
			m_affectors.clear();
			for (const Track& t : m_effect->tracks)
				if (t.affector() && t.enabled) m_affectors.push_back(t);
			for (auto& [id, s] : m_states) s->simValid = false;
		}
	}
	const bool affected = !m_affectors.empty();

	// During a loop crossfade the lap fading in plays beside the one ending:
	// emitters hand over their emission, meshes and baked particles blend.
	const bool fading = m_fade.active;
	const float u = fadeWeight();
	const float headAt = fading ? headTime() : 0.f;
	struct Voice {
		float time;		///< effect time
		float weight;	///< of the tint alpha
	};

	std::vector<ParticleVisual> scratch;
	std::vector<float> afterJump;
	for (const Track& t : m_effect->tracks) {
		if (!shown(t)) continue;
		const bool mainOn = t.contains(m_time);
		const bool headOn = fading && t.contains(headAt);
		if (!mainOn && !headOn) continue;
		Voice voices[2];
		int voiceCount = 0;
		if (mainOn) voices[voiceCount++] = { m_time, fading ? 1.f - u : 1.f };
		if (headOn) voices[voiceCount++] = { headAt, u };
		auto tintAt = [&](float local) {
			glm::vec4 tint = t.tint.eval(local);
			tint.a *= t.envelope(local);
			return tint;
		};

		if (const auto* p = t.as<ParticleTrackData>()) {
			TrackState& s = state(t);
			EmitterParams unsolved;
			if (p->emitter.solved() && m_solve == Solve::Nobody) {
				unsolved = p->emitter;
				unsolved.simulation = ParticleSimulation::Free;
				unsolved.worldSpace = true;
				unsolved.speedOverLife = FloatCurve(1.f);
				unsolved.collisionRadius = unsolved.physics.radius;
			}
			const EmitterParams& em = p->emitter.solved() && m_solve == Solve::Nobody ? unsolved : p->emitter;
			// The laps of a loop crossfade meet in one simulation, which
			// plays on through the loop; its rate need not fade.
			const bool solved = em.solved();
			const bool twoLaps = fading && !solved;
			std::shared_ptr<const EmitSurface> surface;
			if (em.shape == EmitterShape::Mesh) {
				std::string err;
				if (m_assets) {
					surface = m_assets->emitSurface(em.shapeMesh, &err);
					if (!surface) m_problems[t.id] = em.shapeMesh.empty() ? "no mesh to emit from" : err;
				}
			}
			if (!s.simValid || !(s.simParams == em) || !(s.simTransform == t.transform)
				|| s.sim.emitSurface() != surface || (affected && s.simStart != t.start)
				|| (s.sim.stream() && s.sim.stream()->restart)) {
				s.sim.setStreamed(solved && m_solve == Solve::Renderer);
				s.sim.reset(em.seed);
				s.sim.setEmitSurface(surface);
				s.simParams = em;
				s.simTransform = t.transform;
				s.simStart = t.start;
				s.simValid = true;
				s.jumpSerial = m_jumpSerial;
				s.headLive = false;
			}
			if (s.motionCut) {
				s.sim.forgetMotion();
				s.head.forgetMotion();
				s.motionCut = false;
			}
			// Driven: from the last collect's place to now, by the share of the
			// playback since then a step has done. A step in a stretch that ends
			// at track time `end` still has `end - tt` and then `after` to go.
			const auto drv = m_drives.find(t.id);
			const Drive* dr = drv != m_drives.end() ? &drv->second : nullptr;
			if (dr && (dr->jump || m_sinceCollect <= 0.f)) {	// new, seeked, or moved while paused
				s.sim.forgetMotion();
				s.head.forgetMotion();
			}
			auto emitterUntil = [&t, dr, since = m_sinceCollect](float end, float after) {
				return [&t, dr, since, end, after](float tt) -> glm::mat4 {
					if (!dr) return t.transform.eval(tt);
					const float w = since > 0.f ? std::clamp(1.f - (end - tt + after) / since, 0.f, 1.f) : 1.f;
					return dr->from * (1.f - w) + dr->to * w;
				};
			};
			// the playback from each pending jump's landing to now
			afterJump.clear();
			for (float left = 0.f, next = m_time; const Jump& j : std::views::reverse(m_jumps)) {
				if (j.serial <= s.jumpSerial) break;
				left += next - j.to;
				afterJump.push_back(left);
				next = j.from;
			}
			std::reverse(afterJump.begin(), afterJump.end());
			size_t pending = 0;
			auto environmentAt = [&](float tt) -> const SimEnvironment* {
				if (!affected) return nullptr;
				buildEnvironment(*m_effect, t.start + tt, m_env);
				return &m_env;
			};
			// A driven emitter with no motion of its own yet moves on along its path.
			auto simulate = [&](ParticleSystem& sim, float to, auto&& emitter, auto&& emission) {
				if (dr) sim.seedMotion(em, to, emitter);
				sim.simulateTo(em, to, emitter, environmentAt, emission);
			};
			const auto fullRate = [](float) { return 1.f; };
			// Emission through a crossfade: the ending lap's fades out from
			// `tail`, the new lap's fades in from its start.
			auto fadeOut = [&t](float tail, float length) {
				return [&t, tail, length](float tt) { return 1.f - std::clamp((t.start + tt - tail) / length, 0.f, 1.f); };
			};
			auto fadeIn = [&t](float from, float length) {
				return [&t, from, length](float tt) { return std::clamp((t.start + tt - from) / length, 0.f, 1.f); };
			};
			// The new lap gets its own random sequence and ids past the
			// ending lap's; it starts with no bursts before the loop's start.
			auto startHead = [&](float loopStart, uint64_t fade) {
				s.head.reset(em.seed ^ (uint32_t(fade) * 2654435761u), s.sim.nextId() + 65536u);
				s.head.setEmitSurface(surface);
				const float at = std::max(0.f, loopStart - t.start);
				if (at > 0.f) s.head.jumpTo(em, at);
				s.headLive = true;
				s.headFade = fade;
			};
			// Take the jumps playback made since, where the clip spans both
			// ends: play up to where it jumped from, then carry on from where
			// it landed with the particles still in the air. At the end of a
			// crossfade the lap that faded in takes over the ending lap's
			// particles.
			const float eps = 1e-5f;
			for (const Jump& j : m_jumps) {
				if (j.serial <= s.jumpSerial) continue;
				const float after = afterJump[pending++];
				if (j.overlap > 0.f && !solved) {
					if (t.start > j.to + eps || t.end < j.to - eps) {
						s.headLive = false;	// nothing of the new lap at the landing
						continue;
					}
					if (!s.headLive || s.headFade != j.fade) startHead(j.head, j.fade);
					simulate(s.head, j.to - t.start, emitterUntil(j.to - t.start, after), fadeIn(j.head, j.overlap));
					const float from = j.from - t.start;
					if (t.start <= j.from + eps && t.end >= j.from - eps && from >= s.sim.time() - 1e-4f) {
						simulate(s.sim, from, emitterUntil(from, after), fadeOut(j.from - j.overlap, j.overlap));
						s.head.absorb(s.sim, em.maxParticles);
					}
					s.sim = std::move(s.head);
					s.head = ParticleSystem();
					s.headLive = false;
					continue;
				}
				if (t.start > std::min(j.from, j.to) + eps || t.end < std::max(j.from, j.to) - eps) continue;
				const float from = j.from - t.start;
				if (from < s.sim.time() - 1e-4f) continue;
				simulate(s.sim, from, emitterUntil(from, after), fullRate);
				s.sim.jumpTo(em, j.to - t.start, dr != nullptr, (j.overlap > 0.f ? j.head : j.to) - t.start);
			}
			s.jumpSerial = m_jumpSerial;
			// A crossfade cut short (nextStage): what its lap has in the air
			// carries on.
			if (s.headLive && !(twoLaps && s.headFade == m_fade.id)) {
				s.sim.absorb(s.head, em.maxParticles);
				s.head = ParticleSystem();
				s.headLive = false;
			}
			auto draw = [&](ParticleSystem& sim, float at) {
				const float local = t.localTime(at);
				scratch.clear();
				sim.visuals(em, transformAt(t, local), scratch);
				if (world != glm::mat4(1.f)) {
					for (auto& v : scratch) {
						v.pos = transformPoint(world, v.pos);
						v.vel = transformDir(world, v.vel);
					}
				}
				std::shared_ptr<StreamedParticles> streamed;
				if (sim.stream()) {
					streamed = std::make_shared<StreamedParticles>(sim.stream(), em, world, sim.particles().size());
					m_particleCount += sim.particles().size();
				}
				m_particleCount += scratch.size();
				addParticles(out, t, scratch, em, em.texture, em.stretch, tintAt(local),
					upOf(world * transformAt(t, local)), std::move(streamed));
			};
			if (mainOn) {
				const float local = t.localTime(m_time);
				if (twoLaps)
					simulate(s.sim, local, emitterUntil(local, 0.f), fadeOut(m_fade.tail, m_fade.length));
				else
					simulate(s.sim, local, emitterUntil(local, 0.f), fullRate);
				draw(s.sim, m_time);
			}
			if (headOn && !solved) {
				if (!s.headLive || s.headFade != m_fade.id) startHead(m_fade.head, m_fade.id);
				simulate(s.head, t.localTime(headAt), emitterUntil(t.localTime(headAt), 0.f), fadeIn(m_fade.head, m_fade.length));
				draw(s.head, headAt);
			}
		} else if (const auto* b = t.as<BakedParticleTrackData>()) {
			if (!m_assets) continue;
			std::string err;
			auto cache = m_assets->bake(b->cacheFile, &err);
			if (!cache) {
				m_problems[t.id] = b->cacheFile.empty() ? "not baked yet" : err;
				continue;
			}
			for (int vi = 0; vi < voiceCount; ++vi) {
				const float local = t.localTime(voices[vi].time);
				const glm::mat4 xform = world * transformAt(t, local);
				glm::vec4 tint = tintAt(local);
				tint.a *= voices[vi].weight;
				scratch.clear();
				cache->sample(local, b->loopCache, scratch);
				for (auto& v : scratch) {
					v.pos = transformPoint(xform, v.pos);
					v.vel = transformDir(xform, v.vel);
				}
				m_particleCount += scratch.size();
				addParticles(out, t, scratch, b->source, b->texture, b->stretch, tint,
					upOf(xform * b->sourceTransform.eval(local)));
			}
		} else if (const auto* m = t.as<MeshTrackData>()) {
			if (!m_assets) continue;
			std::string err;
			auto model = m_assets->model(m->model, &err);
			if (!model) {
				m_problems[t.id] = m->model.empty() ? "no model" : err;
				continue;
			}
			TrackState& s = state(t);
			for (int vi = 0; vi < voiceCount; ++vi) {
				const float local = t.localTime(voices[vi].time);
				const glm::mat4 xform = world * transformAt(t, local);
				glm::vec4 tint = tintAt(local);
				tint.a *= voices[vi].weight;
				s.pose = model->restPose();
				auto clipTime = [&](int anim) {
					const float dur = model->animations[size_t(anim)].duration;
					float at = m->clipOffset + m->speed.integral(local);
					// a damaged file's numbers can overflow: sample() needs a real time
					if (dur <= 0.f || !std::isfinite(at)) return 0.f;
					if (m->loop) {
						at = std::fmod(at, dur);
						if (at < 0.f) at += dur;
					} else {
						at = std::clamp(at, 0.f, dur);
					}
					return at;
				};
				int a = -1;
				if (m->clipA.empty()) a = model->animations.empty() ? -1 : 0;
				else if (m->clipA != "-") a = model->findAnimation(m->clipA);
				if (a >= 0) model->sample(a, clipTime(a), s.pose);
				const int bClip = m->clipB.empty() || m->clipB == "-" ? -1 : model->findAnimation(m->clipB);
				const float w = std::clamp(m->clipBlend.eval(local), 0.f, 1.f);
				if (bClip >= 0 && w > 0.f) {
					s.poseB = model->restPose();
					model->sample(bClip, clipTime(bClip), s.poseB);
					Model::blend(s.pose, s.poseB, w);
				}
				model->globals(s.pose, s.globals);

				MeshDraw draw;
				draw.trackId = t.id;
				draw.model = model;
				draw.tint = tint;
				draw.blend = t.blend;
				draw.emissive = m->emissive;
				draw.unlit = m->unlit;
				draw.glass = unitOrZero(m->glass);
				draw.frost = unitOrZero(m->frost);
				for (size_t n = 0; n < model->nodes.size(); ++n) {
					const ModelNode& node = model->nodes[n];
					if (node.mesh < 0) continue;
					MeshNodeDraw nd;
					nd.node = int(n);
					nd.mesh = node.mesh;
					nd.world = xform * s.globals[n];
					if (node.skin >= 0) {
						model->jointMatrices(node.skin, int(n), s.globals, s.palette);
						nd.jointOffset = int(out.joints.size());
						nd.jointCount = int(s.palette.size());
						out.joints.insert(out.joints.end(), s.palette.begin(), s.palette.end());
					}
					draw.nodes.push_back(nd);
				}
				out.meshes.push_back(std::move(draw));
			}
		} else if (const auto* d = t.as<DecalTrackData>()) {
			if (m_assets && !m_assets->texture(d->texture))
				m_problems[t.id] = "missing " + d->texture;	// and project a plain white box
			// a missing map leaves the decal without it
			auto map = [&](const std::string& file) {
				if (file.empty() || !m_assets || m_assets->texture(file)) return file;
				m_problems[t.id] = "missing " + file;
				return std::string();
			};
			const std::string reliefMap = map(d->reliefMap), surfaceMap = map(d->surfaceMap), glowMap = map(d->glowMap);
			const int tilesX = std::clamp(d->tilesX, 1, 64), tilesY = std::clamp(d->tilesY, 1, 64);
			for (int vi = 0; vi < voiceCount; ++vi) {
				const float local = t.localTime(voices[vi].time);
				DecalDraw draw;
				draw.trackId = t.id;
				draw.texture = d->texture;
				draw.world = world * transformAt(t, local) * glm::scale(glm::mat4(1.f), d->size);
				draw.color = tintAt(local);
				draw.color.a *= voices[vi].weight;
				draw.blend = t.blend;
				draw.tilesX = tilesX;
				draw.tilesY = tilesY;
				draw.frame = float(atlasTile(d->frame.eval(local), tilesX * tilesY));
				draw.erosion = unitOrZero(d->erosion.eval(local));
				draw.softEdge = d->softEdge;
				draw.lit = d->lit;
				draw.meshes = d->meshes;
				draw.maxSlope = d->maxSlope;
				draw.reliefMap = reliefMap;
				draw.surfaceMap = surfaceMap;
				draw.glowMap = glowMap;
				draw.relief = d->relief;
				draw.depth = d->depth;
				draw.roughness = d->roughness;
				const float glow = glowMap.empty() ? 0.f : d->glow.eval(local);
				draw.glow = std::isfinite(glow) ? std::clamp(glow, 0.f, 100.f) : 0.f;
				out.decals.push_back(std::move(draw));
			}
		} else if (const auto* snd = t.as<SoundTrackData>()) {
			if (m_assets && !snd->file.empty() && !fileExists(m_assets->resolve(snd->file)))
				m_problems[t.id] = "missing " + snd->file;
		}
	}
	// driven tracks start their next stretch here
	m_sinceCollect = 0.f;
	for (auto& [id, dr] : m_drives) {
		dr.from = dr.to;
		dr.jump = false;
	}
}

void EffectPlayer::preloadMeshes(RenderList& out) const
{
	if (!m_effect || !m_assets)
		return;
	for (const Track& t : m_effect->tracks) {
		const auto* m = t.as<MeshTrackData>();
		if (!m || !t.enabled)
			continue;
		auto model = m_assets->model(m->model, nullptr);
		if (!model)
			continue;
		MeshDraw draw;
		draw.trackId = t.id;
		draw.model = model;
		draw.blend = t.blend;
		draw.emissive = m->emissive;
		draw.unlit = m->unlit;
		draw.glass = unitOrZero(m->glass);
		draw.frost = unitOrZero(m->frost);
		for (size_t n = 0; n < model->nodes.size(); ++n) {
			const ModelNode& node = model->nodes[n];
			if (node.mesh < 0) continue;
			MeshNodeDraw nd;
			nd.node = int(n);
			nd.mesh = node.mesh;
			nd.jointOffset = node.skin >= 0 ? 0 : -1;
			draw.nodes.push_back(nd);
		}
		out.meshes.push_back(std::move(draw));
	}
}

bool bakeTrack(Track& track, const std::string& cachePath, const std::string& cacheName, std::string& error,
	const Effect* effect, AssetCache* assets)
{
	EmitterParams source;
	TransformCurves sourceTransform;
	BakedParticleTrackData baked;
	if (const auto* p = track.as<ParticleTrackData>()) {
		source = p->emitter;
		sourceTransform = track.transform;
	} else if (const auto* b = track.as<BakedParticleTrackData>()) {
		baked = *b;
		source = b->source;
		sourceTransform = b->sourceTransform;
	} else {
		error = "only particle tracks can be baked";
		return false;
	}
	std::shared_ptr<const EmitSurface> surface;
	if (source.shape == EmitterShape::Mesh && assets) {
		std::string err;
		surface = assets->emitSurface(source.shapeMesh, &err);
		if (!surface) {
			error = source.shapeMesh.empty() ? "no mesh to emit from" : err;
			return false;
		}
	}
	BakeCache::Environment environment;
	if (effect) {
		const float start = track.start;
		environment = [effect, start](float t, SimEnvironment& out) { buildEnvironment(*effect, start + t, out); };
	}
	const BakeCache cache = BakeCache::bake(source, sourceTransform, track.length(), baked.fps, environment, surface);
	if (!cache.save(cachePath, error)) return false;
	// The cache holds effect-space positions, so a converted track's own
	// transform starts as identity.
	if (track.as<ParticleTrackData>()) track.transform = TransformCurves();
	baked.cacheFile = cacheName;
	baked.source = source;
	baked.sourceTransform = sourceTransform;
	baked.texture = source.texture;
	baked.stretch = source.stretch;
	track.data = baked;
	return true;
}

bool unbakeTrack(Track& track)
{
	const auto* b = track.as<BakedParticleTrackData>();
	if (!b) return false;
	ParticleTrackData p;
	p.emitter = b->source;
	p.emitter.texture = b->texture;
	p.emitter.stretch = b->stretch;
	track.transform = b->sourceTransform;
	track.data = p;
	return true;
}

} // namespace fx
