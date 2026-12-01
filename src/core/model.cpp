#include "core/model.h"

#include <cgltf.h>
#include <stb_image.h>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <glm/gtx/quaternion.hpp>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <functional>

namespace fx {

namespace {
	struct GltfData {
		cgltf_data* data = nullptr;
		~GltfData() { if (data) cgltf_free(data); }
	};

	template <class T>
	int indexOf(const T* item, const T* first)
	{
		return item ? int(item - first) : -1;
	}

	bool decodeImage(const cgltf_image& img, const std::string& baseDir, ModelImage& out)
	{
		int w = 0, h = 0, n = 0;
		stbi_uc* pixels = nullptr;
		if (img.buffer_view) {
			const uint8_t* bytes = cgltf_buffer_view_data(img.buffer_view);
			if (bytes)
				pixels = stbi_load_from_memory(bytes, int(img.buffer_view->size), &w, &h, &n, 4);
		} else if (img.uri && std::string(img.uri).rfind("data:", 0) != 0) {
			std::string file = baseDir + img.uri;
			cgltf_decode_uri(file.data() + baseDir.size());
			file.resize(std::strlen(file.c_str()));
			pixels = stbi_load(file.c_str(), &w, &h, &n, 4);
		}
		if (!pixels) return false;
		out.width = w;
		out.height = h;
		out.rgba.assign(pixels, pixels + size_t(w) * size_t(h) * 4);
		stbi_image_free(pixels);
		return true;
	}
}

bool Model::load(const std::string& file, std::string& error)
{
	*this = Model();
	path = file;
	cgltf_options options = {};
	GltfData gltf;
	cgltf_result r = cgltf_parse_file(&options, file.c_str(), &gltf.data);
	if (r == cgltf_result_success) r = cgltf_load_buffers(&options, gltf.data, file.c_str());
	if (r == cgltf_result_success) r = cgltf_validate(gltf.data);
	if (r != cgltf_result_success) {
		error = "cannot load glTF " + file + " (cgltf error " + std::to_string(int(r)) + ")";
		return false;
	}
	const cgltf_data& d = *gltf.data;
	const size_t slash = file.find_last_of("/\\");
	const std::string baseDir = slash == std::string::npos ? std::string() : file.substr(0, slash + 1);

	// Images and materials.
	images.resize(d.images_count);
	for (size_t i = 0; i < d.images_count; ++i)
		decodeImage(d.images[i], baseDir, images[i]);	// a missing image draws untextured
	for (size_t i = 0; i < d.materials_count; ++i) {
		const cgltf_material& m = d.materials[i];
		ModelMaterial mat;
		mat.name = m.name ? m.name : "";
		if (m.has_pbr_metallic_roughness) {
			const auto& pbr = m.pbr_metallic_roughness;
			mat.baseColor = glm::make_vec4(pbr.base_color_factor);
			if (pbr.base_color_texture.texture && pbr.base_color_texture.texture->image)
				mat.baseColorImage = indexOf(pbr.base_color_texture.texture->image, d.images);
		}
		mat.emissive = glm::make_vec3(m.emissive_factor);
		if (m.has_emissive_strength) mat.emissive *= m.emissive_strength.emissive_strength;
		mat.doubleSided = m.double_sided;
		mat.blend = m.alpha_mode == cgltf_alpha_mode_blend;
		materials.push_back(mat);
	}

	// Meshes: every primitive's vertices and indices appended to one pair of arrays.
	for (size_t mi = 0; mi < d.meshes_count; ++mi) {
		const cgltf_mesh& m = d.meshes[mi];
		ModelMesh mesh;
		mesh.name = m.name ? m.name : "";
		for (size_t pi = 0; pi < m.primitives_count; ++pi) {
			const cgltf_primitive& p = m.primitives[pi];
			if (p.type != cgltf_primitive_type_triangles) continue;
			const cgltf_accessor* pos = nullptr;
			for (size_t a = 0; a < p.attributes_count; ++a)
				if (p.attributes[a].type == cgltf_attribute_type_position) pos = p.attributes[a].data;
			if (!pos) continue;

			ModelPrimitive prim;
			prim.vertexOffset = int32_t(vertices.size());
			prim.material = indexOf(p.material, d.materials);
			const size_t count = pos->count;
			std::vector<ModelVertex> verts(count);
			for (size_t a = 0; a < p.attributes_count; ++a) {
				const cgltf_attribute& at = p.attributes[a];
				const cgltf_accessor* acc = at.data;
				for (size_t v = 0; v < count && v < acc->count; ++v) {
					float f[4] = { 0, 0, 0, 0 };
					switch (at.type) {
					case cgltf_attribute_type_position:
						cgltf_accessor_read_float(acc, v, f, 3);
						verts[v].pos = glm::make_vec3(f);
						break;
					case cgltf_attribute_type_normal:
						cgltf_accessor_read_float(acc, v, f, 3);
						verts[v].normal = glm::make_vec3(f);
						break;
					case cgltf_attribute_type_texcoord:
						if (at.index == 0) {
							cgltf_accessor_read_float(acc, v, f, 2);
							verts[v].uv = glm::make_vec2(f);
						}
						break;
					case cgltf_attribute_type_joints:
						if (at.index == 0) {
							cgltf_uint j[4] = { 0, 0, 0, 0 };
							cgltf_accessor_read_uint(acc, v, j, 4);
							verts[v].joints = glm::u16vec4(j[0], j[1], j[2], j[3]);
							prim.skinned = true;
						}
						break;
					case cgltf_attribute_type_weights:
						if (at.index == 0) {
							cgltf_accessor_read_float(acc, v, f, 4);
							verts[v].weights = glm::make_vec4(f);
						}
						break;
					default: break;
					}
				}
			}
			// Weights must sum to one for skinning; fall back to the first joint.
			for (auto& v : verts) {
				const float sum = v.weights.x + v.weights.y + v.weights.z + v.weights.w;
				v.weights = sum > 0.f ? v.weights / sum : glm::vec4(1.f, 0.f, 0.f, 0.f);
			}
			prim.firstIndex = uint32_t(indices.size());
			if (p.indices) {
				for (size_t k = 0; k < p.indices->count; ++k)
					indices.push_back(uint32_t(cgltf_accessor_read_index(p.indices, k)));
				prim.indexCount = uint32_t(p.indices->count);
			} else {
				for (size_t k = 0; k < count; ++k) indices.push_back(uint32_t(k));
				prim.indexCount = uint32_t(count);
			}
			// Flat normals for meshes without them.
			bool hasNormals = false;
			for (size_t a = 0; a < p.attributes_count; ++a)
				hasNormals |= p.attributes[a].type == cgltf_attribute_type_normal;
			if (!hasNormals) {
				for (auto& v : verts) v.normal = glm::vec3(0.f);
				for (uint32_t k = 0; k + 2 < prim.indexCount; k += 3) {
					uint32_t* tri = &indices[prim.firstIndex + k];
					if (tri[0] >= count || tri[1] >= count || tri[2] >= count) continue;
					const glm::vec3 n = glm::cross(verts[tri[1]].pos - verts[tri[0]].pos, verts[tri[2]].pos - verts[tri[0]].pos);
					for (int c = 0; c < 3; ++c) verts[tri[c]].normal += n;
				}
				for (auto& v : verts) {
					const float l = glm::length(v.normal);
					v.normal = l > 0.f ? v.normal / l : glm::vec3(0.f, 1.f, 0.f);
				}
			}
			// Indices past the vertex count would read out of bounds on the GPU.
			for (uint32_t k = 0; k < prim.indexCount; ++k)
				if (indices[prim.firstIndex + k] >= count) indices[prim.firstIndex + k] = 0;
			vertices.insert(vertices.end(), verts.begin(), verts.end());
			mesh.primitives.push_back(prim);
		}
		meshes.push_back(std::move(mesh));
	}

	// Nodes.
	nodes.resize(d.nodes_count);
	for (size_t i = 0; i < d.nodes_count; ++i) {
		const cgltf_node& n = d.nodes[i];
		ModelNode& node = nodes[i];
		node.name = n.name ? n.name : "";
		node.parent = indexOf(n.parent, d.nodes);
		for (size_t c = 0; c < n.children_count; ++c)
			node.children.push_back(indexOf(n.children[c], d.nodes));
		node.mesh = indexOf(n.mesh, d.meshes);
		node.skin = indexOf(n.skin, d.skins);
		if (n.has_matrix) {
			glm::mat4 m = glm::make_mat4(n.matrix);
			node.rest.t = glm::vec3(m[3]);
			node.rest.s = glm::vec3(glm::length(glm::vec3(m[0])), glm::length(glm::vec3(m[1])), glm::length(glm::vec3(m[2])));
			glm::mat3 rot(glm::vec3(m[0]) / node.rest.s.x, glm::vec3(m[1]) / node.rest.s.y, glm::vec3(m[2]) / node.rest.s.z);
			node.rest.r = glm::quat_cast(rot);
		} else {
			if (n.has_translation) node.rest.t = glm::make_vec3(n.translation);
			if (n.has_rotation) node.rest.r = glm::quat(n.rotation[3], n.rotation[0], n.rotation[1], n.rotation[2]);
			if (n.has_scale) node.rest.s = glm::make_vec3(n.scale);
		}
	}
	const cgltf_scene* scene = d.scene ? d.scene : (d.scenes_count ? &d.scenes[0] : nullptr);
	if (scene) {
		for (size_t i = 0; i < scene->nodes_count; ++i)
			roots.push_back(indexOf(scene->nodes[i], d.nodes));
	} else {
		for (size_t i = 0; i < nodes.size(); ++i)
			if (nodes[i].parent < 0) roots.push_back(int(i));
	}

	// Skins.
	for (size_t i = 0; i < d.skins_count; ++i) {
		const cgltf_skin& s = d.skins[i];
		ModelSkin skin;
		for (size_t j = 0; j < s.joints_count; ++j) {
			skin.joints.push_back(indexOf(s.joints[j], d.nodes));
			glm::mat4 ibm(1.f);
			if (s.inverse_bind_matrices)
				cgltf_accessor_read_float(s.inverse_bind_matrices, j, glm::value_ptr(ibm), 16);
			skin.inverseBind.push_back(ibm);
		}
		skins.push_back(std::move(skin));
	}

	// Animations.
	for (size_t i = 0; i < d.animations_count; ++i) {
		const cgltf_animation& a = d.animations[i];
		ModelAnimation anim;
		anim.name = a.name && *a.name ? a.name : "clip " + std::to_string(i);
		for (size_t s = 0; s < a.samplers_count; ++s) {
			const cgltf_animation_sampler& as = a.samplers[s];
			AnimSampler sampler;
			sampler.mode = as.interpolation == cgltf_interpolation_type_step ? AnimSampler::Mode::Step
				: as.interpolation == cgltf_interpolation_type_cubic_spline ? AnimSampler::Mode::CubicSpline
				: AnimSampler::Mode::Linear;
			sampler.times.resize(as.input->count);
			for (size_t k = 0; k < as.input->count; ++k)
				cgltf_accessor_read_float(as.input, k, &sampler.times[k], 1);
			const size_t comps = cgltf_num_components(as.output->type);
			sampler.values.resize(as.output->count, glm::vec4(0.f));
			for (size_t k = 0; k < as.output->count; ++k)
				cgltf_accessor_read_float(as.output, k, glm::value_ptr(sampler.values[k]), std::min<size_t>(comps, 4));
			if (!sampler.times.empty()) anim.duration = std::max(anim.duration, sampler.times.back());
			anim.samplers.push_back(std::move(sampler));
		}
		for (size_t c = 0; c < a.channels_count; ++c) {
			const cgltf_animation_channel& ac = a.channels[c];
			if (!ac.target_node) continue;
			AnimChannel ch;
			ch.node = indexOf(ac.target_node, d.nodes);
			ch.sampler = indexOf(ac.sampler, a.samplers);
			switch (ac.target_path) {
			case cgltf_animation_path_type_translation: ch.path = AnimChannel::Path::Translation; break;
			case cgltf_animation_path_type_rotation: ch.path = AnimChannel::Path::Rotation; break;
			case cgltf_animation_path_type_scale: ch.path = AnimChannel::Path::Scale; break;
			default: continue;	// morph weights are not supported
			}
			anim.channels.push_back(ch);
		}
		animations.push_back(std::move(anim));
	}

	// Bounds of the rest pose (unskinned).
	std::vector<glm::mat4> g;
	globals(restPose(), g);
	glm::vec3 lo(FLT_MAX), hi(-FLT_MAX);
	for (size_t n = 0; n < nodes.size(); ++n) {
		if (nodes[n].mesh < 0) continue;
		for (const auto& prim : meshes[size_t(nodes[n].mesh)].primitives) {
			for (uint32_t k = 0; k < prim.indexCount; ++k) {
				const ModelVertex& v = vertices[size_t(prim.vertexOffset) + indices[prim.firstIndex + k]];
				const glm::vec3 p = nodes[n].skin >= 0 ? v.pos : glm::vec3(g[n] * glm::vec4(v.pos, 1.f));
				lo = glm::min(lo, p);
				hi = glm::max(hi, p);
			}
		}
	}
	if (lo.x <= hi.x) {
		boundsMin = lo;
		boundsMax = hi;
	}
	return true;
}

std::vector<NodePose> Model::restPose() const
{
	std::vector<NodePose> pose(nodes.size());
	for (size_t i = 0; i < nodes.size(); ++i) pose[i] = nodes[i].rest;
	return pose;
}

void Model::sample(int animation, float t, std::vector<NodePose>& pose) const
{
	if (animation < 0 || size_t(animation) >= animations.size()) return;
	const ModelAnimation& anim = animations[size_t(animation)];
	for (const AnimChannel& ch : anim.channels) {
		if (ch.node < 0 || size_t(ch.node) >= pose.size() || ch.sampler < 0) continue;
		const AnimSampler& s = anim.samplers[size_t(ch.sampler)];
		if (s.times.empty()) continue;
		const bool cubic = s.mode == AnimSampler::Mode::CubicSpline;
		// value of key k: the middle element of the in-tangent, value, out-tangent triple for cubic
		auto value = [&](size_t k) { return cubic ? s.values[k * 3 + 1] : s.values[k]; };
		const size_t keys = cubic ? s.values.size() / 3 : s.values.size();
		if (keys == 0) continue;
		glm::vec4 v;
		const bool rot = ch.path == AnimChannel::Path::Rotation;
		if (t <= s.times.front() || keys == 1) {
			v = value(0);
		} else if (t >= s.times.back()) {
			v = value(std::min(keys, s.times.size()) - 1);
		} else {
			const size_t k1 = size_t(std::upper_bound(s.times.begin(), s.times.end(), t) - s.times.begin());
			const size_t k0 = k1 - 1;
			const float span = s.times[k1] - s.times[k0];
			const float u = span > 0.f ? (t - s.times[k0]) / span : 0.f;
			if (s.mode == AnimSampler::Mode::Step) {
				v = value(k0);
			} else if (cubic) {
				const glm::vec4 p0 = value(k0), p1 = value(k1);
				const glm::vec4 m0 = s.values[k0 * 3 + 2] * span;
				const glm::vec4 m1 = s.values[k1 * 3 + 0] * span;
				const float u2 = u * u, u3 = u2 * u;
				v = (2 * u3 - 3 * u2 + 1) * p0 + (u3 - 2 * u2 + u) * m0 + (-2 * u3 + 3 * u2) * p1 + (u3 - u2) * m1;
				if (rot) v = glm::normalize(v);
			} else if (rot) {
				const glm::quat a(value(k0).w, value(k0).x, value(k0).y, value(k0).z);
				const glm::quat b(value(k1).w, value(k1).x, value(k1).y, value(k1).z);
				const glm::quat q = glm::slerp(a, b, u);
				v = glm::vec4(q.x, q.y, q.z, q.w);
			} else {
				v = glm::mix(value(k0), value(k1), u);
			}
		}
		NodePose& p = pose[size_t(ch.node)];
		switch (ch.path) {
		case AnimChannel::Path::Translation: p.t = glm::vec3(v); break;
		case AnimChannel::Path::Rotation: p.r = glm::normalize(glm::quat(v.w, v.x, v.y, v.z)); break;
		case AnimChannel::Path::Scale: p.s = glm::vec3(v); break;
		}
	}
}

void Model::blend(std::vector<NodePose>& a, const std::vector<NodePose>& b, float w)
{
	w = std::clamp(w, 0.f, 1.f);
	if (w <= 0.f) return;
	for (size_t i = 0; i < a.size() && i < b.size(); ++i) {
		a[i].t = glm::mix(a[i].t, b[i].t, w);
		a[i].s = glm::mix(a[i].s, b[i].s, w);
		a[i].r = glm::slerp(a[i].r, b[i].r, w);
	}
}

void Model::globals(const std::vector<NodePose>& pose, std::vector<glm::mat4>& out) const
{
	out.assign(nodes.size(), glm::mat4(1.f));
	std::function<void(int, const glm::mat4&)> visit = [&](int n, const glm::mat4& parent) {
		const NodePose& p = pose[size_t(n)];
		const glm::mat4 local = glm::translate(glm::mat4(1.f), p.t) * glm::mat4_cast(p.r) * glm::scale(glm::mat4(1.f), p.s);
		out[size_t(n)] = parent * local;
		for (int c : nodes[size_t(n)].children) visit(c, out[size_t(n)]);
	};
	for (int r : roots) visit(r, glm::mat4(1.f));
}

void Model::jointMatrices(int skin, int meshNode, const std::vector<glm::mat4>& g, std::vector<glm::mat4>& out) const
{
	out.clear();
	if (skin < 0 || size_t(skin) >= skins.size()) return;
	const ModelSkin& s = skins[size_t(skin)];
	const glm::mat4 inv = meshNode >= 0 ? glm::inverse(g[size_t(meshNode)]) : glm::mat4(1.f);
	out.reserve(s.joints.size());
	for (size_t j = 0; j < s.joints.size(); ++j)
		out.push_back(inv * g[size_t(s.joints[j])] * s.inverseBind[j]);
}

int Model::findAnimation(const std::string& name) const
{
	for (size_t i = 0; i < animations.size(); ++i)
		if (animations[i].name == name) return int(i);
	return -1;
}

} // namespace fx
