#pragma once

#include "Renderer/Mesh.h"

#include <cstdint>
#include <string>
#include <vector>

namespace Fish {
	// ---- GPU 侧 cluster 数据布局(和 shader 里声明逐字节一致)----
	// ClusterCull:task shader 剔除读(48B)
	// ClusterDraw:mesh shader 绘制读(16B)
	// LodInfo:每 mesh 每级 LOD 的簇区间/误差(16B)
	struct ClusterCull
	{
		glm::vec4 aabbMin{ 0.0f };        // xyz = mesh 局部空间 AABB min,w 保留
		glm::vec4 aabbMax{ 0.0f };        // xyz = mesh 局部空间 AABB max,w 保留
		glm::vec4 cone{ 0.0f, 0.0f, 1.0f, 1.0f }; // xyz = 法线锥轴,w = sin(半角);1 = 不剔除
	};
	static_assert(sizeof(ClusterCull) == 48, "ClusterCull 应为 48 字节");

	struct ClusterDraw
	{
		uint32_t vertexOffset = 0;   // 大 VB 顶点起点
		uint32_t vertexCount = 0;    // <= k_ClusterMaxVertices
		uint32_t indexOffset = 0;    // 大 IB 索引起点
		uint32_t indexCount = 0;     // 三角形数 * 3
	};
	static_assert(sizeof(ClusterDraw) == 16, "ClusterDraw 应为 16 字节");

	struct LodInfo
	{
		uint32_t firstCluster = 0;
		uint32_t clusterCount = 0;
		uint32_t triangleCount = 0;
		float    geometricError = 0.0f; // mesh 局部空间世界单位
	};
	static_assert(sizeof(LodInfo) == 16, "LodInfo 应为 16 字节");

	inline constexpr uint32_t k_ClusterMaxTriangles = 128;
	inline constexpr uint32_t k_ClusterMaxVertices = 256;

	// 一个 mesh 的完整 cluster 化数据;大 VB/IB 是按簇排列的,legacyIndices 是 LOD0 的
	// u32 索引(指向这份大 VB 的全局顶点号),给旧 VS 管线/阴影用。
	struct ClusterizedMeshData
	{
		std::vector<ClusterCull> clustersCull;
		std::vector<ClusterDraw> clustersDraw;
		std::vector<LodInfo>     lods;
		std::vector<MeshVertex>  vertices;
		std::vector<uint16_t>    indices;
		std::vector<uint32_t>    legacyIndices;

		bool Empty() const { return clustersCull.empty() || lods.empty(); }
	};

	// 和 MeshImporter 一致的 FNV 内容哈希(顶点+索引),烘焙缓存校验用。
	uint64_t HashMeshContent(const MeshVertex* vertices, uint32_t vertexCount,
		const uint32_t* indices, uint32_t indexCount);

	// 把一级几何切成 cluster 并追加到 out(偏移相对 out 当前大小)。
	// emitLegacy = true 时同时生成该级索引的 legacy 全局索引(一般只对 LOD0)。
	// geometricError 写进该级的 LodInfo。
	void AppendClusterLevel(ClusterizedMeshData& out,
		const MeshVertex* vertices, uint32_t vertexCount,
		const uint32_t* indices, uint32_t indexCount,
		float geometricError, bool emitLegacy);

	// 只做 LOD0 的便捷入口(非烘焙 mesh 运行时用)。
	void BuildSingleLodClusterized(const MeshVertex* vertices, uint32_t vertexCount,
		const uint32_t* indices, uint32_t indexCount, ClusterizedMeshData& out);

	// 烘焙文件读写。格式:header(sourceHash/lodCount/...)+ LodInfo[] + ClusterCull[]
	// + ClusterDraw[] + MeshVertex[] + uint16[] + legacy uint32[]。
	bool SaveCookedMesh(const std::string& path, uint64_t sourceHash,
		const ClusterizedMeshData& data, std::string* error = nullptr);
	bool LoadCookedMesh(const std::string& path, ClusterizedMeshData& out,
		uint64_t* sourceHash = nullptr, std::string* error = nullptr);

	// 源资产路径 -> 烘焙文件路径:.../models/<rel>.<ext> -> .../models/cooked/<rel>.fmesh。
	std::string CookedPathForSource(const std::string& sourcePath);
}
