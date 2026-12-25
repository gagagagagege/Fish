#include "LayerArenaPacked.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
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

LayerArenaPacked::LayerArenaPacked()
	: Layer("arenaPackedLayer"),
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

	m_CameraController.SetPose({ 40.0f, 26.0f, 44.0f }, 0.0f, -28.0f);
	// 诊断测试用:FS_ARENA_POSE="x,y,z,yaw,pitch" 覆盖默认相机位姿。
	if (const char* pose = std::getenv("FS_ARENA_POSE")) {
		float x = 0.0f, y = 0.0f, z = 0.0f, yaw = 0.0f, pitch = 0.0f;
		if (std::sscanf(pose, "%f,%f,%f,%f,%f", &x, &y, &z, &yaw, &pitch) == 5)
			m_CameraController.SetPose({ x, y, z }, yaw, pitch);
	}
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

Fish::MeshId LayerArenaPacked::LoadMesh(const char* dir, const char* name)
{
	const std::string path =
		"Playground/assets/models/" + std::string(dir) + "/" + std::string(name) + ".obj";
	Fish::SceneInstance scene = Fish::ImportScene(path, m_LitShader);
	if (scene.instances.empty()) {
		FS_CORE_ERROR("LayerArenaPacked: 网格导入为空:{}", path);
		return Fish::k_InvalidMeshId;
	}
	return scene.instances.front().meshId;
}

Fish::MeshId LayerArenaPacked::LoadSimpleMesh(const char* name)
{
	const std::string path = "Playground/assets/models/" + std::string(name) + ".obj";
	Fish::SceneInstance scene = Fish::ImportScene(path, m_LitShader);
	if (scene.instances.empty())
		return Fish::k_InvalidMeshId;
	return scene.instances.front().meshId;
}

glm::mat4 LayerArenaPacked::Place(const glm::vec3& position, float yawDegrees, float scale) const
{
	return glm::translate(glm::mat4(1.0f), position)
		* glm::rotate(glm::mat4(1.0f), glm::radians(yawDegrees), glm::vec3(0.0f, 1.0f, 0.0f))
		* glm::scale(glm::mat4(1.0f), glm::vec3(scale));
}

void LayerArenaPacked::Add(Fish::MeshId mesh, const glm::mat4& transform,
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

void LayerArenaPacked::BuildArena()
{
	const Fish::MeshId cube = LoadSimpleMesh("cube");
	const Fish::MeshId sphere = LoadSimpleMesh("sphere");

	// 50 个棋子 mesh。每个实例按局部 AABB 最长边归一到 2.0 - 2.52m。
	struct Entry
	{
		Fish::MeshId    mesh;
		float           baseSize;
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
		const Fish::MeshId mesh = LoadMesh("chess", name);
		if (mesh != Fish::k_InvalidMeshId)
			chess.push_back({ mesh, meshSize(mesh) });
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

	// 棋子三种占格:1x1 / 2x2(物理尺寸 x2) / 3x3(物理尺寸 x3)。
	// 个数比 1格 : 2格 : 3格 ≈ 4 : 1 : 1;全部非墙格恰好铺满,不留空格、互不重叠。
	// 设 2 格和 3 格各 k 颗、1 格 4k+t 颗:占格数 = 17k + t = 非墙格数。
	const size_t totalCells = static_cast<size_t>(k_GridCols) * k_GridRows;
	const size_t freeCells = totalCells - wallCellCount;
	const size_t k = freeCells / 17;
	const size_t count3 = k;
	const size_t count2 = k;
	const size_t count1 = 4 * k + (freeCells % 17);

	struct Placement { int ix, iz, size; };
	std::vector<Placement> placed3, placed2, placed1;
	bool packed = false;
	for (uint32_t attempt = 0; attempt < 64 && !packed; ++attempt) {
		std::mt19937 packRng(20261221u + attempt);
		std::vector<uint8_t> occupied = wallCells;
		auto regionFree = [&](int x, int z, int s) {
			if (x < 0 || z < 0 || x + s > k_GridCols || z + s > k_GridRows)
				return false;
			for (int dz = 0; dz < s; ++dz)
				for (int dx = 0; dx < s; ++dx)
					if (occupied[static_cast<size_t>(z + dz) * k_GridCols + (x + dx)])
						return false;
			return true;
		};
		auto mark = [&](int x, int z, int s) {
			for (int dz = 0; dz < s; ++dz)
				for (int dx = 0; dx < s; ++dx)
					occupied[static_cast<size_t>(z + dz) * k_GridCols + (x + dx)] = 1;
		};

		// 3x3 先放在 3x3 宏观格子里(互不重叠),随机选 k 个没被墙占到的宏观格。
		std::vector<std::pair<int, int>> slots3;
		for (int cz = 0; cz + 3 <= k_GridRows; cz += 3)
			for (int cx = 0; cx + 3 <= k_GridCols; cx += 3)
				if (regionFree(cx, cz, 3))
					slots3.push_back({ cx, cz });
		if (slots3.size() < count3)
			continue;
		std::shuffle(slots3.begin(), slots3.end(), packRng);
		std::vector<Placement> p3;
		for (const auto& [cx, cz] : slots3) {
			if (p3.size() >= count3)
				break;
			if (regionFree(cx, cz, 3)) {
				mark(cx, cz, 3);
				p3.push_back({ cx, cz, 3 });
			}
		}
		if (p3.size() < count3)
			continue;

		// 2x2:在剩余空位里随机洗牌贪心放,放不下就换一个种子重来。
		std::vector<std::pair<int, int>> anchors2;
		for (int iz = 0; iz + 2 <= k_GridRows; ++iz)
			for (int ix = 0; ix + 2 <= k_GridCols; ++ix)
				if (regionFree(ix, iz, 2))
					anchors2.push_back({ ix, iz });
		std::shuffle(anchors2.begin(), anchors2.end(), packRng);
		std::vector<Placement> p2;
		for (const auto& [ix, iz] : anchors2) {
			if (p2.size() >= count2)
				break;
			if (regionFree(ix, iz, 2)) {
				mark(ix, iz, 2);
				p2.push_back({ ix, iz, 2 });
			}
		}
		if (p2.size() < count2)
			continue;

		// 剩下的空位全部放 1x1,恰好填满。
		std::vector<Placement> p1;
		for (int iz = 0; iz < k_GridRows; ++iz)
			for (int ix = 0; ix < k_GridCols; ++ix)
				if (!occupied[static_cast<size_t>(iz) * k_GridCols + ix])
					p1.push_back({ ix, iz, 1 });
		if (p1.size() != count1)
			continue;

		placed3 = std::move(p3);
		placed2 = std::move(p2);
		placed1 = std::move(p1);
		packed = true;
	}
	FS_CORE_ASSERT(packed, "LayerArenaPacked: 棋子排布失败");

	auto addPieces = [&](const std::vector<Placement>& list) {
		for (const Placement& p : list) {
			const float yaw = unit(rng) * 360.0f;
			const Entry& entry = chess[static_cast<size_t>(rng()) % chess.size()];
			// 物理尺寸倍率:占 1 格 x1,占 2 格 x3,占 3 格 x4.5。
			const float sizeScale = (p.size == 3) ? 4.5f : ((p.size == 2) ? 3.0f : 1.0f);
			const float targetMax = (2.0f + 0.52f * unit(rng)) * sizeScale;
			const float s = targetMax / std::max(entry.baseSize, 1e-3f);
			const glm::vec4 color = (unit(rng) < 0.5f) ? k_WhitePiece : k_BlackPiece;
			const float cx = (static_cast<float>(p.ix) + 0.5f * static_cast<float>(p.size) - halfCols)
				* k_GridStep;
			const float cz = (static_cast<float>(p.iz) + 0.5f * static_cast<float>(p.size) - halfRows)
				* k_GridStep;
			Add(entry.mesh, Place({ cx, k_GroundY, cz }, yaw, s), m_White, color);
		}
	};
	addPieces(placed3);
	addPieces(placed2);
	addPieces(placed1);

	const size_t placedPieces = placed3.size() + placed2.size() + placed1.size();
	const size_t coveredCells = placed3.size() * 9 + placed2.size() * 4 + placed1.size();
	FS_CORE_INFO("LayerArenaPacked: {} instances, {} chess types, chess {} "
		"(size1 {} / size2 {} / size3 {}), {} / {} cells covered, 0 gaps, {} wall cells",
		Fish::Renderer::GetStaticInstanceCount(), chess.size(), placedPieces,
		placed1.size(), placed2.size(), placed3.size(),
		coveredCells, freeCells, wallCellCount);
}

void LayerArenaPacked::OnUpdate(Fish::Timestep ts)
{
	m_CameraController.OnUpdate(ts);

	// 诊断用:FS_ARENA_PAN=<米> 让相机绕默认位姿持续平移,测上一帧 HZB 的平移保守剔除。
	// 用固定帧步长(1/60s)推进,保证按帧号复现相机轨迹,便于截图/A-B 对照。
	if (const char* panEnv = std::getenv("FS_ARENA_PAN")) {
		static float panFrames = 0.0f;
		panFrames += 1.0f;
		const float panTime = panFrames / 60.0f;
		const float amp = std::strtof(panEnv, nullptr);
		const glm::vec3 base(40.0f, 26.0f, 44.0f);
		const float x = base.x + amp * std::sin(panTime * 0.8f);
		const float z = base.z + amp * (std::cos(panTime * 0.6f) - 1.0f);
		m_CameraController.SetPose({ x, base.y, z }, 0.0f, -28.0f);
	}

	Fish::Renderer::SetClearColor({ 0.16f, 0.16f, 0.17f, 1.0f });
}

void LayerArenaPacked::OnEvent(Fish::Event& e)
{
	m_CameraController.OnEvent(e);
}
