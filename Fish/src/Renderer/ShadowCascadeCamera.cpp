#include "fspch.h"
#include "ShadowCascadeCamera.h"

#include "Camera.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

namespace Fish {
	namespace {
		glm::vec4 NormalizePlane(const glm::vec4& plane)
		{
			const float length = glm::length(glm::vec3(plane));
			return length > 0.0f ? plane / length : plane;
		}
	}

	ShadowCascadeCamera::ShadowCascadeCamera(float nearSplit, float farSplit, uint32_t resolution)
		: m_NearSplit(nearSplit), m_FarSplit(farSplit), m_Resolution(std::max(resolution, 1u))
	{
	}

	void ShadowCascadeCamera::Fit(const Camera& mainCamera, const glm::vec3& lightDirection, float margin)
	{
		// 主相机 VP 里带了 k_FlipY,求逆之后 8 个 NDC 角点仍然覆盖整个视锥。
		const glm::mat4 invVP = glm::inverse(mainCamera.GetViewProjectionMatrix());
		const glm::vec3 camPos = mainCamera.GetPosition();

		const auto unproject = [&invVP](float x, float y, float z) {
			glm::vec4 p = invVP * glm::vec4(x, y, z, 1.0f);
			return glm::vec3(p.x, p.y, p.z) / p.w;
		};

		const glm::vec3 nearCorners[4] = {
			unproject(-1.0f, -1.0f, 0.0f), unproject(1.0f, -1.0f, 0.0f),
			unproject(1.0f, 1.0f, 0.0f),   unproject(-1.0f, 1.0f, 0.0f)
		};
		const glm::vec3 farCorners[4] = {
			unproject(-1.0f, -1.0f, 1.0f), unproject(1.0f, -1.0f, 1.0f),
			unproject(1.0f, 1.0f, 1.0f),   unproject(-1.0f, 1.0f, 1.0f)
		};

		const glm::vec3 nearCenter = (nearCorners[0] + nearCorners[1] + nearCorners[2] + nearCorners[3]) * 0.25f;
		const glm::vec3 farCenter  = (farCorners[0] + farCorners[1] + farCorners[2] + farCorners[3]) * 0.25f;
		const glm::vec3 forward    = glm::normalize(farCenter - camPos);

		const float nearDepth = glm::dot(nearCenter - camPos, forward);
		const float farDepth  = glm::dot(farCenter - camPos, forward);
		const float depthSpan = std::max(farDepth - nearDepth, 1e-4f);

		// 沿每个角点的射线，按视深线性插值。透视下视深和射线距离成正比，所以是线性的。
		const auto sliceDepth = [&](float d) {
			return std::clamp((d - nearDepth) / depthSpan, 0.0f, 1.0f);
		};
		const float tNear = sliceDepth(m_NearSplit);
		const float tFar  = sliceDepth(m_FarSplit);

		glm::vec3 corners[8];
		for (int i = 0; i < 4; ++i) {
			corners[i]     = glm::mix(nearCorners[i], farCorners[i], tNear);
			corners[4 + i] = glm::mix(nearCorners[i], farCorners[i], tFar);
		}

		m_Center = camPos + forward * ((m_NearSplit + m_FarSplit) * 0.5f);

		m_Radius = 0.0f;
		for (const glm::vec3& corner : corners)
			m_Radius = std::max(m_Radius, glm::length(corner - m_Center));
		m_Radius = std::max(m_Radius, 1e-3f);

		const glm::vec3 lightDir = glm::normalize(lightDirection);
		const glm::vec3 up = std::abs(lightDir.y) > 0.99f ? glm::vec3(0.0f, 0.0f, 1.0f)
														 : glm::vec3(0.0f, 1.0f, 0.0f);
		// 沿光方向把光盒的上游延长:切片外、但影子会投进来的投射者(例如高墙)
		// 必须进光盒,否则会被 CullShadowCasters 和光栅化一起裁掉。
		// x/y 不变,所以 texel 尺寸不变;只增加深度范围。
		constexpr float k_CasterExtension = 100.0f;
		const glm::vec3 eye = m_Center - lightDir * (m_Radius + margin + k_CasterExtension);

		const glm::mat4 lightView = glm::lookAt(eye, m_Center, up);
		glm::mat4 lightProj = glm::ortho(-m_Radius, m_Radius, -m_Radius, m_Radius,
			margin, 2.0f * m_Radius + margin + k_CasterExtension);

		// 纹素吸附:把一个世界参考点的 NDC 量化到纹素网格，再补回投影平移。
		// 不吸附的话，相机平移时阴影边缘会随纹素网格滑动而爬行。
		m_TexelSize = 2.0f * m_Radius / static_cast<float>(m_Resolution);
		{
			const glm::mat4 vp = lightProj * lightView;
			const glm::vec4 originClip = vp * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
			const glm::vec2 originNdc = glm::vec2(originClip.x, originClip.y) / originClip.w;
			const glm::vec2 texelNdc = glm::vec2(2.0f / static_cast<float>(m_Resolution));
			const glm::vec2 snapped = glm::round(originNdc / texelNdc) * texelNdc;
			const glm::vec2 offset = snapped - originNdc;
			lightProj[3][0] += offset.x;
			lightProj[3][1] += offset.y;
		}

		m_ViewProjection = lightProj * lightView;

		// Vulkan 深度是 [0,1]:近平面是第 3 行，远平面是第 4 行减第 3 行。
		const auto row = [&](int r) {
			return glm::vec4(m_ViewProjection[0][r], m_ViewProjection[1][r],
				m_ViewProjection[2][r], m_ViewProjection[3][r]);
		};
		m_FrustumPlanes[0] = NormalizePlane(row(0) + row(3)); // left
		m_FrustumPlanes[1] = NormalizePlane(row(3) - row(0)); // right
		m_FrustumPlanes[2] = NormalizePlane(row(1) + row(3)); // bottom
		m_FrustumPlanes[3] = NormalizePlane(row(3) - row(1)); // top
		m_FrustumPlanes[4] = NormalizePlane(row(2));          // near
		m_FrustumPlanes[5] = NormalizePlane(row(3) - row(2)); // far
	}
}
