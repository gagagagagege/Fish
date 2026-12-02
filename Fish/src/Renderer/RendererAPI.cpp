#include "D:/Fish/build/CMakeFiles/Fish.dir/Debug/cmake_pch.hxx"
#include "RendererAPI.h"

#include <algorithm>
#include <cmath>

namespace Fish {
	RendererAPI::API RendererAPI::s_API = RendererAPI::API::Vulkan;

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

	void RendererAPI::CullShadowCasters(
		const std::vector<Instance>& items,
		const std::array<ShadowCascadeCamera, 3>& cascades,
		std::array<std::vector<uint32_t>, 3>& outLists) const
	{
		for (std::vector<uint32_t>& list : outLists)
			list.clear();

		for (uint32_t index = 0; index < static_cast<uint32_t>(items.size()); ++index) {
			const Instance& instance = items[index];
			if (!instance.castsShadow)
				continue;

			glm::vec3 localMin{};
			glm::vec3 localMax{};
			if (!GetMeshBounds(instance.meshId, localMin, localMax)) {
				// 查询不到边界时保守处理:三档都保留。
				for (std::vector<uint32_t>& list : outLists)
					list.push_back(index);
				continue;
			}

			const glm::vec3 localCenter = (localMin + localMax) * 0.5f;
			const glm::vec3 localExtent = (localMax - localMin) * 0.5f;

			const glm::vec3 worldCenter = glm::vec3(instance.transform * glm::vec4(localCenter, 1.0f));

			// |M| * extent:和旋转无关的世界 AABB 半长。
			const glm::mat3 m = glm::mat3(instance.transform);
			glm::mat3 absM{};
			for (int column = 0; column < 3; ++column)
				for (int row = 0; row < 3; ++row)
					absM[column][row] = std::abs(m[column][row]);
			const glm::vec3 worldExtent = absM * localExtent;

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
