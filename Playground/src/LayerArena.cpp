#include "LayerArena.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <random>
#include <string>

namespace {
	constexpr float k_GroundY    = -2.0f;
	constexpr int   k_GridCols   = 115;    // 115 x 116 = 13,340 格
	constexpr int   k_GridRows   = 116;
	constexpr float k_GridStep   = 3.9f;   // 一格 3.9m
	constexpr int   k_GroundCols = k_GridCols + 4;   // 两侧各留 2 格边
	constexpr int   k_GroundRows = k_GridRows + 4;
	constexpr float k_GroundHalfX = k_GroundCols * k_GridStep * 0.5f;
	constexpr float k_GroundHalfZ = k_GroundRows * k_GridStep * 0.5f;
	constexpr int   k_CheckerSquares = 8;  // Checkerboard.png 每边 8 格

	// 与水平面约 40 度。
	const glm::vec3 k_LightDirection = glm::normalize(glm::vec3(0.7f, -0.722f, -0.5f));

	const glm::vec4 k_WhitePiece = { 0.95f, 0.95f, 0.93f, 1.0f };
	const glm::vec4 k_BlackPiece = { 0.05f, 0.05f, 0.07f, 1.0f };
}

LayerArena::LayerArena()
	: Layer("arenaLayer"),
	  m_CameraController(1600.0f / 900.0f)
{
	const std::string shaderDir = "Fish/src/Platform/Vulkan/shaders/";
	m_LitShader = Fish::Renderer::CreateShader("Lit", shaderDir + "lit.spv");

	{
		Fish::Ref<Fish::Texture2D> white =
			Fish::Renderer::CreateTexture2D("Playground/assets/textures/White.png");
		m_White.albedoSlot  = white->GetBindlessIndex();
		m_White.samplerSlot = white->GetSamplerIndex();
		m_White.roughness   = 0.45f;
		m_White.metallic    = 0.0f;
		m_Textures.push_back(white);
	}
	{
		Fish::Ref<Fish::Texture2D> checker = Fish::Renderer::CreateTexture2D(
			"Playground/assets/textures/Checkerboard.png", true);
		m_Checker.albedoSlot  = checker->GetBindlessIndex();
		m_Checker.samplerSlot = checker->GetSamplerIndex();
		m_Checker.roughness   = 0.75f;
		m_Checker.metallic    = 0.0f;
		m_Textures.push_back(checker);
	}

	BuildArena();
	BuildCameraPath();

	// 相机自动巡游默认开启;FS_ARENA_MOTION=0 或 FS_ARENA_POSE 可固定相机。
	m_CameraMotion = false;
	if (const char* motionEnv = std::getenv("FS_ARENA_MOTION")) {
		m_CameraMotion = (std::strcmp(motionEnv, "0") != 0);
	}
	if (const char* speedEnv = std::getenv("FS_ARENA_CAM_SPEED")) {
		m_CameraSpeed = std::strtof(speedEnv, nullptr);
		if (!(m_CameraSpeed > 0.0f))
			m_CameraSpeed = 15.0f;
	}
	if (m_CameraMotion) {
		const glm::vec3 start = EvaluateCameraPosition(0.0f);
		const glm::vec3 dir = glm::normalize(glm::vec3(0.0f) - start);
		const float yaw = glm::degrees(std::atan2(dir.x, -dir.z));
		const float pitch = glm::degrees(std::asin(std::clamp(dir.y, -1.0f, 1.0f)));
		m_CameraController.SetPose(start, yaw, pitch);
	}
	else {
		m_CameraController.SetPose({ 40.0f, 26.0f, 44.0f }, 0.0f, -28.0f);
		// 诊断测试用:FS_ARENA_POSE="x,y,z,yaw,pitch" 覆盖默认相机位姿。
		if (const char* pose = std::getenv("FS_ARENA_POSE")) {
			float x = 0.0f, y = 0.0f, z = 0.0f, yaw = 0.0f, pitch = 0.0f;
			if (std::sscanf(pose, "%f,%f,%f,%f,%f", &x, &y, &z, &yaw, &pitch) == 5)
				m_CameraController.SetPose({ x, y, z }, yaw, pitch);
		}
	}
	if (std::getenv("FS_ARENA_POSE") && std::getenv("FS_ARENA_MOTION") == nullptr)
		m_CameraMotion = false;
	m_MainCameraId = Fish::Renderer::AddCamera(m_CameraController.GetCamera());
	Fish::Renderer::SetPassCamera(Fish::RenderPass::Main, m_MainCameraId);
	Fish::Renderer::SetLight({ .direction = k_LightDirection, .color = glm::vec3(0.35f) });
	Fish::Renderer::SetShadowSplits({ 0.1f, 30.0f, 110.0f, 320.0f });
	// 四盏淡黄色点光,放在北隔断/西隔断与外围墙、屋顶相交的四个角内侧。
	// 球半径 0.8 m,圆心从三个相交面各退 0.8 m,让球体贴着墙角和顶底。
	const glm::vec3 paleYellow(900.0f, 840.0f, 675.0f);
	Fish::Renderer::SetPointLights({
		{ .position = { -230.25f, 22.4f,  -0.80f }, .color = paleYellow, .radius = 70.0f },
		{ .position = { -230.25f, 22.4f,   4.70f }, .color = paleYellow, .radius = 70.0f },
		{ .position = { -150.95f, 22.4f, -232.20f }, .color = paleYellow, .radius = 70.0f },
		{ .position = { -145.45f, 22.4f, -232.20f }, .color = paleYellow, .radius = 70.0f }
	});
}

Fish::MeshId LayerArena::LoadMesh(const char* dir, const char* name)
{
	const std::string path =
		"Playground/assets/models/" + std::string(dir) + "/" + std::string(name) + ".obj";
	Fish::SceneInstance scene = Fish::ImportScene(path, m_LitShader);
	if (scene.instances.empty()) {
		FS_CORE_ERROR("LayerArena: 网格导入为空:{}", path);
		return Fish::k_InvalidMeshId;
	}
	return scene.instances.front().meshId;
}

Fish::MeshId LayerArena::LoadSimpleMesh(const char* name)
{
	const std::string path = "Playground/assets/models/" + std::string(name) + ".obj";
	Fish::SceneInstance scene = Fish::ImportScene(path, m_LitShader);
	if (scene.instances.empty())
		return Fish::k_InvalidMeshId;
	return scene.instances.front().meshId;
}

glm::mat4 LayerArena::Place(const glm::vec3& position, float yawDegrees, float scale) const
{
	return glm::translate(glm::mat4(1.0f), position)
		* glm::rotate(glm::mat4(1.0f), glm::radians(yawDegrees), glm::vec3(0.0f, 1.0f, 0.0f))
		* glm::scale(glm::mat4(1.0f), glm::vec3(scale));
}

void LayerArena::Add(Fish::MeshId mesh, const glm::mat4& transform,
	const Material& material, const glm::vec4& color, bool castsShadow,
	const glm::vec3& emissive)
{
	if (mesh == Fish::k_InvalidMeshId)
		return;

	Fish::Renderer::SubmitStatic(Fish::Instance{
		.meshId      = mesh,
		.transform   = transform,
		.color       = color,
		.textureSlot = material.albedoSlot,
		.samplerSlot = material.samplerSlot,
		.normalmap_slot       = material.normalSlot,
		.normalmapSamplerSlot = material.normalSamplerSlot,
		.roughness   = material.roughness,
		.metallic    = material.metallic,
		.emissive    = emissive,
		.castsShadow = castsShadow,
		.shader      = m_LitShader });
}

void LayerArena::BuildArena()
{
	const Fish::MeshId cube = LoadSimpleMesh("cube");
	const Fish::MeshId sphere = LoadSimpleMesh("sphere");

	// 50 个棋子 mesh。每个实例按局部 AABB 最长边归一到 2.0 - 2.52m。
	struct Entry
	{
		Fish::MeshId    mesh;
		float           baseSize;
		float           height;
	};
	std::vector<Entry> chess;
	chess.reserve(50);

	auto meshSize = [](Fish::MeshId mesh) {
		glm::vec3 mn(0.0f), mx(0.0f);
		if (!Fish::Renderer::GetMeshBounds(mesh, mn, mx))
			return 1.0f;
		const glm::vec3 e = mx - mn;
		return std::max({ e.x, e.y, e.z });
	};

	for (int i = 0; i < 50; ++i) {
		char name[32];
		std::snprintf(name, sizeof(name), "chess_%02d", i);
		const Fish::MeshId mesh = LoadMesh("chess_hq", name);
		if (mesh != Fish::k_InvalidMeshId) {
			glm::vec3 mn(0.0f), mx(0.0f);
			Fish::Renderer::GetMeshBounds(mesh, mn, mx);
			chess.push_back({ mesh, meshSize(mesh), mx.y - mn.y });
		}
	}

	// 地面:一格棋盘格 = 一个实例格。棋盘贴图每边 8 格。
	const float uMax = static_cast<float>(k_GroundCols) / k_CheckerSquares;
	const float vMax = static_cast<float>(k_GroundRows) / k_CheckerSquares;
	const Fish::MeshVertex groundVertices[4] = {
		{ { -0.5f, -0.5f, 0.0f }, {   0.0f,   0.0f }, { 0.0f, 0.0f, 1.0f } },
		{ {  0.5f, -0.5f, 0.0f }, {   uMax,   0.0f }, { 0.0f, 0.0f, 1.0f } },
		{ {  0.5f,  0.5f, 0.0f }, {   uMax,   vMax }, { 0.0f, 0.0f, 1.0f } },
		{ { -0.5f,  0.5f, 0.0f }, {   0.0f,   vMax }, { 0.0f, 0.0f, 1.0f } },
	};
	const uint32_t groundIndices[6] = { 0, 1, 2, 2, 3, 0 };
	m_Ground = Fish::Renderer::CreateMesh(groundVertices, 4, groundIndices, 6);
	Add(m_Ground,
		glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, k_GroundY, 0.0f))
		* glm::rotate(glm::mat4(1.0f), glm::radians(-90.0f), glm::vec3(1.0f, 0.0f, 0.0f))
		* glm::scale(glm::mat4(1.0f), glm::vec3(2.0f * k_GroundHalfX, 2.0f * k_GroundHalfZ, 1.0f)),
		m_Checker, glm::vec4(1.0f), false);

	// 内墙:原来 12.6m,现在加倍到 25.2m。外墙同步加倍。
	constexpr float k_InteriorHeight = 25.2f;
	constexpr float k_PerimeterHeight = 50.4f;

	// 地面边缘围墙:内墙的 2 倍 = 50.4m。
	const float py = k_GroundY + k_PerimeterHeight * 0.5f;
	Add(cube, glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, py, -k_GroundHalfZ))
		* glm::scale(glm::mat4(1.0f), glm::vec3(2.0f * k_GroundHalfX, k_PerimeterHeight, 2.0f)),
		m_White, glm::vec4(1.0f));
	Add(cube, glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, py, k_GroundHalfZ))
		* glm::scale(glm::mat4(1.0f), glm::vec3(2.0f * k_GroundHalfX, k_PerimeterHeight, 2.0f)),
		m_White, glm::vec4(1.0f));
	Add(cube, glm::translate(glm::mat4(1.0f), glm::vec3(-k_GroundHalfX, py, 0.0f))
		* glm::scale(glm::mat4(1.0f), glm::vec3(2.0f, k_PerimeterHeight, 2.0f * k_GroundHalfZ)),
		m_White, glm::vec4(1.0f));
	Add(cube, glm::translate(glm::mat4(1.0f), glm::vec3(k_GroundHalfX, py, 0.0f))
		* glm::scale(glm::mat4(1.0f), glm::vec3(2.0f, k_PerimeterHeight, 2.0f * k_GroundHalfZ)),
		m_White, glm::vec4(1.0f));

	if (chess.empty())
		return;

	std::mt19937 rng(20261211u);
	std::uniform_real_distribution<float> unit(0.0f, 1.0f);
	const float halfCols = 0.5f * static_cast<float>(k_GridCols);
	const float halfRows = 0.5f * static_cast<float>(k_GridRows);

	// 墙占满整个棋盘格(厚度 = k_GridStep),落在格子上。
	const float wallCenterY = k_GroundY + k_InteriorHeight * 0.5f;
	std::vector<uint8_t> wallCells(static_cast<size_t>(k_GridCols) * k_GridRows, 0);
	size_t wallCellCount = 0;

	auto markWallCells = [&](int cx0, int cz0, int cx1, int cz1) {
		for (int cz = cz0; cz <= cz1; ++cz) {
			for (int cx = cx0; cx <= cx1; ++cx) {
				if (cx < 0 || cx >= k_GridCols || cz < 0 || cz >= k_GridRows)
					continue;
				const size_t idx = static_cast<size_t>(cz) * k_GridCols + cx;
				if (!wallCells[idx]) {
					wallCells[idx] = 1;
					++wallCellCount;
				}
			}
		}
	};

	// extend: 0 不延伸, 1 -x, 2 +x, 3 -z, 4 +z(接到外墙)。
	auto addWall = [&](int cx0, int cz0, int cx1, int cz1, int extend) {
		markWallCells(std::min(cx0, cx1), std::min(cz0, cz1),
			std::max(cx0, cx1), std::max(cz0, cz1));
		const bool vertical = (cx0 == cx1);
		float xMin = (static_cast<float>(std::min(cx0, cx1)) - halfCols) * k_GridStep;
		float xMax = (static_cast<float>(std::max(cx0, cx1) + 1) - halfCols) * k_GridStep;
		float zMin = (static_cast<float>(std::min(cz0, cz1)) - halfRows) * k_GridStep;
		float zMax = (static_cast<float>(std::max(cz0, cz1) + 1) - halfRows) * k_GridStep;
		if (extend == 1) xMin = -k_GroundHalfX;
		if (extend == 2) xMax = k_GroundHalfX;
		if (extend == 3) zMin = -k_GroundHalfZ;
		if (extend == 4) zMax = k_GroundHalfZ;
		Add(cube, glm::translate(glm::mat4(1.0f),
			glm::vec3(0.5f * (xMin + xMax), wallCenterY, 0.5f * (zMin + zMax)))
			* glm::scale(glm::mat4(1.0f),
				glm::vec3(vertical ? k_GridStep : (xMax - xMin),
					k_InteriorHeight,
					vertical ? (zMax - zMin) : k_GridStep)),
			m_White, glm::vec4(1.0f));
	};

	// 中央只剩十字隔墙,原来的四面封闭外围墙已去掉。
	addWall(57, 38, 57, 78, 0);
	addWall(37, 58, 77, 58, 0);

	// 3 条从外墙伸进来的隔断,互不相连,不形成新的封闭区域。
	addWall(19, 0, 19, 30, 3);    // 北
	addWall(96, 80, 96, 115, 4);  // 南
	addWall(0, 58, 25, 58, 1);    // 西

	// 北隔断和西隔断上的顶:宽 70m(沿墙法线方向居中),长度和墙同长,底面贴墙顶 y=23.2。
	constexpr float k_RoofWidth     = 175.0f;
	constexpr float k_RoofThickness = 1.0f;
	const float roofCenterY = k_GroundY + k_InteriorHeight + k_RoofThickness * 0.5f;

	// 北隔断: x 中心在格子 19,长度从北外围墙(z=-GroundHalfZ)到行 30 的南端。
	const float northWallX    = (19.0f + 0.5f - halfCols) * k_GridStep;
	const float northWallZMin = -k_GroundHalfZ;
	const float northWallZMax = (30.0f + 1.0f - halfRows) * k_GridStep;
	const float northWallLen  = northWallZMax - northWallZMin;
	Add(cube,
		glm::translate(glm::mat4(1.0f), glm::vec3(northWallX, roofCenterY,
			0.5f * (northWallZMin + northWallZMax)))
		* glm::scale(glm::mat4(1.0f), glm::vec3(k_RoofWidth, k_RoofThickness, northWallLen)),
		m_White, glm::vec4(1.0f));

	// 西隔断: z 中心在格子 58,长度从西外围墙(x=-GroundHalfX)到列 25 的东端。
	const float westWallZ    = (58.0f + 0.5f - halfRows) * k_GridStep;
	const float westWallXMin = -k_GroundHalfX;
	const float westWallXMax = (25.0f + 1.0f - halfCols) * k_GridStep;
	const float westWallLen  = westWallXMax - westWallXMin;
	Add(cube,
		glm::translate(glm::mat4(1.0f), glm::vec3(
			0.5f * (westWallXMin + westWallXMax), roofCenterY, westWallZ))
		* glm::scale(glm::mat4(1.0f), glm::vec3(westWallLen, k_RoofThickness, k_RoofWidth)),
		m_White, glm::vec4(1.0f));

	// 四盏点光的发光球体:半径 0.8m(sphere.obj 半径 0.5,scale 1.6)。
	if (sphere != Fish::k_InvalidMeshId) {
		constexpr float k_BulbRadius = 0.8f;
		const glm::vec3 bulbEmissive(6.0f, 5.0f, 2.8f);
		const std::array<glm::vec3, 4> bulbPositions = {
			glm::vec3{ -230.25f, 22.4f,  -0.80f },
			glm::vec3{ -230.25f, 22.4f,   4.70f },
			glm::vec3{ -150.95f, 22.4f, -232.20f },
			glm::vec3{ -145.45f, 22.4f, -232.20f }
		};
		for (const glm::vec3& pos : bulbPositions)
			Add(sphere, Place(pos, 0.0f, 2.0f * k_BulbRadius), m_White,
				glm::vec4(1.0f), false, bulbEmissive);
	}

	if (chess.empty())
		return;

	struct Cell { float x, z; };
	std::vector<Cell> cells;
	cells.reserve(static_cast<size_t>(k_GridCols * k_GridRows) - wallCellCount);
	for (int iz = 0; iz < k_GridRows; ++iz) {
		for (int ix = 0; ix < k_GridCols; ++ix) {
			if (wallCells[static_cast<size_t>(iz) * k_GridCols + ix])
				continue;
			cells.push_back({
				(static_cast<float>(ix) + 0.5f - halfCols) * k_GridStep,
				(static_cast<float>(iz) + 0.5f - halfRows) * k_GridStep });
		}
	}
	std::shuffle(cells.begin(), cells.end(), rng);

	const size_t occupied = std::min<size_t>(10000, cells.size());
	m_MinPieceHeight = std::numeric_limits<float>::max();
	for (size_t i = 0; i < occupied; ++i) {
		const Cell& cell = cells[i];
		const float yaw = unit(rng) * 360.0f;
		const Entry& entry = chess[static_cast<size_t>(rng()) % chess.size()];
		const float targetMax = 2.0f + 0.52f * unit(rng);
		const float s = targetMax / std::max(entry.baseSize, 1e-3f);
		m_MinPieceHeight = std::min(m_MinPieceHeight, entry.height * s);
		const glm::vec4 color = (unit(rng) < 0.5f) ? k_WhitePiece : k_BlackPiece;
		Add(entry.mesh, Place({ cell.x, k_GroundY, cell.z }, yaw, s), m_White, color);
	}
	if (!(m_MinPieceHeight < 1e30f))
		m_MinPieceHeight = 2.0f;

	const size_t totalCells = static_cast<size_t>(k_GridCols) * k_GridRows;
	FS_CORE_INFO("LayerArena: {} instances, {} chess types, {} occupied / {} empty, "
		"5 walls, {} wall cells",
		Fish::Renderer::GetStaticInstanceCount(), chess.size(), occupied, totalCells - occupied, wallCellCount);
}

namespace {
	glm::vec2 CatmullRom(const glm::vec2& p0, const glm::vec2& p1,
		const glm::vec2& p2, const glm::vec2& p3, float t)
	{
		const float t2 = t * t;
		const float t3 = t2 * t;
		return 0.5f * ((2.0f * p1) + (-p0 + p2) * t +
			(2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2 +
			(-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t3);
	}

	float DistanceOutsideRect(float x, float z, float x0, float z0, float x1, float z1)
	{
		const float dx = std::max({ x0 - x, 0.0f, x - x1 });
		const float dz = std::max({ z0 - z, 0.0f, z - z1 });
		return std::sqrt(dx * dx + dz * dz);
	}
}

void LayerArena::BuildCameraPath()
{
	// 顺时针闭合路径:起点西北角,沿外墙内侧(离墙约 10 个棋盘格 = 39m),
	// 绕过北/南/西三道隔断的自由端(离隔断约 30m),平滑 Catmull-Rom 弧线。
	// 平面坐标顺序:北(-z) ├→ 东(+x) ↓ 南(+z) ← 西(-x) ↑ 回西北角。
	const std::vector<glm::vec2> waypoints = {
		{ -192.0f, -194.0f }, // 起点:西北角内侧
		{ -180.0f, -193.5f }, { -168.0f, -192.0f }, { -160.15f, -183.0f },
		{ -160.15f, -130.0f }, { -158.0f, -106.0f }, { -150.0f, -96.0f },
		{ -142.0f, -95.3f }, { -136.25f, -101.0f }, { -136.25f, -130.0f },
		{ -136.25f, -170.0f }, { -132.0f, -189.0f }, { -122.0f, -193.5f },
		// 北边向东:轻微向内弧
		{ -70.0f, -192.0f }, { 0.0f, -190.5f }, { 70.0f, -191.5f },
		{ 140.0f, -193.0f }, { 180.0f, -193.5f }, { 192.0f, -186.0f },
		// 东边向南:轻微向内弧
		{ 189.0f, -130.0f }, { 187.0f, -40.0f }, { 187.0f, 40.0f },
		{ 189.0f, 120.0f }, { 192.0f, 183.0f }, { 190.0f, 193.0f },
		// 南边向西,绕过南隔断(自由端在北侧 z≈85.8)
		{ 166.0f, 190.0f }, { 164.05f, 180.0f }, { 164.05f, 130.0f },
		{ 160.0f, 86.0f }, { 152.0f, 76.5f }, { 144.0f, 75.8f },
		{ 140.15f, 82.0f }, { 140.15f, 140.0f }, { 140.15f, 175.0f },
		{ 134.0f, 190.0f }, { 122.0f, 193.5f },
		{ 60.0f, 191.5f }, { -10.0f, 190.5f }, { -80.0f, 191.5f },
		{ -150.0f, 193.0f }, { -180.0f, 193.5f }, { -192.0f, 186.0f },
		// 西边向北:轻微向内弧,绕过西隔断(自由端在东侧 x≈-122.85)
		{ -190.0f, 130.0f }, { -188.0f, 70.0f }, { -187.0f, 30.0f },
		{ -183.0f, 18.0f }, { -175.0f, 13.9f }, { -150.0f, 13.9f },
		{ -125.0f, 13.9f }, { -116.0f, 13.0f }, { -112.85f, 5.0f },
		{ -112.85f, -4.0f }, { -116.0f, -10.0f }, { -125.0f, -10.0f },
		{ -150.0f, -10.0f }, { -178.0f, -10.0f }, { -188.0f, -16.0f },
		{ -191.0f, -30.0f }, { -189.0f, -80.0f }, { -187.0f, -130.0f },
		{ -190.0f, -180.0f }
	};

	const int subdiv = 24;
	const size_t count = waypoints.size();
	m_PathSamples.clear();
	m_PathSamples.reserve(count * subdiv);
	for (size_t i = 0; i < count; ++i) {
		const glm::vec2& p0 = waypoints[(i + count - 1) % count];
		const glm::vec2& p1 = waypoints[i];
		const glm::vec2& p2 = waypoints[(i + 1) % count];
		const glm::vec2& p3 = waypoints[(i + 2) % count];
		for (int s = 0; s < subdiv; ++s) {
			const float t = static_cast<float>(s) / static_cast<float>(subdiv);
			m_PathSamples.push_back(CatmullRom(p0, p1, p2, p3, t));
		}
	}

	m_PathCumulative.resize(m_PathSamples.size());
	float total = 0.0f;
	for (size_t i = 0; i < m_PathSamples.size(); ++i) {
		if (i > 0)
			total += glm::length(m_PathSamples[i] - m_PathSamples[i - 1]);
		m_PathCumulative[i] = total;
	}
	m_PathLength = total > 1.0f ? total : 1.0f;

	// 简单自检:路径点不能进入墙体(外墙/隔断/中央十字),并统计屋顶下的最大高度。
	constexpr float kOuterMargin = 1.0f;
	bool insideWall = false;
	float maxUnderRoof = -1e30f;
	for (size_t i = 0; i < m_PathSamples.size(); ++i) {
		const glm::vec2& p = m_PathSamples[i];
		if (std::abs(p.x) > k_GroundHalfX - kOuterMargin ||
			std::abs(p.y) > k_GroundHalfZ - kOuterMargin)
			insideWall = true;
		// 北隔断、西隔断、南隔断、中央十字(留 1m 余量)
		if ((std::abs(p.x + 148.2f) < 3.0f && p.y > -234.0f && p.y < -104.0f) ||
			(std::abs(p.y - 1.95f) < 3.0f && p.x > -232.0f && p.x < -121.0f) ||
			(std::abs(p.x - 152.1f) < 3.0f && p.y > 84.0f && p.y < 234.0f) ||
			(std::abs(p.x) < 3.0f && p.y > -79.0f && p.y < 83.0f) ||
			(std::abs(p.y - 1.95f) < 3.0f && std::abs(p.x) < 81.0f))
			insideWall = true;
		const bool underRoof =
			(p.x >= -235.7f && p.x <= -60.7f && p.y >= -234.0f && p.y <= -105.3f) ||
			(p.x >= -232.05f && p.x <= -122.85f && p.y >= -85.55f && p.y <= 89.45f);
		if (underRoof) {
			const glm::vec3 pos = EvaluateCameraPosition(m_PathCumulative[i]);
			maxUnderRoof = std::max(maxUnderRoof, pos.y);
		}
	}
	const float roofCap = k_GroundY + 0.75f * 25.2f;
	FS_CORE_INFO("LayerArena 相机巡游路径: {} 采样点, 周长 {:.1f} m, 最小棋子高度 {:.2f} m, 墙内={}, 屋顶下最高={:.2f} (上限 {:.2f})",
		m_PathSamples.size(), m_PathLength, m_MinPieceHeight, insideWall ? 1 : 0, maxUnderRoof, roofCap);
}

glm::vec3 LayerArena::EvaluateCameraPosition(float distance) const
{
	const float wrapped = m_PathLength > 0.0f ? std::fmod(distance, m_PathLength) : 0.0f;
	size_t hi = 1;
	while (hi < m_PathCumulative.size() && m_PathCumulative[hi] < wrapped)
		++hi;
	if (hi >= m_PathSamples.size()) {
		hi = m_PathSamples.size() - 1;
	}
	const size_t lo = hi > 0 ? hi - 1 : 0;
	const float segStart = m_PathCumulative[lo];
	const float segEnd = m_PathCumulative[hi];
	const float t = segEnd > segStart ? (wrapped - segStart) / (segEnd - segStart) : 0.0f;
	const glm::vec2 p = glm::mix(m_PathSamples[lo], m_PathSamples[hi], t);

	const float lap = m_PathLength > 0.0f ? wrapped / m_PathLength : 0.0f;
	// 高度:最低 = 离地面半个最小棋子高度;最高:无顶处 3/4 外墙高度,
	// 屋顶下(北/西隔断屋顶覆盖区)平滑压到 3/4 屋顶高度。
	const float yMin = k_GroundY + 0.5f * m_MinPieceHeight;
	const float yMaxOpen = k_GroundY + 0.75f * 50.4f;
	const float yMaxRoof = k_GroundY + 0.75f * 25.2f;
	const float roofDistance = std::min(
		DistanceOutsideRect(p.x, p.y, -235.7f, -234.0f, -60.7f, -105.3f),
		DistanceOutsideRect(p.x, p.y, -232.05f, -85.55f, -122.85f, 89.45f));
	const float blend = std::clamp(roofDistance / 25.0f, 0.0f, 1.0f);
	const float smoothBlend = blend * blend * (3.0f - 2.0f * blend);
	const float localMax = glm::mix(yMaxRoof, yMaxOpen, smoothBlend);
	const float vertical = 0.5f * (1.0f - std::cos(lap * 6.28318530718f));
	const float y = yMin + (localMax - yMin) * vertical;
	return glm::vec3(p.x, y, p.y);
}

void LayerArena::UpdateCameraPath(float dt)
{
	if (m_PathSamples.empty())
		return;
	m_PathTime += dt;
	const float distance = std::fmod(m_PathTime * m_CameraSpeed, m_PathLength);
	const glm::vec3 pos = EvaluateCameraPosition(distance);
	const glm::vec3 center(0.0f, 0.0f, 0.0f);
	const glm::vec3 dir = glm::normalize(center - pos);
	const float yaw = glm::degrees(std::atan2(dir.x, -dir.z));
	const float pitch = glm::degrees(std::asin(std::clamp(dir.y, -1.0f, 1.0f)));
	m_CameraController.SetPose(pos, yaw, pitch);
}

void LayerArena::OnUpdate(Fish::Timestep ts)
{
	m_CameraController.OnUpdate(ts);
	if (m_CameraMotion)
		UpdateCameraPath(ts.GetSeconds());

	Fish::Renderer::SetClearColor({ 0.16f, 0.16f, 0.17f, 1.0f });
}

void LayerArena::OnEvent(Fish::Event& e)
{
	m_CameraController.OnEvent(e);
}
