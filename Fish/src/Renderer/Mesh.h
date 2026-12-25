#pragma once

#include "glm/glm.hpp"

#include <cstddef>
#include <cstdint>

namespace Fish {
	// 字段顺序就是内存顺序。shader 按 pos、uv、normal 声明,反射的前缀和才给出
	// 0/12/20;法线在这轮只存不读,阶段 5 再进 VSInput。
	struct MeshVertex
	{
		glm::vec3 position;
		glm::vec2 uv;
		glm::vec3 normal;
	};

	inline constexpr uint32_t k_MeshVertexStride = 32;

	static_assert(sizeof(MeshVertex) == k_MeshVertexStride, "MeshVertex 布局和预期不符");
	static_assert(offsetof(MeshVertex, position) == 0,  "position 不在 offset 0");
	static_assert(offsetof(MeshVertex, uv) == 12,       "uv 不在 offset 12");
	static_assert(offsetof(MeshVertex, normal) == 20,   "normal 不在 offset 20");

	using MeshId = uint32_t;
	inline constexpr MeshId k_InvalidMeshId = 0xFFFFFFFFu;

	// 一段几何在大 buffer 里的位置。meshId 就是这张表的下标,不在 Mesh 里再存一份。
	struct Mesh
	{
		// 旧 VS 管线(阴影 / FS_HZB=0 对照)走集群 VB + legacy 索引:
		// firstVertex 恒 0,firstIndex/indexCount 是 legacy u32 索引区间(指向集群 VB 的全局顶点号)。
		// vertexCount 仍是源网格的原始顶点数(场景汇总用)。
		uint32_t  firstVertex = 0;   // 恒 0(legacy 索引里已带全局顶点号)
		uint32_t  vertexCount = 0;   // 源网格原始顶点数
		uint32_t  firstIndex  = 0;   // legacy u32 索引起点
		uint32_t  indexCount  = 0;   // legacy u32 索引数(= 源索引数)
		glm::vec3 aabbMin{};
		glm::vec3 aabbMax{};

		// cluster 化数据:全局 cluster 表/全局 LOD 表里的区间。
		uint32_t  firstCluster = 0;
		uint32_t  clusterCount = 0;
		uint32_t  firstLod = 0;
		uint32_t  lodCount = 0;
		// LOD0 的 legacy u32 索引(指向 cluster VB 的全局顶点号),给旧 VS 管线/阴影用。
		uint32_t  legacyFirstIndex = 0;
		uint32_t  legacyIndexCount = 0;
	};
}
