#include "Renderer/MeshClustering.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <unordered_map>

namespace Fish {
	namespace {
		constexpr uint32_t k_CookedMagic = 0x31434D46u; // "FMC1"
		constexpr uint32_t k_CookedVersion = 1u;

		struct CookedMeshHeader
		{
			uint64_t sourceHash;
			uint32_t magic;
			uint32_t version;
			uint32_t lodCount;
			uint32_t clusterCount;
			uint32_t vertexCount;
			uint32_t indexCount;
			uint32_t legacyIndexCount;
			uint32_t reserved;
		};
		static_assert(sizeof(CookedMeshHeader) == 40, "CookedMeshHeader 应为 40 字节");

		uint64_t EdgeKey(uint32_t a, uint32_t b)
		{
			const uint32_t lo = std::min(a, b);
			const uint32_t hi = std::max(a, b);
			return (static_cast<uint64_t>(lo) << 32) | hi;
		}

		float Clamp01(float v)
		{
			return std::clamp(v, -1.0f, 1.0f);
		}
	}

	uint64_t HashMeshContent(const MeshVertex* vertices, uint32_t vertexCount,
		const uint32_t* indices, uint32_t indexCount)
	{
		uint64_t hash = 1469598103934665603ull;
		auto mix = [&hash](const void* data, size_t size) {
			const auto* bytes = static_cast<const unsigned char*>(data);
			for (size_t i = 0; i < size; ++i) {
				hash ^= bytes[i];
				hash *= 1099511628211ull;
			}
		};
		if (vertices != nullptr && vertexCount > 0)
			mix(vertices, static_cast<size_t>(vertexCount) * sizeof(MeshVertex));
		if (indices != nullptr && indexCount > 0)
			mix(indices, static_cast<size_t>(indexCount) * sizeof(uint32_t));
		return hash;
	}

	void AppendClusterLevel(ClusterizedMeshData& out,
		const MeshVertex* vertices, uint32_t vertexCount,
		const uint32_t* indices, uint32_t indexCount,
		float geometricError, bool emitLegacy)
	{
		if (vertices == nullptr || indices == nullptr || vertexCount == 0 || indexCount < 3)
			return;

		const uint32_t triCount = indexCount / 3;
		const uint32_t firstCluster = static_cast<uint32_t>(out.clustersCull.size());
		const uint32_t globalVertexBase = static_cast<uint32_t>(out.vertices.size());
		const uint32_t globalIndexBase = static_cast<uint32_t>(out.indices.size());
		const uint32_t legacyBase = static_cast<uint32_t>(out.legacyIndices.size());

		// 三角形邻接(共享边),每三角形最多 3 个邻居。
		constexpr uint32_t k_NoNeighbor = std::numeric_limits<uint32_t>::max();
		std::vector<std::array<uint32_t, 3>> neighbors(triCount, { k_NoNeighbor, k_NoNeighbor, k_NoNeighbor });
		{
			std::unordered_map<uint64_t, std::pair<uint32_t, uint8_t>> edgeOwner;
			edgeOwner.reserve(static_cast<size_t>(triCount) * 3);
			for (uint32_t t = 0; t < triCount; ++t) {
				const uint32_t v[3] = { indices[t * 3 + 0], indices[t * 3 + 1], indices[t * 3 + 2] };
				for (uint32_t e = 0; e < 3; ++e) {
					const uint32_t a = v[e];
					const uint32_t b = v[(e + 1) % 3];
					if (a == b)
						continue;
					const uint64_t key = EdgeKey(a, b);
					const auto it = edgeOwner.find(key);
					if (it == edgeOwner.end()) {
						edgeOwner.emplace(key, std::make_pair(t, static_cast<uint8_t>(e)));
					}
					else {
						const uint32_t otherTri = it->second.first;
						const uint8_t otherSlot = it->second.second;
						if (otherTri != t && neighbors[t][e] == k_NoNeighbor &&
							neighbors[otherTri][otherSlot] == k_NoNeighbor) {
							neighbors[t][e] = otherTri;
							neighbors[otherTri][otherSlot] = t;
						}
					}
				}
			}
		}

		std::vector<uint8_t> assigned(triCount, 0);
		std::vector<int32_t> globalToLocal(vertexCount, -1);
		std::vector<std::array<uint16_t, 3>> triLocal;
		std::vector<std::array<uint32_t, 3>> triGlobal;
		if (emitLegacy) {
			triLocal.resize(triCount);
			triGlobal.resize(triCount);
		}

		for (uint32_t seed = 0; seed < triCount; ++seed) {
			if (assigned[seed])
				continue;

			std::vector<uint32_t> localVertices; // 存全局顶点号,按 local 下标顺序
			std::vector<uint16_t> localIndices;
			std::vector<uint32_t> clusterTris;
			std::vector<uint32_t> queue;
			std::vector<uint32_t> touched;
			localVertices.reserve(k_ClusterMaxVertices);
			localIndices.reserve(k_ClusterMaxTriangles * 3);
			clusterTris.reserve(k_ClusterMaxTriangles);
			queue.reserve(k_ClusterMaxTriangles);
			touched.reserve(k_ClusterMaxVertices);

			const auto tryAddTriangle = [&](uint32_t t) -> bool {
				if (assigned[t] || clusterTris.size() >= k_ClusterMaxTriangles)
					return false;
				const uint32_t v0 = indices[t * 3 + 0];
				const uint32_t v1 = indices[t * 3 + 1];
				const uint32_t v2 = indices[t * 3 + 2];
				if (v0 >= vertexCount || v1 >= vertexCount || v2 >= vertexCount)
					return false;
				const uint32_t vs[3] = { v0, v1, v2 };
				uint32_t newVerts = 0;
				for (uint32_t k = 0; k < 3; ++k)
					if (globalToLocal[vs[k]] < 0)
						++newVerts;
				if (localVertices.size() + newVerts > k_ClusterMaxVertices)
					return false;

				uint16_t li[3];
				for (uint32_t k = 0; k < 3; ++k) {
					int32_t& slot = globalToLocal[vs[k]];
					if (slot < 0) {
						slot = static_cast<int32_t>(localVertices.size());
						localVertices.push_back(vs[k]);
						touched.push_back(vs[k]);
					}
					li[k] = static_cast<uint16_t>(slot);
				}
				localIndices.push_back(li[0]);
				localIndices.push_back(li[1]);
				localIndices.push_back(li[2]);
				if (emitLegacy)
					triLocal[t] = { li[0], li[1], li[2] };
				assigned[t] = 1;
				clusterTris.push_back(t);
				return true;
			};

			tryAddTriangle(seed);
			queue.push_back(seed);
			for (size_t qpos = 0; qpos < queue.size() && clusterTris.size() < k_ClusterMaxTriangles; ++qpos) {
				const uint32_t t = queue[qpos];
				for (uint32_t e = 0; e < 3; ++e) {
					const uint32_t n = neighbors[t][e];
					if (n == k_NoNeighbor || assigned[n])
						continue;
					if (tryAddTriangle(n))
						queue.push_back(n);
				}
			}

			// AABB + 法线锥
			glm::vec3 aabbMin(std::numeric_limits<float>::max());
			glm::vec3 aabbMax(std::numeric_limits<float>::lowest());
			for (const uint32_t gv : localVertices) {
				aabbMin = glm::min(aabbMin, vertices[gv].position);
				aabbMax = glm::max(aabbMax, vertices[gv].position);
			}
			glm::vec3 normalSum(0.0f);
			std::vector<glm::vec3> normals;
			normals.reserve(clusterTris.size());
			for (const uint32_t t : clusterTris) {
				const glm::vec3 p0 = vertices[indices[t * 3 + 0]].position;
				const glm::vec3 p1 = vertices[indices[t * 3 + 1]].position;
				const glm::vec3 p2 = vertices[indices[t * 3 + 2]].position;
				const glm::vec3 n = glm::cross(p1 - p0, p2 - p0);
				const float len = glm::length(n);
				if (len > 1e-12f) {
					const glm::vec3 unit = n / len;
					normals.push_back(unit);
					normalSum += unit;
				}
			}
			ClusterCull cull{};
			cull.aabbMin = glm::vec4(aabbMin, 0.0f);
			cull.aabbMax = glm::vec4(aabbMax, 0.0f);
			cull.cone = glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
			const float sumLen = glm::length(normalSum);
			if (!normals.empty() && sumLen > 1e-5f) {
				const glm::vec3 axis = normalSum / sumLen;
				float maxCos = 1.0f;
				for (const glm::vec3& n : normals)
					maxCos = std::min(maxCos, glm::dot(n, axis));
				const float maxAngle = std::acos(Clamp01(maxCos));
				const float alpha = maxAngle + glm::radians(2.0f);
				if (alpha < glm::radians(89.0f))
					cull.cone = glm::vec4(axis, std::sin(alpha));
				else
					cull.cone = glm::vec4(axis, 1.0f);
			}

			const uint32_t baseVertex = static_cast<uint32_t>(out.vertices.size());
			for (const uint32_t gv : localVertices)
				out.vertices.push_back(vertices[gv]);
			const uint32_t baseIndex = static_cast<uint32_t>(out.indices.size());
			for (const uint16_t li : localIndices)
				out.indices.push_back(li);

			ClusterDraw draw{};
			draw.vertexOffset = baseVertex;
			draw.vertexCount = static_cast<uint32_t>(localVertices.size());
			draw.indexOffset = baseIndex;
			draw.indexCount = static_cast<uint32_t>(localIndices.size());
			out.clustersCull.push_back(cull);
			out.clustersDraw.push_back(draw);

			if (emitLegacy) {
				for (const uint32_t t : clusterTris) {
					triGlobal[t] = {
						baseVertex + triLocal[t][0],
						baseVertex + triLocal[t][1],
						baseVertex + triLocal[t][2] };
				}
			}

			for (const uint32_t gv : touched)
				globalToLocal[gv] = -1;
		}

		if (emitLegacy) {
			out.legacyIndices.resize(static_cast<size_t>(legacyBase) + static_cast<size_t>(triCount) * 3);
			for (uint32_t t = 0; t < triCount; ++t) {
				out.legacyIndices[legacyBase + t * 3 + 0] = triGlobal[t][0];
				out.legacyIndices[legacyBase + t * 3 + 1] = triGlobal[t][1];
				out.legacyIndices[legacyBase + t * 3 + 2] = triGlobal[t][2];
			}
		}

		out.lods.push_back(LodInfo{
			.firstCluster = firstCluster,
			.clusterCount = static_cast<uint32_t>(out.clustersCull.size()) - firstCluster,
			.triangleCount = triCount,
			.geometricError = geometricError });
		// 防止未使用告警(全局偏移在调用方按本函数返回值/数组大小结算)
		(void)globalVertexBase;
		(void)globalIndexBase;
	}

	void BuildSingleLodClusterized(const MeshVertex* vertices, uint32_t vertexCount,
		const uint32_t* indices, uint32_t indexCount, ClusterizedMeshData& out)
	{
		out = ClusterizedMeshData{};
		AppendClusterLevel(out, vertices, vertexCount, indices, indexCount, 0.0f, true);
	}

	bool SaveCookedMesh(const std::string& path, uint64_t sourceHash,
		const ClusterizedMeshData& data, std::string* error)
	{
		const auto fail = [&](const std::string& msg) {
			if (error != nullptr)
				*error = msg;
			return false;
		};
		if (data.Empty())
			return fail("clustered mesh 为空");
		if (data.indices.size() > std::numeric_limits<uint32_t>::max() ||
			data.vertices.size() > std::numeric_limits<uint32_t>::max())
			return fail("数量超出 uint32 范围");

		std::error_code ec;
		const std::filesystem::path fsPath(path);
		if (fsPath.has_parent_path())
			std::filesystem::create_directories(fsPath.parent_path(), ec);

		std::ofstream out(path, std::ios::binary | std::ios::trunc);
		if (!out.is_open())
			return fail("打不开输出文件: " + path);

		CookedMeshHeader header{};
		header.sourceHash = sourceHash;
		header.magic = k_CookedMagic;
		header.version = k_CookedVersion;
		header.lodCount = static_cast<uint32_t>(data.lods.size());
		header.clusterCount = static_cast<uint32_t>(data.clustersCull.size());
		header.vertexCount = static_cast<uint32_t>(data.vertices.size());
		header.indexCount = static_cast<uint32_t>(data.indices.size());
		header.legacyIndexCount = static_cast<uint32_t>(data.legacyIndices.size());

		out.write(reinterpret_cast<const char*>(&header), sizeof(header));
		out.write(reinterpret_cast<const char*>(data.lods.data()),
			static_cast<std::streamsize>(data.lods.size() * sizeof(LodInfo)));
		out.write(reinterpret_cast<const char*>(data.clustersCull.data()),
			static_cast<std::streamsize>(data.clustersCull.size() * sizeof(ClusterCull)));
		out.write(reinterpret_cast<const char*>(data.clustersDraw.data()),
			static_cast<std::streamsize>(data.clustersDraw.size() * sizeof(ClusterDraw)));
		out.write(reinterpret_cast<const char*>(data.vertices.data()),
			static_cast<std::streamsize>(data.vertices.size() * sizeof(MeshVertex)));
		out.write(reinterpret_cast<const char*>(data.indices.data()),
			static_cast<std::streamsize>(data.indices.size() * sizeof(uint16_t)));
		out.write(reinterpret_cast<const char*>(data.legacyIndices.data()),
			static_cast<std::streamsize>(data.legacyIndices.size() * sizeof(uint32_t)));
		if (!out.good())
			return fail("写文件失败: " + path);
		return true;
	}

	bool LoadCookedMesh(const std::string& path, ClusterizedMeshData& out,
		uint64_t* sourceHash, std::string* error)
	{
		const auto fail = [&](const std::string& msg) {
			if (error != nullptr)
				*error = msg;
			return false;
		};
		std::ifstream in(path, std::ios::binary);
		if (!in.is_open())
			return fail("打不开烘焙文件: " + path);

		CookedMeshHeader header{};
		in.read(reinterpret_cast<char*>(&header), sizeof(header));
		if (!in.good())
			return fail("烘焙文件头不完整: " + path);
		if (header.magic != k_CookedMagic || header.version != k_CookedVersion)
			return fail("烘焙文件版本不匹配: " + path);
		if (header.lodCount == 0 || header.clusterCount == 0 || header.lodCount > (1u << 20) ||
			header.clusterCount > (1u << 24) || header.vertexCount > (1u << 26) ||
			header.indexCount > (1u << 28) || header.legacyIndexCount > (1u << 28))
			return fail("烘焙文件数量异常: " + path);

		ClusterizedMeshData tmp;
		tmp.lods.resize(header.lodCount);
		tmp.clustersCull.resize(header.clusterCount);
		tmp.clustersDraw.resize(header.clusterCount);
		tmp.vertices.resize(header.vertexCount);
		tmp.indices.resize(header.indexCount);
		tmp.legacyIndices.resize(header.legacyIndexCount);

		const auto readSection = [&](void* dst, size_t bytes) {
			in.read(static_cast<char*>(dst), static_cast<std::streamsize>(bytes));
			return in.good();
		};
		if (!readSection(tmp.lods.data(), tmp.lods.size() * sizeof(LodInfo)) ||
			!readSection(tmp.clustersCull.data(), tmp.clustersCull.size() * sizeof(ClusterCull)) ||
			!readSection(tmp.clustersDraw.data(), tmp.clustersDraw.size() * sizeof(ClusterDraw)) ||
			!readSection(tmp.vertices.data(), tmp.vertices.size() * sizeof(MeshVertex)) ||
			!readSection(tmp.indices.data(), tmp.indices.size() * sizeof(uint16_t)) ||
			!readSection(tmp.legacyIndices.data(), tmp.legacyIndices.size() * sizeof(uint32_t)))
			return fail("烘焙文件数据不完整: " + path);

		// 基本一致性检查
		for (const LodInfo& lod : tmp.lods) {
			if (lod.clusterCount == 0 ||
				static_cast<uint64_t>(lod.firstCluster) + lod.clusterCount > tmp.clustersCull.size())
				return fail("LodInfo 簇区间越界: " + path);
		}
		for (const ClusterDraw& d : tmp.clustersDraw) {
			if (d.indexCount == 0 || d.indexCount % 3 != 0 ||
				d.vertexCount == 0 || d.vertexCount > k_ClusterMaxVertices ||
				static_cast<uint64_t>(d.vertexOffset) + d.vertexCount > tmp.vertices.size() ||
				static_cast<uint64_t>(d.indexOffset) + d.indexCount > tmp.indices.size())
				return fail("ClusterDraw 越界: " + path);
		}
		for (const uint32_t idx : tmp.legacyIndices) {
			if (idx >= tmp.vertices.size())
				return fail("legacy 索引越界: " + path);
		}

		if (sourceHash != nullptr)
			*sourceHash = header.sourceHash;
		out = std::move(tmp);
		return true;
	}

	std::string CookedPathForSource(const std::string& sourcePath)
	{
		std::filesystem::path p(sourcePath);
		const std::string generic = p.generic_string();
		const std::string marker = "/models/";
		const size_t pos = generic.rfind(marker);
		if (pos == std::string::npos)
			return {};
		const std::string root = generic.substr(0, pos + marker.size());
		const std::string rel = generic.substr(pos + marker.size());
		std::filesystem::path relPath(rel);
		relPath.replace_extension(".fmesh");
		return std::filesystem::path(root + "cooked/").append(relPath.generic_string()).generic_string();
	}
}
