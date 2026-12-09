#pragma once

#include "includings.h"
#include "Renderer/MeshImporter.h"
#include "Core/PerspectiveCameraController.h"

#include <vector>

// 10,000 实例 + 遮挡墙的测试场。给 GPU-driven 的 A/B 和 HZB 的遮挡样本用,
// 画面不追求好看;demo 场景仍是 Layer3D。
class LayerField : public Fish::Layer
{
public:
	LayerField();
	~LayerField() override = default;

	void OnAttach() override {}
	void OnDetach() override {}
	void OnUpdate(Fish::Timestep ts) override;
	void OnEvent(Fish::Event& e) override;

private:
	Fish::Ref<Fish::Shader>    m_LitShader;
	Fish::Ref<Fish::Texture2D> m_WhiteTexture;
	Fish::Ref<Fish::Texture2D> m_CheckerTexture;
	Fish::Ref<Fish::Texture2D> m_NormalTexture;

	Fish::MeshId m_CubeMesh   = Fish::k_InvalidMeshId;
	Fish::MeshId m_SphereMesh = Fish::k_InvalidMeshId;
	Fish::MeshId m_GroundMesh = Fish::k_InvalidMeshId;

	// 500 张法线贴图,每 10 个球共用一张。
	std::vector<Fish::Ref<Fish::Texture2D>> m_NormalMaps;

	// 构造期建一次(地面 + 墙 + 10k 实例),每帧原样 Submit。
	// 不做任何裁剪或实例复用,这就是 baseline 要测的渲染路径。
	std::vector<Fish::Instance> m_Instances;

	// demo 用这个场景,所以相机是可控的;初始位姿由 k_CameraViews 决定。
	Fish::PerspectiveCameraController m_CameraController;
	Fish::CameraId                    m_MainCameraId = Fish::k_InvalidCameraId;
};
