#include "LayerField.h"

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <cstdio>
#include <random>

namespace {
	constexpr float k_GroundY        = -2.0f;
	constexpr int   k_GridCells      = 100;     // 100 × 100 = 10,000 个实例
	constexpr float k_GridSpacing    = 2.0f;
	constexpr float k_GroundHalfSize = 100.0f;
	constexpr uint32_t k_NormalMapCount = 500;
	constexpr uint32_t k_SpheresPerMap  = 10;

	const glm::vec3 k_LightDirection = glm::normalize(glm::vec3(0.4f, -1.0f, -0.6f));

	// 初始机位。控制器挂上之后可以自己飞;测量时别动输入,位姿就是这里定的。
	// yaw 0 看向 -z,pitch 为负是向下看。
	// inside:   相机在场中间,一半实例在身后,视锥外比例大。
	// overview: 从场外看全场。
	// corner:   从一角斜看,近处远处置信不同。
	struct CameraView
	{
		glm::vec3 position;
		float     yaw;
		float     pitch;
	};
	const CameraView k_CameraViews[] = {
		{ { 20.0f, 13.0f, 22.0f },  0.0f, -28.0f },
		{ { 0.0f, 5.0f, 0.0f },      0.0f,  -4.8f },
		{ { 0.0f, 30.0f, 130.0f },   0.0f, -13.0f },
		{ { 80.0f, 5.0f, 80.0f },  -45.0f,  -2.5f },
	};
	constexpr size_t k_ActiveView = 0;

	const glm::vec4 k_Palette[] = {
		{ 0.85f, 0.35f, 0.25f, 1.0f },
		{ 0.30f, 0.60f, 0.90f, 1.0f },
		{ 0.90f, 0.80f, 0.30f, 1.0f },
		{ 0.35f, 0.80f, 0.45f, 1.0f },
		{ 0.80f, 0.45f, 0.85f, 1.0f },
		{ 0.90f, 0.90f, 0.90f, 1.0f },
	};

	// 遮挡墙的位置和尺寸。y 让墙坐在地面上。
	struct Wall
	{
		glm::vec3 position;
		glm::vec3 scale;
	};
	const Wall k_Walls[] = {
		{ { -20.0f, k_GroundY + 4.0f,  -15.0f }, { 30.0f,  8.0f, 1.0f } },
		{ {  20.0f, k_GroundY + 4.0f,  -15.0f }, { 30.0f,  8.0f, 1.0f } },
		{ { -20.0f, k_GroundY + 4.0f,  -35.0f }, { 30.0f,  8.0f, 1.0f } },
		{ {  20.0f, k_GroundY + 4.0f,  -35.0f }, { 30.0f,  8.0f, 1.0f } },
		{ {   0.0f, k_GroundY + 5.0f,  -55.0f }, { 60.0f, 10.0f, 1.0f } },
		{ { -40.0f, k_GroundY + 6.0f,  -70.0f }, { 40.0f, 12.0f, 1.0f } },
	};

	// 墙没有旋转,和 cube 的包围圆做 xz 平面上的相交测试。
	bool HitsWall(float x, float z, float radius)
	{
		for (const Wall& wall : k_Walls) {
			if (std::abs(x - wall.position.x) < 0.5f * wall.scale.x + radius &&
				std::abs(z - wall.position.z) < 0.5f * wall.scale.z + radius)
				return true;
		}
		return false;
	}
}

LayerField::LayerField()
	: Layer("fieldLayer"),
	  m_CameraController(1600.0f / 900.0f)
{
	const std::string shaderDir = "Fish/src/Platform/Vulkan/shaders/";
	m_LitShader = Fish::Renderer::CreateShader("Lit", shaderDir + "lit.spv");

	m_WhiteTexture   = Fish::Renderer::CreateTexture2D("Playground/assets/textures/White.png");
	m_CheckerTexture = Fish::Renderer::CreateTexture2D(
		"Playground/assets/textures/Checkerboard.png", true);
	m_NormalTexture  = Fish::Renderer::CreateTexture2D(
		"Playground/assets/textures/TileNormal.png", true, Fish::TextureFormat::RGBA8_UNORM);

	Fish::SceneInstance cubeScene = Fish::ImportScene(
		"Playground/assets/models/cube.obj", m_LitShader);
	if (!cubeScene.instances.empty())
		m_CubeMesh = cubeScene.instances.front().meshId;

	Fish::SceneInstance sphereScene = Fish::ImportScene(
		"Playground/assets/models/sphere.obj", m_LitShader);
	if (!sphereScene.instances.empty())
		m_SphereMesh = sphereScene.instances.front().meshId;

	// 每个球一张不同的法线贴图,10 个球共用一张。
	m_NormalMaps.reserve(k_NormalMapCount);
	for (uint32_t i = 0; i < k_NormalMapCount; ++i) {
		char path[128];
		std::snprintf(path, sizeof(path),
			"Playground/assets/textures/normal_maps/%03u.png", i);
		m_NormalMaps.push_back(Fish::Renderer::CreateTexture2D(
			path, true, Fish::TextureFormat::RGBA8_UNORM));
	}

	// 地面:200 × 200。UV 乘 100,保持和原来的 20 m / 10 UV 一样的贴图密度。
	const Fish::MeshVertex groundVertices[4] = {
		{ { -0.5f, -0.5f, 0.0f }, {   0.0f,   0.0f }, { 0.0f, 0.0f, 1.0f } },
		{ {  0.5f, -0.5f, 0.0f }, { 100.0f,   0.0f }, { 0.0f, 0.0f, 1.0f } },
		{ {  0.5f,  0.5f, 0.0f }, { 100.0f, 100.0f }, { 0.0f, 0.0f, 1.0f } },
		{ { -0.5f,  0.5f, 0.0f }, {   0.0f, 100.0f }, { 0.0f, 0.0f, 1.0f } },
	};
	const uint32_t groundIndices[6] = { 0, 1, 2, 2, 3, 0 };
	m_GroundMesh = Fish::Renderer::CreateMesh(groundVertices, 4, groundIndices, 6);

	m_Instances.reserve(k_GridCells * k_GridCells + 16);

	// 地面先提交,之后是墙和实例。
	m_Instances.push_back(Fish::Instance{
		.meshId      = m_GroundMesh,
		.transform   = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, k_GroundY, 0.0f))
			* glm::rotate(glm::mat4(1.0f), glm::radians(-90.0f), glm::vec3(1.0f, 0.0f, 0.0f))
			* glm::scale(glm::mat4(1.0f), glm::vec3(2.0f * k_GroundHalfSize, 2.0f * k_GroundHalfSize, 1.0f)),
		.color       = glm::vec4(0.35f, 0.35f, 0.35f, 1.0f),
		.textureSlot = m_CheckerTexture->GetBindlessIndex(),
		.samplerSlot = m_CheckerTexture->GetSamplerIndex(),
		.normalmap_slot       = m_NormalTexture->GetBindlessIndex(),
		.normalmapSamplerSlot = m_NormalTexture->GetSamplerIndex(),
		.castsShadow = false,
		.shader      = m_LitShader });

	for (const Wall& wall : k_Walls) {
		m_Instances.push_back(Fish::Instance{
			.meshId      = m_CubeMesh,
			.transform   = glm::translate(glm::mat4(1.0f), wall.position)
				* glm::scale(glm::mat4(1.0f), wall.scale),
			.color       = glm::vec4(0.55f, 0.55f, 0.58f, 1.0f),
			.textureSlot = m_WhiteTexture->GetBindlessIndex(),
			.samplerSlot = m_WhiteTexture->GetSamplerIndex(),
			.shader      = m_LitShader });
	}

	std::mt19937 rng(20261209u);
	std::uniform_real_distribution<float> jitter(-0.5f, 0.5f);
	std::uniform_real_distribution<float> size(0.3f, 0.8f);
	std::uniform_real_distribution<float> yaw(0.0f, 360.0f);

	const float halfCells = 0.5f * static_cast<float>(k_GridCells);
	uint32_t skippedInWalls = 0;
	uint32_t sphereCount = 0;
	uint32_t cubeCount = 0;
	for (int iz = 0; iz < k_GridCells; ++iz) {
		for (int ix = 0; ix < k_GridCells; ++ix) {
			const float x = (static_cast<float>(ix) + 0.5f - halfCells) * k_GridSpacing + jitter(rng);
			const float z = (static_cast<float>(iz) + 0.5f - halfCells) * k_GridSpacing + jitter(rng);
			const float s = size(rng);
			// 0.707 * s 是 cube 在 xz 平面上旋转后的包围圆半径,留一点余量。
			if (HitsWall(x, z, 0.75f * s)) {
				++skippedInWalls;
				continue;
			}

			// 棋盘式交替:一半 cube,一半球。
			const bool isSphere = ((ix + iz) & 1) == 0;

			const glm::mat4 transform =
				glm::translate(glm::mat4(1.0f), glm::vec3(x, k_GroundY + 0.5f * s, z))
				* glm::rotate(glm::mat4(1.0f), glm::radians(yaw(rng)), glm::vec3(0.0f, 1.0f, 0.0f))
				* glm::scale(glm::mat4(1.0f), glm::vec3(s));

			Fish::Instance instance{
				.meshId      = isSphere ? m_SphereMesh : m_CubeMesh,
				.transform   = transform,
				.color       = k_Palette[(ix * 7 + iz * 13) % 6],
				.textureSlot = m_WhiteTexture->GetBindlessIndex(),
				.samplerSlot = m_WhiteTexture->GetSamplerIndex(),
				.shader      = m_LitShader };

			if (isSphere) {
				const uint32_t mapIndex = sphereCount / k_SpheresPerMap;
				instance.normalmap_slot       = m_NormalMaps[mapIndex]->GetBindlessIndex();
				instance.normalmapSamplerSlot = m_NormalMaps[mapIndex]->GetSamplerIndex();
				++sphereCount;
			}
			else {
				++cubeCount;
			}
			m_Instances.push_back(instance);
		}
	}

	m_CameraController.SetPose(k_CameraViews[k_ActiveView].position,
		k_CameraViews[k_ActiveView].yaw, k_CameraViews[k_ActiveView].pitch);
	m_MainCameraId = Fish::Renderer::AddCamera(m_CameraController.GetCamera());
	Fish::Renderer::SetPassCamera(Fish::RenderPass::Main, m_MainCameraId);
	Fish::Renderer::SetLight({ .direction = k_LightDirection });

	FS_CORE_INFO("LayerField: {} instances ({} cubes, {} spheres, {} skipped inside walls, {} normal maps)",
		m_Instances.size(), cubeCount, sphereCount, skippedInWalls, m_NormalMaps.size());
}

void LayerField::OnUpdate(Fish::Timestep ts)
{
	m_CameraController.OnUpdate(ts);

	Fish::Renderer::SetClearColor({ 0.08f, 0.09f, 0.12f, 1.0f });
	for (const Fish::Instance& instance : m_Instances)
		Fish::Renderer::Submit(instance);
}

void LayerField::OnEvent(Fish::Event& e)
{
	m_CameraController.OnEvent(e);
}
