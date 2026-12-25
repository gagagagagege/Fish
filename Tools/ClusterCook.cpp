// 离线烘焙工具:把源模型 (.obj/.gltf/.glb) 切成 cluster 并写 .fmesh 文件。
// 当前版本只生成 LOD0(几何划分 + 法线锥 + 每簇顶点块/局部索引 + legacy u32 索引);
// LOD 简化链在接入简化器后由同一结构追加。
//
// 用法: ClusterCook <assetsModelsRoot> <cookedOutputRoot>
//   例: ClusterCook Playground/assets/models Playground/assets/models/cooked

#include "Renderer/MeshClustering.h"

#include <meshoptimizer.h>

#include <assimp/Importer.hpp>
#include <assimp/postprocess.h>
#include <assimp/scene.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace {
	bool BuildAiMeshData(const aiMesh& mesh, std::vector<Fish::MeshVertex>& vertices,
		std::vector<uint32_t>& indices)
	{
		if (mesh.mNumVertices == 0 || mesh.mNumFaces == 0)
			return false;
		const bool hasUv = mesh.mTextureCoords[0] != nullptr && mesh.mNumUVComponents[0] >= 2;
		vertices.resize(mesh.mNumVertices);
		for (uint32_t i = 0; i < mesh.mNumVertices; ++i) {
			Fish::MeshVertex& v = vertices[i];
			v.position = glm::vec3(mesh.mVertices[i].x, mesh.mVertices[i].y, mesh.mVertices[i].z);
			v.uv = hasUv ? glm::vec2(mesh.mTextureCoords[0][i].x, mesh.mTextureCoords[0][i].y)
				: glm::vec2(0.0f);
			v.normal = mesh.mNormals
				? glm::vec3(mesh.mNormals[i].x, mesh.mNormals[i].y, mesh.mNormals[i].z)
				: glm::vec3(0.0f, 1.0f, 0.0f);
		}
		indices.clear();
		indices.reserve(static_cast<size_t>(mesh.mNumFaces) * 3);
		for (uint32_t f = 0; f < mesh.mNumFaces; ++f) {
			const aiFace& face = mesh.mFaces[f];
			if (face.mNumIndices != 3)
				return false;
			indices.push_back(face.mIndices[0]);
			indices.push_back(face.mIndices[1]);
			indices.push_back(face.mIndices[2]);
		}
		return !indices.empty();
	}

	std::string LowerExtension(const std::filesystem::path& path)
	{
		std::string ext = path.extension().string();
		for (char& c : ext)
			c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		return ext;
	}
}

int main(int argc, char** argv)
{
	if (argc < 3) {
		std::fprintf(stderr, "usage: ClusterCook <assetsModelsRoot> <cookedOutputRoot>\n");
		return 2;
	}
	const std::filesystem::path sourceRoot = std::filesystem::path(argv[1]);
	const std::filesystem::path outputRoot = std::filesystem::path(argv[2]);
	if (!std::filesystem::exists(sourceRoot)) {
		std::fprintf(stderr, "source root missing: %s\n", sourceRoot.string().c_str());
		return 1;
	}

	size_t baked = 0;
	size_t failed = 0;
	uint64_t totalClusters = 0;
	uint64_t totalVerts = 0;
	uint64_t totalIndices = 0;
	uint64_t totalTris = 0;

	for (const auto& entry : std::filesystem::recursive_directory_iterator(sourceRoot)) {
		if (!entry.is_regular_file())
			continue;
		const std::string ext = LowerExtension(entry.path());
		if (ext != ".obj" && ext != ".gltf" && ext != ".glb")
			continue;
		// 跳过输出目录里可能残留的源文件
		if (entry.path().generic_string().find("/cooked/") != std::string::npos)
			continue;

		Assimp::Importer importer;
		importer.SetPropertyInteger(AI_CONFIG_PP_SBP_REMOVE,
			aiPrimitiveType_POINT | aiPrimitiveType_LINE);
		unsigned int flags = aiProcess_Triangulate | aiProcess_JoinIdenticalVertices |
			aiProcess_GenSmoothNormals | aiProcess_SortByPType | aiProcess_ImproveCacheLocality;
		if (ext == ".gltf" || ext == ".glb")
			flags |= aiProcess_FlipUVs;
		const aiScene* scene = importer.ReadFile(entry.path().string().c_str(), flags);
		if (scene == nullptr || scene->mNumMeshes != 1) {
			std::fprintf(stderr, "skip (scene/mesh count): %s (%s)\n",
				entry.path().generic_string().c_str(),
				scene == nullptr ? importer.GetErrorString() : "mNumMeshes != 1");
			++failed;
			continue;
		}

		std::vector<Fish::MeshVertex> vertices;
		std::vector<uint32_t> indices;
		if (!BuildAiMeshData(*scene->mMeshes[0], vertices, indices)) {
			std::fprintf(stderr, "skip (bad mesh): %s\n", entry.path().generic_string().c_str());
			++failed;
			continue;
		}

		const uint64_t hash = Fish::HashMeshContent(vertices.data(),
			static_cast<uint32_t>(vertices.size()), indices.data(),
			static_cast<uint32_t>(indices.size()));
		Fish::ClusterizedMeshData clustered;
		Fish::AppendClusterLevel(clustered,
			vertices.data(), static_cast<uint32_t>(vertices.size()),
			indices.data(), static_cast<uint32_t>(indices.size()), 0.0f, true);

		// 简化链:4 档(1 / 0.5 / 0.25 / 0.125),只对三角形数 >= 64 的 mesh 生成;
		// 先按位置焊接(OBJ 在 UV/法线缝处会复制顶点,不焊接会被当成边界锁死),
		// 锁边界;误差取 meshopt 返回的相对误差 × 网格尺度 = 世界单位。
		const size_t baseIndices = indices.size();
		if (baseIndices / 3 >= 64) {
			std::vector<float> positions(vertices.size() * 3);
			for (size_t i = 0; i < vertices.size(); ++i) {
				positions[i * 3 + 0] = vertices[i].position.x;
				positions[i * 3 + 1] = vertices[i].position.y;
				positions[i * 3 + 2] = vertices[i].position.z;
			}
			std::vector<uint32_t> remap(vertices.size());
			const size_t uniqueCount = meshopt_generateVertexRemap(remap.data(), indices.data(),
				baseIndices, positions.data(), vertices.size(), sizeof(float) * 3);
			std::vector<float> uniquePos(uniqueCount * 3, 0.0f);
			std::vector<uint32_t> repOriginal(uniqueCount, 0);
			std::vector<uint8_t> repSet(uniqueCount, 0);
			for (size_t i = 0; i < vertices.size(); ++i) {
				const uint32_t u = remap[i];
				if (u >= uniqueCount)
					continue;
				if (!repSet[u]) {
					repSet[u] = 1;
					repOriginal[u] = static_cast<uint32_t>(i);
					uniquePos[u * 3 + 0] = positions[i * 3 + 0];
					uniquePos[u * 3 + 1] = positions[i * 3 + 1];
					uniquePos[u * 3 + 2] = positions[i * 3 + 2];
				}
			}
			std::vector<uint32_t> weldedIndices(baseIndices);
			for (size_t i = 0; i < baseIndices; ++i)
				weldedIndices[i] = remap[indices[i]];

			const float scale = meshopt_simplifyScale(uniquePos.data(), uniqueCount, sizeof(float) * 3);
			const float ratios[] = { 0.5f, 0.25f, 0.125f };
			std::vector<uint32_t> simplified(baseIndices);
			size_t prevCount = baseIndices;
			for (const float ratio : ratios) {
				const size_t target = std::max<size_t>(3, (static_cast<size_t>(baseIndices * ratio) / 3) * 3);
				float resultError = 0.0f;
				const size_t n = meshopt_simplify(simplified.data(), weldedIndices.data(), baseIndices,
					uniquePos.data(), uniqueCount, sizeof(float) * 3,
					target, 1.0f, meshopt_SimplifyLockBorder, &resultError);
				if (n < 3 || (n % 3) != 0 || n >= prevCount)
					continue;

				// 重建顶点属性:按位置焊接会丢掉法线/UV 缝;直接用某个原顶点的旧法线会在
				// 折痕处出现错法线。这里对简化后网格按面法线夹角(>60° 拆开)重新生成
				// 平滑法线,UV 取该位置代表原顶点的 UV。
				struct FaceRef { uint32_t tri; uint8_t corner; glm::vec3 faceNormal; };
				std::vector<std::vector<FaceRef>> incident(uniqueCount);
				for (size_t i = 0; i < n; i += 3) {
					const uint32_t a = simplified[i + 0];
					const uint32_t b = simplified[i + 1];
					const uint32_t c = simplified[i + 2];
					const glm::vec3 pa(uniquePos[a * 3], uniquePos[a * 3 + 1], uniquePos[a * 3 + 2]);
					const glm::vec3 pb(uniquePos[b * 3], uniquePos[b * 3 + 1], uniquePos[b * 3 + 2]);
					const glm::vec3 pc(uniquePos[c * 3], uniquePos[c * 3 + 1], uniquePos[c * 3 + 2]);
					const glm::vec3 fn = glm::cross(pb - pa, pc - pa);
					incident[a].push_back({ static_cast<uint32_t>(i / 3), 0, fn });
					incident[b].push_back({ static_cast<uint32_t>(i / 3), 1, fn });
					incident[c].push_back({ static_cast<uint32_t>(i / 3), 2, fn });
				}
				std::vector<Fish::MeshVertex> lodVerts;
				lodVerts.reserve(n);
				std::vector<uint32_t> lodIndices(n, 0);
				struct Group { glm::vec3 normalSum; std::vector<FaceRef> refs; };
				for (uint32_t u = 0; u < uniqueCount; ++u) {
					if (incident[u].empty())
						continue;
					const Fish::MeshVertex& base = vertices[repOriginal[u]];
					std::vector<Group> groups;
					for (const FaceRef& ref : incident[u]) {
						const float len = glm::length(ref.faceNormal);
						if (len < 1e-12f) {
							// 退化面法线为 0,并入第一组
							if (groups.empty())
								groups.push_back({ glm::vec3(0.0f), {} });
							groups[0].refs.push_back(ref);
							continue;
						}
						const glm::vec3 unit = ref.faceNormal / len;
						bool placed = false;
						for (Group& g : groups) {
							const float gl = glm::length(g.normalSum);
							if (gl > 1e-6f && glm::dot(unit, g.normalSum / gl) >= 0.5f) {
								g.normalSum += unit;
								g.refs.push_back(ref);
								placed = true;
								break;
							}
						}
						if (!placed) {
							Group g;
							g.normalSum = unit;
							g.refs.push_back(ref);
							groups.push_back(std::move(g));
						}
					}
					for (Group& g : groups) {
						const float gl = glm::length(g.normalSum);
						Fish::MeshVertex v = base;
						v.normal = gl > 1e-6f ? g.normalSum / gl : glm::vec3(0.0f, 1.0f, 0.0f);
						const uint32_t newIndex = static_cast<uint32_t>(lodVerts.size());
						lodVerts.push_back(v);
						for (const FaceRef& ref : g.refs)
							lodIndices[ref.tri * 3 + ref.corner] = newIndex;
					}
				}
				Fish::AppendClusterLevel(clustered,
					lodVerts.data(), static_cast<uint32_t>(lodVerts.size()),
					lodIndices.data(), static_cast<uint32_t>(n),
					resultError * scale * 1.05f, false);
				prevCount = n;
			}
		}

		std::filesystem::path rel = std::filesystem::relative(entry.path(), sourceRoot);
		rel.replace_extension(".fmesh");
		const std::filesystem::path outPath = outputRoot / rel;
		std::string error;
		if (!Fish::SaveCookedMesh(outPath.string(), hash, clustered, &error)) {
			std::fprintf(stderr, "write failed: %s: %s\n", outPath.string().c_str(), error.c_str());
			++failed;
			continue;
		}
		++baked;
		totalClusters += clustered.clustersCull.size();
		totalVerts += clustered.vertices.size();
		totalIndices += clustered.indices.size();
		totalTris += indices.size() / 3;
		uint32_t maxClusterVerts = 0;
		for (const Fish::ClusterDraw& d : clustered.clustersDraw)
			maxClusterVerts = std::max(maxClusterVerts, d.vertexCount);
		std::printf("%s: tris=%zu lods=%zu clusters=%zu clusterVerts=%zu legacyIdx=%zu maxClusterVerts=%u",
			rel.generic_string().c_str(), indices.size() / 3, clustered.lods.size(),
			clustered.clustersCull.size(), clustered.vertices.size(),
			clustered.legacyIndices.size(), maxClusterVerts);
		for (const Fish::LodInfo& lod : clustered.lods)
			std::printf(" [tris=%u err=%.4f]", lod.triangleCount, lod.geometricError);
		std::printf("\n");
	}
	std::printf("baked=%zu failed=%zu clusters=%llu clusterVerts=%llu clusterIndices=%llu tris=%llu\n",
		baked, failed, static_cast<unsigned long long>(totalClusters),
		static_cast<unsigned long long>(totalVerts),
		static_cast<unsigned long long>(totalIndices),
		static_cast<unsigned long long>(totalTris));
	return failed == 0 ? 0 : 1;
}
