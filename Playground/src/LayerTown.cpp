#include "LayerTown.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <random>
#include <string>

namespace {
	const glm::vec3 k_LightDirection = glm::normalize(glm::vec3(0.4f, -1.0f, -0.6f));

	const glm::vec4 k_White  = { 1.0f, 1.0f, 1.0f, 1.0f };
	const glm::vec4 k_Cream  = { 1.00f, 1.00f, 0.96f, 1.0f };
	const glm::vec4 k_Ochre  = { 1.00f, 0.84f, 0.62f, 1.0f };
	const glm::vec4 k_Blue   = { 0.78f, 0.88f, 1.00f, 1.0f };
	const glm::vec4 k_Rose   = { 1.00f, 0.84f, 0.80f, 1.0f };
	const glm::vec4 k_Mint   = { 0.84f, 0.96f, 0.86f, 1.0f };

	// 初始机位。yaw 0 看向 -z,负数 pitch 向下。
	struct CameraView
	{
		glm::vec3 position;
		float     yaw;
		float     pitch;
	};
	const CameraView k_CameraViews[] = {
		{ { 14.0f,  2.2f,  18.0f }, -38.0f,  -4.0f },  // 广场,看向喷泉和北侧建筑
		{ {  0.0f,  1.8f,  44.0f },   0.0f,  -2.0f },  // 南街,看向广场和拱门
		{ { 46.0f, 34.0f,  58.0f }, -38.0f, -26.0f },  // 俯视全景
		{ { -9.0f,  2.0f,   9.0f },  45.0f,  -8.0f },  // 市场摊位
	};
	constexpr size_t k_ActiveView = 0;
}

LayerTown::LayerTown()
	: Layer("townLayer"),
	  m_CameraController(1600.0f / 900.0f)
{
	const std::string shaderDir = "Fish/src/Platform/Vulkan/shaders/";
	m_LitShader = Fish::Renderer::CreateShader("Lit", shaderDir + "lit.spv");

	m_Brick   = LoadMaterial("brick",       0.85f, 0.0f);
	m_Plaster = LoadMaterial("plaster",     0.90f, 0.0f);
	m_Stone   = LoadMaterial("stone",       0.78f, 0.0f);
	m_Cobble  = LoadMaterial("cobblestone", 0.82f, 0.0f);
	m_Roof    = LoadMaterial("roof_tile",   0.72f, 0.0f);
	m_Wood    = LoadMaterial("wood",        0.72f, 0.0f);
	m_Metal   = LoadMaterial("metal",       0.36f, 0.88f);
	m_Foliage = LoadMaterial("foliage",     0.90f, 0.0f);
	m_Burlap  = LoadMaterial("burlap",      0.95f, 0.0f);
	m_Cloth   = LoadMaterial("cloth",       0.94f, 0.0f);
	m_Glass   = LoadMaterial("glass",       0.08f, 0.0f, false);
	m_Water   = LoadMaterial("water",       0.06f, 0.0f);
	m_Lamp    = LoadMaterial("lamp",        0.22f, 0.0f, false);
	m_Clay    = LoadMaterial("clay",        0.80f, 0.0f);

	m_GroundMesh         = LoadMesh("ground");
	m_PlazaMesh          = LoadMesh("plaza_slab");
	m_Wall4Mesh          = LoadMesh("wall_4x3");
	m_Wall6Mesh          = LoadMesh("wall_6x3");
	m_WindowFrameMesh    = LoadMesh("window_frame");
	m_WindowPaneMesh     = LoadMesh("window_pane");
	m_DoorMesh           = LoadMesh("door");
	m_Roof8Mesh          = LoadMesh("roof_gable_8x8");
	m_Roof12x8Mesh       = LoadMesh("roof_gable_12x8");
	m_Roof12Mesh         = LoadMesh("roof_gable_12x12");
	m_CityBlockMesh      = LoadMesh("city_block");
	m_BlockBaseMesh      = LoadMesh("block_base");
	m_ColumnMesh         = LoadMesh("column");
	m_ArchMesh           = LoadMesh("arch");
	m_BarrelMesh         = LoadMesh("barrel");
	m_CrateMesh          = LoadMesh("crate");
	m_BenchMesh          = LoadMesh("bench");
	m_LampPostMesh       = LoadMesh("lamp_post");
	m_LampGlassMesh      = LoadMesh("lamp_glass");
	m_TreeTrunkMesh      = LoadMesh("tree_trunk");
	m_TreeCanopyMesh     = LoadMesh("tree_canopy");
	m_StallFrameMesh     = LoadMesh("stall_frame");
	m_StallCanopyMesh    = LoadMesh("stall_canopy");
	m_FountainBasinMesh  = LoadMesh("fountain_basin");
	m_FountainWaterMesh  = LoadMesh("fountain_water");
	m_FountainColumnMesh = LoadMesh("fountain_column");
	m_PlanterMesh        = LoadMesh("planter");
	m_PotMesh            = LoadMesh("pot");
	m_SackMesh           = LoadMesh("sack");
	m_BushMesh           = LoadMesh("bush");

	BuildBuildings();
	BuildProps();

	m_CameraController.SetPose(k_CameraViews[k_ActiveView].position,
		k_CameraViews[k_ActiveView].yaw, k_CameraViews[k_ActiveView].pitch);
	m_MainCameraId = Fish::Renderer::AddCamera(m_CameraController.GetCamera());
	Fish::Renderer::SetPassCamera(Fish::RenderPass::Main, m_MainCameraId);
	Fish::Renderer::SetLight({ .direction = k_LightDirection });
	// 主街区半径约 60 m,远景到 120 m;原来的 0.1/8/24/60 会让远档挤在 60 m 处。
	Fish::Renderer::SetShadowSplits({ 0.1f, 12.0f, 40.0f, 110.0f });

	FS_CORE_INFO("LayerTown: {} instances, {} textures", m_Instances.size(), m_Textures.size());
}

LayerTown::Material LayerTown::LoadMaterial(const char* name, float roughness,
	float metallic, bool hasNormal)
{
	const std::string dir = "Playground/assets/textures/town/";
	Material material;
	material.roughness = roughness;
	material.metallic  = metallic;

	// 颜色贴图走 sRGB;法线是数据,必须 UNORM,否则会被 gamma 解码。
	Fish::Ref<Fish::Texture2D> albedo =
		Fish::Renderer::CreateTexture2D(dir + name + "_albedo.png", true);
	material.albedoSlot  = albedo->GetBindlessIndex();
	material.samplerSlot = albedo->GetSamplerIndex();
	m_Textures.push_back(albedo);

	if (hasNormal) {
		Fish::Ref<Fish::Texture2D> normal = Fish::Renderer::CreateTexture2D(
			dir + name + "_normal.png", true, Fish::TextureFormat::RGBA8_UNORM);
		material.normalSlot        = normal->GetBindlessIndex();
		material.normalSamplerSlot = normal->GetSamplerIndex();
		m_Textures.push_back(normal);
	}
	return material;
}

Fish::MeshId LayerTown::LoadMesh(const char* name)
{
	const std::string path =
		"Playground/assets/models/town/" + std::string(name) + ".obj";
	Fish::SceneInstance scene = Fish::ImportScene(path, m_LitShader);
	if (scene.instances.empty()) {
		FS_CORE_ERROR("LayerTown: 网格导入为空:{}", path);
		return Fish::k_InvalidMeshId;
	}
	return scene.instances.front().meshId;
}

glm::mat4 LayerTown::Place(const glm::vec3& position, float yawDegrees, float scale) const
{
	return Place(position, yawDegrees, glm::vec3(scale));
}

glm::mat4 LayerTown::Place(const glm::vec3& position, float yawDegrees,
	const glm::vec3& scale) const
{
	return glm::translate(glm::mat4(1.0f), position)
		* glm::rotate(glm::mat4(1.0f), glm::radians(yawDegrees), glm::vec3(0.0f, 1.0f, 0.0f))
		* glm::scale(glm::mat4(1.0f), scale);
}

void LayerTown::Add(Fish::MeshId mesh, const glm::mat4& transform,
	const Material& material, const glm::vec4& color, bool castsShadow)
{
	if (mesh == Fish::k_InvalidMeshId)
		return;

	m_Instances.push_back(Fish::Instance{
		.meshId      = mesh,
		.transform   = transform,
		.color       = color,
		.textureSlot = material.albedoSlot,
		.samplerSlot = material.samplerSlot,
		.normalmap_slot       = material.normalSlot,
		.normalmapSamplerSlot = material.normalSamplerSlot,
		.roughness   = material.roughness,
		.metallic    = material.metallic,
		.castsShadow = castsShadow,
		.shader      = m_LitShader });
}

void LayerTown::AddBuilding(const glm::vec3& center, float width, float depth,
	int floors, float yawDegrees, const Material& wall, const glm::vec4& tint)
{
	const float floorH = 3.2f;
	const float wallT  = 0.35f;
	const glm::mat4 base = Place(center, yawDegrees);

	// 墙模块只有 4 m 和 6 m 两种,sideLen 8 用 4 m(2 段),12 用 6 m(2 段)。
	auto addWallRow = [&](float sideLen, float y, bool alongX, float fixedCoord,
		float wallYaw) {
		const bool  useLong = sideLen > 8.5f;
		const Fish::MeshId mesh = useLong ? m_Wall6Mesh : m_Wall4Mesh;
		const float segLen = useLong ? 6.0f : 4.0f;
		const int   count  = std::max(1, static_cast<int>(std::lround(sideLen / segLen)));
		for (int i = 0; i < count; ++i) {
			const float offset = -0.5f * sideLen + segLen * (static_cast<float>(i) + 0.5f);
			const glm::vec3 local = alongX
				? glm::vec3(offset, y, fixedCoord)
				: glm::vec3(fixedCoord, y, offset);
			Add(mesh,
				base * glm::translate(glm::mat4(1.0f), local)
					* glm::rotate(glm::mat4(1.0f), glm::radians(wallYaw), glm::vec3(0, 1, 0)),
				wall, tint);
		}
	};

	for (int f = 0; f < floors; ++f) {
		const float y = static_cast<float>(f) * floorH;
		addWallRow(width, y, true,  depth * 0.5f - wallT * 0.5f,   0.0f);  // +z
		addWallRow(width, y, true, -depth * 0.5f + wallT * 0.5f, 180.0f);  // -z
		addWallRow(depth, y, false, -width * 0.5f + wallT * 0.5f, -90.0f); // -x
		addWallRow(depth, y, false,  width * 0.5f - wallT * 0.5f,  90.0f); // +x
	}

	// 窗户只做正面和左侧:背面贴着别的楼,右侧留给下一栋。
	auto addWindow = [&](const glm::vec3& local, float facadeYaw) {
		const glm::mat4 transform = base
			* glm::translate(glm::mat4(1.0f), local)
			* glm::rotate(glm::mat4(1.0f), glm::radians(facadeYaw), glm::vec3(0, 1, 0));
		Add(m_WindowFrameMesh, transform, m_Wood, glm::vec4(0.92f, 0.92f, 0.92f, 1.0f));
		// 玻璃是贴在墙面的薄板,让它投影只会在窗框里出现一条黑影。
		Add(m_WindowPaneMesh, transform, m_Glass, k_White, false);
	};

	for (int f = 0; f < floors; ++f) {
		const float y = static_cast<float>(f) * floorH + 0.9f;

		const int frontCols = width > 8.5f ? 3 : 2;
		for (int i = 0; i < frontCols; ++i) {
			const float offset = -0.5f * width + width * (static_cast<float>(i) + 0.5f) / frontCols;
			// 一层中间让给门。
			if (f == 0 && std::abs(offset) < 1.0f)
				continue;
			addWindow({ offset, y, depth * 0.5f + 0.06f }, 0.0f);
		}

		const int sideCols = depth > 8.5f ? 3 : 2;
		for (int i = 0; i < sideCols; ++i) {
			const float offset = -0.5f * depth + depth * (static_cast<float>(i) + 0.5f) / sideCols;
			addWindow({ -width * 0.5f - 0.06f, y, offset }, -90.0f);
		}
	}

	Add(m_DoorMesh,
		base * glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, depth * 0.5f + 0.05f)),
		m_Wood, glm::vec4(0.82f, 0.72f, 0.62f, 1.0f));

	Fish::MeshId roofMesh = m_Roof12x8Mesh;
	if (width > 8.5f && depth > 8.5f)
		roofMesh = m_Roof12Mesh;
	else if (width < 8.5f && depth < 8.5f)
		roofMesh = m_Roof8Mesh;

	Add(roofMesh,
		base * glm::translate(glm::mat4(1.0f),
			glm::vec3(0.0f, static_cast<float>(floors) * floorH, 0.0f)),
		m_Roof);
}

void LayerTown::BuildBuildings()
{
	struct Spec
	{
		glm::vec3 center;
		float     width;
		float     depth;
		int       floors;
		float     yaw;
		bool      brick;
		glm::vec4 tint;
	};

	// 广场四周的 8 栋:正面朝向广场,宽度沿街 12 m,进深 8 m。
	// 四条街的 16 栋:沿街排布,正面朝向街道。
	const Spec specs[] = {
		// 广场北侧,面向 +z
		{ { -18.0f, 0.0f, -22.0f }, 12.0f, 8.0f, 2, 180.0f, false, k_Cream },
		{ {  18.0f, 0.0f, -22.0f }, 12.0f, 8.0f, 2, 180.0f, true,  k_White },
		// 广场南侧,面向 -z
		{ { -18.0f, 0.0f,  22.0f }, 12.0f, 8.0f, 2,   0.0f, true,  k_White },
		{ {  18.0f, 0.0f,  22.0f }, 12.0f, 8.0f, 2,   0.0f, false, k_Blue  },
		// 广场东侧,面向 -x
		{ {  22.0f, 0.0f, -18.0f }, 12.0f, 8.0f, 2, -90.0f, false, k_Ochre },
		{ {  22.0f, 0.0f,  18.0f }, 12.0f, 8.0f, 2, -90.0f, true,  k_White },
		// 广场西侧,面向 +x
		{ { -22.0f, 0.0f, -18.0f }, 12.0f, 8.0f, 2,  90.0f, true,  k_White },
		{ { -22.0f, 0.0f,  18.0f }, 12.0f, 8.0f, 2,  90.0f, false, k_Rose  },

		// 北街两侧
		{ {  18.0f, 0.0f, -40.0f }, 12.0f, 8.0f, 2, -90.0f, false, k_Mint  },
		{ { -18.0f, 0.0f, -40.0f }, 12.0f, 8.0f, 3,  90.0f, true,  k_White },
		{ {  18.0f, 0.0f, -56.0f }, 12.0f, 8.0f, 3, -90.0f, true,  k_White },
		{ { -18.0f, 0.0f, -56.0f }, 12.0f, 8.0f, 2,  90.0f, false, k_Ochre },
		// 南街两侧
		{ {  18.0f, 0.0f,  40.0f }, 12.0f, 8.0f, 3, -90.0f, false, k_Cream },
		{ { -18.0f, 0.0f,  40.0f }, 12.0f, 8.0f, 2,  90.0f, true,  k_White },
		{ {  18.0f, 0.0f,  56.0f }, 12.0f, 8.0f, 2, -90.0f, true,  k_White },
		{ { -18.0f, 0.0f,  56.0f }, 12.0f, 8.0f, 3,  90.0f, false, k_Blue  },
		// 东街两侧
		{ {  40.0f, 0.0f, -18.0f }, 12.0f, 8.0f, 2, 180.0f, false, k_Ochre },
		{ {  40.0f, 0.0f,  18.0f }, 12.0f, 8.0f, 3,   0.0f, true,  k_White },
		{ {  56.0f, 0.0f, -18.0f }, 12.0f, 8.0f, 3, 180.0f, true,  k_White },
		{ {  56.0f, 0.0f,  18.0f }, 12.0f, 8.0f, 2,   0.0f, false, k_Mint  },
		// 西街两侧
		{ { -40.0f, 0.0f, -18.0f }, 12.0f, 8.0f, 3, 180.0f, false, k_Rose  },
		{ { -40.0f, 0.0f,  18.0f }, 12.0f, 8.0f, 2,   0.0f, true,  k_White },
		{ { -56.0f, 0.0f, -18.0f }, 12.0f, 8.0f, 2, 180.0f, true,  k_White },
		{ { -56.0f, 0.0f,  18.0f }, 12.0f, 8.0f, 3,   0.0f, false, k_Cream },
	};

	for (const Spec& spec : specs) {
		const Material& wall = spec.brick ? m_Brick : m_Plaster;
		AddBuilding(spec.center, spec.width, spec.depth, spec.floors, spec.yaw,
			wall, spec.tint);
	}
}

void LayerTown::BuildProps()
{
	std::mt19937 rng(20261211u);
	std::uniform_real_distribution<float> unit(0.0f, 1.0f);

	// 地面和广场铺装。广场比地面高 2 cm,避免共面。
	Add(m_GroundMesh, glm::mat4(1.0f), m_Cobble, k_White, false);
	Add(m_PlazaMesh,  glm::mat4(1.0f), m_Stone, glm::vec4(0.88f, 0.86f, 0.82f, 1.0f), false);

	// 喷泉
	Add(m_FountainBasinMesh,  Place({ 0.0f, 0.02f, 0.0f }, 0.0f), m_Stone, k_White);
	Add(m_FountainColumnMesh, Place({ 0.0f, 0.02f, 0.0f }, 0.0f), m_Stone, k_White);
	Add(m_FountainWaterMesh,  Place({ 0.0f, 0.55f, 0.0f }, 0.0f), m_Water,
		glm::vec4(0.80f, 0.95f, 1.00f, 1.0f), false);

	// 四条街的入口各一座拱门:两根柱子 + 半圆拱。拱的起拱线高 3.2 m。
	auto addArch = [&](const glm::vec3& center, float yaw) {
		const glm::mat4 base = Place(center, yaw);
		for (float x : { -1.8f, 1.8f }) {
			Add(m_ColumnMesh, base * glm::translate(glm::mat4(1.0f),
				glm::vec3(x, 0.02f, 0.0f)), m_Stone, k_White);
		}
		Add(m_ArchMesh, base * glm::translate(glm::mat4(1.0f),
			glm::vec3(0.0f, 3.22f, 0.0f)), m_Stone, k_White);
	};
	addArch({ 0.0f, 0.0f, -30.0f }, 0.0f);
	addArch({ 0.0f, 0.0f,  30.0f }, 0.0f);
	addArch({ 30.0f, 0.0f,  0.0f }, 90.0f);
	addArch({ -30.0f, 0.0f, 0.0f }, 90.0f);

	// 市场的四个摊位,朝向喷泉。
	const glm::vec2 stallPositions[] = {
		{ -7.0f, -7.0f }, { 7.0f, -7.0f }, { -7.0f, 7.0f }, { 7.0f, 7.0f },
	};
	for (const glm::vec2& p : stallPositions) {
		const float yaw = glm::degrees(std::atan2(-p.x, -p.y));
		const glm::mat4 base = Place({ p.x, 0.02f, p.y }, yaw);
		Add(m_StallFrameMesh,  base, m_Wood, glm::vec4(0.90f, 0.82f, 0.72f, 1.0f));
		Add(m_StallCanopyMesh, base, m_Cloth, k_White);

		// 摊位前的货:两个木箱、一个陶罐、一个麻袋。
		for (int i = 0; i < 2; ++i) {
			const float ox = (i == 0 ? -1.0f : 1.05f) + unit(rng) * 0.2f;
			const float oz = 1.15f + unit(rng) * 0.3f;
			Add(m_CrateMesh,
				base * Place({ ox, 0.0f, oz }, unit(rng) * 360.0f),
				m_Wood, glm::vec4(0.88f, 0.78f, 0.66f, 1.0f));
		}
		Add(m_PotMesh, base * Place({ -1.55f, 0.0f, 0.55f }, unit(rng) * 360.0f),
			m_Clay, k_White);
		Add(m_SackMesh, base * Place({ 1.65f, 0.0f, 0.45f }, unit(rng) * 360.0f),
			m_Burlap, k_White);
	}

	// 路灯:广场四角 + 沿街。灯罩不投影。
	auto addLamp = [&](float x, float z) {
		const glm::mat4 transform = Place({ x, 0.02f, z }, 0.0f);
		Add(m_LampPostMesh, transform, m_Metal);
		Add(m_LampGlassMesh, transform, m_Lamp, glm::vec4(1.0f, 0.92f, 0.72f, 1.0f), false);
	};
	for (float x : { -10.0f, 10.0f })
		for (float z : { -10.0f, 10.0f })
			addLamp(x, z);
	for (float x : { -6.0f, 6.0f })
		for (float z : { -34.0f, -50.0f, 34.0f, 50.0f })
			addLamp(x, z);
	for (float x : { -34.0f, -50.0f, 34.0f, 50.0f })
		for (float z : { -6.0f, 6.0f })
			addLamp(x, z);

	// 树:广场一圈 8 棵,四条街再各 2 棵。
	auto addTree = [&](const glm::vec3& position, float scale) {
		const glm::mat4 transform = Place(position, unit(rng) * 360.0f, scale);
		Add(m_TreeTrunkMesh, transform, m_Wood, glm::vec4(0.62f, 0.48f, 0.34f, 1.0f));
		Add(m_TreeCanopyMesh, transform, m_Foliage, glm::vec4(0.88f, 1.0f, 0.84f, 1.0f));
	};
	for (int i = 0; i < 8; ++i) {
		const float angle = glm::radians(22.5f + 45.0f * static_cast<float>(i));
		addTree({ 13.5f * std::cos(angle), 0.02f, 13.5f * std::sin(angle) },
			0.90f + unit(rng) * 0.30f);
	}
	for (float x : { -10.0f, 10.0f })
		for (float z : { -26.0f, 26.0f })
			addTree({ x, 0.02f, z }, 0.85f + unit(rng) * 0.25f);
	for (float x : { -26.0f, 26.0f })
		for (float z : { -10.0f, 10.0f })
			addTree({ x, 0.02f, z }, 0.85f + unit(rng) * 0.25f);

	// 花箱 + 灌木。花箱顶到 0.64 m,灌木底面从这里开始。
	auto addPlanter = [&](float x, float z) {
		const glm::mat4 transform = Place({ x, 0.02f, z }, unit(rng) * 360.0f);
		Add(m_PlanterMesh, transform, m_Stone, glm::vec4(0.86f, 0.84f, 0.80f, 1.0f));
		Add(m_BushMesh, Place({ x, 0.66f, z }, unit(rng) * 360.0f),
			m_Foliage, glm::vec4(0.88f, 1.0f, 0.84f, 1.0f));
	};
	for (int i = 0; i < 8; ++i) {
		const float angle = glm::radians(22.5f + 45.0f * static_cast<float>(i));
		addPlanter(16.0f * std::cos(angle), 16.0f * std::sin(angle));
	}
	for (float x : { -13.0f, 13.0f })
		for (float z : { -22.0f, 22.0f })
			addPlanter(x, z);
	for (float x : { -22.0f, 22.0f })
		for (float z : { -13.0f, 13.0f })
			addPlanter(x, z);

	// 长椅一圈,朝向喷泉。
	for (int i = 0; i < 8; ++i) {
		const float angle = glm::radians(45.0f * static_cast<float>(i));
		const float x = 10.5f * std::cos(angle);
		const float z = 10.5f * std::sin(angle);
		const float yaw = glm::degrees(std::atan2(-x, -z));
		Add(m_BenchMesh, Place({ x, 0.02f, z }, yaw), m_Wood,
			glm::vec4(0.88f, 0.78f, 0.66f, 1.0f));
	}

	// 散货堆在摊位和广场边缘,不撒到广场中央。
	const glm::vec2 k_ClutterCenters[] = {
		{ -7.0f, -7.0f }, { 7.0f, -7.0f }, { -7.0f, 7.0f }, { 7.0f, 7.0f },
		{ -13.0f, -4.0f }, { 13.0f, -4.0f }, { -13.0f, 4.0f }, { 13.0f, 4.0f },
		{ -4.0f, -13.0f }, { 4.0f, -13.0f }, { -4.0f, 13.0f }, { 4.0f, 13.0f },
	};
	for (int i = 0; i < 72; ++i) {
		const glm::vec2& center = k_ClutterCenters[i % 12];
		const float angle  = unit(rng) * 6.2831853f;
		const float radius = 1.6f + unit(rng) * 2.2f;
		const float x = center.x + radius * std::cos(angle);
		const float z = center.y + radius * std::sin(angle);
		const float yaw = unit(rng) * 360.0f;
		const float scale = 0.75f + unit(rng) * 0.30f;
		const glm::mat4 transform = Place({ x, 0.02f, z }, yaw, scale);

		switch (i % 3) {
		case 0:
			Add(m_BarrelMesh, transform, m_Wood, glm::vec4(0.86f, 0.74f, 0.60f, 1.0f));
			break;
		case 1:
			Add(m_CrateMesh, transform, m_Wood, glm::vec4(0.90f, 0.80f, 0.68f, 1.0f));
			break;
		default:
			Add(m_PotMesh, transform, m_Clay, k_White);
			break;
		}
	}

	// 麻袋单独放,数量少一些,集中在四个摊位边上。
	for (int i = 0; i < 10; ++i) {
		const glm::vec2& center = k_ClutterCenters[i % 4];
		const float angle  = unit(rng) * 6.2831853f;
		const float radius = 1.5f + unit(rng) * 1.8f;
		Add(m_SackMesh,
			Place({ center.x + radius * std::cos(angle), 0.02f,
				center.y + radius * std::sin(angle) },
				unit(rng) * 360.0f, 0.85f + unit(rng) * 0.25f),
			m_Burlap, k_White);
	}

	// 远景街区,只用来撑天际线和遮挡。两圈:近圈 68-84 m,远圈 92-120 m。
	// 石基座让体块和地面有接触,不然俯视时像悬空。
	const glm::vec4 k_FarTints[] = { k_Cream, k_Ochre, k_Blue, k_Rose, k_Mint, k_White };
	for (int i = 0; i < 44; ++i) {
		const bool nearRing = i >= 24;
		const int  ringIndex = nearRing ? i - 24 : i;
		const int  ringCount = nearRing ? 20 : 24;
		const float angle  = 6.2831853f * static_cast<float>(ringIndex) / ringCount
			+ unit(rng) * 0.08f;
		const float radius = nearRing
			? 68.0f + unit(rng) * 16.0f
			: 92.0f + unit(rng) * 28.0f;
		const float scale = nearRing
			? 0.80f + unit(rng) * 0.40f
			: 0.90f + unit(rng) * 0.70f;
		const bool brick = (i % 3) == 0;
		const glm::mat4 transform =
			Place({ radius * std::cos(angle), 0.0f, radius * std::sin(angle) },
				unit(rng) * 360.0f, scale);
		Add(m_BlockBaseMesh, transform, m_Stone, glm::vec4(0.80f, 0.78f, 0.74f, 1.0f));
		Add(m_CityBlockMesh, transform,
			brick ? m_Brick : m_Plaster, k_FarTints[i % 6]);
	}
}

void LayerTown::OnUpdate(Fish::Timestep ts)
{
	m_CameraController.OnUpdate(ts);

	Fish::Renderer::SetClearColor({ 0.10f, 0.12f, 0.16f, 1.0f });
	for (const Fish::Instance& instance : m_Instances)
		Fish::Renderer::Submit(instance);
	Fish::Renderer::EndScene();
}

void LayerTown::OnEvent(Fish::Event& e)
{
	m_CameraController.OnEvent(e);
}
