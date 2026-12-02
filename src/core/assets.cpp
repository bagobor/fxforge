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
}

const std::vector<std::string>& builtinParticleTextureNames()
{
	static const std::vector<std::string> names = { "dot", "spark", "smoke", "ring", "star", "shard", "puffs" };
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
	auto& surface = m_surfaces[m.get()];
	if (!surface) surface = buildEmitSurface(*m);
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
	if (auto it = m_models.find(path); it != m_models.end()) m_surfaces.erase(it->second.get());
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
