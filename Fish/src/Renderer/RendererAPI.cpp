#include "RendererAPI.h"

#include "glm/gtc/matrix_transform.hpp"
#include "glm/gtc/matrix_inverse.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace Fish {
	RendererAPI::API RendererAPI::s_API = RendererAPI::API::Vulkan;

	void RendererAPI::RegisterStaticInstance(const Instance& instance)
	{
		if (m_InstanceRegistry.built())
			throw std::runtime_error("RendererAPI: 静态实例表已构建,不再接受 SubmitStatic");

		glm::vec3 localMin{};
		glm::vec3 localMax{};
		const bool hasBounds = GetMeshBounds(instance.meshId, localMin, localMax);

		glm::vec4 boundsMin;
		glm::vec4 boundsMax;
		if (hasBounds) {
			const glm::vec3 localCenter = (localMin + localMax) * 0.5f;
			const glm::vec3 localExtent = (localMax - localMin) * 0.5f;
			const glm::vec3 worldCenter =
				glm::vec3(instance.transform * glm::vec4(localCenter, 1.0f));

			const glm::mat3 m = glm::mat3(instance.transform);
			glm::mat3 absM{};
			for (int column = 0; column < 3; ++column)
				for (int row = 0; row < 3; ++row)
					absM[column][row] = std::abs(m[column][row]);
			const glm::vec3 worldExtent = absM * localExtent;

			boundsMin = glm::vec4(worldCenter - worldExtent, 0.0f);
			boundsMax = glm::vec4(worldCenter + worldExtent, 0.0f);
		}
		else {
			// 查不到局部包围盒:保守处理,让剔除放行。
			boundsMin = glm::vec4(-1e30f, -1e30f, -1e30f, 0.0f);
			boundsMax = glm::vec4(1e30f, 1e30f, 1e30f, 0.0f);
		}

		const glm::mat4 normalMatrix =
			glm::mat4(glm::inverseTranspose(glm::mat3(instance.transform)));
		m_InstanceRegistry.Register(instance, boundsMin, boundsMax, normalMatrix);
	}

	void RendererAPI::BuildInstanceTable()
	{
		m_InstanceRegistry.Build(GetMeshCount());
	}

	std::array<ShadowCascadeCamera, 3> RendererAPI::FitShadowCascades(
		const Camera& mainCamera, const glm::vec3& lightDirection, const glm::vec4& splits) const
	{
		float nearSplit = splits.x;
		float split0    = splits.y;
		float split1    = splits.z;
		float farSplit  = splits.w;

		const bool valid = nearSplit > 0.0f && split0 > nearSplit && split1 > split0 && farSplit > split1;
		if (!valid) {
			nearSplit = 0.1f;
			split0    = 8.0f;
			split1    = 24.0f;
			farSplit  = 60.0f;
		}

		std::array<ShadowCascadeCamera, 3> cascades{
			ShadowCascadeCamera(nearSplit, split0, k_ShadowCascadeResolutions[0]),
			ShadowCascadeCamera(split0, split1, k_ShadowCascadeResolutions[1]),
			ShadowCascadeCamera(split1, farSplit, k_ShadowCascadeResolutions[2])
		};

		for (ShadowCascadeCamera& cascade : cascades)
			cascade.Fit(mainCamera, lightDirection);

		return cascades;
	}

	void RendererAPI::FitPointLightFaces(const PointLight& light,
		std::array<glm::mat4, k_PointShadowFaceCount>& outFaces) const
	{
		// GL cube 面朝向约定,Vulkan 与 GL 的 cube 采样约定一致。
		static const glm::vec3 k_Directions[k_PointShadowFaceCount] = {
			{  1.0f,  0.0f,  0.0f }, { -1.0f,  0.0f,  0.0f },
			{  0.0f,  1.0f,  0.0f }, {  0.0f, -1.0f,  0.0f },
			{  0.0f,  0.0f,  1.0f }, {  0.0f,  0.0f, -1.0f }
		};
		static const glm::vec3 k_Ups[k_PointShadowFaceCount] = {
			{ 0.0f, -1.0f, 0.0f }, { 0.0f, -1.0f, 0.0f },
			{ 0.0f,  0.0f, 1.0f }, { 0.0f,  0.0f, -1.0f },
			{ 0.0f, -1.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }
		};

		constexpr float k_NearPlane = 0.1f;
		const float farPlane = std::max(light.radius, k_NearPlane + 0.01f);
		const glm::mat4 projection = glm::perspective(glm::radians(90.0f), 1.0f, k_NearPlane, farPlane);

		for (uint32_t face = 0; face < k_PointShadowFaceCount; ++face) {
			const glm::mat4 view = glm::lookAt(light.position,
				light.position + k_Directions[face], k_Ups[face]);
			outFaces[face] = projection * view;
		}
	}

	void RendererAPI::CullPointShadowCasters(
		const std::vector<PointLight>& pointLights,
		std::array<std::vector<uint32_t>, k_MaxPointLights>& outLists) const
	{
		for (std::vector<uint32_t>& list : outLists)
			list.clear();

		const uint32_t lightCount = static_cast<uint32_t>(
			std::min(pointLights.size(), static_cast<size_t>(k_MaxPointLights)));
		if (lightCount == 0 || !m_InstanceRegistry.built())
			return;

		const std::vector<Instance>& items = m_InstanceRegistry.instances();
		const std::vector<glm::vec4>& boundsMin = m_InstanceRegistry.boundsMin();
		const std::vector<glm::vec4>& boundsMax = m_InstanceRegistry.boundsMax();

		for (uint32_t index = 0; index < static_cast<uint32_t>(items.size()); ++index) {
			const Instance& instance = items[index];
			if (!instance.castsShadow)
				continue;

			const glm::vec3 boxMin = glm::vec3(boundsMin[index]);
			const glm::vec3 boxMax = glm::vec3(boundsMax[index]);

			for (uint32_t l = 0; l < lightCount; ++l) {
				const PointLight& light = pointLights[l];
				const glm::vec3 closest = glm::clamp(light.position, boxMin, boxMax);
				const glm::vec3 diff = closest - light.position;
				const float radius = std::max(light.radius, 0.0f);
				if (glm::dot(diff, diff) <= radius * radius)
					outLists[l].push_back(index);
			}
		}
	}

	void RendererAPI::CullShadowCasters(
		const std::array<ShadowCascadeCamera, 3>& cascades,
		std::array<std::vector<uint32_t>, 3>& outLists) const
	{
		for (std::vector<uint32_t>& list : outLists)
			list.clear();

		if (!m_InstanceRegistry.built())
			return;

		const std::vector<Instance>& items = m_InstanceRegistry.instances();
		const std::vector<glm::vec4>& boundsMin = m_InstanceRegistry.boundsMin();
		const std::vector<glm::vec4>& boundsMax = m_InstanceRegistry.boundsMax();

		for (uint32_t index = 0; index < static_cast<uint32_t>(items.size()); ++index) {
			const Instance& instance = items[index];
			if (!instance.castsShadow)
				continue;

			const glm::vec3 boxMin = glm::vec3(boundsMin[index]);
			const glm::vec3 boxMax = glm::vec3(boundsMax[index]);
			const glm::vec3 worldCenter = (boxMin + boxMax) * 0.5f;
			const glm::vec3 worldExtent = (boxMax - boxMin) * 0.5f;

			for (size_t cascade = 0; cascade < cascades.size(); ++cascade) {
				bool intersects = true;
				for (const glm::vec4& plane : cascades[cascade].GetFrustumPlanes()) {
					const float distance = glm::dot(glm::vec3(plane), worldCenter) + plane.w;
					const float extent   = glm::dot(glm::abs(glm::vec3(plane)), worldExtent);
					if (distance + extent < 0.0f) {
						intersects = false;
						break;
					}
				}
				if (intersects)
					outLists[cascade].push_back(index);
			}
		}
	}
}
