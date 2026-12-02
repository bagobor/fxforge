#include "core/player.h"

#include "core/bake.h"

#include <algorithm>
#include <cmath>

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
	// sound
	SoundId sound = 0;
	std::string soundPath;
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
	m_time = std::max(0.f, m_time);
}

EffectPlayer::TrackState& EffectPlayer::state(const Track& t)
{
	auto& s = m_states[t.id];
	if (!s || s->type != t.type()) {
		if (s && s->sound && m_audio) m_audio->stop(s->sound);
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
	m_time = 0.f;
}

void EffectPlayer::seek(float t)
{
	stopSounds();
	m_jumps.clear();
	const float d = m_effect ? m_effect->duration : 0.f;
	m_time = std::clamp(t, 0.f, std::max(0.f, d));
	if (m_playing) updateSounds();
}

void EffectPlayer::jump(float from, float to)
{
	stopSounds();	// they restart where the new time puts them
	m_time = to;
	m_jumps.push_back({ ++m_jumpSerial, from, to });
	if (m_jumps.size() > 64) m_jumps.erase(m_jumps.begin());
}

bool EffectPlayer::nextStage()
{
	if (!m_effect) return false;
	const int next = m_effect->stageAt(m_time) + 1;
	if (next >= int(m_effect->stages.size())) return false;
	jump(m_time, m_effect->stages[size_t(next)].start);
	if (m_playing) updateSounds();
	return true;
}

void EffectPlayer::seekStage(int index)
{
	if (!m_effect || index < 0 || index >= int(m_effect->stages.size())) return;
	seek(m_effect->stages[size_t(index)].start);
}

void EffectPlayer::advance(float dt)
{
	if (!m_playing || !m_effect || dt <= 0.f) return;
	const float d = std::max(1e-3f, m_effect->duration);
	float left = dt;
	// Each round reaches the next boundary: a looping stage's end, where it
	// goes round, or the effect's end. The guard bounds huge steps.
	for (int guard = 0; guard < 64 && left > 0.f; ++guard) {
		float boundary = d;
		float holdStart = -1.f;
		const int si = m_effect->stageAt(m_time);
		if (si >= 0 && m_effect->stages[size_t(si)].loop) {
			const float s0 = m_effect->stages[size_t(si)].start;
			const float s1 = m_effect->stageEnd(si);
			if (s1 - s0 > 1e-3f && m_time < s1) {
				boundary = s1;
				holdStart = s0;
			}
		} else if (si + 1 < int(m_effect->stages.size())) {
			// Stop where the next stage starts, to see whether it holds.
			const float next = m_effect->stages[size_t(si) + 1].start;
			if (next > m_time && next < d) boundary = next;
		}
		const float to = m_time + left;
		if (to < boundary) {
			fireEvents(m_time, to);
			m_time = to;
			break;
		}
		fireEvents(m_time, boundary);
		left = to - boundary;
		if (holdStart >= 0.f) {
			jump(boundary, holdStart);
			continue;
		}
		if (boundary < d) {
			m_time = boundary;
			continue;
		}
		if (!m_effect->loop) {
			m_time = d;
			m_playing = false;
			stopSounds();
			return;
		}
		stopSounds();	// they restart from their clip start on the next lap
		m_jumps.clear();	// the simulations start over anyway
		m_time = 0.f;
	}
	updateSounds();
}

void EffectPlayer::fireEvents(float from, float to)
{
	if (!m_onEvent || !m_effect) return;
	for (const Track& t : m_effect->tracks) {
		const auto* ev = t.as<EventTrackData>();
		if (!ev || !m_effect->audible(t)) continue;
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
	for (const Track& t : m_effect->tracks) {
		const auto* snd = t.as<SoundTrackData>();
		if (!snd) continue;
		TrackState& s = state(t);
		const bool on = m_playing && m_effect->audible(t) && t.contains(m_time) && !snd->file.empty();
		const std::string path = on && m_assets ? m_assets->resolve(snd->file) : snd->file;
		if (s.sound && (!on || path != s.soundPath || !m_audio->playing(s.sound))) {
			const bool ended = on && path == s.soundPath && !m_audio->playing(s.sound);
			m_audio->stop(s.sound);
			s.sound = 0;
			if (ended) continue;	// played to its end; do not restart this lap
		}
		if (!on) {
			s.soundPath.clear();
			continue;
		}
		const float local = t.localTime(m_time);
		const float vol = std::max(0.f, snd->volume.eval(local)) * t.envelope(local);
		if (!s.sound && s.soundPath != path) {
			s.sound = m_audio->play(path, vol, snd->pitch, snd->loop, local * snd->pitch);
			s.soundPath = path;
		} else if (s.sound) {
			m_audio->setVolume(s.sound, vol);
			m_audio->setPitch(s.sound, snd->pitch);
		}
	}
}

void EffectPlayer::stopSounds()
{
	for (auto& [id, s] : m_states) {
		if (s->sound && m_audio) m_audio->stop(s->sound);
		s->sound = 0;
		s->soundPath.clear();
	}
}

namespace {
	glm::vec3 transformPoint(const glm::mat4& m, const glm::vec3& p) { return glm::vec3(m * glm::vec4(p, 1.f)); }
	glm::vec3 transformDir(const glm::mat4& m, const glm::vec3& d) { return glm::vec3(m * glm::vec4(d, 0.f)); }

	glm::vec3 upOf(const glm::mat4& m)
	{
		const glm::vec3 up = transformDir(m, glm::vec3(0.f, 1.f, 0.f));
		const float len = glm::length(up);
		return len > 1e-6f ? up / len : glm::vec3(0.f, 1.f, 0.f);
	}
}

void EffectPlayer::addParticles(RenderList& out, const Track& t, const std::vector<ParticleVisual>& particles,
	const EmitterParams& look, const std::string& texture, float stretch, const glm::vec4& tint, const glm::vec3& up)
{
	if (particles.empty()) return;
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
	b.first = out.particles.size();
	b.count = particles.size();
	out.particles.insert(out.particles.end(), particles.begin(), particles.end());
	out.batches.push_back(std::move(b));
}

void EffectPlayer::collect(RenderList& out, const glm::mat4& world)
{
	m_particleCount = 0;
	if (!m_effect) return;
	// Forget state of tracks that are gone.
	for (auto it = m_states.begin(); it != m_states.end();) {
		if (!m_effect->find(it->first)) {
			if (it->second->sound && m_audio) m_audio->stop(it->second->sound);
			it = m_states.erase(it);
		} else {
			++it;
		}
	}
	m_problems.clear();

	// Simulations depend on the force and collider tracks: start them over
	// when one of those changes.
	{
		size_t n = 0;
		bool same = true;
		for (const Track& t : m_effect->tracks) {
			if (!t.affector() || !t.enabled) continue;
			same = same && n < m_affectors.size() && m_affectors[n] == t;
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

	std::vector<ParticleVisual> scratch;
	for (const Track& t : m_effect->tracks) {
		if (!m_effect->audible(t) || !t.contains(m_time)) continue;
		const float local = t.localTime(m_time);
		const float env = t.envelope(local);
		glm::vec4 tint = t.tint.eval(local);
		tint.a *= env;
		const glm::mat4 xform = world * t.transform.eval(local);

		if (const auto* p = t.as<ParticleTrackData>()) {
			TrackState& s = state(t);
			std::shared_ptr<const EmitSurface> surface;
			if (p->emitter.shape == EmitterShape::Mesh) {
				std::string err;
				if (m_assets) {
					surface = m_assets->emitSurface(p->emitter.shapeMesh, &err);
					if (!surface) m_problems[t.id] = p->emitter.shapeMesh.empty() ? "no mesh to emit from" : err;
				}
			}
			if (!s.simValid || !(s.simParams == p->emitter) || !(s.simTransform == t.transform)
				|| s.sim.emitSurface() != surface || (affected && s.simStart != t.start)) {
				s.sim.reset(p->emitter.seed);
				s.sim.setEmitSurface(surface);
				s.simParams = p->emitter;
				s.simTransform = t.transform;
				s.simStart = t.start;
				s.simValid = true;
				s.jumpSerial = m_jumpSerial;
			}
			auto emitterAt = [&](float tt) { return t.transform.eval(tt); };
			auto environmentAt = [&](float tt) -> const SimEnvironment* {
				if (!affected) return nullptr;
				buildEnvironment(*m_effect, t.start + tt, m_env);
				return &m_env;
			};
			// Take the jumps playback made since, where the clip spans both
			// ends: play up to where it jumped from, then carry on from where
			// it landed with the particles still in the air.
			for (const Jump& j : m_jumps) {
				if (j.serial <= s.jumpSerial) continue;
				if (t.start > std::min(j.from, j.to) + 1e-5f || t.end < std::max(j.from, j.to) - 1e-5f) continue;
				const float from = j.from - t.start;
				if (from < s.sim.time() - 1e-4f) continue;
				s.sim.simulateTo(p->emitter, from, emitterAt, environmentAt);
				s.sim.jumpTo(p->emitter, j.to - t.start);
			}
			s.jumpSerial = m_jumpSerial;
			s.sim.simulateTo(p->emitter, local, emitterAt, environmentAt);
			scratch.clear();
			s.sim.visuals(p->emitter, t.transform.eval(local), scratch);
			if (world != glm::mat4(1.f)) {
				for (auto& v : scratch) {
					v.pos = transformPoint(world, v.pos);
					v.vel = transformDir(world, v.vel);
				}
			}
			m_particleCount += scratch.size();
			addParticles(out, t, scratch, p->emitter, p->emitter.texture, p->emitter.stretch, tint, upOf(xform));
		} else if (const auto* b = t.as<BakedParticleTrackData>()) {
			if (!m_assets) continue;
			std::string err;
			auto cache = m_assets->bake(b->cacheFile, &err);
			if (!cache) {
				m_problems[t.id] = b->cacheFile.empty() ? "not baked yet" : err;
				continue;
			}
			scratch.clear();
			cache->sample(local, b->loopCache, scratch);
			for (auto& v : scratch) {
				v.pos = transformPoint(xform, v.pos);
				v.vel = transformDir(xform, v.vel);
			}
			m_particleCount += scratch.size();
			addParticles(out, t, scratch, b->source, b->texture, b->stretch, tint,
				upOf(xform * b->sourceTransform.eval(local)));
		} else if (const auto* m = t.as<MeshTrackData>()) {
			if (!m_assets) continue;
			std::string err;
			auto model = m_assets->model(m->model, &err);
			if (!model) {
				m_problems[t.id] = m->model.empty() ? "no model" : err;
				continue;
			}
			TrackState& s = state(t);
			s.pose = model->restPose();
			auto clipTime = [&](int anim) {
				const float dur = model->animations[size_t(anim)].duration;
				float at = m->clipOffset + local * m->speed;
				if (dur <= 0.f) return 0.f;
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
		} else if (const auto* snd = t.as<SoundTrackData>()) {
			if (m_assets && !snd->file.empty() && !fileExists(m_assets->resolve(snd->file)))
				m_problems[t.id] = "missing " + snd->file;
		}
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
