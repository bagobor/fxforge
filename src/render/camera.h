#pragma once

// An orbit camera for the preview: yaw and pitch around a target.

#include "core/view_gizmo.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

namespace fx {

struct OrbitCamera {
	glm::vec3 target{ 0.f, 1.f, 0.f };
	float yaw = 35.f;		///< degrees around +Y
	float pitch = 22.f;		///< degrees above the horizon
	float distance = 7.f;
	float fov = 45.f;		///< vertical, degrees
	float nearZ = 0.05f, farZ = 500.f;
	static constexpr float kMinDistance = 0.3f, kMaxDistance = 200.f;

	glm::vec3 position() const
	{
		const float y = glm::radians(yaw), p = glm::radians(pitch);
		return target + distance * glm::vec3(std::cos(p) * std::sin(y), std::sin(p), std::cos(p) * std::cos(y));
	}
	glm::mat4 view() const { return glm::lookAt(position(), target, glm::vec3(0.f, 1.f, 0.f)); }
	/// Vulkan clip space: depth 0..1 (GLM_FORCE_DEPTH_ZERO_TO_ONE), Y down.
	glm::mat4 projection(float aspect) const
	{
		glm::mat4 p = glm::perspective(glm::radians(fov), std::max(aspect, 0.01f), nearZ, farZ);
		p[1][1] *= -1.f;
		return p;
	}

	void orbit(float dx, float dy)
	{
		yaw -= dx * 0.4f;
		pitch = std::clamp(pitch + dy * 0.4f, -gizmo::kMaxPitch, gizmo::kMaxPitch);
	}
	void pan(float dx, float dy, float viewHeightPx)
	{
		const glm::mat4 v = view();
		const glm::vec3 right(v[0][0], v[1][0], v[2][0]);
		const glm::vec3 up(v[0][1], v[1][1], v[2][1]);
		const float perPixel = 2.f * distance * std::tan(glm::radians(fov) * 0.5f) / std::max(viewHeightPx, 1.f);
		target += (-dx * right + dy * up) * perPixel;
	}
	void zoom(float steps) { distance = std::clamp(distance * std::pow(0.88f, steps), kMinDistance, kMaxDistance); }
	/// Frames a box.
	void frame(const glm::vec3& mn, const glm::vec3& mx)
	{
		target = (mn + mx) * 0.5f;
		const float radius = std::max(glm::length(mx - mn) * 0.5f, 0.5f);
		distance = radius / std::sin(glm::radians(fov) * 0.5f) * 1.1f;
	}
};

} // namespace fx
