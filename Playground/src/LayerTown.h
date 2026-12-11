#pragma once

#include "includings.h"
#include "Renderer/MeshImporter.h"
#include "Core/PerspectiveCameraController.h"

#include <vector>

// 街区场景:广场 + 四条街,建筑由墙/窗/门/屋顶模块拼,道具由木桶/木箱/摊位/
// 路灯/树/喷泉等模块拼。和 LayerField 的两种网格不同,这里网格种类多、贴图多,
// 每类实例数量不等,是更接近实际项目的剔除/合批样本。
class LayerTown : public Fish::Layer
{
public:
	LayerTown();
	~LayerTown() override = default;

	void OnAttach() override {}
	void OnDetach() override {}
	void OnUpdate(Fish::Timestep ts) override;
	void OnEvent(Fish::Event& e) override;

private:
	// 一组贴图 + 材质参数。贴图对象由 m_Textures 持有,这里只留槽位。
	struct Material
	{
		uint32_t albedoSlot       = 0;
		uint32_t samplerSlot      = 0;
		uint32_t normalSlot       = Fish::k_InvalidTextureSlot;
		uint32_t normalSamplerSlot = Fish::k_InvalidTextureSlot;
		float    roughness        = 0.5f;
		float    metallic         = 0.0f;
	};

	Material LoadMaterial(const char* name, float roughness, float metallic,
		bool hasNormal = true);
	Fish::MeshId LoadMesh(const char* name);

	glm::mat4 Place(const glm::vec3& position, float yawDegrees, float scale = 1.0f) const;
	glm::mat4 Place(const glm::vec3& position, float yawDegrees, const glm::vec3& scale) const;

	void Add(Fish::MeshId mesh, const glm::mat4& transform, const Material& material,
		const glm::vec4& color = glm::vec4(1.0f), bool castsShadow = true);

	void BuildBuildings();
	void AddBuilding(const glm::vec3& center, float width, float depth, int floors,
		float yawDegrees, const Material& wall, const glm::vec4& tint);
	void BuildProps();

private:
	Fish::Ref<Fish::Shader> m_LitShader;

	// 贴图必须活到最后一帧;Instance 里只有槽位号。
	std::vector<Fish::Ref<Fish::Texture2D>> m_Textures;

	// 构造期建一次(地面 + 建筑 + 道具),每帧原样 Submit。
	std::vector<Fish::Instance> m_Instances;

	// 网格模块
	Fish::MeshId m_GroundMesh          = Fish::k_InvalidMeshId;
	Fish::MeshId m_PlazaMesh           = Fish::k_InvalidMeshId;
	Fish::MeshId m_Wall4Mesh           = Fish::k_InvalidMeshId;
	Fish::MeshId m_Wall6Mesh           = Fish::k_InvalidMeshId;
	Fish::MeshId m_WindowFrameMesh     = Fish::k_InvalidMeshId;
	Fish::MeshId m_WindowPaneMesh      = Fish::k_InvalidMeshId;
	Fish::MeshId m_DoorMesh            = Fish::k_InvalidMeshId;
	Fish::MeshId m_Roof8Mesh           = Fish::k_InvalidMeshId;
	Fish::MeshId m_Roof12x8Mesh        = Fish::k_InvalidMeshId;
	Fish::MeshId m_Roof12Mesh          = Fish::k_InvalidMeshId;
	Fish::MeshId m_CityBlockMesh       = Fish::k_InvalidMeshId;
	Fish::MeshId m_BlockBaseMesh       = Fish::k_InvalidMeshId;
	Fish::MeshId m_ColumnMesh          = Fish::k_InvalidMeshId;
	Fish::MeshId m_ArchMesh            = Fish::k_InvalidMeshId;
	Fish::MeshId m_BarrelMesh          = Fish::k_InvalidMeshId;
	Fish::MeshId m_CrateMesh           = Fish::k_InvalidMeshId;
	Fish::MeshId m_BenchMesh           = Fish::k_InvalidMeshId;
	Fish::MeshId m_LampPostMesh        = Fish::k_InvalidMeshId;
	Fish::MeshId m_LampGlassMesh       = Fish::k_InvalidMeshId;
	Fish::MeshId m_TreeTrunkMesh       = Fish::k_InvalidMeshId;
	Fish::MeshId m_TreeCanopyMesh      = Fish::k_InvalidMeshId;
	Fish::MeshId m_StallFrameMesh      = Fish::k_InvalidMeshId;
	Fish::MeshId m_StallCanopyMesh     = Fish::k_InvalidMeshId;
	Fish::MeshId m_FountainBasinMesh   = Fish::k_InvalidMeshId;
	Fish::MeshId m_FountainWaterMesh   = Fish::k_InvalidMeshId;
	Fish::MeshId m_FountainColumnMesh  = Fish::k_InvalidMeshId;
	Fish::MeshId m_PlanterMesh         = Fish::k_InvalidMeshId;
	Fish::MeshId m_PotMesh             = Fish::k_InvalidMeshId;
	Fish::MeshId m_SackMesh            = Fish::k_InvalidMeshId;
	Fish::MeshId m_BushMesh            = Fish::k_InvalidMeshId;

	// 材质
	Material m_Brick;
	Material m_Plaster;
	Material m_Stone;
	Material m_Cobble;
	Material m_Roof;
	Material m_Wood;
	Material m_Metal;
	Material m_Foliage;
	Material m_Burlap;
	Material m_Cloth;
	Material m_Glass;
	Material m_Water;
	Material m_Lamp;
	Material m_Clay;

	Fish::PerspectiveCameraController m_CameraController;
	Fish::CameraId                    m_MainCameraId = Fish::k_InvalidCameraId;
};
