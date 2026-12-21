#pragma once

#include "includings.h"
#include "Renderer/MeshImporter.h"
#include "Core/PerspectiveCameraController.h"

#include <vector>

// HZB 测试场:从 LayerArena 复制;棋子占 1/2/3 格(物理尺寸 x1/x3/x4.5),4:1:1 铺满非墙格。
// 棋盘格地面,9 面横纵交错的墙(4 个封闭房间),外圈围墙。
class LayerArenaPacked : public Fish::Layer
{
public:
	LayerArenaPacked();
	~LayerArenaPacked() override = default;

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

private:
	Fish::Ref<Fish::Shader> m_LitShader;
	std::vector<Fish::Ref<Fish::Texture2D>> m_Textures;
	Fish::MeshId m_Ground = Fish::k_InvalidMeshId;

	Material m_White;     // 墙体和棋子共用白色贴图,棋子靠 color 分红黑
	Material m_Checker;   // 地面棋盘格

	Fish::PerspectiveCameraController m_CameraController;
	Fish::CameraId                    m_MainCameraId = Fish::k_InvalidCameraId;
};
