#include "core/bake.h"

#include <glm/gtx/compatibility.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace fx {

namespace {
	const char kMagic[4] = { 'F', 'X', 'B', 'K' };
	const uint32_t kVersion = 2;	// 2 added the atlas frame and the erosion

	// Version 1 records end after `rotation`.
	struct Record {
		uint32_t id;
		float pos[3];
		float size;
		float color[4];
		float vel[3];
		float rotation;
		float frame;
		float erosion;
	};
	static_assert(sizeof(Record) == 4 * 15, "packed record");
	const size_t kRecordSizeV1 = 4 * 13;

	bool sortById(const ParticleVisual& a, const ParticleVisual& b) { return a.id < b.id; }
}

BakeCache BakeCache::bake(const EmitterParams& emitter, const TransformCurves& transform, float duration, float fps,
	const Environment& environment, std::shared_ptr<const EmitSurface> surface)
{
	BakeCache cache;
	cache.m_fps = std::max(1.f, fps);
	const int frames = std::max(1, int(std::ceil(duration * cache.m_fps - 1e-4f))) + 1;
	ParticleSystem sim;
	sim.reset(emitter.seed);
	sim.setEmitSurface(std::move(surface));
	auto xform = [&](float t) { return transform.eval(t); };
	SimEnvironment env;
	auto envAt = [&](float t) -> const SimEnvironment* {
		if (!environment) return nullptr;
		environment(t, env);
		return &env;
	};
	cache.m_frames.resize(size_t(frames));
	for (int i = 0; i < frames; ++i) {
		const float t = float(i) / cache.m_fps;
		sim.simulateTo(emitter, t, xform, envAt);
		auto& out = cache.m_frames[size_t(i)];
		sim.visuals(emitter, transform.eval(t), out);
		std::sort(out.begin(), out.end(), sortById);
	}
	return cache;
}

size_t BakeCache::particleCount() const
{
	size_t n = 0;
	for (const auto& f : m_frames) n += f.size();
	return n;
}

void BakeCache::sample(float t, bool loop, std::vector<ParticleVisual>& out) const
{
	if (m_frames.empty()) return;
	const float d = duration();
	if (loop && d > 0.f) {
		t = std::fmod(t, d);
		if (t < 0.f) t += d;
	}
	const float f = std::clamp(t * m_fps, 0.f, float(m_frames.size() - 1));
	const size_t f0 = size_t(std::floor(f));
	const size_t f1 = std::min(f0 + 1, m_frames.size() - 1);
	const float s = f - float(f0);
	const auto& a = m_frames[f0];
	const auto& b = m_frames[f1];
	if (f0 == f1 || s <= 0.f) {
		out.insert(out.end(), a.begin(), a.end());
		return;
	}

	// Merge the two id-sorted frames.
	size_t i = 0, j = 0;
	while (i < a.size() || j < b.size()) {
		if (j >= b.size() || (i < a.size() && a[i].id < b[j].id)) {
			if (s < 0.5f) out.push_back(a[i]);	// dies before the next frame
			++i;
		} else if (i >= a.size() || b[j].id < a[i].id) {
			if (s >= 0.5f) out.push_back(b[j]);	// born after this frame
			++j;
		} else {
			ParticleVisual v;
			v.id = a[i].id;
			v.pos = glm::mix(a[i].pos, b[j].pos, s);
			v.size = glm::mix(a[i].size, b[j].size, s);
			v.color = glm::mix(a[i].color, b[j].color, s);
			v.vel = glm::mix(a[i].vel, b[j].vel, s);
			v.rotation = glm::mix(a[i].rotation, b[j].rotation, s);
			v.frame = a[i].frame;	// a tile, not a quantity: no blending
			v.erosion = glm::mix(a[i].erosion, b[j].erosion, s);
			out.push_back(v);
			++i;
			++j;
		}
	}
}

bool BakeCache::save(const std::string& path, std::string& error) const
{
	FILE* fp = std::fopen(path.c_str(), "wb");
	if (!fp) {
		error = "cannot write " + path;
		return false;
	}
	const uint32_t frames = uint32_t(m_frames.size());
	bool ok = std::fwrite(kMagic, 4, 1, fp) == 1
		&& std::fwrite(&kVersion, 4, 1, fp) == 1
		&& std::fwrite(&m_fps, 4, 1, fp) == 1
		&& std::fwrite(&frames, 4, 1, fp) == 1;
	std::vector<Record> records;
	for (const auto& f : m_frames) {
		if (!ok) break;
		const uint32_t n = uint32_t(f.size());
		records.resize(n);
		for (uint32_t k = 0; k < n; ++k) {
			const ParticleVisual& v = f[k];
			Record& r = records[k];
			r.id = v.id;
			std::memcpy(r.pos, &v.pos, sizeof r.pos);
			r.size = v.size;
			std::memcpy(r.color, &v.color, sizeof r.color);
			std::memcpy(r.vel, &v.vel, sizeof r.vel);
			r.rotation = v.rotation;
			r.frame = v.frame;
			r.erosion = v.erosion;
		}
		ok = std::fwrite(&n, 4, 1, fp) == 1 && (n == 0 || std::fwrite(records.data(), sizeof(Record), n, fp) == n);
	}
	ok = std::fclose(fp) == 0 && ok;
	if (!ok) error = "failed writing " + path;
	return ok;
}

bool BakeCache::load(const std::string& path, std::string& error)
{
	FILE* fp = std::fopen(path.c_str(), "rb");
	if (!fp) {
		error = "cannot open " + path;
		return false;
	}
	char magic[4] = {};
	uint32_t version = 0, frames = 0;
	float fps = 0.f;
	bool ok = std::fread(magic, 4, 1, fp) == 1 && std::memcmp(magic, kMagic, 4) == 0
		&& std::fread(&version, 4, 1, fp) == 1 && version >= 1 && version <= kVersion
		&& std::fread(&fps, 4, 1, fp) == 1 && fps > 0.f
		&& std::fread(&frames, 4, 1, fp) == 1 && frames < 1000000;
	std::vector<std::vector<ParticleVisual>> data;
	if (ok) data.resize(frames);
	const size_t recordSize = version == 1 ? kRecordSizeV1 : sizeof(Record);
	std::vector<uint8_t> bytes;
	for (uint32_t i = 0; ok && i < frames; ++i) {
		uint32_t n = 0;
		ok = std::fread(&n, 4, 1, fp) == 1 && n < 10000000;
		if (!ok) break;
		bytes.resize(size_t(n) * recordSize);
		ok = n == 0 || std::fread(bytes.data(), recordSize, n, fp) == n;
		auto& out = data[i];
		out.resize(n);
		for (uint32_t k = 0; ok && k < n; ++k) {
			Record r{};
			std::memcpy(&r, bytes.data() + size_t(k) * recordSize, recordSize);
			ParticleVisual& v = out[k];
			v.id = r.id;
			std::memcpy(&v.pos, r.pos, sizeof r.pos);
			v.size = r.size;
			std::memcpy(&v.color, r.color, sizeof r.color);
			std::memcpy(&v.vel, r.vel, sizeof r.vel);
			v.rotation = r.rotation;
			v.frame = r.frame;
			v.erosion = r.erosion;
		}
	}
	std::fclose(fp);
	if (!ok) {
		error = "not a valid bake cache: " + path;
		return false;
	}
	m_fps = fps;
	m_frames = std::move(data);
	return true;
}

} // namespace fx
