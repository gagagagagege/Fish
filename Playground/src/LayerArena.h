#pragma once

#include "includings.h"
#include "Renderer/MeshImporter.h"
#include "Core/PerspectiveCameraController.h"

#include <vector>

// 1 万实例的剔除/优化测试场:50 种程序生成的棋子,网格 AABB 差异大。
// 棋盘格地面,9 面横纵交错的墙(4 个封闭房间),外圈围墙。
class LayerArena : public Fish::Layer
{
public:
	LayerArena();
	~LayerArena() override = default;

	void OnAttach() override {}
	void OnDetach() override {}
	void OnUpdate(Fish::Timestep ts) override;
	void OnEvent(Fish::Event& e) override;

private:
	struct Material
	{
		uint32_t albedoSlot        = 0;
		uint32_t samplerSlot       = 0;
		uint32_t normalSlot        = Fish::k_InvalidTextureSlot;
		uint32_t normalSamplerSlot = Fish::k_InvalidTextureSlot;
		float    roughness         = 0.5f;
		float    metallic          = 0.0f;
	};

	Fish::MeshId LoadMesh(const char* dir, const char* name);
	Fish::MeshId LoadSimpleMesh(const char* name);

	glm::mat4 Place(const glm::vec3& position, float yawDegrees, float scale) const;
	void Add(Fish::MeshId mesh, const glm::mat4& transform, const Material& material,
		const glm::vec4& color, bool castsShadow = true,
		const glm::vec3& emissive = glm::vec3(0.0f));

	void BuildArena();
	void BuildCameraPath();
	void UpdateCameraPath(float dt);
	glm::vec3 EvaluateCameraPosition(float distance) const;

private:
	Fish::Ref<Fish::Shader> m_LitShader;
	std::vector<Fish::Ref<Fish::Texture2D>> m_Textures;
	Fish::MeshId m_Ground = Fish::k_InvalidMeshId;

	Material m_White;     // 墙体和棋子共用白色贴图,棋子靠 color 分红黑
	Material m_Checker;   // 地面棋盘格

	Fish::PerspectiveCameraController m_CameraController;
	Fish::CameraId                    m_MainCameraId = Fish::k_InvalidCameraId;

	// 相机自动巡游(沿外墙内侧绕圈,始终看向地图中心)。
	bool                     m_CameraMotion = true;
	float                    m_CameraSpeed  = 15.0f;   // m/s(与手动飞行相机 k_MoveSpeed 一致)
	float                    m_PathTime     = 0.0f;
	float                    m_MinPieceHeight = 2.0f;   // 世界空间,最小棋子的高度
	std::vector<glm::vec2>   m_PathSamples;             // 闭合路径采样点 (x,z)
	std::vector<float>       m_PathCumulative;          // 累计弧长
	float                    m_PathLength = 0.0f;
};
