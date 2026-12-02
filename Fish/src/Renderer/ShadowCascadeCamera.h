#pragma once

#include "glm/glm.hpp"

#include <array>
#include <cstdint>

namespace Fish {
	class Camera;

	inline constexpr uint32_t k_ShadowCascadeCount = 3;
	// 三档分辨率写死。改这里时 Vulkan 侧建图和读数都跟着走。
	inline constexpr uint32_t k_ShadowCascadeResolutions[k_ShadowCascadeCount] = { 2048, 2048, 1024 };

	// 一档级联:主相机视深 [nearSplit, farSplit] 的那一段,拟合到一张正交光空间图。
	// 不乘 k_FlipY —— 它渲染到深度图,不经过屏幕,和 ShadowCamera 的约定一致。
	class ShadowCascadeCamera
	{
	public:
		ShadowCascadeCamera() = default;
		ShadowCascadeCamera(float nearSplit, float farSplit, uint32_t resolution);

		// 输入主相机、光传播方向;输出自己的 lightVP、纹素尺寸和 6 个剔除平面。
		void Fit(const Camera& mainCamera, const glm::vec3& lightDirection, float margin = 0.1f);

		float GetNearSplit() const { return m_NearSplit; }
		float GetFarSplit() const { return m_FarSplit; }
		uint32_t GetResolution() const { return m_Resolution; }
		const glm::mat4& GetViewProjection() const { return m_ViewProjection; }
		float GetTexelSize() const { return m_TexelSize; }
		const glm::vec3& GetCenter() const { return m_Center; }
		float GetRadius() const { return m_Radius; }
		const std::array<glm::vec4, 6>& GetFrustumPlanes() const { return m_FrustumPlanes; }

	private:
		float      m_NearSplit = 0.0f;
		float      m_FarSplit = 0.0f;
		uint32_t   m_Resolution = 1;
		glm::mat4  m_ViewProjection{ 1.0f };
		float      m_TexelSize = 0.0f;
		glm::vec3  m_Center{ 0.0f };
		float      m_Radius = 0.0f;
		std::array<glm::vec4, 6> m_FrustumPlanes{};
	};
}
