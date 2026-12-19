#include "fspch.h"

#include "InstanceRegistry.h"

#include <stdexcept>
#include <utility>

namespace Fish {

	void InstanceRegistry::Register(Instance instance, const glm::vec4& boundsMin,
		const glm::vec4& boundsMax, const glm::mat4& normalMatrix)
	{
		if (m_built)
			throw std::runtime_error("InstanceRegistry: 静态实例表已构建,不再接受注册");

		m_registered.push_back(Entry{
			.instance     = std::move(instance),
			.boundsMin    = boundsMin,
			.boundsMax    = boundsMax,
			.normalMatrix = normalMatrix });
	}

	void InstanceRegistry::Build(uint32_t meshCount)
	{
		if (m_built)
			return;

		m_meshBase.assign(meshCount, 0);
		m_meshTotal.assign(meshCount, 0);

		// 有效 meshId 计数;无效 meshId 不进任何 mesh 区间,放表尾。
		uint32_t validCount = 0;
		for (const Entry& entry : m_registered) {
			const MeshId meshId = entry.instance.meshId;
			if (meshId < meshCount) {
				++m_meshTotal[meshId];
				++validCount;
			}
		}

		// base 是 total 的前缀和。
		uint32_t running = 0;
		for (uint32_t mesh = 0; mesh < meshCount; ++mesh) {
			m_meshBase[mesh] = running;
			running += m_meshTotal[mesh];
		}

		const size_t totalCount = m_registered.size();
		m_instances.resize(totalCount);
		m_boundsMin.resize(totalCount);
		m_boundsMax.resize(totalCount);
		m_normalMatrices.resize(totalCount);

		// 稳定分组:按注册顺序填进各自 mesh 区间的下一个位置。
		std::vector<uint32_t> next(meshCount, 0);
		for (uint32_t mesh = 0; mesh < meshCount; ++mesh)
			next[mesh] = m_meshBase[mesh];

		uint32_t tail = running;
		for (const Entry& entry : m_registered) {
			const MeshId meshId = entry.instance.meshId;
			const uint32_t dst = (meshId < meshCount) ? next[meshId]++ : tail++;
			m_instances[dst] = entry.instance;
			m_boundsMin[dst] = entry.boundsMin;
			m_boundsMax[dst] = entry.boundsMax;
			m_normalMatrices[dst] = entry.normalMatrix;
		}

		FS_CORE_ASSERT(running == validCount, "InstanceRegistry: base 前缀和与有效实例数不一致");
		FS_CORE_ASSERT(tail == totalCount, "InstanceRegistry: 分桶后写入数量不对");
		for (uint32_t mesh = 0; mesh < meshCount; ++mesh) {
			const uint32_t begin = m_meshBase[mesh];
			const uint32_t end = begin + m_meshTotal[mesh];
			FS_CORE_ASSERT(end <= totalCount, "InstanceRegistry: mesh 区间越界");
			for (uint32_t i = begin; i < end; ++i)
				FS_CORE_ASSERT(m_instances[i].meshId == mesh, "InstanceRegistry: 分桶后 meshId 不匹配");
		}

		m_built = true;
	}

	void InstanceRegistry::Clear()
	{
		m_registered.clear();
		m_instances.clear();
		m_boundsMin.clear();
		m_boundsMax.clear();
		m_normalMatrices.clear();
		m_meshBase.clear();
		m_meshTotal.clear();
		m_built = false;
	}
}
