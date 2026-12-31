#include "core/assets.h"

#include <stb_image.h>

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>

namespace fx {

namespace {
	const int kTex = 64;

	float smoothstep(float a, float b, float x)
	{
		const float t = std::clamp((x - a) / (b - a), 0.f, 1.f);
		return t * t * (3.f - 2.f * t);
	}

	// Value noise for the smoke puff, deterministic.
	float hashNoise(int x, int y)
	{
		uint32_t h = uint32_t(x) * 374761393u + uint32_t(y) * 668265263u;
		h = (h ^ (h >> 13)) * 1274126177u;
		return float(h & 0xffff) / 65535.f;
	}
	float valueNoise(float x, float y)
	{
		const int xi = int(std::floor(x)), yi = int(std::floor(y));
		const float fx = x - float(xi), fy = y - float(yi);
		const float a = hashNoise(xi, yi), b = hashNoise(xi + 1, yi);
		const float c = hashNoise(xi, yi + 1), d = hashNoise(xi + 1, yi + 1);
		const float ux = fx * fx * (3 - 2 * fx), uy = fy * fy * (3 - 2 * fy);
		return (a + (b - a) * ux) + ((c + (d - c) * ux) - (a + (b - a) * ux)) * uy;
	}
	// Octaves of value noise, each turned a little so the grid doesn't show; 0..1.
	float fbm(float x, float y, int octaves, float seed)
	{
		float n = 0.f, amp = 0.5f, sum = 0.f;
		x += seed;
		y += seed * 0.7f;
		for (int o = 0; o < octaves; ++o, amp *= 0.5f) {
			n += amp * valueNoise(x, y);
			sum += amp;
			const float rx = 0.8f * x - 0.6f * y, ry = 0.6f * x + 0.8f * y;
			x = rx * 2.03f + 3.1f;
			y = ry * 2.03f + 1.7f;
		}
		return n / sum;
	}
	struct Texel {
		float lum = 1.f;	///< brightness, multiplies the particle colour
		float a = 0.f;
	};

	// An atlas of tiles x tiles frames, `tile` texels square. f(u, v, frame,
	// frames) gives each texel, with u, v in -1..1 across the tile (v down).
	template <class F>
	ModelImage atlasImage(int tiles, int tile, F f)
	{
		const int size = tile * tiles, frames = tiles * tiles;
		ModelImage img;
		img.width = img.height = size;
		img.rgba.assign(size_t(size * size * 4), 255);
		for (int y = 0; y < size; ++y) {
			for (int x = 0; x < size; ++x) {
				const int frame = (y / tile) * tiles + x / tile;
				const float u = (float(x % tile) + 0.5f) / float(tile) * 2.f - 1.f;
				const float v = (float(y % tile) + 0.5f) / float(tile) * 2.f - 1.f;
				const Texel t = f(u, v, frame, frames);
				uint8_t* px = &img.rgba[size_t(y * size + x) * 4];
				const uint8_t l = uint8_t(std::clamp(t.lum, 0.f, 1.f) * 255.f + 0.5f);
				px[0] = px[1] = px[2] = l;
				px[3] = uint8_t(std::clamp(t.a, 0.f, 1.f) * 255.f + 0.5f);
			}
		}
		return img;
	}

	const int kHiTex = 128;

	// Noise that scrolls down `speed` as t goes 0..1 and ends as it began:
	// two scrolls of it, crossfaded, with the contrast that costs put back.
	float loopFbm(float x, float y, float t, float speed, int octaves, float seed)
	{
		const float a = fbm(x, y + t * speed, octaves, seed);
		const float b = fbm(x, y + (t - 1.f) * speed, octaves, seed);
		const float w = std::sqrt((1.f - t) * (1.f - t) + t * t);
		return 0.5f + ((a * (1.f - t) + b * t) - 0.5f) / w;
	}

	// A 4x4 looping flipbook of a churning ball of fire: the last frame runs
	// into the first. Brighter texels are hotter.
	ModelImage flameAtlas()
	{
		return atlasImage(4, kHiTex, [](float u, float v, int frame, int frames) {
			const float t = float(frame) / float(frames);
			const float wx = loopFbm(u * 1.6f, v * 1.6f, t, 1.4f, 3, 3.1f) - 0.5f;
			const float wy = loopFbm(u * 1.6f, v * 1.6f, t, 1.4f, 3, 9.7f) - 0.5f;
			const float d = loopFbm((u + wx * 0.7f) * 3.2f, (v + wy * 0.7f) * 3.2f, t, 3.2f, 4, 1.3f);
			const float r = std::sqrt(u * u + v * v);
			const float shape = 1.f - smoothstep(0.1f, 0.95f, r + (d - 0.5f) * 0.8f);
			const float heat = shape * (0.45f + 1.0f * d);
			Texel out;
			out.a = smoothstep(0.04f, 0.3f, heat) * (1.f - smoothstep(0.9f, 1.f, r));
			out.lum = 0.06f + 0.94f * smoothstep(0.12f, 1.1f, heat);
			return out;
		});
	}

	// A 4x4 looping flipbook of a tongue of flame: a leaf-shaped sheet, wide
	// low down and drawn to a point, torn into strands that run up it. For
	// sprites that point along their motion.
	ModelImage tongueAtlas()
	{
		return atlasImage(4, kHiTex, [](float u, float v, int frame, int frames) {
			const float t = float(frame) / float(frames);
			const float h = 0.5f - 0.5f * v;	// 0 at the foot, 1 at the tip
			// the higher up, the further it sways
			const float sway = (loopFbm(u * 0.7f, v * 1.3f, t, 1.6f, 2, 5.3f) - 0.5f) * (0.15f + 1.1f * h);
			const float curl = (loopFbm(u * 2.4f, v * 2.0f, t, 2.4f, 3, 8.1f) - 0.5f) * 0.4f;
			const float x = u + sway + curl;
			const float width = 0.62f * std::pow(std::max(h, 0.f), 0.45f) * std::pow(std::max(1.f - h, 0.f), 0.75f) * 1.7f;
			const float body = 1.f - std::abs(x) / std::max(width, 1e-3f);	// 1 along the middle, 0 at the edge
			const float strand = loopFbm(x * 2.9f, v * 0.9f, t, 2.0f, 4, 2.9f);
			const float d = body + (strand - 0.5f) * 2.2f - 0.25f * h;
			const float frame01 = (1.f - smoothstep(0.75f, 0.98f, std::abs(u))) * smoothstep(0.f, 0.14f, h)
				* (1.f - smoothstep(0.84f, 0.99f, h));
			Texel out;
			out.a = smoothstep(0.f, 0.95f, d) * smoothstep(0.f, 0.35f, body) * frame01;
			out.lum = 0.45f + 0.55f * smoothstep(0.1f, 1.2f, d);
			return out;
		});
	}

	// A 4x4 atlas of a lumpy cloud of smoke rolling outwards and breaking
	// up, first tile to last, lit from the top left as a bumpy dome.
	ModelImage billowAtlas()
	{
		return atlasImage(4, kHiTex, [](float u, float v, int frame, int frames) {
			const float k = float(frame) / float(frames - 1);
			const float ang = 0.4f * k;	// the lumps roll round as it ages
			const float ca = std::cos(ang), sa = std::sin(ang);
			const float reach = 0.62f + 0.3f * k;
			// height of the cloud's surface: a dome with lumps on it
			auto height = [&](float x, float y) {
				const float rx = ca * x - sa * y, ry = sa * x + ca * y;
				const float r = std::sqrt(x * x + y * y) / reach;
				const float dome = std::sqrt(std::max(0.f, 1.f - r * r));
				return dome + 0.45f * fbm(rx * 2.6f, ry * 2.6f - k * 0.5f, 3, 2.3f)
					+ 0.18f * fbm(rx * 7.f, ry * 7.f - k, 2, 6.1f);
			};
			const float e = 0.02f;
			const float h = height(u, v);
			const float nx = (height(u - e, v) - height(u + e, v)) / (2.f * e);
			const float ny = (height(u, v - e) - height(u, v + e)) / (2.f * e);
			const float nl = std::sqrt(nx * nx + ny * ny + 1.f);
			// light from the top left, in front (v runs down)
			const float lx = -0.45f, ly = -0.6f, lz = 0.66f;
			const float lit = std::max(0.f, (nx * lx + ny * ly + lz) / nl);
			const float r = std::sqrt(u * u + v * v);
			const float edge = r - (fbm(ca * u * 2.4f, sa * u + ca * v * 2.4f, 3, 7.7f) - 0.5f) * 0.5f;
			float dens = 1.f - smoothstep(reach * 0.5f, reach, edge);
			const float fine = fbm(u * 5.f, v * 5.f + k * 1.3f, 3, 4.2f);
			dens *= smoothstep(k * 0.6f - 0.1f, k * 0.6f + 0.25f, fine * 1.2f + (1.f - r) * 0.35f);	// holes open
			Texel out;
			out.a = std::clamp(dens * (0.75f + 0.4f * h), 0.f, 1.f) * (1.f - smoothstep(0.93f, 1.f, r));
			out.lum = std::clamp(0.3f + 0.75f * lit, 0.f, 1.f);
			return out;
		});
	}

	// A wide soft halo with a hot middle, for bloom and light on the ground.
	ModelImage glowImage()
	{
		return atlasImage(1, kHiTex, [](float u, float v, int, int) {
			const float r = std::sqrt(u * u + v * v);
			Texel out;
			out.a = (0.7f * std::exp(-r * r * 16.f) + 0.35f * std::exp(-r * 4.2f)) * (1.f - smoothstep(0.8f, 1.f, r));
			return out;
		});
	}

	// A burn mark: dark, ragged, with streaks thrown out from the middle.
	ModelImage scorchImage()
	{
		return atlasImage(1, kHiTex, [](float u, float v, int, int) {
			const float r = std::sqrt(u * u + v * v);
			const float dx = u / std::max(r, 1e-3f), dy = v / std::max(r, 1e-3f);
			const float streak = fbm(dx * 2.5f + 5.f, dy * 2.5f + 5.f, 3, 2.f);
			const float n = fbm(u * 4.f, v * 4.f, 4, 8.8f);
			const float reach = 0.55f + 0.45f * smoothstep(0.3f, 0.7f, streak);
			Texel out;
			out.a = std::clamp((1.f - smoothstep(reach * 0.35f, reach, r + (n - 0.5f) * 0.25f)) * (0.6f + 0.6f * n),
				0.f, 1.f) * (1.f - smoothstep(0.94f, 1.f, r));
			out.lum = 0.08f + 0.5f * smoothstep(0.15f, 0.9f, r) * n;
			return out;
		});
	}
}

const std::vector<std::string>& builtinParticleTextureNames()
{
	static const std::vector<std::string> names = { "dot", "spark", "smoke", "ring", "star", "shard", "puffs", "flames", "tongues", "billow", "glow", "scorch", "streak", "strands" };
	return names;
}

bool isBuiltinParticleTexture(const std::string& name)
{
	const auto& n = builtinParticleTextureNames();
	return std::find(n.begin(), n.end(), name) != n.end();
}

namespace {
	// A 4x4 atlas: one puff of smoke that swells, thins and breaks up from
	// the first tile to the last.
	ModelImage puffAtlas()
	{
		const int tiles = 4, size = kTex * tiles;
		ModelImage img;
		img.width = img.height = size;
		img.rgba.assign(size_t(size * size * 4), 255);
		for (int y = 0; y < size; ++y) {
			for (int x = 0; x < size; ++x) {
				const int tile = (y / kTex) * tiles + x / kTex;
				const float k = float(tile) / float(tiles * tiles - 1);
				const float u = (float(x % kTex) + 0.5f) / kTex * 2.f - 1.f;
				const float v = (float(y % kTex) + 0.5f) / kTex * 2.f - 1.f;
				const float r = std::sqrt(u * u + v * v);
				// the noise drifts up and loosens as the puff ages
				float n = 0.f, amp = 0.5f, f = 2.5f;
				for (int o = 0; o < 4; ++o, amp *= 0.5f, f *= 2.f)
					n += amp * valueNoise(u * f + 11.f, v * f + 5.f + k * 1.5f);
				const float reach = 0.45f + 0.5f * k;
				float a = (1.f - smoothstep(reach * 0.35f, reach, r)) * (0.5f + 0.9f * n);
				a *= smoothstep(k * 0.75f - 0.15f, k * 0.75f + 0.2f, n * 1.6f);	// holes open up
				a *= 1.f - smoothstep(0.92f, 1.f, r);
				img.rgba[size_t(y * size + x) * 4 + 3] = uint8_t(std::clamp(a, 0.f, 1.f) * 255.f + 0.5f);
			}
		}
		return img;
	}
}

ModelImage builtinParticleTexture(const std::string& name)
{
	if (name == "puffs") return puffAtlas();
	if (name == "flames") return flameAtlas();
	if (name == "tongues") return tongueAtlas();
	if (name == "billow") return billowAtlas();
	if (name == "glow") return glowImage();
	if (name == "scorch") return scorchImage();
	ModelImage img;
	img.width = img.height = kTex;
	img.rgba.assign(size_t(kTex * kTex * 4), 255);
	for (int y = 0; y < kTex; ++y) {
		for (int x = 0; x < kTex; ++x) {
			const float u = (float(x) + 0.5f) / kTex * 2.f - 1.f;
			const float v = (float(y) + 0.5f) / kTex * 2.f - 1.f;
			const float r = std::sqrt(u * u + v * v);
			float a = 0.f;
			if (name == "spark") {
				// a hot core with a soft halo
				a = std::exp(-r * r * 18.f) + 0.35f * std::exp(-r * r * 4.f);
			} else if (name == "smoke") {
				float n = 0.f, amp = 0.5f, f = 3.f;
				for (int o = 0; o < 4; ++o, amp *= 0.5f, f *= 2.f) n += amp * valueNoise(u * f + 7.f, v * f + 3.f);
				a = (1.f - smoothstep(0.35f, 1.f, r)) * (0.45f + 0.75f * n);
			} else if (name == "ring") {
				a = std::exp(-std::pow((r - 0.7f) / 0.1f, 2.f)) * (1.f - smoothstep(0.95f, 1.f, r));
			} else if (name == "shard") {
				// a hard-edged splinter, for cutout and lit sprites
				const float d = std::abs(u) * 2.6f + std::abs(v + 0.25f * u) * 1.1f;
				a = 1.f - smoothstep(0.92f, 1.f, d);
			} else if (name == "streak") {
				// a band along the picture, for a ribbon: a bright core, soft
				// edges, the same all the way
				a = 0.55f * std::exp(-v * v * 40.f) + 0.45f * std::pow(std::max(0.f, 1.f - v * v), 2.f);
			} else if (name == "strands") {
				// the same band combed into threads; it repeats along itself
				const float turn = u * 3.14159265f;
				float n = 0.f, amp = 0.6f, across = 5.f;
				for (int o = 0; o < 3; ++o, amp *= 0.55f, across *= 2.1f)
					n += amp * valueNoise(20.f + std::cos(turn) * 0.8f + float(o) * 9.f, 20.f + v * across + std::sin(turn) * 0.8f);
				a = smoothstep(0.32f, 0.95f, n) * 1.25f * std::pow(std::max(0.f, 1.f - v * v), 1.5f);
			} else if (name == "star") {
				const float ang = std::atan2(v, u);
				const float arms = std::pow(std::abs(std::cos(ang * 2.f)), 12.f);
				a = std::exp(-r * r * 30.f) + arms * std::exp(-r * 3.5f) * (1.f - smoothstep(0.8f, 1.f, r));
			} else {
				a = 1.f - smoothstep(0.f, 1.f, r);
				a *= a;
			}
			img.rgba[size_t(y * kTex + x) * 4 + 3] = uint8_t(std::clamp(a, 0.f, 1.f) * 255.f + 0.5f);
		}
	}
	return img;
}

std::string directoryOf(const std::string& path)
{
	const size_t slash = path.find_last_of("/\\");
	return slash == std::string::npos ? std::string() : path.substr(0, slash + 1);
}

bool fileExists(const std::string& path)
{
	std::error_code ec;
	return !path.empty() && std::filesystem::is_regular_file(path, ec);
}

void AssetCache::addSearchPath(const std::string& dir)
{
	if (dir.empty()) return;
	std::string d = dir;
	if (d.back() != '/' && d.back() != '\\') d += '/';
	if (std::find(m_searchPaths.begin(), m_searchPaths.end(), d) == m_searchPaths.end())
		m_searchPaths.push_back(d);
}

std::string AssetCache::resolve(const std::string& name) const
{
	if (name.empty()) return name;
	if (std::filesystem::path(name).is_absolute()) return name;
	std::string base = m_baseDir;
	if (!base.empty() && base.back() != '/' && base.back() != '\\') base += '/';
	if (fileExists(base + name)) return base + name;
	for (const auto& dir : m_searchPaths)
		if (fileExists(dir + name)) return dir + name;
	return fileExists(name) ? name : base + name;
}

template <class T, class Load>
std::shared_ptr<const T> AssetCache::get(std::map<std::string, std::shared_ptr<const T>>& cache,
	const std::string& name, std::string* error, Load&& load)
{
	if (name.empty()) {
		if (error) *error = "no file";
		return nullptr;
	}
	const std::string path = resolve(name);
	if (auto it = cache.find(path); it != cache.end()) return it->second;
	if (auto it = m_failed.find(path); it != m_failed.end()) {
		if (error) *error = it->second;
		return nullptr;
	}
	std::string err;
	auto asset = std::make_shared<T>();
	if (!load(path, *asset, err)) {
		m_failed[path] = err;
		if (error) *error = err;
		return nullptr;
	}
	cache[path] = asset;
	++m_generation;
	return asset;
}

std::shared_ptr<const Model> AssetCache::model(const std::string& name, std::string* error)
{
	return get(m_models, name, error, [](const std::string& path, Model& m, std::string& err) { return m.load(path, err); });
}

std::shared_ptr<const EmitSurface> buildEmitSurface(const Model& model)
{
	auto surface = std::make_shared<EmitSurface>();
	std::vector<glm::mat4> globals;
	model.globals(model.restPose(), globals);
	for (size_t n = 0; n < model.nodes.size(); ++n) {
		const ModelNode& node = model.nodes[n];
		if (node.mesh < 0 || size_t(node.mesh) >= model.meshes.size()) continue;
		const glm::mat4 m = node.skin >= 0 ? glm::mat4(1.f) : globals[n];
		for (const ModelPrimitive& prim : model.meshes[size_t(node.mesh)].primitives) {
			for (uint32_t i = 0; i + 2 < prim.indexCount; i += 3) {
				glm::vec3 corner[3];
				bool ok = true;
				for (uint32_t k = 0; k < 3 && ok; ++k) {
					const size_t index = size_t(prim.firstIndex) + i + k;
					ok = index < model.indices.size();
					if (!ok) break;
					const int64_t vertex = int64_t(prim.vertexOffset) + int64_t(model.indices[index]);
					ok = vertex >= 0 && size_t(vertex) < model.vertices.size();
					if (ok) corner[k] = glm::vec3(m * glm::vec4(model.vertices[size_t(vertex)].pos, 1.f));
				}
				if (ok) surface->add(corner[0], corner[1], corner[2]);
			}
		}
	}
	surface->finish();
	return surface;
}

std::shared_ptr<const EmitSurface> AssetCache::emitSurface(const std::string& name, std::string* error)
{
	const auto m = model(name, error);
	if (!m) return nullptr;
	SurfaceEntry& entry = m_surfaces[resolve(name)];
	if (!entry.surface || entry.model != m) {
		entry.model = m;
		entry.surface = buildEmitSurface(*m);
	}
	const auto& surface = entry.surface;
	if (surface->empty()) {
		if (error) *error = "no triangles in " + name;
		return nullptr;
	}
	return surface;
}

std::shared_ptr<const BakeCache> AssetCache::bake(const std::string& name, std::string* error)
{
	return get(m_bakes, name, error, [](const std::string& path, BakeCache& b, std::string& err) { return b.load(path, err); });
}

std::shared_ptr<const ModelImage> AssetCache::texture(const std::string& name, std::string* error)
{
	if (isBuiltinParticleTexture(name) || name.empty()) {
		const std::string key = "builtin:" + (name.empty() ? std::string("dot") : name);
		if (auto it = m_textures.find(key); it != m_textures.end()) return it->second;
		auto img = std::make_shared<ModelImage>(builtinParticleTexture(name));
		m_textures[key] = img;
		return img;
	}
	return get(m_textures, name, error, [](const std::string& path, ModelImage& img, std::string& err) {
		int w = 0, h = 0, n = 0;
		stbi_uc* px = stbi_load(path.c_str(), &w, &h, &n, 4);
		if (!px) {
			err = "cannot load image " + path;
			return false;
		}
		img.width = w;
		img.height = h;
		img.rgba.assign(px, px + size_t(w) * size_t(h) * 4);
		stbi_image_free(px);
		return true;
	});
}

void AssetCache::invalidate(const std::string& name)
{
	const std::string path = resolve(name);
	m_surfaces.erase(path);
	m_models.erase(path);
	m_bakes.erase(path);
	m_textures.erase(path);
	m_failed.erase(path);
	++m_generation;
}

void AssetCache::clear()
{
	m_surfaces.clear();
	m_models.clear();
	m_bakes.clear();
	m_textures.clear();
	m_failed.clear();
	++m_generation;
}

} // namespace fx
