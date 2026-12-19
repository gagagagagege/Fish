#pragma once

#include "Renderer/Instance.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace Fish {
	// 静态实例的 CPU 注册表和构建表。
	//
	// 注册表:按 SubmitStatic 的调用顺序保存原始实例 + 世界 AABB + 法线矩阵,
	// 供注册后、构建前查看和未来可能的动态路径使用。
	//
	// 构建表:第一次画帧前由 Build() 生成,按 meshId 稳定分桶后的实例表。
	// 剔除输出、主 pass 遍历、后端绘制都用这张表的下标。
	class InstanceRegistry
	{
	public:
		struct Entry
		{
			Instance  instance;
			glm::vec4 boundsMin{ 0.0f };
			glm::vec4 boundsMax{ 0.0f };
			glm::mat4 normalMatrix{ 1.0f };
		};

		// 构建完成后再注册会抛 std::runtime_error。
		void Register(Instance instance, const glm::vec4& boundsMin,
			const glm::vec4& boundsMax, const glm::mat4& normalMatrix);

		// 幂等:构建过就直接返回。
		void Build(uint32_t meshCount);

		// 清空注册表和构建表。必须在销毁后端设备之前调 —— 表里的 Instance
		// 持有 Ref<Shader>,晚释放会让 shader 模块在 device 销毁之后才析构。
		void Clear();

		bool   built() const { return m_built; }
		size_t size() const { return m_registered.size(); }

		const std::vector<Instance>&  instances() const { return m_instances; }
		const std::vector<glm::vec4>& boundsMin() const { return m_boundsMin; }
		const std::vector<glm::vec4>& boundsMax() const { return m_boundsMax; }
		const std::vector<glm::mat4>& normalMatrices() const { return m_normalMatrices; }
		const std::vector<uint32_t>&  meshBase() const { return m_meshBase; }
		const std::vector<uint32_t>&  meshTotal() const { return m_meshTotal; }

	private:
		std::vector<Entry> m_registered;
		bool               m_built = false;

		std::vector<Instance>  m_instances;
		std::vector<glm::vec4> m_boundsMin;
		std::vector<glm::vec4> m_boundsMax;
		std::vector<glm::mat4> m_normalMatrices;
		std::vector<uint32_t>  m_meshBase;
		std::vector<uint32_t>  m_meshTotal;
	};
}
