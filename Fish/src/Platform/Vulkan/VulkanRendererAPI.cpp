#include "VulkanRendererAPI.h"

#include "VulkanSurface.h"
#include "VulkanShader.h"
#include "VulkanVertexBuffer.h"
#include "VulkanTexture2D.h"

#include "Diagnostics/CoveragePoints.h"
#include "Diagnostics/ImageDiff.h"
#include "Diagnostics/LifecycleLog.h"
#include "Diagnostics/Profiler.h"
#include "Diagnostics/ScopedTimer.h"
#include "Diagnostics/Session.h"

#include <algorithm>
#include <cstdlib>
#include <stdexcept>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace Fish {

	namespace {
		const std::vector<const char*> k_ValidationLayers = { "VK_LAYER_KHRONOS_validation" };
		const std::vector<const char*> k_DeviceExtensions = {
			VK_KHR_SWAPCHAIN_EXTENSION_NAME,
			VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME,
			VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME,
			VK_EXT_MESH_SHADER_EXTENSION_NAME
		};
		constexpr uint32_t k_PointShadowResolution = 512;
		constexpr uint32_t k_CullThreadsPerGroup = 64;

		const float k_UnitQuad[4][2]     = { {-0.5f,-0.5f}, {0.5f,-0.5f}, {0.5f,0.5f}, {-0.5f,0.5f} };
		const float k_UnitQuadUv[4][2]   = { {0.0f,0.0f}, {1.0f,0.0f}, {1.0f,1.0f}, {0.0f,1.0f} };

		const uint32_t k_QuadOrder[6]    = { 0, 1, 2, 2, 3, 0 };

		const float k_UnitTriangle[3][2]   = { {-0.5f,-0.5f}, {0.5f,-0.5f}, {0.0f,0.5f} };
		const float k_UnitTriangleUv[3][2] = { {0.0f,0.0f}, {1.0f,0.0f}, {0.5f,1.0f} };

		constexpr uint32_t k_InitialTriangleVertices = 3000;
		constexpr uint32_t k_InitialQuadVertices     = 60000;

		// mesh 表 / 大 buffer 的起始容量。扩容都是 1.5 倍(整数除以 2)。
		constexpr uint32_t k_InitialMeshCount    = 64;
		constexpr uint32_t k_InitialMeshVertices = 65536;
		constexpr uint32_t k_InitialMeshIndices  = 131072;

		// GPU-driven 静态/每帧数据的 CPU 镜像。字段布局和 cull.slang / finalize.slang
		// 里那份逐字节一致。
		struct GpuInstanceBounds
		{
			glm::vec4 min;
			glm::vec4 max;
		};
		static_assert(sizeof(GpuInstanceBounds) == 32, "GpuInstanceBounds 不是 32 字节");
		static_assert(offsetof(GpuInstanceBounds, max) == 16, "GpuInstanceBounds.max 不在 16");

		struct GpuMeshCullInfo
		{
			uint32_t base;
			uint32_t indexCount;
			uint32_t firstIndex;
			int32_t  vertexOffset;
		};
		static_assert(sizeof(GpuMeshCullInfo) == 16, "GpuMeshCullInfo 不是 16 字节");
		static_assert(offsetof(GpuMeshCullInfo, indexCount) == 4, "GpuMeshCullInfo.indexCount 不在 4");
		static_assert(offsetof(GpuMeshCullInfo, firstIndex) == 8, "GpuMeshCullInfo.firstIndex 不在 8");
		static_assert(offsetof(GpuMeshCullInfo, vertexOffset) == 12, "GpuMeshCullInfo.vertexOffset 不在 12");

		// 和 prepass.slang 的 MeshClusterInfo 一致。每 mesh 16B。
		struct GpuMeshClusterInfo
		{
			uint32_t firstCluster;
			uint32_t clusterCount;
			uint32_t firstLod;
			uint32_t lodCount;
		};
		static_assert(sizeof(GpuMeshClusterInfo) == 16, "GpuMeshClusterInfo 不是 16 字节");

		// 和 cull.slang / finalize.slang 的 GpuFrameCullUbo 逐字节一致。
		// 主 pass 用 views[0] + viewCount=1;阴影用 views[0..26] + castersOnly=1。
		struct GpuViewPlanes
		{
			glm::vec4 planes[6];
		};
		static_assert(sizeof(GpuViewPlanes) == 96, "GpuViewPlanes 不是 96 字节");

		struct GpuFrameCullUbo
		{
			GpuViewPlanes views[k_MaxCullViews];
			uint32_t  instanceCount;
			uint32_t  meshCount;
			uint32_t  viewCount;
			uint32_t  castersOnly;
		};
		static_assert(sizeof(GpuFrameCullUbo) == k_MaxCullViews * 96 + 16,
			"GpuFrameCullUbo 大小不对");
		static_assert(offsetof(GpuFrameCullUbo, instanceCount) == k_MaxCullViews * 96,
			"GpuFrameCullUbo.instanceCount 偏移不对");
		static_assert(offsetof(GpuFrameCullUbo, meshCount) == k_MaxCullViews * 96 + 4,
			"GpuFrameCullUbo.meshCount 偏移不对");
		static_assert(offsetof(GpuFrameCullUbo, viewCount) == k_MaxCullViews * 96 + 8,
			"GpuFrameCullUbo.viewCount 偏移不对");
		static_assert(offsetof(GpuFrameCullUbo, castersOnly) == k_MaxCullViews * 96 + 12,
			"GpuFrameCullUbo.castersOnly 偏移不对");

		// 和 hzb_build.slang 的 push constant 一致。
		struct HzbBuildPush
		{
			uint32_t level;
			uint32_t srcW;
			uint32_t srcH;
			uint32_t dstW;
			uint32_t dstH;
		};
		static_assert(sizeof(HzbBuildPush) == 20, "HzbBuildPush 不是 20 字节");

		// point_shadow_cache.slang 的 push constant。
		struct PointCachePush
		{
			uint32_t redrawMask;
			uint32_t instanceCount;
			uint32_t stride;
			uint32_t pad;
		};
		static_assert(sizeof(PointCachePush) == 16, "PointCachePush 不是 16 字节");

		// 和 hzb_phase1/phase2.slang 的 HzbParams 一致(std140:全 16B 对齐)。
		struct HzbParams
		{
			alignas(16) glm::mat4 prevViewProj;
			alignas(16) glm::mat4 currentViewProj;
			alignas(16) glm::vec4 prevEye;
			alignas(16) glm::vec4 currentEye;
			alignas(16) glm::vec4 params;   // x=hzbBaseW, y=hzbBaseH, z=mipCount, w=flags
			alignas(16) glm::vec4 params2;  // x=instanceCount, y=meshCount, z=screenW, w=screenH
			alignas(16) glm::vec4 params3;  // x=上一帧投影像素焦距;阶段 1 平移路径用
		};
		static_assert(sizeof(HzbParams) == 208, "HzbParams 不是 208 字节");
		static_assert(offsetof(HzbParams, params) == 160, "HzbParams.params 偏移不对");
		static_assert(offsetof(HzbParams, params2) == 176, "HzbParams.params2 偏移不对");
		static_assert(offsetof(HzbParams, params3) == 192, "HzbParams.params3 偏移不对");

		// storage buffer 描述符偏移必须是 minStorageBufferOffsetAlignment 的倍数(本机 16),
		// 统一按 256 对齐,顺便让每段起点落在缓存行边界。
		constexpr vk::DeviceSize k_ListRegionAlign = 256;
		vk::DeviceSize AlignStorageRegion(vk::DeviceSize bytes)
		{
			return (bytes + k_ListRegionAlign - 1) / k_ListRegionAlign * k_ListRegionAlign;
		}
		uint32_t NextPow2(uint32_t v)
		{
			uint32_t p = 1;
			while (p < v)
				p <<= 1;
			return p;
		}

		glm::mat4 ResolvePassVP(const std::vector<glm::mat4>& cameraVPs,
			const std::array<CameraId, k_RenderPassCount>& passCameras, RenderPass pass)
		{
			const CameraId id = passCameras[static_cast<size_t>(pass)];
			if (id == k_InvalidCameraId || id >= cameraVPs.size()) {
				Diagnostics::CoveragePoints::ResolvePassVpFallback.Hit();
				FS_CORE_ASSERT(false, "这个 pass 没有设置相机");
				return glm::mat4(1.0f);
			}
			return cameraVPs[id];
		}

		// 和 ResolvePassVP 同一次查表。无效 id 时 ResolvePassVP 已经断言过,这里给 0。
		glm::vec3 ResolvePassCameraPosition(const std::vector<glm::vec3>& cameraPositions,
			const std::array<CameraId, k_RenderPassCount>& passCameras, RenderPass pass)
		{
			const CameraId id = passCameras[static_cast<size_t>(pass)];
			if (id == k_InvalidCameraId || id >= cameraPositions.size())
				return glm::vec3(0.0f);
			return cameraPositions[id];
		}

		// 从 viewProj 提取 6 个视锥平面。Vulkan 深度 [0,1]:近平面是第 3 行,
		// 远平面是第 4 行减第 3 行;法线朝视锥内。约定和 ShadowCascadeCamera::Fit 一致。
		void ExtractFrustumPlanes(const glm::mat4& viewProj, std::array<glm::vec4, 6>& out)
		{
			const auto row = [&viewProj](int r) {
				return glm::vec4(viewProj[0][r], viewProj[1][r], viewProj[2][r], viewProj[3][r]);
			};
			const auto normalizePlane = [](const glm::vec4& plane) {
				const float length = glm::length(glm::vec3(plane));
				return length > 0.0f ? plane / length : plane;
			};
			const glm::vec4 r0 = row(0);
			const glm::vec4 r1 = row(1);
			const glm::vec4 r2 = row(2);
			const glm::vec4 r3 = row(3);
			out[0] = normalizePlane(r0 + r3); // left
			out[1] = normalizePlane(r3 - r0); // right
			out[2] = normalizePlane(r1 + r3); // bottom
			out[3] = normalizePlane(r3 - r1); // top
			out[4] = normalizePlane(r2);      // near
			out[5] = normalizePlane(r3 - r2); // far
		}

		void AppendShapeVertices(std::vector<BatchVertex>& out, const DrawBatch& batch)
		{
			auto emit = [&](const float local[2], const float uv[2]) {
				const glm::vec4 p = batch.transform * glm::vec4(local[0], local[1], 0.0f, 1.0f);
				out.push_back(BatchVertex{
					.position     = glm::vec3(p),
					.color        = batch.color,
					.uv           = glm::vec2(uv[0], uv[1]),
					.texId        = batch.texId,
					.samplerId    = batch.samplerId,
					.tilingFactor = batch.tilingFactor });
			};

			if (batch.shape == BatchShape::Quad) {
				for (uint32_t i = 0; i < 6; ++i) {
					const uint32_t corner = k_QuadOrder[i];
					emit(k_UnitQuad[corner], k_UnitQuadUv[corner]);
				}
			}
			else {
				for (uint32_t i = 0; i < 3; ++i)
					emit(k_UnitTriangle[i], k_UnitTriangleUv[i]);
			}
		}

		void transitionSwapImage(vk::raii::CommandBuffer& commandBuffer, vk::Image image,
			vk::ImageLayout oldLayout, vk::ImageLayout newLayout,
			vk::AccessFlags srcAccess, vk::AccessFlags dstAccess,
			vk::PipelineStageFlags srcStage, vk::PipelineStageFlags dstStage,
			vk::ImageAspectFlags aspect, uint32_t layerCount = 1)
		{
			vk::ImageMemoryBarrier barrier{};
			barrier.oldLayout = oldLayout;
			barrier.newLayout = newLayout;
			barrier.srcQueueFamilyIndex = vk::QueueFamilyIgnored;
			barrier.dstQueueFamilyIndex = vk::QueueFamilyIgnored;
			barrier.image = image;
			barrier.subresourceRange.aspectMask = aspect;
			barrier.subresourceRange.baseMipLevel = 0;
			barrier.subresourceRange.levelCount = 1;
			barrier.subresourceRange.baseArrayLayer = 0;
			barrier.subresourceRange.layerCount = layerCount;
			barrier.srcAccessMask = srcAccess;
			barrier.dstAccessMask = dstAccess;

			commandBuffer.pipelineBarrier(srcStage, dstStage, vk::DependencyFlags{}, nullptr, nullptr, barrier);
			Diagnostics::Session::Get().Counters().barriers++;
		}

		// 支持 mip 范围的 image barrier(HZB 用):layout 相同也可以只做内存依赖。
		void imageBarrier(vk::raii::CommandBuffer& commandBuffer, vk::Image image,
			vk::ImageLayout oldLayout, vk::ImageLayout newLayout,
			vk::PipelineStageFlags srcStage, vk::AccessFlags srcAccess,
			vk::PipelineStageFlags dstStage, vk::AccessFlags dstAccess,
			vk::ImageAspectFlags aspect, uint32_t baseMip, uint32_t mipCount)
		{
			vk::ImageMemoryBarrier barrier{};
			barrier.oldLayout = oldLayout;
			barrier.newLayout = newLayout;
			barrier.srcQueueFamilyIndex = vk::QueueFamilyIgnored;
			barrier.dstQueueFamilyIndex = vk::QueueFamilyIgnored;
			barrier.image = image;
			barrier.subresourceRange.aspectMask = aspect;
			barrier.subresourceRange.baseMipLevel = baseMip;
			barrier.subresourceRange.levelCount = mipCount;
			barrier.subresourceRange.baseArrayLayer = 0;
			barrier.subresourceRange.layerCount = 1;
			barrier.srcAccessMask = srcAccess;
			barrier.dstAccessMask = dstAccess;

			commandBuffer.pipelineBarrier(srcStage, dstStage, vk::DependencyFlags{}, nullptr, nullptr, barrier);
			Diagnostics::Session::Get().Counters().barriers++;
		}

		// 只对一块 buffer 的屏障。GPU-driven 剔除的 compute→compute / compute→vertex 也走这里。
		void bufferBarrier(vk::raii::CommandBuffer& commandBuffer, vk::Buffer buffer,
			vk::PipelineStageFlags srcStage, vk::AccessFlags srcAccess,
			vk::PipelineStageFlags dstStage, vk::AccessFlags dstAccess,
			vk::DeviceSize offset, vk::DeviceSize size)
		{
			vk::BufferMemoryBarrier barrier{};
			barrier.srcAccessMask = srcAccess;
			barrier.dstAccessMask = dstAccess;
			barrier.srcQueueFamilyIndex = vk::QueueFamilyIgnored;
			barrier.dstQueueFamilyIndex = vk::QueueFamilyIgnored;
			barrier.buffer = buffer;
			barrier.offset = offset;
			barrier.size = size;

			commandBuffer.pipelineBarrier(srcStage, dstStage, vk::DependencyFlags{}, nullptr, barrier, nullptr);
			Diagnostics::Session::Get().Counters().barriers++;
		}

		// RenderDoc 的 pass 名字。debug utils 扩展只在开验证层时才启用,
		// 没启用时调 vkCmdBeginDebugUtilsLabelEXT 会踩空函数指针。
		void BeginDebugLabel(vk::raii::CommandBuffer& commandBuffer, const char* name)
		{
			if (enableValidationLayers) {
				commandBuffer.beginDebugUtilsLabelEXT(vk::DebugUtilsLabelEXT{ .pLabelName = name });
			}
		}

		void EndDebugLabel(vk::raii::CommandBuffer& commandBuffer)
		{
			if (enableValidationLayers) {
				commandBuffer.endDebugUtilsLabelEXT();
			}
		}
	}

	void VulkanRendererAPI::Init(void* nativeWindow)
	{
		m_Window = static_cast<GLFWwindow*>(nativeWindow);
		if (m_Window == nullptr) {
			throw std::runtime_error("VulkanRendererAPI::Init: nativeWindow is null");
		}

		createInstance();
		setupDebugMessenger(m_Instance, m_DebugMessenger);
		surface::createWin32Surface(m_Instance, m_Surface, m_Window);

		m_DeviceContext = std::make_unique<VulkanContext>(m_Instance, m_Surface, k_DeviceExtensions, k_ValidationLayers);

		m_SwapChain = SwapChain(m_DeviceContext.get(), m_Window);

		m_CommandPool   = CommandPool(m_DeviceContext.get());
		m_TransientPool = CommandPool(m_DeviceContext.get());

		m_Frames = Frames(k_MaxFramesInFlight, m_DeviceContext.get(), m_CommandPool);

		CreateShadowResources();
		CreatePostImages();

		// 后端自己的 shader:阴影 pass 不走应用层的材质表。必须在第一个描述符集
		// 分配之前建 —— 它声明的 set 0 UBO 要进 layout。
		m_ShadowShader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
			m_DescriptorAllocator, "Shadow", "Fish/src/Platform/Vulkan/shaders/shadow.spv");
		m_ShadowTaskShader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
			m_DescriptorAllocator, "ShadowTask", "Fish/src/Platform/Vulkan/shaders/shadow_task.spv");
		m_ShadowMeshShader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
			m_DescriptorAllocator, "ShadowMesh", "Fish/src/Platform/Vulkan/shaders/shadow_mesh.spv");

		// 四个 post pass 各一个 shader,片元入口都叫 fragMain。
		m_PostTonemapShader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
			m_DescriptorAllocator, "PostTonemap", "Fish/src/Platform/Vulkan/shaders/post_tonemap.spv");
		m_PostFxaaShader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
			m_DescriptorAllocator, "PostFxaa", "Fish/src/Platform/Vulkan/shaders/post_fxaa.spv");
		m_PostBloomBrightShader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
			m_DescriptorAllocator, "PostBloomBright", "Fish/src/Platform/Vulkan/shaders/post_bloom_bright.spv");
		m_PostBloomDownShader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
			m_DescriptorAllocator, "PostBloomDown", "Fish/src/Platform/Vulkan/shaders/post_bloom_down.spv");

		// GPU-driven 剔除/finalize 的 compute shader。同样必须在第一次
		// EnsureRenderState 之前建好 —— 它们的 set 3 绑定要进 layout。
		m_CullShader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
			m_DescriptorAllocator, "Cull", "Fish/src/Platform/Vulkan/shaders/cull.spv");
		m_FinalizeShader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
			m_DescriptorAllocator, "Finalize", "Fish/src/Platform/Vulkan/shaders/finalize.spv");

		// HZB 三件套:build / 阶段1(视锥+上一帧 HZB)/ 阶段2(本帧 HZB 收紧)。
		m_HzbBuildShader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
			m_DescriptorAllocator, "HzbBuild", "Fish/src/Platform/Vulkan/shaders/hzb_build.spv");
		m_PointShadowCacheShader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
			m_DescriptorAllocator, "PointShadowCache", "Fish/src/Platform/Vulkan/shaders/point_shadow_cache.spv");
		m_ShadowHzbBuildShader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
			m_DescriptorAllocator, "ShadowHzbBuild", "Fish/src/Platform/Vulkan/shaders/shadow_hzb_build.spv");
		m_HzbPhase1Shader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
			m_DescriptorAllocator, "HzbPhase1", "Fish/src/Platform/Vulkan/shaders/hzb_phase1.spv");
		m_HzbPhase2Shader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
			m_DescriptorAllocator, "HzbPhase2", "Fish/src/Platform/Vulkan/shaders/hzb_phase2.spv");
		m_PrepassTaskShader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
			m_DescriptorAllocator, "PrepassTask", "Fish/src/Platform/Vulkan/shaders/prepass_task.spv");
		m_PrepassMeshShader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
			m_DescriptorAllocator, "PrepassMesh", "Fish/src/Platform/Vulkan/shaders/prepass_mesh.spv");
		m_MainTaskShader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
			m_DescriptorAllocator, "MainTask", "Fish/src/Platform/Vulkan/shaders/main_task.spv");
		m_MainMeshShader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
			m_DescriptorAllocator, "MainMesh", "Fish/src/Platform/Vulkan/shaders/main_mesh.spv");

		// 最小计算冒烟测试:只有显式设置环境变量才加载测试 shader,平时不走这段。
		// 必须在第一次 EnsureRenderState 之前建好,set 3 的 SSBO 绑定才会进 layout。
		if (std::getenv("FS_COMPUTE_SMOKE_TEST")) {
			m_ComputeTestShader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
				m_DescriptorAllocator, "ComputeTest", "Fish/src/Platform/Vulkan/shaders/compute_test.spv");
			m_ComputeSmokeTest = true;
		}

		// mesh 管线冒烟测试:只有 FS_MESH_SMOKE=1 才加载,同样要在第一次
		// EnsureRenderState 之前建好(它声明了 set 3 binding 0 的 mesh stage 使用位)。
		if (const char* meshSmokeEnv = std::getenv("FS_MESH_SMOKE")) {
			if (std::strcmp(meshSmokeEnv, "0") != 0) {
				m_MeshSmokeShader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
					m_DescriptorAllocator, "MeshSmoke", "Fish/src/Platform/Vulkan/shaders/mesh_smoke.spv");
				m_MeshSmokeTest = true;
			}
		}

		// 批的顶点缓冲每帧槽一份,槽数跟着帧在飞数走。真正的 Buffer 推迟到
		// 第一次画那个批时才建 —— 那时才知道要多大。
		for (BatchState& batch : m_Batches) {
			batch.frames.resize(k_MaxFramesInFlight);
		}

		m_Meshes.reserve(k_InitialMeshCount);
		m_MeshCapacity = k_InitialMeshCount;

		// HZB 两阶段开关:默认 ON;FS_HZB=0 退回现有视锥 -> 主 pass 路径。
		m_HzbEnabled = true;
		if (const char* hzbEnv = std::getenv("FS_HZB")) {
			m_HzbEnabled = (std::strcmp(hzbEnv, "0") != 0);
		}
		if (const char* prevEnv = std::getenv("FS_HZB_DISABLE_PREV")) {
			m_HzbDisablePrev = (std::strcmp(prevEnv, "0") != 0);
		}
		if (const char* moveEnv = std::getenv("FS_HZB_PREV_MOVE")) {
			m_HzbDisablePrevMove = (std::strcmp(moveEnv, "0") == 0);
		}
		// LOD 开关/阈值:FS_LOD=0 强制 LOD0(对照),FS_LOD_BIAS=<px> 调阈值(默认 2px)。
		m_LodEnabled = true;
		if (const char* lodEnv = std::getenv("FS_LOD")) {
			m_LodEnabled = (std::strcmp(lodEnv, "0") != 0);
		}
		if (const char* biasEnv = std::getenv("FS_LOD_BIAS")) {
			m_LodThresholdPx = std::strtof(biasEnv, nullptr);
		}
		if (const char* forceEnv = std::getenv("FS_LOD_FORCE")) {
			m_LodForceLevel = std::atoi(forceEnv);
			if (m_LodForceLevel < 0)
				m_LodForceLevel = -1;
		}
		if (!(m_LodThresholdPx > 0.0f))
			m_LodThresholdPx = 1.0f;
		// 点光静态缓存开关:默认 ON;FS_POINT_SHADOW_CACHE=0 退回每帧重画(对照用)。
		m_PointShadowCacheEnabled = true;
		if (const char* cacheEnv = std::getenv("FS_POINT_SHADOW_CACHE")) {
			m_PointShadowCacheEnabled = (std::strcmp(cacheEnv, "0") != 0);
		}
		// 阴影 HZB 遮挡剔除开关:默认 ON;FS_SHADOW_HZB=0 退回只做视锥(对照用)。
		m_ShadowHzbEnabled = true;
		if (const char* shzbEnv = std::getenv("FS_SHADOW_HZB")) {
			m_ShadowHzbEnabled = (std::strcmp(shzbEnv, "0") != 0);
		}
		if (m_HzbEnabled)
			CreateHZBImage();

		// 抓帧触发:FS_DIAG_CAPTURE_FRAME=<帧号>。设成 0 表示不抓。
		if (const char* captureFrame = std::getenv("FS_DIAG_CAPTURE_FRAME")) {
			m_CaptureAtFrame = std::strtoull(captureFrame, nullptr, 10);
		}
		if (const char* screenshotFrame = std::getenv("FS_DIAG_SCREENSHOT_FRAME")) {
			m_ScreenshotAtFrame = std::strtoull(screenshotFrame, nullptr, 10);
		}
		// 诊断回读:在这一帧把 GPU 写的 commands/meshCounts/visibleIds 拷回 host,
		// 和 CPU 用同一组平面算出的参考剔除逐 mesh 比对。只在指定帧做一次。
		if (const char* readbackFrame = std::getenv("FS_CULL_READBACK_FRAME")) {
			m_CullReadbackAtFrame = std::strtoull(readbackFrame, nullptr, 10);
		}
	}

	void VulkanRendererAPI::BeginDiagnosticsSession(const std::string& sceneName)
	{
		using namespace Diagnostics;

		const vk::StructureChain<vk::PhysicalDeviceProperties2, vk::PhysicalDeviceDriverProperties> properties2 =
			m_DeviceContext->physicalDevice.getProperties2<
				vk::PhysicalDeviceProperties2, vk::PhysicalDeviceDriverProperties>();
		const vk::PhysicalDeviceProperties& properties =
			properties2.get<vk::PhysicalDeviceProperties2>().properties;
		const vk::PhysicalDeviceDriverProperties& driverProperties =
			properties2.get<vk::PhysicalDeviceDriverProperties>();
		const QueueFamilyIndices indices = QueueFamilyIndices::findQueueFamilies(
			m_DeviceContext->physicalDevice, m_DeviceContext->surface);
		const std::vector<vk::QueueFamilyProperties> families =
			m_DeviceContext->physicalDevice.getQueueFamilyProperties();

		RunManifest manifest;

		manifest.build.config =
#ifdef NDEBUG
			"Release";
#else
			"Debug";
#endif
		manifest.build.validation = enableValidationLayers;

		DeviceInfo& device = manifest.device;
		device.name = std::string(properties.deviceName.data());
		device.vendorId = properties.vendorID;
		device.deviceId = properties.deviceID;
		device.driverId = static_cast<uint32_t>(driverProperties.driverID);
		device.driverVersion =
			std::to_string(VK_VERSION_MAJOR(properties.driverVersion)) + "." +
			std::to_string(VK_VERSION_MINOR(properties.driverVersion)) + "." +
			std::to_string(VK_VERSION_PATCH(properties.driverVersion)) +
			" / " + driverProperties.driverName.data();
		device.apiVersion =
			std::to_string(VK_VERSION_MAJOR(properties.apiVersion)) + "." +
			std::to_string(VK_VERSION_MINOR(properties.apiVersion)) + "." +
			std::to_string(VK_VERSION_PATCH(properties.apiVersion));
		device.timestampPeriod = properties.limits.timestampPeriod;
		if (indices.graphicsFamily.has_value()) {
			device.queueFamilyIndex = *indices.graphicsFamily;
			device.queueCount = families[*indices.graphicsFamily].queueCount;
			device.timestampValidBits = families[*indices.graphicsFamily].timestampValidBits;
		}
		m_TimestampPeriodNs = properties.limits.timestampPeriod;

		manifest.run.scene = sceneName;
		manifest.run.width = m_SwapChain.extent().width;
		manifest.run.height = m_SwapChain.extent().height;
		manifest.run.presentMode = vk::to_string(m_SwapChain.GetPresentMode());
		manifest.run.swapchainFormat = vk::to_string(m_SwapChain.imageFormat());
		manifest.run.colorSpace = vk::to_string(m_SwapChain.GetColorSpace());
		// 前 60 帧算预热:管线创建、描述符扩容都在这段里发生。
		manifest.run.warmupFrames = 60;
		// 默认最多留 6 万个原始样本,约 12MB。长时间挂机采集不至于吃满内存;
		// 要更长用 FS_DIAG_SAMPLE_FRAMES 覆盖,设 0 表示不设上限。
		manifest.run.sampleFrames = 60'000;
		if (const char* sampleFrames = std::getenv("FS_DIAG_SAMPLE_FRAMES")) {
			manifest.run.sampleFrames = static_cast<uint32_t>(
				std::strtoul(sampleFrames, nullptr, 10));
		}
		manifest.run.hitchThresholdNs = 33'000'000;

		Session::Get().Begin(manifest);
	}

	void VulkanRendererAPI::CreateShadowResources()
	{
		for (uint32_t i = 0; i < k_ShadowCascadeCount; ++i) {
			const uint32_t size = k_ShadowCascadeResolutions[i];
			m_ShadowImages[i] = Image(ShadowMapDesc{
				.extent     = ImageExtent{ size, size },
				.format     = ShadowFormat::D32_SFLOAT,
				.layerCount = 1 }, m_DeviceContext.get());

			// 级联 HZB:底图取阴影图半分辨率(2x2 归约),mip 链到 1x1,R32_SFLOAT max 链。
			const uint32_t base = size / 2;
			m_ShadowHzbBaseW[i] = base;
			m_ShadowHzbBaseH[i] = base;
			uint32_t mips = 1;
			while ((1u << (mips - 1)) < base)
				++mips;
			m_ShadowHzbMipCount[i] = mips;
			const vk::Format hzbFormat = vk::Format::eR32Sfloat;
			const vk::FormatProperties hzbProps = m_DeviceContext->physicalDevice.getFormatProperties(hzbFormat);
			FS_CORE_ASSERT((hzbProps.optimalTilingFeatures & vk::FormatFeatureFlagBits::eStorageImage) != vk::FormatFeatureFlags{},
				"R32_SFLOAT 不支持 storage image,无法建阴影 HZB");
			m_ShadowHzbImages[i] = Image(PostMapDesc{
				.extent = ImageExtent{ base, base },
				.format = TextureFormat::R32_SFLOAT,
				.usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eStorage,
				.mipLevels = mips }, m_DeviceContext.get());
			m_ShadowHzbStorageViews[i].clear();
			m_ShadowHzbStorageViews[i].reserve(mips);
			for (uint32_t k = 0; k < mips; ++k) {
				m_ShadowHzbStorageViews[i].emplace_back(Image::createView(
					*m_ShadowHzbImages[i].getHandle(), hzbFormat, m_DeviceContext->device,
					1, 1, vk::ImageViewType::e2D, 0, k));
			}
		}

		// 比较采样器:硬件做 ref <= stored。三档级联用 ClampToBorder,
		// 点光 cube 用 ClampToEdge(Vulkan 不允许 cube 采样用 ClampToBorder)。
		const auto createSampler = [&](vk::Filter filter, vk::SamplerAddressMode addressMode) {
			const vk::SamplerCreateInfo samplerInfo{
				.magFilter               = filter,
				.minFilter               = filter,
				.mipmapMode              = vk::SamplerMipmapMode::eNearest,
				.addressModeU            = addressMode,
				.addressModeV            = addressMode,
				.addressModeW            = addressMode,
				.mipLodBias              = 0.0f,
				.anisotropyEnable        = vk::False,
				.maxAnisotropy           = 1.0f,
				.compareEnable           = vk::True,
				.compareOp               = vk::CompareOp::eLessOrEqual,
				.minLod                  = 0.0f,
				.maxLod                  = 0.0f,
				// 视锥外的坐标当"没被遮挡",否则视锥边缘会拉出一条黑边。
				.borderColor             = vk::BorderColor::eFloatOpaqueWhite,
				.unnormalizedCoordinates = vk::False
			};
			return vk::raii::Sampler(m_DeviceContext->device, samplerInfo);
		};

		// D32 的线性过滤是可选特性。不支持时 linear 档退回 nearest,
		// 中档的 4 次 tap 就变成 4 个最近邻采样,画面略硬但不会撞验证层。
		const vk::FormatProperties formatProps =
			m_DeviceContext->physicalDevice.getFormatProperties(vk::Format::eD32Sfloat);
		const bool linearSupported =
			(formatProps.optimalTilingFeatures & vk::FormatFeatureFlagBits::eSampledImageFilterLinear) !=
			vk::FormatFeatureFlags{};
		if (!linearSupported)
			FS_CORE_WARN("D32_SFLOAT 不支持线性过滤,PCF 的 linear 档退回 nearest");
		const vk::Filter shadowFilter = linearSupported ? vk::Filter::eLinear : vk::Filter::eNearest;
		m_ShadowSamplerLinear =
			createSampler(shadowFilter, vk::SamplerAddressMode::eClampToBorder);
		m_PointShadowSampler =
			createSampler(shadowFilter, vk::SamplerAddressMode::eClampToEdge);

		// 4 盏点光各一张 512² × 6 层 D32 cube 图;Image 里的默认 view 是 eCube,
		// 渲染用的 6 个面 view 单独建并存起来。
		for (uint32_t i = 0; i < k_MaxPointLights; ++i) {
			m_PointShadowImages[i] = Image(ShadowMapDesc{
				.extent     = ImageExtent{ k_PointShadowResolution, k_PointShadowResolution },
				.format     = ShadowFormat::D32_SFLOAT,
				.layerCount = 6,
				.cube       = true }, m_DeviceContext.get());

			m_PointShadowFaceViews[i].clear();
			m_PointShadowFaceViews[i].reserve(k_PointShadowFaceCount);
			for (uint32_t face = 0; face < k_PointShadowFaceCount; ++face) {
				m_PointShadowFaceViews[i].emplace_back(Image::createView(
					*m_PointShadowImages[i].getHandle(),
					m_PointShadowImages[i].getFormat(),
					m_DeviceContext->device,
					1, 1, vk::ImageViewType::e2D, face));
			}
		}
	}

	// 发号优先用回收回来的,没有才往上加。两个表各管各的。
	uint32_t VulkanRendererAPI::TakeImageSlot()
	{
		if (!m_FreeImageSlots.empty()) {
			const uint32_t slot = m_FreeImageSlots.back();
			m_FreeImageSlots.pop_back();
			return slot;
		}
		if (m_NextImageSlot >= m_ImageCapacity) {
			throw std::runtime_error("纹理表满了:已经发了 " + std::to_string(m_NextImageSlot) +
				" 个槽位,上限是 " + std::to_string(m_ImageCapacity));
		}
		return m_NextImageSlot++;
	}

	uint32_t VulkanRendererAPI::TakeSamplerSlot()
	{
		if (!m_FreeSamplerSlots.empty()) {
			const uint32_t slot = m_FreeSamplerSlots.back();
			m_FreeSamplerSlots.pop_back();
			return slot;
		}
		if (m_NextSamplerSlot >= m_SamplerCapacity) {
			throw std::runtime_error("采样器表满了:已经发了 " + std::to_string(m_NextSamplerSlot) +
				" 个槽位,上限是 " + std::to_string(m_SamplerCapacity));
		}
		return m_NextSamplerSlot++;
	}

	void VulkanRendererAPI::CreatePostImages()
	{
		// 16F 要同时能当颜色附件、被采样、线性过滤;缺一个 post 就用不了这张图。
		const vk::FormatProperties formatProps =
			m_DeviceContext->physicalDevice.getFormatProperties(vk::Format::eR16G16B16A16Sfloat);
		const vk::FormatFeatureFlags required = vk::FormatFeatureFlagBits::eColorAttachment
			| vk::FormatFeatureFlagBits::eSampledImage
			| vk::FormatFeatureFlagBits::eSampledImageFilterLinear;
		if ((formatProps.optimalTilingFeatures & required) != required)
			throw std::runtime_error("R16G16B16A16_SFLOAT 缺少离屏后处理需要的 format feature");

		// 每个帧槽一张。recreate 前已经 waitIdle,旧的可以当场换掉。
		const vk::Extent2D extent = m_SwapChain.extent();
		m_PostImages.resize(k_MaxFramesInFlight);
		for (Image& image : m_PostImages) {
			image = Image(PostMapDesc{
				.extent = ImageExtent{ extent.width, extent.height },
				.format = TextureFormat::RGBA16_SFLOAT }, m_DeviceContext.get());
		}

		// tonemap 的输出。UNORM 让 shader 手动编码后的值按原样存下来,
		// post pass 读到的就是编码值,不做隐式转换。
		m_PostLdrImages.resize(k_MaxFramesInFlight);
		for (Image& image : m_PostLdrImages) {
			image = Image(PostMapDesc{
				.extent = ImageExtent{ extent.width, extent.height },
				.format = TextureFormat::RGBA8_UNORM }, m_DeviceContext.get());
		}

		// bloom 链:1/2 和 1/4 分辨率,都是 16F 线性 HDR。
		const ImageExtent halfExtent{ std::max(1u, extent.width / 2),
			std::max(1u, extent.height / 2) };
		const ImageExtent quarterExtent{ std::max(1u, halfExtent.width / 2),
			std::max(1u, halfExtent.height / 2) };
		m_BloomHalfImages.resize(k_MaxFramesInFlight);
		for (Image& image : m_BloomHalfImages) {
			image = Image(PostMapDesc{ .extent = halfExtent,
				.format = TextureFormat::RGBA16_SFLOAT }, m_DeviceContext.get());
		}
		m_BloomQuarterImages.resize(k_MaxFramesInFlight);
		for (Image& image : m_BloomQuarterImages) {
			image = Image(PostMapDesc{ .extent = quarterExtent,
				.format = TextureFormat::RGBA16_SFLOAT }, m_DeviceContext.get());
		}

		// 两个 post pass 都采样整帧,只需要 clamp + linear,不涉及 mip。
		if (m_PostSampler == nullptr) {
			m_PostSampler = vk::raii::Sampler(m_DeviceContext->device, vk::SamplerCreateInfo{
				.magFilter = vk::Filter::eLinear,
				.minFilter = vk::Filter::eLinear,
				.mipmapMode = vk::SamplerMipmapMode::eNearest,
				.addressModeU = vk::SamplerAddressMode::eClampToEdge,
				.addressModeV = vk::SamplerAddressMode::eClampToEdge,
				.addressModeW = vk::SamplerAddressMode::eClampToEdge,
				.minLod = 0.0f,
				.maxLod = 0.0f });
		}

		// 表已经建出来的话,resize 换图后立刻改描述符;没建则由
		// EnsureTextureTable 第一次建表时一起写。
		WritePostDescriptors();
	}

	void VulkanRendererAPI::WritePostDescriptors()
	{
		// 调用时 set 1 必须已经在 layout 里,也就是 post shader 已经创建过。
		if (m_TextureTableSet == nullptr || m_PostImages.empty())
			return;

		std::vector<vk::DescriptorImageInfo> colorInfos;
		std::vector<vk::DescriptorImageInfo> ldrInfos;
		std::vector<vk::DescriptorImageInfo> bloomHalfInfos;
		std::vector<vk::DescriptorImageInfo> bloomQuarterInfos;
		colorInfos.reserve(m_PostImages.size());
		ldrInfos.reserve(m_PostLdrImages.size());
		bloomHalfInfos.reserve(m_BloomHalfImages.size());
		bloomQuarterInfos.reserve(m_BloomQuarterImages.size());
		for (Image& image : m_PostImages) {
			colorInfos.push_back({ .imageView = *image.getView(),
				.imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal });
		}
		for (Image& image : m_PostLdrImages) {
			ldrInfos.push_back({ .imageView = *image.getView(),
				.imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal });
		}
		for (Image& image : m_BloomHalfImages) {
			bloomHalfInfos.push_back({ .imageView = *image.getView(),
				.imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal });
		}
		for (Image& image : m_BloomQuarterImages) {
			bloomQuarterInfos.push_back({ .imageView = *image.getView(),
				.imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal });
		}

		m_DescriptorAllocator.writeSampledImages(m_TextureTableSet,
			k_PostColorImagesBinding, 0, colorInfos);
		m_DescriptorAllocator.writeSampledImages(m_TextureTableSet,
			k_PostLdrImagesBinding, 0, ldrInfos);
		m_DescriptorAllocator.writeSampledImages(m_TextureTableSet,
			k_BloomHalfImagesBinding, 0, bloomHalfInfos);
		m_DescriptorAllocator.writeSampledImages(m_TextureTableSet,
			k_BloomQuarterImagesBinding, 0, bloomQuarterInfos);
		m_DescriptorAllocator.writeSamplers(m_TextureTableSet,
			k_PostSamplerBinding, 0,
			{ vk::DescriptorImageInfo{ .sampler = *m_PostSampler } });

		// 点光 cube 阴影图 + 采样器。
		FS_CORE_ASSERT(m_PointShadowSampler != nullptr, "点光阴影资源还没建");
		std::vector<vk::DescriptorImageInfo> pointShadowInfos;
		pointShadowInfos.reserve(m_PointShadowImages.size());
		for (Image& image : m_PointShadowImages) {
			pointShadowInfos.push_back({ .imageView = *image.getView(),
				.imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal });
		}
		m_DescriptorAllocator.writeSampledImages(m_TextureTableSet,
			k_PointShadowImagesBinding, 0, pointShadowInfos);
		m_DescriptorAllocator.writeSamplers(m_TextureTableSet,
			k_PointShadowSamplerBinding, 0,
			{ vk::DescriptorImageInfo{ .sampler = *m_PointShadowSampler } });
	}

	VulkanRendererAPI::BindlessTextureIndices VulkanRendererAPI::RegisterTexture(texture& tex)
	{
		// 先问表多大 —— 表的格数就是 layout 的 descriptorCount,所以没登记过
		// shader 时这里会抛,不会发出去一个指不到任何东西的槽位。
		m_ImageCapacity   = m_DescriptorAllocator.sampledImageTableSize();
		m_SamplerCapacity = m_DescriptorAllocator.samplerTableSize();

		// 两个号一起拿。后一个抛时前一个会白丢 —— 那条路是终止进程的异常路径,
		// 不值得为它写回滚。
		const uint32_t imageSlot   = TakeImageSlot();
		const uint32_t samplerSlot = TakeSamplerSlot();

		const vk::DescriptorImageInfo imageInfo{
			.imageView   = tex.getView(),
			.imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
		const vk::DescriptorImageInfo samplerInfo{ .sampler = tex.getSampler() };

		if (m_ImageInfos.size() <= imageSlot)
			m_ImageInfos.resize(imageSlot + 1);
		m_ImageInfos[imageSlot] = imageInfo;

		if (m_SamplerInfos.size() <= samplerSlot)
			m_SamplerInfos.resize(samplerSlot + 1);
		m_SamplerInfos[samplerSlot] = samplerInfo;

		// 表已经建出来了,那就不用等 —— 只写这两格,别的格不碰。
		// 这一步合法靠的是 set 上那两个 flag(见 DescriptorAllocator::BuildLayout)。
		if (m_TextureTableSet != nullptr) {
			m_DescriptorAllocator.writeSampledImages(m_TextureTableSet,
				k_TextureImageBinding, imageSlot, { imageInfo });
			m_DescriptorAllocator.writeSamplers(m_TextureTableSet,
				k_TextureSamplerBinding, samplerSlot, { samplerInfo });
		}

		return { imageSlot, samplerSlot };
	}

	void VulkanRendererAPI::ReleaseTexture(texture&& gpu, uint32_t imageSlot, uint32_t samplerSlot)
	{
		// 构造之后、注册之前就析构:没有任何命令引用过它,当场销毁。
		if (imageSlot == k_InvalidBindlessIndex && samplerSlot == k_InvalidBindlessIndex)
			return;

		m_DeferredTextures.push_back(DeferredTexture{
			.gpu         = std::move(gpu),
			.imageSlot   = imageSlot,
			.samplerSlot = samplerSlot,
			.frame       = m_FrameNumber });
	}

	void VulkanRendererAPI::ReclaimTextures()
	{
		// 帧 #j 提交的工作用第 j 帧槽;同一槽的下一次 fence 等待在帧 #j+2 的开头。
		// 本函数只在那个等待之后调,所以"frame + 帧在飞数 <= 当前帧号"就够。
		while (!m_DeferredTextures.empty()) {
			DeferredTexture& oldest = m_DeferredTextures.front();
			if (oldest.frame + k_MaxFramesInFlight > m_FrameNumber)
				break;

			if (oldest.imageSlot != k_InvalidBindlessIndex)
				m_FreeImageSlots.push_back(oldest.imageSlot);
			if (oldest.samplerSlot != k_InvalidBindlessIndex)
				m_FreeSamplerSlots.push_back(oldest.samplerSlot);

			// pop_front 析构 texture —— image/view/sampler 到这一刻才真正销毁。
			m_DeferredTextures.pop_front();
		}
	}

	void VulkanRendererAPI::SubmitBatch(const DrawBatch& batch)
	{
		BatchState& state = m_Batches[static_cast<uint32_t>(batch.shape)];

		if (state.shader == nullptr) {
			state.shader = batch.shader;
		}
		else {
			FS_CORE_ASSERT(state.shader == batch.shader, "同一个批里两个 shader");
		}

		AppendShapeVertices(state.vertices, batch);
	}

	void VulkanRendererAPI::EnsureBatchBuffer(BatchBuffer& target, uint32_t needed, uint32_t initial)
	{
		if (target.capacity >= needed)
			return;

		const uint32_t capacity = std::max(needed, std::max(initial, target.capacity * 2));

		Buffer buffer(static_cast<vk::DeviceSize>(capacity) * sizeof(BatchVertex),
			vk::BufferUsageFlagBits::eVertexBuffer,
			vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
			m_DeviceContext.get());

		// 先 map 再搬。move 赋值会给旧的那份跑 unmap,mapped 必须在那之后才换。
		// 旧缓冲不用拷内容 —— 每帧都从 offset 0 重写,它那点数据是死的。
		void* mapped = buffer.map(0, buffer.getSize());
		target.buffer = std::move(buffer);
		target.mapped = mapped;
		target.capacity = capacity;
	}

	void VulkanRendererAPI::EnsureMeshCapacity()
	{
		if (m_Meshes.size() < m_MeshCapacity)
			return;

		const uint32_t capacity = std::max(k_InitialMeshCount, m_MeshCapacity * 3 / 2);
		m_Meshes.reserve(capacity);
		m_MeshCapacity = capacity;
	}

	void VulkanRendererAPI::CreateHZBImage()
	{
		// 先释放旧的 view / 图(设备在调用点已 idle:初始化或 swapchain recreate 内部 waitIdle)。
		m_HzbStorageViews.clear();
		m_HzbMinStorageViews.clear();
		for (HzbBuildSet& entry : m_HzbBuildSets)
			m_DescriptorAllocator.releaseSet(k_HZBSet, entry.set);
		m_HzbBuildSets.clear();
		for (uint32_t slot = 0; slot < k_MaxFramesInFlight; ++slot)
			m_DescriptorAllocator.releaseSet(k_HZBSet, m_HzbCullSets[slot]);
		m_HzbDescriptorsCreated = false;
		m_HzbHasContent = false;
		m_PrevHzbValid = false;
		m_HzbImage = Image();
		m_HzbMinImage = Image();

		const vk::Extent2D extent = m_SwapChain.extent();
		m_HzbScreenW = extent.width;
		m_HzbScreenH = extent.height;
		const uint32_t halfW = std::max(1u, (extent.width + 1) / 2);
		const uint32_t halfH = std::max(1u, (extent.height + 1) / 2);
		// 半分辨率向上取 2 的幂:保证每级正好 2x2 归约且 HZB mip k 覆盖屏幕 2^(k+1) 像素。
		m_HzbBaseW = NextPow2(halfW);
		m_HzbBaseH = NextPow2(halfH);
		const uint32_t maxDim = std::max(m_HzbBaseW, m_HzbBaseH);
		m_HzbMipCount = 1;
		while ((1u << (m_HzbMipCount - 1)) < maxDim)
			++m_HzbMipCount;

		const vk::Format format = vk::Format::eR32Sfloat;
		const vk::FormatProperties props = m_DeviceContext->physicalDevice.getFormatProperties(format);
		FS_CORE_ASSERT((props.optimalTilingFeatures & vk::FormatFeatureFlagBits::eStorageImage) != vk::FormatFeatureFlags{},
			"R32_SFLOAT 不支持 storage image,无法建 HZB");
		m_HzbImage = Image(PostMapDesc{
			.extent = ImageExtent{ m_HzbBaseW, m_HzbBaseH },
			.format = TextureFormat::R32_SFLOAT,
			.usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eStorage |
				vk::ImageUsageFlagBits::eTransferSrc,
			.mipLevels = m_HzbMipCount }, m_DeviceContext.get());
		// min-HZB:与 max 链同尺寸同 mip,给相机平移动态保守剔除用(存每块最近深度)。
		m_HzbMinImage = Image(PostMapDesc{
			.extent = ImageExtent{ m_HzbBaseW, m_HzbBaseH },
			.format = TextureFormat::R32_SFLOAT,
			.usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eStorage |
				vk::ImageUsageFlagBits::eTransferSrc,
			.mipLevels = m_HzbMipCount }, m_DeviceContext.get());
		m_HzbStorageViews.reserve(m_HzbMipCount);
		m_HzbMinStorageViews.reserve(m_HzbMipCount);
		for (uint32_t k = 0; k < m_HzbMipCount; ++k) {
			m_HzbStorageViews.emplace_back(Image::createView(
				*m_HzbImage.getHandle(), format, m_DeviceContext->device,
				1, 1, vk::ImageViewType::e2D, 0, k));
			m_HzbMinStorageViews.emplace_back(Image::createView(
				*m_HzbMinImage.getHandle(), format, m_DeviceContext->device,
				1, 1, vk::ImageViewType::e2D, 0, k));
		}
	}

	void VulkanRendererAPI::CreateHZBDescriptors()
	{
		if (m_HzbDescriptorsCreated || !m_HzbEnabled)
			return;
		if (*m_HzbImage.getHandle() == nullptr || m_HzbStorageViews.empty() ||
			*m_HzbMinImage.getHandle() == nullptr || m_HzbMinStorageViews.empty())
			return;
		if (*m_SlotMeshBuffer.getHandle() == nullptr)
			return;

		const uint32_t meshCount = static_cast<uint32_t>(m_Meshes.size());
		const uint32_t instanceCount = static_cast<uint32_t>(InstanceTable().size());
		const vk::DeviceSize countsBytes = static_cast<vk::DeviceSize>(meshCount) * sizeof(uint32_t);
		const vk::DeviceSize visibleBytes = static_cast<vk::DeviceSize>(instanceCount) * sizeof(uint32_t);
		const vk::DeviceSize paramsBytes = sizeof(HzbParams);
		const uint32_t imageCount = m_SwapChain.imageCount();
		const vk::DescriptorImageInfo hzbSampledInfo{
			.imageView = *m_HzbImage.getView(),
			.imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
		const vk::DescriptorImageInfo hzbStorage0Info{
			.imageView = *m_HzbStorageViews[0],
			.imageLayout = vk::ImageLayout::eGeneral };
		const vk::DescriptorImageInfo hzbMinSampledInfo{
			.imageView = *m_HzbMinImage.getView(),
			.imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
		const vk::DescriptorImageInfo hzbMinStorage0Info{
			.imageView = *m_HzbMinStorageViews[0],
			.imageLayout = vk::ImageLayout::eGeneral };
		const vk::DescriptorImageInfo dummyDepthInfo{
			.imageView = *m_SwapChain.depthView(0),
			.imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
		const vk::DescriptorBufferInfo slotMeshInfo{
			.buffer = *m_SlotMeshBuffer.getHandle(), .offset = 0, .range = visibleBytes };

		// ---- build 描述符集:每个 (imageIndex, mip) ----
		m_HzbBuildSets.clear();
		m_HzbBuildSets.reserve(static_cast<size_t>(imageCount) * m_HzbMipCount);
		for (uint32_t imageIndex = 0; imageIndex < imageCount; ++imageIndex) {
			const vk::DescriptorImageInfo depthInfo{
				.imageView = *m_SwapChain.depthView(imageIndex),
				.imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
			for (uint32_t level = 0; level < m_HzbMipCount; ++level) {
				HzbBuildSet entry;
				entry.imageIndex = imageIndex;
				entry.level = level;
				entry.set = m_DescriptorAllocator.allocateSet(k_HZBSet);

				m_DescriptorAllocator.writeSampledImages(entry.set, k_HZBSampledBinding, 0, { hzbSampledInfo });
				m_DescriptorAllocator.writeSampledImages(entry.set, k_HZBSceneDepthBinding, 0, { depthInfo });
				const vk::DescriptorImageInfo srcInfo{
					.imageView = *m_HzbStorageViews[level == 0 ? 0 : level - 1],
					.imageLayout = vk::ImageLayout::eGeneral };
				const vk::DescriptorImageInfo dstInfo{
					.imageView = *m_HzbStorageViews[level],
					.imageLayout = vk::ImageLayout::eGeneral };
				m_DescriptorAllocator.writeStorageImages(entry.set, k_HZBSrcBinding, 0, { srcInfo });
				m_DescriptorAllocator.writeStorageImages(entry.set, k_HZBDstBinding, 0, { dstInfo });
				const vk::DescriptorImageInfo minSrcInfo{
					.imageView = *m_HzbMinStorageViews[level == 0 ? 0 : level - 1],
					.imageLayout = vk::ImageLayout::eGeneral };
				const vk::DescriptorImageInfo minDstInfo{
					.imageView = *m_HzbMinStorageViews[level],
					.imageLayout = vk::ImageLayout::eGeneral };
				m_DescriptorAllocator.writeStorageImages(entry.set, k_HZBMinSrcBinding, 0, { minSrcInfo });
				m_DescriptorAllocator.writeStorageImages(entry.set, k_HZBMinDstBinding, 0, { minDstInfo });
				// build shader 不用后面几个 binding,写合法的占位值避免未初始化。
				m_DescriptorAllocator.writeSampledImages(entry.set, k_HZBMinSampledBinding, 0, { hzbMinSampledInfo });
				GpuDrivenFrame& dummy = m_GpuDrivenFrames[0];
				m_DescriptorAllocator.writeStorageBuffer(entry.set, k_HZBPrevVisibleIdsBinding,
					vk::DescriptorBufferInfo{ .buffer = *dummy.visibleIds.getHandle(), .offset = 0, .range = visibleBytes });
				m_DescriptorAllocator.writeStorageBuffer(entry.set, k_HZBPrevMeshCountsBinding,
					vk::DescriptorBufferInfo{ .buffer = *dummy.meshCounts.getHandle(), .offset = 0, .range = countsBytes });
				m_DescriptorAllocator.writeStorageBuffer(entry.set, k_HZBSlotMeshBinding, slotMeshInfo);
				m_DescriptorAllocator.writeUniformBuffer(entry.set, k_HZBParamsBinding,
					vk::DescriptorBufferInfo{ .buffer = *m_HzbParams[0].getHandle(), .offset = 0, .range = paramsBytes });
				m_DescriptorAllocator.writeStorageBuffer(entry.set, k_HZBLodStateBinding,
					vk::DescriptorBufferInfo{ .buffer = *m_LodStateBuffer.getHandle(), .offset = 0, .range = visibleBytes });
				m_HzbBuildSets.push_back(std::move(entry));
			}
		}

		// ---- 剔除描述符集:每个帧槽一份(阶段 1/2 共用;A 名单从 set 4 读,输出走 set 3)----
		for (uint32_t slot = 0; slot < k_MaxFramesInFlight; ++slot) {
			GpuDrivenFrame& frame = m_GpuDrivenFrames[slot];
			vk::raii::DescriptorSet set = m_DescriptorAllocator.allocateSet(k_HZBSet);
			m_DescriptorAllocator.writeSampledImages(set, k_HZBSampledBinding, 0, { hzbSampledInfo });
			m_DescriptorAllocator.writeSampledImages(set, k_HZBSceneDepthBinding, 0, { dummyDepthInfo });
			m_DescriptorAllocator.writeStorageImages(set, k_HZBSrcBinding, 0, { hzbStorage0Info });
			m_DescriptorAllocator.writeStorageImages(set, k_HZBDstBinding, 0, { hzbStorage0Info });
			m_DescriptorAllocator.writeSampledImages(set, k_HZBMinSampledBinding, 0, { hzbMinSampledInfo });
			m_DescriptorAllocator.writeStorageImages(set, k_HZBMinSrcBinding, 0, { hzbMinStorage0Info });
			m_DescriptorAllocator.writeStorageImages(set, k_HZBMinDstBinding, 0, { hzbMinStorage0Info });
			m_DescriptorAllocator.writeStorageBuffer(set, k_HZBPrevVisibleIdsBinding,
				vk::DescriptorBufferInfo{ .buffer = *frame.visibleIds.getHandle(), .offset = 0, .range = visibleBytes });
			m_DescriptorAllocator.writeStorageBuffer(set, k_HZBPrevMeshCountsBinding,
				vk::DescriptorBufferInfo{ .buffer = *frame.meshCounts.getHandle(), .offset = 0, .range = countsBytes });
			m_DescriptorAllocator.writeStorageBuffer(set, k_HZBSlotMeshBinding, slotMeshInfo);
			m_DescriptorAllocator.writeUniformBuffer(set, k_HZBParamsBinding,
				vk::DescriptorBufferInfo{ .buffer = *m_HzbParams[slot].getHandle(), .offset = 0, .range = paramsBytes });
			m_DescriptorAllocator.writeStorageBuffer(set, k_HZBLodStateBinding,
				vk::DescriptorBufferInfo{ .buffer = *m_LodStateBuffer.getHandle(),
					.offset = static_cast<vk::DeviceSize>(slot) * m_LodStateStride, .range = visibleBytes });
			m_HzbCullSets[slot] = std::move(set);
		}
		m_HzbDescriptorsCreated = true;
	}

	// 构建表已生成、第一次画帧时把静态实例数据上传一次,并建好每帧槽的
	// GPU-driven 资源和两套 set 3。
	void VulkanRendererAPI::EnsureStaticGpuData()
	{
		if (m_StaticGpuDataUploaded)
			return;
		if (!Registry().built())
			return;
		if (!m_DescriptorAllocator.hasLayout())
			return;
		if (InstanceTable().empty())
			return;

		UploadStaticGpuData();
		m_StaticGpuDataUploaded = true;
	}

	void VulkanRendererAPI::UploadStaticGpuData()
	{
		const std::vector<Instance>& items = InstanceTable();
		const InstanceRegistry& registry = Registry();

		// 实例数据:字段和 ObjectUbo 一一对应,法线矩阵用注册时算好的。
		std::vector<ObjectUbo> data(items.size());
		const std::vector<glm::mat4>& normalMatrices = registry.normalMatrices();
		FS_CORE_ASSERT(normalMatrices.size() == items.size(), "实例表和法线矩阵数量不一致");
		for (size_t i = 0; i < items.size(); ++i) {
			const Instance& instance = items[i];
			data[i] = ObjectUbo{
				.model           = instance.transform,
				.color           = instance.color,
				.texId           = instance.textureSlot,
				.samplerId       = instance.samplerSlot,
				.normalTexId     = instance.normalmap_slot,
				.normalSamplerId = instance.normalmapSamplerSlot,
				.roughness       = instance.roughness,
				.metallic        = instance.metallic,
				.normalMatrix    = normalMatrices[i],
				.emissive        = instance.emissive };
		}

		const uint32_t meshCount = static_cast<uint32_t>(m_Meshes.size());
		const std::vector<uint32_t>& meshBase = registry.meshBase();
		const std::vector<uint32_t>& meshTotal = registry.meshTotal();
		const std::vector<glm::vec4>& boundsMin = registry.boundsMin();
		const std::vector<glm::vec4>& boundsMax = registry.boundsMax();
		FS_CORE_ASSERT(meshBase.size() == meshCount && meshTotal.size() == meshCount,
			"构建表的 mesh 数和后端 mesh 表不一致");
		FS_CORE_ASSERT(boundsMin.size() == items.size() && boundsMax.size() == items.size(),
			"构建表的包围盒数量和实例总数不一致");

		uint64_t totalInstances = 0;
		for (uint32_t meshId = 0; meshId < meshCount; ++meshId)
			totalInstances += meshTotal[meshId];
		FS_CORE_ASSERT(totalInstances == items.size(),
			"实例表里有无效 meshId 或分桶计数和实例总数对不上");

		// 剔除用的静态数据:世界 AABB 用 32B AoS,meshId 单独一列。
		std::vector<GpuInstanceBounds> bounds(items.size());
		std::vector<uint32_t> instanceMesh(items.size());
		for (size_t i = 0; i < items.size(); ++i) {
			// min.w 原来没用,拿它存 castsShadow:阴影剔除在 GPU 上按它过滤。
			glm::vec4 boxMin = boundsMin[i];
			boxMin.w = items[i].castsShadow ? 1.0f : 0.0f;
			bounds[i] = GpuInstanceBounds{ .min = boxMin, .max = boundsMax[i] };
			instanceMesh[i] = items[i].meshId;
		}

		// finalize 用的静态几何信息:每个 mesh 16B。
		std::vector<GpuMeshCullInfo> meshCullInfo(meshCount);
		for (uint32_t meshId = 0; meshId < meshCount; ++meshId) {
			const Mesh& mesh = m_Meshes[meshId];
			if (meshTotal[meshId] > 0)
				FS_CORE_ASSERT(mesh.indexCount > 0, "间接绘制要求静态 mesh 有索引");
			meshCullInfo[meshId] = GpuMeshCullInfo{
				.base         = meshBase[meshId],
				.indexCount   = mesh.indexCount,
				.firstIndex   = mesh.firstIndex,
				.vertexOffset = static_cast<int32_t>(mesh.firstVertex) };
		}

		// 阶段 2 收紧剔除按槽位遍历名单 A:slot -> meshId 静态表(每 mesh 的保留区间 [base, base+total))。
		std::vector<uint32_t> slotMesh(items.size());
		for (uint32_t meshId = 0; meshId < meshCount; ++meshId) {
			for (uint32_t local = 0; local < meshTotal[meshId]; ++local)
				slotMesh[meshBase[meshId] + local] = meshId;
		}

		const vk::PhysicalDeviceLimits limits =
			m_DeviceContext->physicalDevice.getProperties().limits;
		FS_CORE_ASSERT(limits.maxDrawIndirectCount >= meshCount,
			"设备 maxDrawIndirectCount 小于 mesh 数");
		const uint32_t cullGroups = static_cast<uint32_t>(
			(items.size() + k_CullThreadsPerGroup - 1) / k_CullThreadsPerGroup);
		FS_CORE_ASSERT(limits.maxComputeWorkGroupCount[0] >= cullGroups,
			"设备 maxComputeWorkGroupCount 小于 cull 组数");
		FS_CORE_ASSERT(limits.maxComputeWorkGroupCount[1] >= k_MaxCullViews,
			"设备 maxComputeWorkGroupCount[1] 小于 view 数");

		// ---- 静态 SSBO,一次上传 ----
		const vk::DeviceSize instanceBytes =
			static_cast<vk::DeviceSize>(data.size()) * sizeof(ObjectUbo);
		m_InstanceDataBuffer = Buffer::createDeviceLocal(data.data(), instanceBytes,
			vk::BufferUsageFlagBits::eStorageBuffer,
			m_DeviceContext.get(), m_TransientPool);

		const vk::DeviceSize boundsBytes =
			static_cast<vk::DeviceSize>(bounds.size()) * sizeof(GpuInstanceBounds);
		m_BoundsBuffer = Buffer::createDeviceLocal(bounds.data(), boundsBytes,
			vk::BufferUsageFlagBits::eStorageBuffer,
			m_DeviceContext.get(), m_TransientPool);

		const vk::DeviceSize instanceMeshBytes =
			static_cast<vk::DeviceSize>(instanceMesh.size()) * sizeof(uint32_t);
		m_InstanceMeshBuffer = Buffer::createDeviceLocal(instanceMesh.data(), instanceMeshBytes,
			vk::BufferUsageFlagBits::eStorageBuffer,
			m_DeviceContext.get(), m_TransientPool);

		const vk::DeviceSize meshCullInfoBytes =
			static_cast<vk::DeviceSize>(meshCullInfo.size()) * sizeof(GpuMeshCullInfo);
		m_MeshCullInfoBuffer = Buffer::createDeviceLocal(meshCullInfo.data(), meshCullInfoBytes,
			vk::BufferUsageFlagBits::eStorageBuffer,
			m_DeviceContext.get(), m_TransientPool);
		const vk::DeviceSize slotMeshBytes =
			static_cast<vk::DeviceSize>(slotMesh.size()) * sizeof(uint32_t);
		m_SlotMeshBuffer = Buffer::createDeviceLocal(slotMesh.data(), slotMeshBytes,
			vk::BufferUsageFlagBits::eStorageBuffer,
			m_DeviceContext.get(), m_TransientPool);

		// ---- cluster 化静态数据:簇表 / LOD 表 / 按簇排列的大 VB/IB / legacy 索引 ----
		if (!m_ClusterData.Empty()) {
			const vk::DeviceSize cullBytes =
				static_cast<vk::DeviceSize>(m_ClusterData.clustersCull.size()) * sizeof(ClusterCull);
			m_ClusterCullBuffer = Buffer::createDeviceLocal(m_ClusterData.clustersCull.data(), cullBytes,
				vk::BufferUsageFlagBits::eStorageBuffer,
				m_DeviceContext.get(), m_TransientPool);

			const vk::DeviceSize drawBytes =
				static_cast<vk::DeviceSize>(m_ClusterData.clustersDraw.size()) * sizeof(ClusterDraw);
			m_ClusterDrawBuffer = Buffer::createDeviceLocal(m_ClusterData.clustersDraw.data(), drawBytes,
				vk::BufferUsageFlagBits::eStorageBuffer,
				m_DeviceContext.get(), m_TransientPool);

			const vk::DeviceSize lodBytes =
				static_cast<vk::DeviceSize>(m_ClusterData.lods.size()) * sizeof(LodInfo);
			m_LodInfoBuffer = Buffer::createDeviceLocal(m_ClusterData.lods.data(), lodBytes,
				vk::BufferUsageFlagBits::eStorageBuffer,
				m_DeviceContext.get(), m_TransientPool);

			const vk::DeviceSize clusterVbBytes =
				static_cast<vk::DeviceSize>(m_ClusterData.vertices.size()) * sizeof(MeshVertex);
			m_ClusterVertexBuffer = Buffer::createDeviceLocal(m_ClusterData.vertices.data(), clusterVbBytes,
				vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eVertexBuffer,
				m_DeviceContext.get(), m_TransientPool);

			std::vector<uint32_t> packedIndices((m_ClusterData.indices.size() + 1) / 2, 0u);
			for (size_t i = 0; i < m_ClusterData.indices.size(); ++i)
				packedIndices[i / 2] |= static_cast<uint32_t>(m_ClusterData.indices[i]) << ((i & 1) ? 16 : 0);
			const vk::DeviceSize clusterIbBytes =
				static_cast<vk::DeviceSize>(packedIndices.size()) * sizeof(uint32_t);
			m_ClusterIndexBuffer = Buffer::createDeviceLocal(packedIndices.data(), clusterIbBytes,
				vk::BufferUsageFlagBits::eStorageBuffer,
				m_DeviceContext.get(), m_TransientPool);

			if (!m_ClusterData.legacyIndices.empty()) {
				const vk::DeviceSize legacyBytes =
					static_cast<vk::DeviceSize>(m_ClusterData.legacyIndices.size()) * sizeof(uint32_t);
				m_LegacyIndexBuffer = Buffer::createDeviceLocal(m_ClusterData.legacyIndices.data(), legacyBytes,
					vk::BufferUsageFlagBits::eIndexBuffer | vk::BufferUsageFlagBits::eStorageBuffer,
					m_DeviceContext.get(), m_TransientPool);
			}

			std::vector<GpuMeshClusterInfo> meshClusterInfo(meshCount);
			for (uint32_t m = 0; m < meshCount; ++m) {
				const Mesh& mesh = m_Meshes[m];
				uint32_t firstCluster = mesh.firstCluster;
				uint32_t clusterCount = mesh.clusterCount;
				// 预 pass 目前固定画 LOD0:从 LOD 表取该级的簇区间(多 LOD 时
				// mesh.clusterCount 是全部级总数,不能直接拿来发 mesh 组)。
				if (mesh.lodCount > 0 && mesh.firstLod < m_ClusterData.lods.size()) {
					const LodInfo& lod0 = m_ClusterData.lods[mesh.firstLod];
					firstCluster = lod0.firstCluster;
					clusterCount = lod0.clusterCount;
				}
				meshClusterInfo[m] = GpuMeshClusterInfo{
					.firstCluster = firstCluster,
					.clusterCount = clusterCount,
					.firstLod = mesh.firstLod,
					.lodCount = mesh.lodCount };
			}
			const vk::DeviceSize meshClusterBytes =
				static_cast<vk::DeviceSize>(meshClusterInfo.size()) * sizeof(GpuMeshClusterInfo);
			m_MeshClusterInfoBuffer = Buffer::createDeviceLocal(meshClusterInfo.data(), meshClusterBytes,
				vk::BufferUsageFlagBits::eStorageBuffer,
				m_DeviceContext.get(), m_TransientPool);

			// set 5 描述符集:全局一份,cluster 静态缓冲只读。
			m_ClusterSet = m_DescriptorAllocator.allocateSet(k_ClusterSet);
			m_DescriptorAllocator.writeStorageBuffer(m_ClusterSet, k_ClusterCullBinding,
				vk::DescriptorBufferInfo{ .buffer = *m_ClusterCullBuffer.getHandle(), .offset = 0, .range = cullBytes });
			m_DescriptorAllocator.writeStorageBuffer(m_ClusterSet, k_ClusterDrawBinding,
				vk::DescriptorBufferInfo{ .buffer = *m_ClusterDrawBuffer.getHandle(), .offset = 0, .range = drawBytes });
			m_DescriptorAllocator.writeStorageBuffer(m_ClusterSet, k_LodInfoBinding,
				vk::DescriptorBufferInfo{ .buffer = *m_LodInfoBuffer.getHandle(), .offset = 0, .range = lodBytes });
			m_DescriptorAllocator.writeStorageBuffer(m_ClusterSet, k_ClusterVertexBinding,
				vk::DescriptorBufferInfo{ .buffer = *m_ClusterVertexBuffer.getHandle(), .offset = 0, .range = clusterVbBytes });
			m_DescriptorAllocator.writeStorageBuffer(m_ClusterSet, k_ClusterIndexBinding,
				vk::DescriptorBufferInfo{ .buffer = *m_ClusterIndexBuffer.getHandle(), .offset = 0, .range = clusterIbBytes });
			m_DescriptorAllocator.writeStorageBuffer(m_ClusterSet, k_MeshClusterInfoBinding,
				vk::DescriptorBufferInfo{ .buffer = *m_MeshClusterInfoBuffer.getHandle(), .offset = 0, .range = meshClusterBytes });

			// LOD 误差余量:局部空间最大误差 × 实例最大缩放(保守),给上一帧 HZB 平移路径用。
			float maxLocalError = 0.0f;
			for (const LodInfo& lod : m_ClusterData.lods)
				maxLocalError = std::max(maxLocalError, lod.geometricError);
			float maxScale = 1.0f;
			for (const Instance& instance : items) {
				const glm::mat4& t = instance.transform;
				const float scale = std::max({
					glm::length(glm::vec3(t[0])), glm::length(glm::vec3(t[1])), glm::length(glm::vec3(t[2])) });
				maxScale = std::max(maxScale, scale);
			}
			m_MaxLodError = maxLocalError * maxScale;

			FS_CORE_INFO("cluster 静态数据已上传: {} 簇 / {} LOD, clusterVB {} 顶点, clusterIB {} 索引(u16), legacyIB {} 索引; "
				"clusterCull {}B, clusterDraw {}B, lodInfo {}B",
				m_ClusterData.clustersCull.size(), m_ClusterData.lods.size(),
				m_ClusterData.vertices.size(), m_ClusterData.indices.size(),
				m_ClusterData.legacyIndices.size(), cullBytes, drawBytes, lodBytes);
		}
		else {
			FS_CORE_WARN("cluster 静态数据为空(没有任何 mesh 产生簇)");
		}

		// 每帧槽一份 per-instance LOD 状态(双缓冲,初始 LOD0):prepass 读旧值+滞回写新值,
		// main task 读同一槽的新值,保证预 pass/主 pass 选级一致。
		m_LodStateStride = static_cast<uint32_t>(AlignStorageRegion(
			static_cast<vk::DeviceSize>(items.size()) * sizeof(uint32_t)));
		std::vector<uint8_t> lodStateInit(static_cast<size_t>(m_LodStateStride) * k_MaxFramesInFlight, 0);
		m_LodStateBuffer = Buffer::createDeviceLocal(lodStateInit.data(), lodStateInit.size(),
			vk::BufferUsageFlagBits::eStorageBuffer, m_DeviceContext.get(), m_TransientPool);

		// 点光静态缓存:LOD 缓存 c_i[light*stride+instance] + 每槽 stats(4 uint)及其 host 回读。
		m_PointShadowCacheStride = static_cast<uint32_t>(items.size());
		const vk::DeviceSize cacheLodBytes =
			static_cast<vk::DeviceSize>(k_MaxPointLights) * m_PointShadowCacheStride * sizeof(uint32_t);
		std::vector<uint8_t> cacheLodInit(static_cast<size_t>(cacheLodBytes), 0);
		m_PointShadowCacheLodBuffer = Buffer::createDeviceLocal(cacheLodInit.data(), cacheLodInit.size(),
			vk::BufferUsageFlagBits::eStorageBuffer, m_DeviceContext.get(), m_TransientPool);
		m_PointShadowCacheReady = false;
		m_PointShadowRedrawPending = 0;
		m_LastPointShadowLightCount = 0xFFFFFFFFu;
		const vk::DeviceSize cacheStatsBytes = sizeof(uint32_t) * k_MaxPointLights;
		for (uint32_t slot = 0; slot < k_MaxFramesInFlight; ++slot) {
			m_PointShadowCacheStats[slot] = Buffer(cacheStatsBytes,
				vk::BufferUsageFlagBits::eStorageBuffer |
				vk::BufferUsageFlagBits::eTransferSrc | vk::BufferUsageFlagBits::eTransferDst,
				vk::MemoryPropertyFlagBits::eDeviceLocal, m_DeviceContext.get());
			m_PointShadowCacheStatsReadback[slot] = Buffer(cacheStatsBytes,
				vk::BufferUsageFlagBits::eTransferDst,
				vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
				m_DeviceContext.get());
			m_PointShadowCacheStatsMapped[slot] =
				m_PointShadowCacheStatsReadback[slot].map(0, cacheStatsBytes);
			memset(m_PointShadowCacheStatsMapped[slot], 0, static_cast<size_t>(cacheStatsBytes));
		}

		// set 6:阴影 mesh pass 辅助描述符(lodState 每槽 + 静态 slotMesh + 点光缓存数据)。
		for (uint32_t slot = 0; slot < k_MaxFramesInFlight; ++slot) {
			m_AuxSets[slot] = m_DescriptorAllocator.allocateSet(k_AuxSet);
			m_DescriptorAllocator.writeStorageBuffer(m_AuxSets[slot], k_AuxLodStateBinding,
				vk::DescriptorBufferInfo{ .buffer = *m_LodStateBuffer.getHandle(),
					.offset = static_cast<vk::DeviceSize>(slot) * m_LodStateStride,
					.range = static_cast<vk::DeviceSize>(items.size()) * sizeof(uint32_t) });
			m_DescriptorAllocator.writeStorageBuffer(m_AuxSets[slot], k_AuxSlotMeshBinding,
				vk::DescriptorBufferInfo{ .buffer = *m_SlotMeshBuffer.getHandle(), .offset = 0,
					.range = slotMeshBytes });
			m_DescriptorAllocator.writeStorageBuffer(m_AuxSets[slot], k_AuxCacheLodBinding,
				vk::DescriptorBufferInfo{ .buffer = *m_PointShadowCacheLodBuffer.getHandle(),
					.offset = 0, .range = cacheLodBytes });
			m_DescriptorAllocator.writeStorageBuffer(m_AuxSets[slot], k_AuxCacheStatsBinding,
				vk::DescriptorBufferInfo{ .buffer = *m_PointShadowCacheStats[slot].getHandle(),
					.offset = 0, .range = cacheStatsBytes });
		}

		// ---- 每帧槽资源 + set 3 ----
		const vk::DeviceSize meshCountsBytes = static_cast<vk::DeviceSize>(meshCount) * sizeof(uint32_t);
		const vk::DeviceSize visibleIdsBytes = static_cast<vk::DeviceSize>(items.size()) * sizeof(uint32_t);
		const vk::DeviceSize commandBytes =
			static_cast<vk::DeviceSize>(meshCount) * sizeof(vk::DrawIndexedIndirectCommand);
		const vk::DeviceSize frameUboBytes = sizeof(GpuFrameCullUbo);
		const vk::DeviceSize hzbParamsBytes = sizeof(HzbParams);
		const vk::DeviceSize countsStride = AlignStorageRegion(meshCountsBytes);
		const vk::DeviceSize visibleStride = AlignStorageRegion(visibleIdsBytes);
		const vk::DeviceSize commandStride = AlignStorageRegion(commandBytes);

		for (uint32_t slot = 0; slot < k_MaxFramesInFlight; ++slot) {
			GpuDrivenFrame& frame = m_GpuDrivenFrames[slot];

			// A/B 两段:偏移 0 = 名单 A(阶段1/预 pass),偏移 stride = 名单 B(阶段2/主 pass)。
			frame.meshCounts = Buffer(countsStride * 2,
				vk::BufferUsageFlagBits::eStorageBuffer |
				vk::BufferUsageFlagBits::eTransferDst |
				vk::BufferUsageFlagBits::eTransferSrc,
				vk::MemoryPropertyFlagBits::eDeviceLocal, m_DeviceContext.get());
			frame.visibleIds = Buffer(visibleStride * 2,
				vk::BufferUsageFlagBits::eStorageBuffer |
				vk::BufferUsageFlagBits::eTransferSrc,
				vk::MemoryPropertyFlagBits::eDeviceLocal, m_DeviceContext.get());
			frame.commands = Buffer(commandStride * 2,
				vk::BufferUsageFlagBits::eStorageBuffer |
				vk::BufferUsageFlagBits::eIndirectBuffer |
				vk::BufferUsageFlagBits::eTransferSrc,
				vk::MemoryPropertyFlagBits::eDeviceLocal, m_DeviceContext.get());
			frame.frameUbo = Buffer(frameUboBytes, vk::BufferUsageFlagBits::eUniformBuffer,
				vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
				m_DeviceContext.get());
			frame.frameUboMapped = frame.frameUbo.map(0, frameUboBytes);

			// 异步回读目标: [最终 counts][最终 commands][名单 A counts]
			// (ON 时最终 = B;OFF 时最终 = A,A counts 恒为阶段1/A 列表)。
			const vk::DeviceSize readbackBytes = meshCountsBytes * 2 + commandBytes;
			frame.readback = Buffer(readbackBytes, vk::BufferUsageFlagBits::eTransferDst,
				vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
				m_DeviceContext.get());
			frame.readbackMapped = frame.readback.map(0, readbackBytes);
			frame.lastRecordedFrame = 0;
			frame.lastRecordedHzbOn = false;

			// HZB 参数 UBO(每帧槽一份,host visible)。
			m_HzbParams[slot] = Buffer(hzbParamsBytes, vk::BufferUsageFlagBits::eUniformBuffer,
				vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
				m_DeviceContext.get());
			m_HzbParamsMapped[slot] = m_HzbParams[slot].map(0, hzbParamsBytes);

			frame.descriptorSet = m_DescriptorAllocator.allocateSet(k_GpuDrivenSet);
			frame.finalDescriptorSet = m_DescriptorAllocator.allocateSet(k_GpuDrivenSet);
			for (int region = 0; region < 2; ++region) {
				vk::raii::DescriptorSet& set = (region == 0) ? frame.descriptorSet : frame.finalDescriptorSet;
				const vk::DeviceSize countsOffset = region == 0 ? 0 : countsStride;
				const vk::DeviceSize visibleOffset = region == 0 ? 0 : visibleStride;
				const vk::DeviceSize commandsOffset = region == 0 ? 0 : commandStride;
				m_DescriptorAllocator.writeStorageBuffer(set, k_InstanceDataBinding,
					vk::DescriptorBufferInfo{ .buffer = *m_InstanceDataBuffer.getHandle(),
						.offset = 0, .range = instanceBytes });
				m_DescriptorAllocator.writeStorageBuffer(set, k_BoundsBinding,
					vk::DescriptorBufferInfo{ .buffer = *m_BoundsBuffer.getHandle(),
						.offset = 0, .range = boundsBytes });
				m_DescriptorAllocator.writeStorageBuffer(set, k_InstanceMeshBinding,
					vk::DescriptorBufferInfo{ .buffer = *m_InstanceMeshBuffer.getHandle(),
						.offset = 0, .range = instanceMeshBytes });
				m_DescriptorAllocator.writeStorageBuffer(set, k_MeshCullInfoBinding,
					vk::DescriptorBufferInfo{ .buffer = *m_MeshCullInfoBuffer.getHandle(),
						.offset = 0, .range = meshCullInfoBytes });
				m_DescriptorAllocator.writeStorageBuffer(set, k_MeshCountsBinding,
					vk::DescriptorBufferInfo{ .buffer = *frame.meshCounts.getHandle(),
						.offset = countsOffset, .range = meshCountsBytes });
				m_DescriptorAllocator.writeStorageBuffer(set, k_VisibleIdsBinding,
					vk::DescriptorBufferInfo{ .buffer = *frame.visibleIds.getHandle(),
						.offset = visibleOffset, .range = visibleIdsBytes });
				m_DescriptorAllocator.writeStorageBuffer(set, k_CommandsBinding,
					vk::DescriptorBufferInfo{ .buffer = *frame.commands.getHandle(),
						.offset = commandsOffset, .range = commandBytes });
				m_DescriptorAllocator.writeUniformBuffer(set, k_FrameCullUboBinding,
					vk::DescriptorBufferInfo{ .buffer = *frame.frameUbo.getHandle(),
						.offset = 0, .range = frameUboBytes });
			}
		}

		// ---- 阴影 GPU-driven 每帧槽资源 + 第二个 set 3(同一布局) ----
		const vk::DeviceSize shadowCountsMaxBytes =
			static_cast<vk::DeviceSize>(k_MaxShadowViews) * meshCount * sizeof(uint32_t);
		const vk::DeviceSize shadowVisibleMaxBytes =
			static_cast<vk::DeviceSize>(k_MaxShadowViews) * items.size() * sizeof(uint32_t);
		const vk::DeviceSize shadowCommandMaxBytes =
			static_cast<vk::DeviceSize>(k_MaxShadowViews) * meshCount * sizeof(vk::DrawIndexedIndirectCommand);
		const vk::DeviceSize shadowReadbackBytes = shadowCountsMaxBytes + shadowCommandMaxBytes;

		for (uint32_t slot = 0; slot < k_MaxFramesInFlight; ++slot) {
			GpuShadowDrivenFrame& shadow = m_ShadowDrivenFrames[slot];

			shadow.meshCounts = Buffer(shadowCountsMaxBytes,
				vk::BufferUsageFlagBits::eStorageBuffer |
				vk::BufferUsageFlagBits::eTransferDst |
				vk::BufferUsageFlagBits::eTransferSrc,
				vk::MemoryPropertyFlagBits::eDeviceLocal, m_DeviceContext.get());
			shadow.visibleIds = Buffer(shadowVisibleMaxBytes,
				vk::BufferUsageFlagBits::eStorageBuffer |
				vk::BufferUsageFlagBits::eTransferSrc,
				vk::MemoryPropertyFlagBits::eDeviceLocal, m_DeviceContext.get());
			shadow.commands = Buffer(shadowCommandMaxBytes,
				vk::BufferUsageFlagBits::eStorageBuffer |
				vk::BufferUsageFlagBits::eIndirectBuffer |
				vk::BufferUsageFlagBits::eTransferSrc,
				vk::MemoryPropertyFlagBits::eDeviceLocal, m_DeviceContext.get());
			shadow.frameUbo = Buffer(frameUboBytes, vk::BufferUsageFlagBits::eUniformBuffer,
				vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
				m_DeviceContext.get());
			shadow.frameUboMapped = shadow.frameUbo.map(0, frameUboBytes);

			// 异步回读目标:前段 meshCounts(按最大 view 数预留),后段 commands。
			shadow.readback = Buffer(shadowReadbackBytes, vk::BufferUsageFlagBits::eTransferDst,
				vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
				m_DeviceContext.get());
			shadow.readbackMapped = shadow.readback.map(0, shadowReadbackBytes);
			shadow.lastRecordedFrame = 0;
			shadow.lastRecordedViewCount = 0;

			shadow.descriptorSet = m_DescriptorAllocator.allocateSet(k_GpuDrivenSet);
			m_DescriptorAllocator.writeStorageBuffer(shadow.descriptorSet, k_InstanceDataBinding,
				vk::DescriptorBufferInfo{ .buffer = *m_InstanceDataBuffer.getHandle(),
					.offset = 0, .range = instanceBytes });
			m_DescriptorAllocator.writeStorageBuffer(shadow.descriptorSet, k_BoundsBinding,
				vk::DescriptorBufferInfo{ .buffer = *m_BoundsBuffer.getHandle(),
					.offset = 0, .range = boundsBytes });
			m_DescriptorAllocator.writeStorageBuffer(shadow.descriptorSet, k_InstanceMeshBinding,
				vk::DescriptorBufferInfo{ .buffer = *m_InstanceMeshBuffer.getHandle(),
					.offset = 0, .range = instanceMeshBytes });
			m_DescriptorAllocator.writeStorageBuffer(shadow.descriptorSet, k_MeshCullInfoBinding,
				vk::DescriptorBufferInfo{ .buffer = *m_MeshCullInfoBuffer.getHandle(),
					.offset = 0, .range = meshCullInfoBytes });
			m_DescriptorAllocator.writeStorageBuffer(shadow.descriptorSet, k_MeshCountsBinding,
				vk::DescriptorBufferInfo{ .buffer = *shadow.meshCounts.getHandle(),
					.offset = 0, .range = shadowCountsMaxBytes });
			m_DescriptorAllocator.writeStorageBuffer(shadow.descriptorSet, k_VisibleIdsBinding,
				vk::DescriptorBufferInfo{ .buffer = *shadow.visibleIds.getHandle(),
					.offset = 0, .range = shadowVisibleMaxBytes });
			m_DescriptorAllocator.writeStorageBuffer(shadow.descriptorSet, k_CommandsBinding,
				vk::DescriptorBufferInfo{ .buffer = *shadow.commands.getHandle(),
					.offset = 0, .range = shadowCommandMaxBytes });
			m_DescriptorAllocator.writeUniformBuffer(shadow.descriptorSet, k_FrameCullUboBinding,
				vk::DescriptorBufferInfo{ .buffer = *shadow.frameUbo.getHandle(),
					.offset = 0, .range = frameUboBytes });
		}

		// 阴影级联 HZB build 描述符集(set 7):每档每 mip 一份。
		for (uint32_t c = 0; c < k_ShadowCascadeCount; ++c) {
			for (vk::raii::DescriptorSet& oldSet : m_ShadowHzbBuildSets[c])
				m_DescriptorAllocator.releaseSet(k_ShadowHzbSet, oldSet);
			m_ShadowHzbBuildSets[c].clear();
			const uint32_t mips = m_ShadowHzbMipCount[c];
			m_ShadowHzbBuildSets[c].reserve(mips);
			const vk::DescriptorImageInfo depthInfo{
				.imageView = *m_ShadowImages[c].getView(),
				.imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
			for (uint32_t level = 0; level < mips; ++level) {
				vk::raii::DescriptorSet set = m_DescriptorAllocator.allocateSet(k_ShadowHzbSet);
				m_DescriptorAllocator.writeSampledImages(set, k_ShadowHzbDepthBinding, 0, { depthInfo });
				const vk::DescriptorImageInfo srcInfo{
					.imageView = *m_ShadowHzbStorageViews[c][level == 0 ? 0 : level - 1],
					.imageLayout = vk::ImageLayout::eGeneral };
				const vk::DescriptorImageInfo dstInfo{
					.imageView = *m_ShadowHzbStorageViews[c][level],
					.imageLayout = vk::ImageLayout::eGeneral };
				m_DescriptorAllocator.writeStorageImages(set, k_ShadowHzbSrcBinding, 0, { srcInfo });
				m_DescriptorAllocator.writeStorageImages(set, k_ShadowHzbDstBinding, 0, { dstInfo });
				m_ShadowHzbBuildSets[c].push_back(std::move(set));
			}
		}

		// set 3 新 binding 8(上一帧级联阴影 HZB):所有 set 3 都要写合法值,主 pass 不使用但同一 layout。
		{
			std::vector<vk::DescriptorImageInfo> hzbInfos;
			hzbInfos.reserve(k_ShadowCascadeCount);
			for (uint32_t c = 0; c < k_ShadowCascadeCount; ++c) {
				hzbInfos.push_back(vk::DescriptorImageInfo{
					.imageView = *m_ShadowHzbImages[c].getView(),
					.imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal });
			}
			for (uint32_t slot = 0; slot < k_MaxFramesInFlight; ++slot) {
				m_DescriptorAllocator.writeSampledImages(m_GpuDrivenFrames[slot].descriptorSet,
					k_ShadowHzbBinding, 0, hzbInfos);
				m_DescriptorAllocator.writeSampledImages(m_GpuDrivenFrames[slot].finalDescriptorSet,
					k_ShadowHzbBinding, 0, hzbInfos);
				m_DescriptorAllocator.writeSampledImages(m_ShadowDrivenFrames[slot].descriptorSet,
					k_ShadowHzbBinding, 0, hzbInfos);
			}
		}
		m_ShadowHzbInitialized = false;
		m_PrevShadowCascadeValid = false;
		m_ShadowHzbBuiltLastFrame = {};

		FS_CORE_INFO("GPU-driven 静态数据已上传: {} 实例, {} mesh;"
			" per-frame: meshCounts {}B, visibleIds {}B, commands {}B, frameUbo {}B (x{});"
			" shadow(x{}, max {} views): meshCounts {}B, visibleIds {}B, commands {}B",
			items.size(), meshCount, meshCountsBytes, visibleIdsBytes, commandBytes,
			frameUboBytes, k_MaxFramesInFlight,
			k_MaxFramesInFlight, k_MaxShadowViews, shadowCountsMaxBytes, shadowVisibleMaxBytes,
			shadowCommandMaxBytes);
	}

	void VulkanRendererAPI::ComputeFrustumPlanes(const glm::mat4& viewProj)
	{
		ExtractFrustumPlanes(viewProj, m_CurrentFrustumPlanes);
	}

	// 异步回读:从本帧槽的 host 可见 readback 内存里读 meshCounts 和 commands,
	// 求和得到 GPU 实际可见 / 剔除的实例总数,逐 mesh 核对 commands.instanceCount
	// 和 meshCounts 一致,并把每 mesh 可见数写到 <OutputDir>/cull_meshes.txt
	// (分布变化时才重写)。只在帧首等过本槽 fence 之后调;滞后 k_MaxFramesInFlight 帧。
	void VulkanRendererAPI::ConsumeCullReadback(uint32_t frameSlot)
	{
		GpuDrivenFrame& gpuFrame = m_GpuDrivenFrames[frameSlot];
		if (gpuFrame.lastRecordedFrame == 0 || gpuFrame.readbackMapped == nullptr)
			return;

		const uint64_t sourceFrame = gpuFrame.lastRecordedFrame;
		gpuFrame.lastRecordedFrame = 0;

		const uint32_t meshCount = static_cast<uint32_t>(m_Meshes.size());
		const vk::DeviceSize meshCountsBytes =
			static_cast<vk::DeviceSize>(meshCount) * sizeof(uint32_t);
		const bool hzbOnThisFrame = gpuFrame.lastRecordedHzbOn;
		const auto* bytes = static_cast<const uint8_t*>(gpuFrame.readbackMapped);

		std::vector<uint32_t> meshCounts(meshCount);
		memcpy(meshCounts.data(), bytes, static_cast<size_t>(meshCountsBytes));
		std::vector<vk::DrawIndexedIndirectCommand> commands(meshCount);
		memcpy(commands.data(), bytes + meshCountsBytes,
			static_cast<size_t>(meshCount) * sizeof(vk::DrawIndexedIndirectCommand));

		uint64_t visible = 0;
		uint64_t commandInstances = 0;
		uint32_t mismatches = 0;
		for (uint32_t m = 0; m < meshCount; ++m) {
			visible += meshCounts[m];
			if (!hzbOnThisFrame) {
				commandInstances += commands[m].instanceCount;
				if (commands[m].instanceCount != meshCounts[m]) {
					if (mismatches < 8) {
						FS_CORE_ERROR("cull async readback mismatch mesh {}: meshCounts={} commands.instanceCount={}",
							m, meshCounts[m], commands[m].instanceCount);
					}
					++mismatches;
				}
			}
		}
		if (mismatches > 0) {
			FS_CORE_ERROR("cull async readback: {} mesh count mismatches (source frame {})",
				mismatches, sourceFrame);
		}

		// 名单 A counts 在回读缓冲最后一段:阶段 1 的可见数(视锥 + 上一帧 HZB)。
		uint64_t phase1Visible = visible;
		if (hzbOnThisFrame) {
			const vk::DeviceSize commandBytes =
				static_cast<vk::DeviceSize>(meshCount) * sizeof(vk::DrawIndexedIndirectCommand);
			std::vector<uint32_t> countsA(meshCount);
			memcpy(countsA.data(), bytes + meshCountsBytes + commandBytes,
				static_cast<size_t>(meshCountsBytes));
			phase1Visible = 0;
			for (uint32_t m = 0; m < meshCount; ++m)
				phase1Visible += countsA[m];
		}

		const uint64_t total = InstanceTable().size();
		const uint64_t culled = total >= visible ? total - visible : 0;

		m_CullStatsSourceFrame = sourceFrame;
		m_CullVisible = visible;
		m_CullCulled = culled;
		m_CullPhase1Visible = hzbOnThisFrame ? phase1Visible : visible;
		m_CullStatsValid = true;

		if (visible != m_LastLoggedCullVisible || culled != m_LastLoggedCullCulled) {
			m_LastLoggedCullVisible = visible;
			m_LastLoggedCullCulled = culled;
			FS_CORE_INFO("cull async readback (source frame {}): visible {}/{}, culled {}, "
				"command instance sum {}, mismatches {}",
				sourceFrame, visible, total, culled, commandInstances, mismatches);
		}

		// 每 mesh 可见数写文本文件;分布(不只是总数)变了才重写。
		if (meshCounts != m_LastWrittenCullCounts) {
			m_LastWrittenCullCounts = meshCounts;
			const std::filesystem::path path =
				std::filesystem::path(Diagnostics::Session::Get().OutputDir()) / "cull_meshes.txt";
			std::ofstream out(path, std::ios::out | std::ios::trunc);
			if (!out) {
				FS_CORE_WARN("cull async readback: 写不了 {}", path.string());
			}
			else {
				out << "# cull per-mesh visible counts (async readback, rewritten when distribution changes)\n";
				out << "source_frame " << sourceFrame << "\n";
				out << "total " << total << "\n";
				out << "visible " << visible << "\n";
				out << "culled " << culled << "\n";
				out << "command_instance_sum " << commandInstances << "\n";
				out << "command_count_mismatches " << mismatches << "\n";
				out << "mesh_count " << meshCount << "\n";
				out << "# mesh_id visible_count\n";
				for (uint32_t m = 0; m < meshCount; ++m)
					out << m << ' ' << meshCounts[m] << '\n';
			}
		}
	}

	// 诊断回读:把指定帧槽的 commands / meshCounts / visibleIds 拷回 host,
	// 和 CPU 用同一组平面算出的参考剔除逐 mesh 比对,并把该帧的 mainInstances
	// 改成 GPU 实际可见数。只在 FS_CULL_READBACK_FRAME 指定的那一帧调用。
	void VulkanRendererAPI::ValidateCullReadback(uint32_t frameSlot)
	{
		const std::vector<Instance>& items = InstanceTable();
		const InstanceRegistry& registry = Registry();
		const uint32_t instanceCount = static_cast<uint32_t>(items.size());
		const uint32_t meshCount = static_cast<uint32_t>(m_Meshes.size());
		const GpuDrivenFrame& frame = m_GpuDrivenFrames[frameSlot];
		const bool hzbOnFrame = frame.lastRecordedHzbOn && m_HzbHasContent;

		const vk::DeviceSize meshCountsBytes = static_cast<vk::DeviceSize>(meshCount) * sizeof(uint32_t);
		const vk::DeviceSize visibleIdsBytes = static_cast<vk::DeviceSize>(instanceCount) * sizeof(uint32_t);
		const vk::DeviceSize commandBytes =
			static_cast<vk::DeviceSize>(meshCount) * sizeof(vk::DrawIndexedIndirectCommand);
		const vk::DeviceSize countsStride = AlignStorageRegion(meshCountsBytes);
		const vk::DeviceSize visibleStride = AlignStorageRegion(visibleIdsBytes);
		const vk::DeviceSize commandStride = AlignStorageRegion(commandBytes);
		const vk::DeviceSize countsOffset = hzbOnFrame ? countsStride : 0;
		const vk::DeviceSize visibleOffset = hzbOnFrame ? visibleStride : 0;
		const vk::DeviceSize commandOffset = hzbOnFrame ? commandStride : 0;

		const auto readbackBuffer = [&](const Buffer& src, vk::DeviceSize offset,
			vk::DeviceSize bytes) -> std::vector<uint8_t>
		{
			Buffer staging(bytes, vk::BufferUsageFlagBits::eTransferDst,
				vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
				m_DeviceContext.get());
			staging.copyBuffer(src.getHandle(), offset, 0, bytes, m_TransientPool);
			std::vector<uint8_t> result(static_cast<size_t>(bytes));
			memcpy(result.data(), staging.map(0, bytes), static_cast<size_t>(bytes));
			staging.unmap();
			return result;
		};

		const std::vector<vk::DrawIndexedIndirectCommand> gpuCommands =
			[&] {
				const std::vector<uint8_t> bytes = readbackBuffer(frame.commands, commandOffset, commandBytes);
				std::vector<vk::DrawIndexedIndirectCommand> out(meshCount);
				memcpy(out.data(), bytes.data(), static_cast<size_t>(commandBytes));
				return out;
			}();

		const std::vector<uint32_t> gpuMeshCounts =
			[&] {
				const std::vector<uint8_t> bytes = readbackBuffer(frame.meshCounts, countsOffset, meshCountsBytes);
				std::vector<uint32_t> out(meshCount);
				memcpy(out.data(), bytes.data(), static_cast<size_t>(meshCountsBytes));
				return out;
			}();

		const std::vector<uint32_t> gpuVisibleIds =
			[&] {
				const std::vector<uint8_t> bytes = readbackBuffer(frame.visibleIds, visibleOffset, visibleIdsBytes);
				std::vector<uint32_t> out(instanceCount);
				memcpy(out.data(), bytes.data(), static_cast<size_t>(visibleIdsBytes));
				return out;
			}();

		// HZB ON 时:回读整条 HZB 链,先核对各级 max/min 归约内部一致,再用它做 CPU 参考遮挡测试。
		std::vector<float> hzbData;
		std::vector<float> hzbMinData;
		std::vector<size_t> hzbOffsets;
		uint32_t hzbBuildMismatches = 0;
		uint32_t hzbMinBuildMismatches = 0;
		if (hzbOnFrame) {
			const uint32_t mipCount = m_HzbMipCount;
			size_t totalFloats = 0;
			for (uint32_t k = 0; k < mipCount; ++k) {
				hzbOffsets.push_back(totalFloats);
				totalFloats += static_cast<size_t>(std::max(1u, m_HzbBaseW >> k)) *
					std::max(1u, m_HzbBaseH >> k);
			}
			const vk::DeviceSize hzbBytes = static_cast<vk::DeviceSize>(totalFloats) * sizeof(float);
			Buffer staging(hzbBytes, vk::BufferUsageFlagBits::eTransferDst,
				vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
				m_DeviceContext.get());
			Buffer minStaging(hzbBytes, vk::BufferUsageFlagBits::eTransferDst,
				vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
				m_DeviceContext.get());
			vk::raii::CommandBuffer cmd = beginSingleTimeCommands(m_DeviceContext.get(), m_TransientPool);
			const auto toSrcBarrier = [&](vk::Image image) {
				vk::ImageMemoryBarrier b{};
				b.oldLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
				b.newLayout = vk::ImageLayout::eTransferSrcOptimal;
				b.srcQueueFamilyIndex = vk::QueueFamilyIgnored;
				b.dstQueueFamilyIndex = vk::QueueFamilyIgnored;
				b.image = image;
				b.subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
					.baseMipLevel = 0, .levelCount = VK_REMAINING_MIP_LEVELS,
					.baseArrayLayer = 0, .layerCount = 1 };
				b.srcAccessMask = vk::AccessFlagBits::eShaderRead;
				b.dstAccessMask = vk::AccessFlagBits::eTransferRead;
				return b;
			};
			cmd.pipelineBarrier(vk::PipelineStageFlagBits::eComputeShader, vk::PipelineStageFlagBits::eTransfer,
				{}, {}, nullptr, toSrcBarrier(*m_HzbImage.getHandle()));
			cmd.pipelineBarrier(vk::PipelineStageFlagBits::eComputeShader, vk::PipelineStageFlagBits::eTransfer,
				{}, {}, nullptr, toSrcBarrier(*m_HzbMinImage.getHandle()));
			for (uint32_t k = 0; k < mipCount; ++k) {
				const uint32_t w = std::max(1u, m_HzbBaseW >> k);
				const uint32_t h = std::max(1u, m_HzbBaseH >> k);
				const vk::BufferImageCopy region{
					.bufferOffset = static_cast<vk::DeviceSize>(hzbOffsets[k]) * sizeof(float),
					.bufferRowLength = 0, .bufferImageHeight = 0,
					.imageSubresource = { .aspectMask = vk::ImageAspectFlagBits::eColor, .mipLevel = k,
						.baseArrayLayer = 0, .layerCount = 1 },
					.imageOffset = { 0, 0, 0 }, .imageExtent = { w, h, 1 } };
				cmd.copyImageToBuffer(*m_HzbImage.getHandle(),
					vk::ImageLayout::eTransferSrcOptimal, *staging.getHandle(), region);
				cmd.copyImageToBuffer(*m_HzbMinImage.getHandle(),
					vk::ImageLayout::eTransferSrcOptimal, *minStaging.getHandle(), region);
			}
			const auto toReadBarrier = [&](vk::Image image) {
				vk::ImageMemoryBarrier b{};
				b.oldLayout = vk::ImageLayout::eTransferSrcOptimal;
				b.newLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
				b.srcQueueFamilyIndex = vk::QueueFamilyIgnored;
				b.dstQueueFamilyIndex = vk::QueueFamilyIgnored;
				b.image = image;
				b.subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
					.baseMipLevel = 0, .levelCount = VK_REMAINING_MIP_LEVELS,
					.baseArrayLayer = 0, .layerCount = 1 };
				b.srcAccessMask = vk::AccessFlagBits::eTransferRead;
				b.dstAccessMask = vk::AccessFlagBits::eShaderRead;
				return b;
			};
			cmd.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eComputeShader,
				{}, {}, nullptr, toReadBarrier(*m_HzbImage.getHandle()));
			cmd.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eComputeShader,
				{}, {}, nullptr, toReadBarrier(*m_HzbMinImage.getHandle()));
			endSingleTimeCommands(m_DeviceContext.get(), cmd);

			hzbData.resize(totalFloats);
			memcpy(hzbData.data(), staging.map(0, hzbBytes), static_cast<size_t>(hzbBytes));
			staging.unmap();
			hzbMinData.resize(totalFloats);
			memcpy(hzbMinData.data(), minStaging.map(0, hzbBytes), static_cast<size_t>(hzbBytes));
			minStaging.unmap();

			// 内部一致:每级纹素 == 上一级 2x2 子纹素的 max / min(只统计存在的子纹素)。
			for (uint32_t k = 1; k < mipCount; ++k) {
				const uint32_t w = std::max(1u, m_HzbBaseW >> k);
				const uint32_t h = std::max(1u, m_HzbBaseH >> k);
				const float* dst = hzbData.data() + hzbOffsets[k];
				const float* src = hzbData.data() + hzbOffsets[k - 1];
				const float* minDst = hzbMinData.data() + hzbOffsets[k];
				const float* minSrc = hzbMinData.data() + hzbOffsets[k - 1];
				const uint32_t sw = std::max(1u, m_HzbBaseW >> (k - 1));
				const uint32_t sh = std::max(1u, m_HzbBaseH >> (k - 1));
				for (uint32_t y = 0; y < h; ++y) {
					for (uint32_t x = 0; x < w; ++x) {
						float expected = 0.0f;
						float expectedMin = 1.0f;
						for (uint32_t dy = 0; dy < 2; ++dy) {
							for (uint32_t dx = 0; dx < 2; ++dx) {
								const uint32_t sx = x * 2 + dx;
								const uint32_t sy = y * 2 + dy;
								if (sx >= sw || sy >= sh)
									continue;
								expected = std::max(expected, src[sy * sw + sx]);
								expectedMin = std::min(expectedMin, minSrc[sy * sw + sx]);
							}
						}
						if (std::fabs(dst[y * w + x] - expected) > 1e-6f) {
							if (hzbBuildMismatches < 8)
								FS_CORE_ERROR("HZB build mismatch mip {} ({},{}): gpu={} cpu={}",
									k, x, y, dst[y * w + x], expected);
							++hzbBuildMismatches;
						}
						if (std::fabs(minDst[y * w + x] - expectedMin) > 1e-6f) {
							if (hzbMinBuildMismatches < 8)
								FS_CORE_ERROR("HZB min build mismatch mip {} ({},{}): gpu={} cpu={}",
									k, x, y, minDst[y * w + x], expectedMin);
							++hzbMinBuildMismatches;
						}
					}
				}
			}
		}

		// CPU 参考:视锥和 cull.slang 同样的中心/半长测试;HZB ON 时用回读的 HZB 做遮挡测试。
		const std::vector<glm::vec4>& boundsMin = registry.boundsMin();
		const std::vector<glm::vec4>& boundsMax = registry.boundsMax();
		const glm::mat4 cpuVP = m_PrevMainVP; // 本帧记录结束时写入的当前帧 VP
		const auto cpuOccludedByHzb = [&](uint32_t i) -> bool {
			if (!hzbOnFrame)
				return false;
			const glm::vec3 mn = glm::vec3(boundsMin[i]);
			const glm::vec3 mx = glm::vec3(boundsMax[i]);
			const float screenW = static_cast<float>(m_HzbScreenW);
			const float screenH = static_cast<float>(m_HzbScreenH);
			const int mipCount = static_cast<int>(m_HzbMipCount);
			float minX = 1e30f, minY = 1e30f, maxX = -1e30f, maxY = -1e30f;
			float nearDepth = 1e30f;
			for (int c = 0; c < 8; ++c) {
				const glm::vec3 p = glm::vec3((c & 1) ? mx.x : mn.x,
					(c & 2) ? mx.y : mn.y, (c & 4) ? mx.z : mn.z);
				const glm::vec4 clip = cpuVP * glm::vec4(p, 1.0f);
				if (clip.w <= 1e-4f)
					return false;
				const glm::vec3 ndc = glm::vec3(clip) / clip.w;
				if (ndc.z < 0.0f || ndc.z > 1.0f)
					return false;
				const float px = (ndc.x * 0.5f + 0.5f) * screenW;
				const float py = (ndc.y * 0.5f + 0.5f) * screenH;
				if (px < 0.0f || py < 0.0f || px > screenW || py > screenH)
					return false;
				minX = std::min(minX, px); maxX = std::max(maxX, px);
				minY = std::min(minY, py); maxY = std::max(maxY, py);
				nearDepth = std::min(nearDepth, ndc.z);
			}
			const float maxExtent = std::max(maxX - minX, maxY - minY);
			int level = 0;
			if (maxExtent > 2.0f)
				level = static_cast<int>(std::ceil(std::log2(maxExtent))) - 1;
			level = std::clamp(level, 0, mipCount - 1);
			const int block = 1 << (level + 1);
			const int mipW = static_cast<int>(std::max(1u, m_HzbBaseW >> level));
			const int mipH = static_cast<int>(std::max(1u, m_HzbBaseH >> level));
			const int x0 = std::clamp(static_cast<int>(std::floor(minX / static_cast<float>(block))), 0, mipW - 1);
			const int x1 = std::clamp(static_cast<int>(std::floor(maxX / static_cast<float>(block))), 0, mipW - 1);
			const int y0 = std::clamp(static_cast<int>(std::floor(minY / static_cast<float>(block))), 0, mipH - 1);
			const int y1 = std::clamp(static_cast<int>(std::floor(maxY / static_cast<float>(block))), 0, mipH - 1);
			const float* src = hzbData.data() + hzbOffsets[level];
			float farthest = 0.0f;
			for (int ty = y0; ty <= y1; ++ty)
				for (int tx = x0; tx <= x1; ++tx)
					farthest = std::max(farthest, src[ty * mipW + tx]);
			return farthest + 1e-5f < nearDepth;
		};

		std::vector<uint8_t> cpuVisible(instanceCount, 0);
		std::vector<uint32_t> cpuCounts(meshCount, 0);
		uint32_t cpuTotal = 0;
		for (uint32_t i = 0; i < instanceCount; ++i) {
			const glm::vec3 center = (glm::vec3(boundsMin[i]) + glm::vec3(boundsMax[i])) * 0.5f;
			const glm::vec3 extent = (glm::vec3(boundsMax[i]) - glm::vec3(boundsMin[i])) * 0.5f;
			bool visible = true;
			for (const glm::vec4& plane : m_CurrentFrustumPlanes) {
				const float distance = glm::dot(glm::vec3(plane), center) + plane.w;
				const float radius = glm::dot(glm::abs(glm::vec3(plane)), extent);
				if (distance + radius < 0.0f) {
					visible = false;
					break;
				}
			}
			if (visible && hzbOnFrame && cpuOccludedByHzb(i))
				visible = false;
			cpuVisible[i] = visible ? 1 : 0;
			if (visible) {
				if (items[i].meshId < meshCount)
					++cpuCounts[items[i].meshId];
				++cpuTotal;
			}
		}

		uint32_t gpuTotal = 0;
		uint32_t mismatches = 0;
		uint32_t invalidIds = 0;
		uint32_t duplicates = 0;
		std::vector<uint8_t> seen(instanceCount, 0);
		const std::vector<uint32_t>& meshBase = registry.meshBase();

		for (uint32_t m = 0; m < meshCount; ++m) {
			const Mesh& mesh = m_Meshes[m];
			const vk::DrawIndexedIndirectCommand& cmd = gpuCommands[m];
			uint32_t count = 0;
			if (hzbOnFrame) {
				// mesh 主 pass 路径:名单 B 由主 pass task 写,没有间接命令数组可核。
				count = gpuMeshCounts[m];
				if (count != cpuCounts[m]) {
					if (mismatches < 8) {
						FS_CORE_ERROR("cull readback mismatch mesh {}: count={} cpu={}",
							m, count, cpuCounts[m]);
					}
					++mismatches;
				}
			}
			else {
				if (cmd.instanceCount != gpuMeshCounts[m] || cmd.instanceCount != cpuCounts[m]) {
					if (mismatches < 8) {
						FS_CORE_ERROR("cull readback mismatch mesh {}: command={} count={} cpu={}",
							m, cmd.instanceCount, gpuMeshCounts[m], cpuCounts[m]);
					}
					++mismatches;
				}
				if (cmd.indexCount != mesh.indexCount || cmd.firstIndex != mesh.firstIndex ||
					cmd.vertexOffset != static_cast<int32_t>(mesh.firstVertex) ||
					cmd.firstInstance != meshBase[m]) {
					if (mismatches < 8)
						FS_CORE_ERROR("cull readback command field mismatch mesh {}", m);
					++mismatches;
				}
				count = cmd.instanceCount;
			}
			gpuTotal += count;

			for (uint32_t slot = 0; slot < count && slot < instanceCount; ++slot) {
				const uint32_t index = meshBase[m] + slot;
				if (index >= instanceCount) { ++invalidIds; continue; }
				const uint32_t id = gpuVisibleIds[index];
				if (id >= instanceCount || items[id].meshId != m || !cpuVisible[id]) {
					if (invalidIds < 8)
						FS_CORE_ERROR("cull readback invalid visibleIds edge: mesh {} slot {} id {}", m, slot, id);
					++invalidIds;
					continue;
				}
				if (seen[id] != 0)
					++duplicates;
				seen[id] = 1;
			}
		}

		if (gpuTotal != cpuTotal) {
			FS_CORE_ERROR("cull readback total mismatch: gpu={} cpu={}", gpuTotal, cpuTotal);
			++mismatches;
		}
		if (invalidIds > 0 || duplicates > 0)
			FS_CORE_ERROR("cull readback visibleIds problems: invalid={} duplicates={}", invalidIds, duplicates);

		Diagnostics::Session::Get().Counters().mainInstances = gpuTotal;

		FS_CORE_INFO("cull readback: gpu visible {}/{} (culled {}), meshes={}, mismatches={}, invalidIds={}, duplicates={}, hzb={}, hzbBuildMismatches={}, hzbMinBuildMismatches={}",
			gpuTotal, instanceCount, instanceCount - gpuTotal, meshCount, mismatches, invalidIds, duplicates,
			hzbOnFrame ? 1 : 0, hzbBuildMismatches, hzbMinBuildMismatches);
	}

	// 阴影异步回读:读回每个 view 的 meshCounts 和 commands(滞后 k_MaxFramesInFlight 帧),
	// 求每 view 可见数、总可见 pair 和剔除 pair,核对 commands 与 counts 一致;
	// 分布变化时写 <OutputDir>/shadow_cull_views.txt。
	void VulkanRendererAPI::ConsumeShadowCullReadback(uint32_t frameSlot)
	{
		GpuShadowDrivenFrame& shadowFrame = m_ShadowDrivenFrames[frameSlot];
		if (shadowFrame.lastRecordedFrame == 0 || shadowFrame.readbackMapped == nullptr)
			return;

		const uint64_t sourceFrame = shadowFrame.lastRecordedFrame;
		const uint32_t viewCount = shadowFrame.lastRecordedViewCount;
		shadowFrame.lastRecordedFrame = 0;
		if (viewCount == 0)
			return;

		const uint32_t meshCount = static_cast<uint32_t>(m_Meshes.size());
		const std::vector<Instance>& items = InstanceTable();
		const vk::DeviceSize countsBytes =
			static_cast<vk::DeviceSize>(viewCount) * meshCount * sizeof(uint32_t);
		const vk::DeviceSize countsRegionMaxBytes =
			static_cast<vk::DeviceSize>(k_MaxShadowViews) * meshCount * sizeof(uint32_t);
		const vk::DeviceSize commandBytes =
			static_cast<vk::DeviceSize>(viewCount) * meshCount * sizeof(vk::DrawIndexedIndirectCommand);
		const auto* bytes = static_cast<const uint8_t*>(shadowFrame.readbackMapped);

		std::vector<uint32_t> meshCounts(static_cast<size_t>(viewCount) * meshCount);
		memcpy(meshCounts.data(), bytes, static_cast<size_t>(countsBytes));
		std::vector<vk::DrawIndexedIndirectCommand> commands(
			static_cast<size_t>(viewCount) * meshCount);
		memcpy(commands.data(), bytes + countsRegionMaxBytes, static_cast<size_t>(commandBytes));

		uint64_t casterCount = 0;
		for (const Instance& instance : items) {
			if (instance.castsShadow)
				++casterCount;
		}

		std::vector<uint32_t> viewVisible(viewCount, 0);
		uint64_t visiblePairs = 0;
		uint64_t commandInstances = 0;
		uint32_t mismatches = 0;
		for (uint32_t v = 0; v < viewCount; ++v) {
			for (uint32_t m = 0; m < meshCount; ++m) {
				const uint32_t index = v * meshCount + m;
				const uint32_t count = meshCounts[index];
				viewVisible[v] += count;
				commandInstances += commands[index].instanceCount;
				if (commands[index].instanceCount != count) {
					if (mismatches < 8) {
						FS_CORE_ERROR("shadow cull async readback mismatch view {} mesh {}: "
							"meshCounts={} commands.instanceCount={}",
							v, m, count, commands[index].instanceCount);
					}
					++mismatches;
				}
			}
			visiblePairs += viewVisible[v];
		}
		if (mismatches > 0) {
			FS_CORE_ERROR("shadow cull async readback: {} mismatches (source frame {})",
				mismatches, sourceFrame);
		}

		const uint64_t totalPairs = static_cast<uint64_t>(viewCount) * casterCount;
		const uint64_t culledPairs = totalPairs >= visiblePairs ? totalPairs - visiblePairs : 0;

		m_ShadowCullSourceFrame = sourceFrame;
		m_ShadowCullViewCount = viewCount;
		m_ShadowCullVisiblePairs = visiblePairs;
		m_ShadowCullCulledPairs = culledPairs;
		m_ShadowCullStatsValid = true;

		if (visiblePairs != m_LastLoggedShadowVisible || culledPairs != m_LastLoggedShadowCulled) {
			m_LastLoggedShadowVisible = visiblePairs;
			m_LastLoggedShadowCulled = culledPairs;
			FS_CORE_INFO("shadow cull async readback (source frame {}): views {}, "
				"visible pairs {}/{}, culled pairs {}, command instance sum {}, mismatches {}",
				sourceFrame, viewCount, visiblePairs, totalPairs, culledPairs,
				commandInstances, mismatches);
		}

		if (viewVisible != m_LastWrittenShadowViewCounts) {
			m_LastWrittenShadowViewCounts = viewVisible;
			const std::filesystem::path path =
				std::filesystem::path(Diagnostics::Session::Get().OutputDir()) / "shadow_cull_views.txt";
			std::ofstream out(path, std::ios::out | std::ios::trunc);
			if (!out) {
				FS_CORE_WARN("shadow cull async readback: 写不了 {}", path.string());
			}
			else {
				out << "# shadow cull per-view visible counts (async readback, rewritten when distribution changes)\n";
				out << "# view kind light face visible caster_total\n";
				out << "source_frame " << sourceFrame << "\n";
				out << "view_count " << viewCount << "\n";
				out << "caster_instances " << casterCount << "\n";
				out << "visible_pairs " << visiblePairs << "\n";
				out << "culled_pairs " << culledPairs << "\n";
				out << "command_count_mismatches " << mismatches << "\n";
				for (uint32_t v = 0; v < viewCount; ++v) {
					if (v < k_ShadowCascadeCount) {
						out << v << " cascade -1 -1 " << viewVisible[v] << ' ' << casterCount << '\n';
					}
					else {
						const uint32_t rem = v - k_ShadowCascadeCount;
						out << v << " point_light " << rem / k_PointShadowFaceCount
							<< ' ' << rem % k_PointShadowFaceCount << ' '
							<< viewVisible[v] << ' ' << casterCount << '\n';
					}
				}
			}
		}
	}

	// 诊断回读:把阴影每帧槽的 commands / meshCounts / visibleIds 拷回 host,和 CPU 用
	// m_ShadowViewPlanes 算出的参考剔除逐 view 逐 mesh 比对。只在 FS_CULL_READBACK_FRAME
	// 指定的那一帧调用(紧跟 ValidateCullReadback 之后)。
	void VulkanRendererAPI::ValidateShadowCullReadback(uint32_t frameSlot)
	{
		const std::vector<Instance>& items = InstanceTable();
		const InstanceRegistry& registry = Registry();
		const uint32_t instanceCount = static_cast<uint32_t>(items.size());
		const uint32_t meshCount = static_cast<uint32_t>(m_Meshes.size());
		const uint32_t viewCount = m_ShadowViewCount;
		const GpuShadowDrivenFrame& frame = m_ShadowDrivenFrames[frameSlot];
		FS_CORE_ASSERT(viewCount <= k_MaxShadowViews, "阴影 view 数超过上限");
		if (viewCount == 0)
			return;

		const auto readbackBuffer = [&](const Buffer& src, vk::DeviceSize bytes) -> std::vector<uint8_t>
		{
			Buffer staging(bytes, vk::BufferUsageFlagBits::eTransferDst,
				vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
				m_DeviceContext.get());
			staging.copyBuffer(src.getHandle(), 0, 0, bytes, m_TransientPool);
			std::vector<uint8_t> result(static_cast<size_t>(bytes));
			memcpy(result.data(), staging.map(0, bytes), static_cast<size_t>(bytes));
			staging.unmap();
			return result;
		};

		const size_t entryCount = static_cast<size_t>(viewCount) * meshCount;
		const vk::DeviceSize commandBytes =
			static_cast<vk::DeviceSize>(entryCount) * sizeof(vk::DrawIndexedIndirectCommand);
		const std::vector<vk::DrawIndexedIndirectCommand> gpuCommands =
			[&] {
				const std::vector<uint8_t> bytes = readbackBuffer(frame.commands, commandBytes);
				std::vector<vk::DrawIndexedIndirectCommand> out(entryCount);
				memcpy(out.data(), bytes.data(), static_cast<size_t>(commandBytes));
				return out;
			}();
		const vk::DeviceSize meshCountsBytes = static_cast<vk::DeviceSize>(entryCount) * sizeof(uint32_t);
		const std::vector<uint32_t> gpuMeshCounts =
			[&] {
				const std::vector<uint8_t> bytes = readbackBuffer(frame.meshCounts, meshCountsBytes);
				std::vector<uint32_t> out(entryCount);
				memcpy(out.data(), bytes.data(), static_cast<size_t>(meshCountsBytes));
				return out;
			}();
		const vk::DeviceSize visibleIdsBytes =
			static_cast<vk::DeviceSize>(viewCount) * instanceCount * sizeof(uint32_t);
		const std::vector<uint32_t> gpuVisibleIds =
			[&] {
				const std::vector<uint8_t> bytes = readbackBuffer(frame.visibleIds, visibleIdsBytes);
				std::vector<uint32_t> out(static_cast<size_t>(viewCount) * instanceCount);
				memcpy(out.data(), bytes.data(), static_cast<size_t>(visibleIdsBytes));
				return out;
			}();

		// CPU 参考:和 cull.slang 同样的中心/半长测试,按 view 分别算,外加 castsShadow 过滤。
		const std::vector<glm::vec4>& boundsMin = registry.boundsMin();
		const std::vector<glm::vec4>& boundsMax = registry.boundsMax();
		const std::vector<uint32_t>& meshBase = registry.meshBase();
		std::vector<uint8_t> cpuVisible(static_cast<size_t>(viewCount) * instanceCount, 0);
		std::vector<uint32_t> cpuCounts(entryCount, 0);
		for (uint32_t v = 0; v < viewCount; ++v) {
			const auto& planes = m_ShadowViewPlanes[v];
			for (uint32_t i = 0; i < instanceCount; ++i) {
				if (!items[i].castsShadow)
					continue;
				const glm::vec3 center = (glm::vec3(boundsMin[i]) + glm::vec3(boundsMax[i])) * 0.5f;
				const glm::vec3 extent = (glm::vec3(boundsMax[i]) - glm::vec3(boundsMin[i])) * 0.5f;
				bool visible = true;
				for (const glm::vec4& plane : planes) {
					const float distance = glm::dot(glm::vec3(plane), center) + plane.w;
					const float radius = glm::dot(glm::abs(glm::vec3(plane)), extent);
					if (distance + radius < 0.0f) {
						visible = false;
						break;
					}
				}
				if (!visible)
					continue;
				cpuVisible[static_cast<size_t>(v) * instanceCount + i] = 1;
				if (items[i].meshId < meshCount)
					++cpuCounts[v * meshCount + items[i].meshId];
			}
		}

		uint32_t gpuTotal = 0;
		uint32_t cpuTotal = 0;
		uint32_t mismatches = 0;
		uint32_t invalidIds = 0;
		uint32_t duplicates = 0;
		std::vector<uint8_t> seen(instanceCount, 0);
		for (uint32_t v = 0; v < viewCount; ++v) {
			std::fill(seen.begin(), seen.end(), 0);
			for (uint32_t m = 0; m < meshCount; ++m) {
				const uint32_t entry = v * meshCount + m;
				const Mesh& mesh = m_Meshes[m];
				const vk::DrawIndexedIndirectCommand& cmd = gpuCommands[entry];
				if (cmd.instanceCount != gpuMeshCounts[entry] ||
					cmd.instanceCount != cpuCounts[entry]) {
					if (mismatches < 8) {
						FS_CORE_ERROR("shadow cull readback mismatch view {} mesh {}: "
							"command={} count={} cpu={}",
							v, m, cmd.instanceCount, gpuMeshCounts[entry], cpuCounts[entry]);
					}
					++mismatches;
				}
				if (cmd.indexCount != mesh.indexCount || cmd.firstIndex != mesh.firstIndex ||
					cmd.vertexOffset != static_cast<int32_t>(mesh.firstVertex) ||
					cmd.firstInstance != v * instanceCount + meshBase[m]) {
					if (mismatches < 8)
						FS_CORE_ERROR("shadow cull readback command field mismatch view {} mesh {}", v, m);
					++mismatches;
				}
				gpuTotal += cmd.instanceCount;
				for (uint32_t slot = 0; slot < cmd.instanceCount && slot < instanceCount; ++slot) {
					const uint32_t listIndex = v * instanceCount + meshBase[m] + slot;
					if (listIndex >= static_cast<uint32_t>(viewCount) * instanceCount) {
						++invalidIds;
						continue;
					}
					const uint32_t id = gpuVisibleIds[listIndex];
					if (id >= instanceCount || items[id].meshId != m || !items[id].castsShadow ||
						cpuVisible[static_cast<size_t>(v) * instanceCount + id] == 0) {
						if (invalidIds < 8) {
							FS_CORE_ERROR("shadow cull readback invalid visibleIds edge: "
								"view {} mesh {} slot {} id {}", v, m, slot, id);
						}
						++invalidIds;
						continue;
					}
					if (seen[id] != 0)
						++duplicates;
					seen[id] = 1;
				}
			}
			for (uint32_t m = 0; m < meshCount; ++m)
				cpuTotal += cpuCounts[v * meshCount + m];
		}

		if (gpuTotal != cpuTotal) {
			FS_CORE_ERROR("shadow cull readback total mismatch: gpu={} cpu={}", gpuTotal, cpuTotal);
			++mismatches;
		}
		if (invalidIds > 0 || duplicates > 0) {
			FS_CORE_ERROR("shadow cull readback visibleIds problems: invalid={} duplicates={}",
				invalidIds, duplicates);
		}

		FS_CORE_INFO("shadow cull readback: views={}, gpu visible pairs={}, cpu pairs={}, "
			"mismatches={}, invalidIds={}, duplicates={}",
			viewCount, gpuTotal, cpuTotal, mismatches, invalidIds, duplicates);
	}

	MeshId VulkanRendererAPI::CreateMesh(const MeshVertex* vertices, uint32_t vertexCount,
		const uint32_t* indices, uint32_t indexCount,
		const ClusterizedMeshData* clusters)
	{
		if (vertices == nullptr || vertexCount == 0)
			return k_InvalidMeshId;
		if (indexCount > 0 && indices == nullptr)
			return k_InvalidMeshId;

		// 几何不再写旧的整 mesh 大 VB/IB:集群 VB + legacy 索引(指向集群 VB)就是唯一一份。
		Mesh mesh{};
		mesh.firstVertex = 0;
		mesh.vertexCount = vertexCount;
		mesh.firstIndex  = 0;
		mesh.indexCount  = 0;
		mesh.aabbMin = vertices[0].position;
		mesh.aabbMax = vertices[0].position;
		for (uint32_t i = 1; i < vertexCount; ++i) {
			mesh.aabbMin = glm::min(mesh.aabbMin, vertices[i].position);
			mesh.aabbMax = glm::max(mesh.aabbMax, vertices[i].position);
		}

		// cluster 化数据:有烘焙数据用烘焙数据,否则现场按 LOD0 切簇。
		ClusterizedMeshData fallback;
		const ClusterizedMeshData* source = clusters;
		if (source == nullptr || source->Empty()) {
			BuildSingleLodClusterized(vertices, vertexCount, indices, indexCount, fallback);
			source = &fallback;
		}
		if (!source->Empty()) {
			const uint32_t clusterBase = static_cast<uint32_t>(m_ClusterData.clustersCull.size());
			const uint32_t vertexBase = static_cast<uint32_t>(m_ClusterData.vertices.size());
			const uint32_t indexBase = static_cast<uint32_t>(m_ClusterData.indices.size());
			const uint32_t lodBase = static_cast<uint32_t>(m_ClusterData.lods.size());
			const uint32_t legacyBase = static_cast<uint32_t>(m_ClusterData.legacyIndices.size());

			for (LodInfo lod : source->lods) {
				lod.firstCluster += clusterBase;
				m_ClusterData.lods.push_back(lod);
			}
			for (const ClusterCull& cull : source->clustersCull)
				m_ClusterData.clustersCull.push_back(cull);
			for (ClusterDraw draw : source->clustersDraw) {
				draw.vertexOffset += vertexBase;
				draw.indexOffset += indexBase;
				m_ClusterData.clustersDraw.push_back(draw);
			}
			m_ClusterData.vertices.insert(m_ClusterData.vertices.end(),
				source->vertices.begin(), source->vertices.end());
			m_ClusterData.indices.insert(m_ClusterData.indices.end(),
				source->indices.begin(), source->indices.end());
			for (const uint32_t idx : source->legacyIndices)
				m_ClusterData.legacyIndices.push_back(idx + vertexBase);

			mesh.firstCluster = clusterBase;
			mesh.clusterCount = static_cast<uint32_t>(source->clustersCull.size());
			mesh.firstLod = lodBase;
			mesh.lodCount = static_cast<uint32_t>(source->lods.size());
			mesh.legacyFirstIndex = legacyBase;
			mesh.legacyIndexCount = static_cast<uint32_t>(source->legacyIndices.size());
			// 旧 VS 管线(阴影/OFF 对照)也改画集群 VB + legacy 索引:vertexOffset 恒 0。
			mesh.firstVertex = 0;
			mesh.firstIndex = legacyBase;
			mesh.indexCount = static_cast<uint32_t>(source->legacyIndices.size());
		}

		EnsureMeshCapacity();
		m_Meshes.push_back(mesh);
		FS_CORE_ASSERT(!m_StaticGpuDataUploaded, "静态数据上传后不能再新增 mesh");
		return static_cast<MeshId>(m_Meshes.size() - 1);
	}

	bool VulkanRendererAPI::GetMeshBounds(MeshId id, glm::vec3& outMin, glm::vec3& outMax) const
	{
		if (id >= m_Meshes.size())
			return false;
		outMin = m_Meshes[id].aabbMin;
		outMax = m_Meshes[id].aabbMax;
		return true;
	}

	uint32_t VulkanRendererAPI::GetMeshCount() const
	{
		return static_cast<uint32_t>(m_Meshes.size());
	}

	void VulkanRendererAPI::ReclaimBuffers()
	{
		while (!m_DeferredBuffers.empty()) {
			DeferredBuffer& oldest = m_DeferredBuffers.front();
			if (oldest.frame + k_MaxFramesInFlight > m_FrameNumber)
				break;
			m_DeferredBuffers.pop_front();
			Diagnostics::CoveragePoints::BufferDeferredDestroy.Hit();
		}
	}

	// 表是懒建的:格数要在 layout 出来之后才知道(那是第一个 shader 的事)。
	// 建的那一刻把之前攒下的槽一次写进去,之后就只走 RegisterTexture 那条增量路。
	void VulkanRendererAPI::EnsureTextureTable()
	{
		if (m_TextureTableSet != nullptr)
			return;

		m_TextureTableSet = m_DescriptorAllocator.allocateSet(k_TextureSet);

		// 没写过的格不填:binding 上带着 ePartiallyBound,表里允许有空洞。
		m_DescriptorAllocator.writeSampledImages(m_TextureTableSet,
			k_TextureImageBinding, 0, m_ImageInfos);
		m_DescriptorAllocator.writeSamplers(m_TextureTableSet,
			k_TextureSamplerBinding, 0, m_SamplerInfos);

		// 三张级联图不走发号。主 pass 只在它们处于 ShaderReadOnly 时采样。
		FS_CORE_ASSERT(m_ShadowSamplerLinear != nullptr, "阴影资源还没建");
		std::vector<vk::DescriptorImageInfo> shadowImageInfos;
		shadowImageInfos.reserve(m_ShadowImages.size());
		for (Image& image : m_ShadowImages) {
			shadowImageInfos.push_back(vk::DescriptorImageInfo{
				.imageView   = *image.getView(),
				.imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal });
		}
		m_DescriptorAllocator.writeSampledImages(m_TextureTableSet,
			k_ShadowImageBinding, 0, shadowImageInfos);
		m_DescriptorAllocator.writeSamplers(m_TextureTableSet,
			k_ShadowSamplerLinearBinding, 0,
			{ vk::DescriptorImageInfo{ .sampler = *m_ShadowSamplerLinear } });

		WritePostDescriptors();
	}

	// 管线缓存、贴图 set 缓存和每个帧槽的描述符集都推迟到这里 —— 它们都依赖
	// 描述符 layout,而那个要等应用层创建第一个 shader。一个 shader 都没有就
	// 直接返回:这一帧本来也没东西可画。
	void VulkanRendererAPI::EnsureRenderState()
	{
		if (!m_DescriptorAllocator.hasLayout())
			return;

		m_Frames.EnsureDescriptorSets(m_DescriptorAllocator);
		EnsureTextureTable();

		if (m_PipelineCache.has_value())
			return;

		// range 按最大的那份登记;阴影只写前 4B,post 写满 12B。
		m_PipelineCache.emplace(m_DeviceContext.get(),
			m_DescriptorAllocator.layoutHandles(),
			std::vector<vk::PushConstantRange>{ vk::PushConstantRange{
				.stageFlags = vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment |
					vk::ShaderStageFlagBits::eCompute |
					vk::ShaderStageFlagBits::eTaskEXT | vk::ShaderStageFlagBits::eMeshEXT,
				.offset = 0,
				.size = 32 } });

		if (m_ComputeSmokeTest) {
			m_ComputeSmokeTest = false;
			RunComputeSmokeTest();
		}
	}

	void VulkanRendererAPI::RunComputeSmokeTest()
	{
		constexpr uint32_t kElementCount = 64;
		constexpr vk::DeviceSize kByteSize = kElementCount * sizeof(uint32_t);

		auto shader = std::dynamic_pointer_cast<VulkanShader>(m_ComputeTestShader);
		FS_CORE_ASSERT(shader && shader->isCompute(), "compute 测试 shader 不是 compute 模块");

		// 一块 device-local 的 SSBO 给 shader 写,一块 host-visible 的读回缓冲。
		Buffer storage(kByteSize,
			vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eTransferSrc,
			vk::MemoryPropertyFlagBits::eDeviceLocal, m_DeviceContext.get());
		Buffer readback(kByteSize,
			vk::BufferUsageFlagBits::eTransferDst,
			vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
			m_DeviceContext.get());

		vk::raii::DescriptorSet set = m_DescriptorAllocator.allocateSet(k_GpuDrivenSet);
		const vk::DescriptorBufferInfo info{
			.buffer = *storage.getHandle(), .offset = 0, .range = kByteSize };
		m_DescriptorAllocator.writeStorageBuffer(set, 0, info);

		vk::raii::Pipeline& pipeline = m_PipelineCache->GetOrCreateCompute(
			shader->module(), shader->computeEntry());

		vk::raii::CommandBuffer cmd = beginSingleTimeCommands(m_DeviceContext.get(), m_TransientPool);
		cmd.bindPipeline(vk::PipelineBindPoint::eCompute, *pipeline);
		cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
			m_PipelineCache->layout(), k_GpuDrivenSet, *set, nullptr);
		cmd.dispatch(kElementCount / 64, 1, 1);
		bufferBarrier(cmd, *storage.getHandle(),
			vk::PipelineStageFlagBits::eComputeShader,
			vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
			vk::PipelineStageFlagBits::eTransfer,
			vk::AccessFlags(vk::AccessFlagBits::eTransferRead),
			0, kByteSize);
		cmd.copyBuffer(*storage.getHandle(), *readback.getHandle(),
			vk::BufferCopy{ .size = kByteSize });
		bufferBarrier(cmd, *readback.getHandle(),
			vk::PipelineStageFlagBits::eTransfer,
			vk::AccessFlags(vk::AccessFlagBits::eTransferWrite),
			vk::PipelineStageFlagBits::eHost,
			vk::AccessFlags(vk::AccessFlagBits::eHostRead),
			0, kByteSize);
		endSingleTimeCommands(m_DeviceContext.get(), cmd);

		const uint32_t* values = static_cast<const uint32_t*>(readback.map(0, kByteSize));
		for (uint32_t i = 0; i < kElementCount; ++i) {
			if (values[i] != i + 1) {
				const uint32_t actual = values[i];
				readback.unmap();
				throw std::runtime_error("compute smoke test 失败: data[" + std::to_string(i) +
					"] = " + std::to_string(actual) + ",期望 " + std::to_string(i + 1));
			}
		}
		readback.unmap();
		FS_CORE_INFO("compute smoke test 通过: {}/{} 一致", kElementCount, kElementCount);
	}

	VulkanRendererAPI::~VulkanRendererAPI()
	{
		// 必须等 GPU 空转再析构
		if (m_DeviceContext) {
			m_DeviceContext->device.waitIdle();
		}

		// 场景规模要等资源导入完才知道;Session::End 在后面,会拿这份重写 manifest。
		Diagnostics::Session::Get().SetSceneSummary(BuildSceneSummary());
	}

	Diagnostics::SceneSummary VulkanRendererAPI::BuildSceneSummary() const
	{
		Diagnostics::SceneSummary summary;
		summary.meshCount = static_cast<uint32_t>(m_Meshes.size());
		for (const Mesh& mesh : m_Meshes) {
			summary.vertexCount += mesh.vertexCount;
			summary.indexCount += mesh.indexCount;
		}
		summary.triangleCount = summary.indexCount / 3;
		summary.instanceCount = static_cast<uint32_t>(m_LastInputItems);
		summary.cameraCount = static_cast<uint32_t>(m_LastCameraCount);
		summary.hasCameraVP = m_LastScene.hasCameraVP;
		summary.cameraVP = m_LastScene.cameraVP;
		return summary;
	}

	void VulkanRendererAPI::createInstance()
	{
		if (enableValidationLayers && !checkValidationLayerSupport(m_Context, k_ValidationLayers)) {
			throw std::runtime_error("validation layers requested, but not available!");
		}

		vk::ApplicationInfo appInfo{};
		appInfo.pApplicationName = "Fish";
		appInfo.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
		appInfo.pEngineName = "Fish";
		appInfo.engineVersion = VK_MAKE_VERSION(1, 0, 0);
		appInfo.apiVersion = VK_API_VERSION_1_3;

		auto requiredExtensions = getRequiredExtensions();

		// vkCreateInstance 自己会因为缺扩展失败,但只给 VK_ERROR_EXTENSION_NOT_PRESENT,
		// 看不出缺的是哪个。先查一遍把名字带进异常。
		auto availableExtensions = m_Context.enumerateInstanceExtensionProperties();
		for (const char* required : requiredExtensions) {
			const bool found = std::ranges::any_of(availableExtensions, [required](const auto& e) {
				return strcmp(required, e.extensionName) == 0;
			});
			if (!found) {
				throw std::runtime_error(std::string("required instance extension not supported: ") + required);
			}
		}

		vk::InstanceCreateInfo createInfo{};
		createInfo.pApplicationInfo = &appInfo;
		createInfo.enabledExtensionCount = static_cast<uint32_t>(requiredExtensions.size());
		createInfo.ppEnabledExtensionNames = requiredExtensions.data();
		if (enableValidationLayers) {
			createInfo.enabledLayerCount = static_cast<uint32_t>(k_ValidationLayers.size());
			createInfo.ppEnabledLayerNames = k_ValidationLayers.data();
		}

		m_Instance = vk::raii::Instance(m_Context, createInfo);
	}

	void VulkanRendererAPI::NotifyWindowResized()
	{
		m_FramebufferResized = true;
	}

	void VulkanRendererAPI::SetClearColor(const glm::vec4& color)
	{
		m_ClearColor = color;
	}

	void VulkanRendererAPI::WaitIdle()
	{
		if (m_DeviceContext) {
			m_DeviceContext->device.waitIdle();
		}
	}

	// 批处理段:每个批一次管线绑定 + 一次 pushConstants + 一次 draw,没有逐项循环。
	void VulkanRendererAPI::RecordBatches(vk::raii::CommandBuffer& commandBuffer,
		const glm::mat4& viewProjection)
	{
		if (!m_PipelineCache.has_value()) {
			// 一个 shader 都没建过(EnsureRenderState 提前返回了)。数据是这一帧的,
			// 清掉就行。
			for (BatchState& state : m_Batches)
				state.vertices.clear();
			return;
		}

		const uint32_t slot = m_Frames.currentIndex();

		for (uint32_t i = 0; i < k_BatchShapeCount; ++i) {
			BatchState& state = m_Batches[i];
			if (state.vertices.empty())
				continue;

			auto shader = std::dynamic_pointer_cast<VulkanShader>(state.shader);
			FS_CORE_ASSERT(shader, "批的 shader 不是 Vulkan 的");
			if (!shader)
				continue;

			const uint32_t vertexCount = static_cast<uint32_t>(state.vertices.size());
			const uint32_t initial = (i == static_cast<uint32_t>(BatchShape::Triangle))
				? k_InitialTriangleVertices : k_InitialQuadVertices;

			// 扩容点在这里是安全的:进 DrawFrame 时已经等过当前帧槽的 fence,
			// 这一槽上一轮的缓冲不再在飞,可以换掉。
			BatchBuffer& target = state.frames[slot];
			EnsureBatchBuffer(target, vertexCount, initial);

			memcpy(target.mapped, state.vertices.data(),
				static_cast<size_t>(vertexCount) * sizeof(BatchVertex));

			const PipelineDesc desc{
				.vertexModule   = shader->module(),
				.fragmentModule = shader->module(),
				.vertexEntry    = shader->vertexEntry(),
				.fragmentEntry  = shader->fragmentEntry(),
				.vertexStride   = k_BatchVertexStride,
				.colorFormat    = m_SwapChain.imageFormat(),
				.depthFormat    = m_SwapChain.GetDepthFormat()
			};
			vk::raii::Pipeline& pipeline = m_PipelineCache->GetOrCreate(desc, shader->vertexInput());
			commandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, *pipeline);

			// 同上:只推 viewProj,不碰光源那一段。
			commandBuffer.pushConstants<glm::mat4>(m_PipelineCache->layout(),
				vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment | vk::ShaderStageFlagBits::eCompute | vk::ShaderStageFlagBits::eTaskEXT | vk::ShaderStageFlagBits::eMeshEXT, 0,
				viewProjection);

			commandBuffer.bindVertexBuffers(0, *target.buffer.getHandle(), { 0 });
			commandBuffer.draw(vertexCount, 1, 0, 0);

			Diagnostics::FrameCounters& counters = Diagnostics::Session::Get().Counters();
			counters.batchCount++;
			counters.batchDraws++;
			counters.drawnMain++;
			counters.pipelineBinds++;
			counters.pushConstantCalls++;
			counters.nonIndexedDraws++;
			Diagnostics::CoveragePoints::RenderBatchPath.Hit();
		}

		// 顶点已经进了 GPU 缓冲,CPU 侧这段这一帧不再需要。
		for (BatchState& state : m_Batches)
			state.vertices.clear();
	}

	void VulkanRendererAPI::DrawFrame(const std::vector<Instance>& items, const Light& light,
		const std::vector<glm::mat4>& cameraVPs,
		const std::vector<glm::vec3>& cameraPositions,
		const std::array<CameraId, k_RenderPassCount>& passCameras,
		const std::array<ShadowCascadeCamera, 3>& shadowCascades,
		float exposure,
		const std::vector<PointLight>& pointLights,
		const PointShadowFrameData& pointShadow)
	{
		FS_PROFILE_SCOPE("VulkanRendererAPI::DrawFrame");
		using namespace Diagnostics;

		Session& diag = Session::Get();
		FrameTimings timings;

		// 从上一次进 DrawFrame 到这一次,包含上一帧 present 和这一帧 OnUpdate,
		// 才是帧循环的周期;不能用 present 到 present,那样漏掉 CPU 更新。
		const uint64_t frameStartNs = NowNs();
		if (m_LastFrameStartNs != 0)
			timings.wallIntervalNs = frameStartNs - m_LastFrameStartNs;
		m_LastFrameStartNs = frameStartNs;

		m_LastInputItems  = items.size();
		m_LastCameraCount = cameraVPs.size();

		const uint32_t pointLightCount = static_cast<uint32_t>(
			std::min(pointLights.size(), static_cast<size_t>(k_MaxPointLights)));

		EnsureRenderState();
		EnsureStaticGpuData();
		if (m_HzbEnabled && m_StaticGpuDataUploaded && !m_HzbDescriptorsCreated)
			CreateHZBDescriptors();

		const glm::mat4 mainVP = ResolvePassVP(cameraVPs, passCameras, RenderPass::Main);
		ComputeFrustumPlanes(mainVP);

		// 阴影 view 表:0..2 = 三档级联,3 + light*6 + face = 点光面。
		// 级联平面 Fit 里已经算好;点光面从 faceVP 现提,约定和主 pass 一样。
		const uint32_t shadowViewCount = 3 + pointLightCount * k_PointShadowFaceCount;
		FS_CORE_ASSERT(shadowViewCount <= k_MaxShadowViews, "阴影 view 数超过上限");
		for (uint32_t i = 0; i < 3; ++i)
			m_ShadowViewPlanes[i] = shadowCascades[i].GetFrustumPlanes();
		for (uint32_t l = 0; l < pointLightCount; ++l)
			for (uint32_t face = 0; face < k_PointShadowFaceCount; ++face)
				ExtractFrustumPlanes(pointShadow.faceVPs[l][face],
					m_ShadowViewPlanes[3 + l * k_PointShadowFaceCount + face]);
		m_ShadowViewCount = shadowViewCount;

		m_LastScene.hasCameraVP = true;
		for (int column = 0; column < 4; ++column)
			for (int row = 0; row < 4; ++row)
				m_LastScene.cameraVP[column * 4 + row] = mainVP[column][row];

		if (m_FramebufferResized) {
			m_FramebufferResized = false;
			m_SwapChain.recreate();
			CreatePostImages();
			if (m_HzbEnabled) {
				CreateHZBImage();
				if (m_StaticGpuDataUploaded)
					CreateHZBDescriptors();
			}
		}

		FrameData& frame = m_Frames.current();
		const uint32_t frameSlot = m_Frames.currentIndex();

		{
			FS_PROFILE_SCOPE("Frame::WaitFence");
			ScopedTimer timer(timings.waitFenceNs);
			if (m_DeviceContext->device.waitForFences(*frame.inFlightFence(), vk::True, UINT64_MAX) != vk::Result::eSuccess) {
				throw std::runtime_error("failed to wait for in-flight fence");
			}
		}

		// 等过 fence 之后这一槽的 readback 里是上一轮(滞后 k_MaxFramesInFlight 帧)的
		// 剔除结果,读回来算可见/剔除总数。
		m_CullStatsValid = false;
		m_ShadowCullStatsValid = false;
		if (diag.Active() && m_StaticGpuDataUploaded && !items.empty()) {
			ConsumeCullReadback(frameSlot);
			ConsumeShadowCullReadback(frameSlot);
		}

		// 点光静态缓存:读上一轮 GPU 算的每灯 max|ΔLOD|,决定本帧要不要整盏灯重画;
		// 同一帧最多重画一盏,启动第一帧全部画一次。
		uint32_t pointShadowRedrawMask = 0;
		const bool pointShadowCacheOn = m_PointShadowCacheEnabled && m_StaticGpuDataUploaded &&
			!items.empty() && pointLightCount > 0 && *m_PointShadowCacheLodBuffer.getHandle() != nullptr;
		if (pointShadowCacheOn) {
			bool lightsChanged = (m_LastPointShadowLightCount != pointLightCount);
			if (!lightsChanged) {
				for (uint32_t l = 0; l < pointLightCount; ++l) {
					const glm::vec4 pr = glm::vec4(pointLights[l].position, pointLights[l].radius);
					if (pr != m_LastPointShadowLightPR[l]) { lightsChanged = true; break; }
				}
			}
			if (lightsChanged) {
				m_PointShadowCacheReady = false;
				m_PointShadowRedrawPending = 0;
				m_LastPointShadowLightCount = pointLightCount;
				for (uint32_t l = 0; l < pointLightCount; ++l)
					m_LastPointShadowLightPR[l] = glm::vec4(pointLights[l].position, pointLights[l].radius);
			}
			if (!m_PointShadowCacheReady) {
				pointShadowRedrawMask = (1u << pointLightCount) - 1u;
				m_PointShadowRedrawPending = 0;
				m_PointShadowCacheReady = true;
			} else {
				const auto* stats = static_cast<const uint32_t*>(m_PointShadowCacheStatsMapped[frameSlot]);
				for (uint32_t l = 0; l < pointLightCount; ++l) {
					if (stats[l] >= 2u)
						m_PointShadowRedrawPending |= 1u << l;
				}
				if (m_PointShadowRedrawPending != 0) {
					const uint32_t bit = m_PointShadowRedrawPending & (~m_PointShadowRedrawPending + 1u);
					pointShadowRedrawMask = bit;
					m_PointShadowRedrawPending &= ~bit;
				}
			}
		}

		// 等过 fence 之后这一槽的 frameUbo 才安全可写;写本帧的视锥平面和数量。
		if (m_StaticGpuDataUploaded && !items.empty()) {
			const uint32_t meshCount = static_cast<uint32_t>(m_Meshes.size());
			const uint32_t instanceCount = static_cast<uint32_t>(items.size());

			GpuFrameCullUbo frameCull{};
			frameCull.views[0].planes[0] = m_CurrentFrustumPlanes[0];
			frameCull.views[0].planes[1] = m_CurrentFrustumPlanes[1];
			frameCull.views[0].planes[2] = m_CurrentFrustumPlanes[2];
			frameCull.views[0].planes[3] = m_CurrentFrustumPlanes[3];
			frameCull.views[0].planes[4] = m_CurrentFrustumPlanes[4];
			frameCull.views[0].planes[5] = m_CurrentFrustumPlanes[5];
			frameCull.instanceCount = instanceCount;
			frameCull.meshCount = meshCount;
			frameCull.viewCount = 1;
			frameCull.castersOnly = 0;
			memcpy(m_GpuDrivenFrames[frameSlot].frameUboMapped, &frameCull, sizeof(frameCull));

			// HZB 参数:阶段 1 用上一帧的 VP/眼点,阶段 2 用本帧 VP;params.w = 1 表示阶段 1 可测上一帧 HZB。
			if (m_HzbEnabled && m_HzbDescriptorsCreated) {
				const glm::vec3 mainEye = ResolvePassCameraPosition(cameraPositions, passCameras, RenderPass::Main);
				const vk::Extent2D extent = m_SwapChain.extent();
				// 相机平移也启用上一帧 HZB:阶段 1 shader 用 min-HZB + |Δ| 做保守扩张。
				// FS_HZB_PREV_MOVE=0 时退回旧的"平移只做视锥"行为,方便 A/B。
				bool prevOk = !m_HzbDisablePrev && m_PrevHzbValid && m_PrevHzbExtent == extent;
				if (prevOk && m_HzbDisablePrevMove && glm::length(m_PrevEye - mainEye) > 1e-4f)
					prevOk = false;
				// 上一帧投影的像素焦距(像素/单位正切):mainVP = FlipY·P·V,第 1 行 xyz 范数 = P11。
				const glm::vec3 vpRow1(m_PrevMainVP[0][1], m_PrevMainVP[1][1], m_PrevMainVP[2][1]);
				const float focalPx = 0.5f * static_cast<float>(m_PrevHzbExtent.height) * glm::length(vpRow1);
				// 当前帧像素焦距(LOD 选级用;主相机与上一帧同分辨率同投影,单独再算一次)。
				const glm::vec3 curVpRow1(mainVP[0][1], mainVP[1][1], mainVP[2][1]);
				const float focalCurPx = 0.5f * static_cast<float>(extent.height) * glm::length(curVpRow1);
				HzbParams hp{};
				hp.prevViewProj = m_PrevMainVP;
				hp.currentViewProj = mainVP;
				hp.prevEye = glm::vec4(m_PrevEye, 0.0f);
				hp.currentEye = glm::vec4(mainEye, 0.0f);
				hp.params = glm::vec4(static_cast<float>(m_HzbBaseW), static_cast<float>(m_HzbBaseH),
					static_cast<float>(m_HzbMipCount),
					prevOk ? 1.0f : 0.0f);
				hp.params2 = glm::vec4(static_cast<float>(instanceCount),
					static_cast<float>(meshCount), static_cast<float>(extent.width),
					static_cast<float>(extent.height));
				// params3.y=当前焦距, z=LOD 阈值像素(<=0 强制 LOD0;<= -2 解码为强制级别), w=最大 LOD 误差余量
				float lodParamZ = m_LodEnabled ? m_LodThresholdPx : -1.0f;
				if (m_LodForceLevel >= 0)
					lodParamZ = -2.0f - static_cast<float>(m_LodForceLevel);
				hp.params3 = glm::vec4(focalPx, focalCurPx, lodParamZ, m_MaxLodError);
				memcpy(m_HzbParamsMapped[frameSlot], &hp, sizeof(hp));
			}

			GpuFrameCullUbo shadowCull{};
			for (uint32_t v = 0; v < m_ShadowViewCount; ++v) {
				for (int p = 0; p < 6; ++p)
					shadowCull.views[v].planes[p] = m_ShadowViewPlanes[v][p];
			}
			shadowCull.instanceCount = instanceCount;
			shadowCull.meshCount = meshCount;
			shadowCull.viewCount = m_ShadowViewCount;
			shadowCull.castersOnly = 1;
			memcpy(m_ShadowDrivenFrames[frameSlot].frameUboMapped, &shadowCull, sizeof(shadowCull));
		}

		// 等过这一槽的 fence 之后,上一轮写进去的时间戳才可读。读的是"上一轮"
		// 的 GPU 时间 —— GPU 通常比 CPU 慢一两帧,这是时间戳查询的固有延迟。
		if (diag.Active() && frame.HasTimestamps() && frame.TimestampPending()) {
			// 16 个时间戳:0..7 = 帧首 / 阴影段结束 / 阶段1 结束 / 预 pass 结束 /
			// HZB build 结束 / 阶段2 结束 / 主 pass 结束 / 帧尾;
			// 8 = 阴影剔除 compute 结束;9..11 = 级联 0..2 结束;12..15 = 点光 0..3 结束。
			const uint8_t shadowMask = m_ShadowTimestampMask[frameSlot];
			uint64_t values[k_TimestampQueryCount] = {};
			const vk::Result queryResult = frame.timestampQueryPool().getResults(
				0, k_TimestampQueryCount, sizeof(values), values, sizeof(uint64_t),
				vk::QueryResultFlagBits::e64);
			if (queryResult == vk::Result::eSuccess) {
				const uint32_t validBits = frame.TimestampValidBits();
				const uint64_t mask = validBits >= 64 ? ~0ull : ((1ull << validBits) - 1ull);
				uint64_t ticks[k_TimestampQueryCount];
				for (uint32_t i = 0; i < k_TimestampQueryCount; ++i)
					ticks[i] = values[i] & mask;
				const auto toNs = [this](uint64_t delta) {
					return static_cast<uint64_t>(
						static_cast<double>(delta) * m_TimestampPeriodNs);
				};
				if (ticks[7] >= ticks[0]) {
					timings.gpuTotalNs = toNs(ticks[7] - ticks[0]);
					timings.gpuShadowNs = ticks[1] >= ticks[0] ? toNs(ticks[1] - ticks[0]) : 0;
					// 阴影段细分:只采用本轮实际写过的时间戳槽(见 m_ShadowTimestampMask)。
					if ((shadowMask & 0x01u) && ticks[8] >= ticks[0])
						timings.gpuShadowComputeNs = toNs(ticks[8] - ticks[0]);
					for (uint32_t c = 0; c < k_ShadowCascadeCount; ++c) {
						if ((shadowMask & (1u << (1 + c))) == 0)
							continue;
						const uint64_t prev = ticks[c == 0 ? 8 : 9 + c - 1];
						if (ticks[9 + c] >= prev)
							timings.gpuShadowCascadeNs[c] = toNs(ticks[9 + c] - prev);
					}
					for (uint32_t l = 0; l < k_MaxPointLights; ++l) {
						if ((shadowMask & (1u << (4 + l))) == 0)
							continue;
						const uint64_t prev = ticks[l == 0 ? 11 : 12 + l - 1];
						if (ticks[12 + l] >= prev)
							timings.gpuShadowPointNs[l] = toNs(ticks[12 + l] - prev);
					}
					timings.gpuMainComputeNs = ticks[2] >= ticks[1] ? toNs(ticks[2] - ticks[1]) : 0;
					timings.gpuMainPrepassNs = ticks[3] >= ticks[2] ? toNs(ticks[3] - ticks[2]) : 0;
					timings.gpuHzbBuildNs = ticks[4] >= ticks[3] ? toNs(ticks[4] - ticks[3]) : 0;
					timings.gpuMainPhase2Ns = ticks[5] >= ticks[4] ? toNs(ticks[5] - ticks[4]) : 0;
					timings.gpuMainPassNs = ticks[6] >= ticks[5] ? toNs(ticks[6] - ticks[5]) : 0;
					timings.gpuPostNs = ticks[7] >= ticks[6] ? toNs(ticks[7] - ticks[6]) : 0;
				}
			}
			frame.SetTimestampPending(false);
		}

		GpuStats gpu;
		if (frame.HasStatistics() && frame.StatisticsPending()) {
			if (diag.Active()) {
				// 两个值按创建时 flag 的顺序排列(fragment, compute);mesh 路径不统计输入装配/VS。
				uint64_t values[2] = { 0, 0 };
				const vk::Result queryResult = frame.statisticsQueryPool().getResults(
					0, 1, sizeof(values), values, sizeof(uint64_t), vk::QueryResultFlagBits::e64);
				if (queryResult == vk::Result::eSuccess) {
					gpu.valid = true;
					gpu.fragmentShaderInvocations  = values[0];
					gpu.computeShaderInvocations   = values[1];
				}
			}
			frame.SetStatisticsPending(false);
		}

		// 帧号在等过 fence 之后才自增 —— 这个等待才是回收判据的来源。
		++m_FrameNumber;
		ReclaimTextures();
		ReclaimBuffers();

		// 截图:只在这一帧把交换链图拷到 host buffer,present 之后 waitIdle 再读。
		// waitIdle 会拖慢这一次帧循环,但截图是诊断产物,不是性能样本。
		const bool takeScreenshot = diag.Active() && m_ScreenshotAtFrame != 0 &&
			!m_ScreenshotTaken && m_FrameNumber == m_ScreenshotAtFrame;
		const vk::Extent2D screenshotExtent = m_SwapChain.extent();
		const vk::DeviceSize screenshotBytes =
			static_cast<vk::DeviceSize>(screenshotExtent.width) * screenshotExtent.height * 4;
		if (takeScreenshot && m_ScreenshotBufferSize < screenshotBytes) {
			m_ScreenshotBuffer = Buffer(screenshotBytes, vk::BufferUsageFlagBits::eTransferDst,
				vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
				m_DeviceContext.get());
			m_ScreenshotBufferSize = screenshotBytes;
		}

		vk::Result acquireResult = vk::Result::eSuccess;
		uint32_t   imageIndex = 0;
		{
			FS_PROFILE_SCOPE("Frame::Acquire");
			ScopedTimer timer(timings.acquireNs);
			const vk::ResultValue<uint32_t> acquired = m_SwapChain.handle().acquireNextImage(
				UINT64_MAX, *frame.presentCompleteSemaphore(), nullptr);
			acquireResult = acquired.result;
			imageIndex = acquired.value;
		}

		if (acquireResult == vk::Result::eErrorOutOfDateKHR || acquireResult == vk::Result::eErrorSurfaceLostKHR) {
			CoveragePoints::PresentOutOfDate.Hit();
			m_SwapChain.recreate();
			CreatePostImages();
			if (m_HzbEnabled) {
				CreateHZBImage();
				if (m_StaticGpuDataUploaded)
					CreateHZBDescriptors();
			}
			return;
		}
		if (acquireResult != vk::Result::eSuccess && acquireResult != vk::Result::eSuboptimalKHR) {
			throw std::runtime_error("failed to acquire swap chain image");
		}
		if (acquireResult == vk::Result::eSuboptimalKHR)
			CoveragePoints::PresentSuboptimal.Hit();

		m_DeviceContext->device.resetFences(*frame.inFlightFence());

		// 抓帧请求只包住"下一次 BeginFrame/EndFrame",所以要在 BeginFrame 之前发。
		if (diag.Active() && !m_CaptureScheduled && m_CaptureAtFrame != 0 &&
			m_FrameNumber == m_CaptureAtFrame) {
			m_CaptureScheduled = true;
			if (!diag.RequestCapture()) {
				LifecycleLog::Get().OnEvent("capture.unavailable",
					"FS_DIAG_CAPTURE_FRAME: RenderDoc 没注入进程");
			}
		}

		diag.BeginFrame(m_FrameNumber);
		FrameCounters& counters = diag.Counters();
		counters.inputItems = items.size();
		// GPU 剔除结果:滞后 k_MaxFramesInFlight 帧读回;前两帧还没有值,按 0=没测 记。
		if (m_CullStatsValid) {
			counters.cullVisible = m_CullVisible;
			counters.cullCulled = m_CullCulled;
			counters.hzbPhase1Visible = m_CullPhase1Visible;
			counters.hzbPhase1Culled = m_LastInputItems >= m_CullPhase1Visible
				? m_LastInputItems - m_CullPhase1Visible : 0;
			counters.hzbPhase2Culled = m_CullPhase1Visible >= m_CullVisible
				? m_CullPhase1Visible - m_CullVisible : 0;
		}
		counters.shadowViews = m_ShadowViewCount;
		if (m_ShadowCullStatsValid) {
			counters.shadowCullVisible = m_ShadowCullVisiblePairs;
			counters.shadowCullCulled = m_ShadowCullCulledPairs;
		}

		vk::raii::CommandBuffer& commandBuffer = frame.commandBuffer();
		commandBuffer.reset();
		const uint64_t recordStartNs = Diagnostics::NowNs();
		commandBuffer.begin(vk::CommandBufferBeginInfo{});

		if (frame.HasTimestamps()) {
			m_ShadowTimestampMask[frameSlot] = 0;
			commandBuffer.resetQueryPool(*frame.timestampQueryPool(), 0, k_TimestampQueryCount);
			commandBuffer.writeTimestamp(vk::PipelineStageFlagBits::eTopOfPipe,
				*frame.timestampQueryPool(), 0);
		}
		if (frame.HasStatistics()) {
			commandBuffer.resetQueryPool(*frame.statisticsQueryPool(), 0, 1);
			commandBuffer.beginQuery(*frame.statisticsQueryPool(), 0);
		}
		BeginDebugLabel(commandBuffer, "Frame");

		// 每帧的相机/级联 UBO。必须在这个帧槽的 fence 等过之后写。
		MainCameraUbo mainCameraUbo{};
		mainCameraUbo.viewProj = mainVP;
		mainCameraUbo.cameraPosition = glm::vec4(
			ResolvePassCameraPosition(cameraPositions, passCameras, RenderPass::Main), 0.0f);

		LightCascadeUbo lightCascadeUbo{};
		for (uint32_t i = 0; i < 3; ++i) {
			lightCascadeUbo.cascadeVP[i]   = shadowCascades[i].GetViewProjection();
			lightCascadeUbo.texelSizes[i]  = shadowCascades[i].GetTexelSize();
			lightCascadeUbo.invResolutions[i] =
				1.0f / static_cast<float>(shadowCascades[i].GetResolution());
		}
		lightCascadeUbo.splits = glm::vec4(
			shadowCascades[0].GetNearSplit(), shadowCascades[0].GetFarSplit(),
			shadowCascades[1].GetFarSplit(), shadowCascades[2].GetFarSplit());
		lightCascadeUbo.lightDirection = glm::vec4(glm::normalize(light.direction), 0.0f);
		lightCascadeUbo.lightColor     = glm::vec4(light.color, 1.0f);
		lightCascadeUbo.ambientColor   = glm::vec4(light.ambient, 1.0f);

		lightCascadeUbo.pointLightCount = pointLightCount;
		for (uint32_t i = 0; i < pointLightCount; ++i) {
			const PointLight& pointLight = pointLights[i];
			lightCascadeUbo.pointLights[i].positionRadius =
				glm::vec4(pointLight.position, pointLight.radius);
			lightCascadeUbo.pointLights[i].color = glm::vec4(pointLight.color, 1.0f);
			for (uint32_t face = 0; face < k_PointShadowFaceCount; ++face)
				lightCascadeUbo.pointFaceVP[i * k_PointShadowFaceCount + face] =
					pointShadow.faceVPs[i][face];
		}
		// 阴影 HZB 遮挡测试(上一帧级联 VP + 各档 HZB 尺寸);只有相机没动、VP 一致、
		// 且上一帧确实用同一 VP 建过 HZB 时才启用,否则退回只做视锥(保守)。
		std::array<bool, k_ShadowCascadeCount> shadowHzbBuild{};
		for (uint32_t i = 0; i < k_ShadowCascadeCount; ++i) {
			const glm::mat4& curVP = shadowCascades[i].GetViewProjection();
			lightCascadeUbo.prevCascadeVP[i] = m_PrevShadowCascadeVP[i];
			bool vpSame = true;
			if (!m_PrevShadowCascadeValid) {
				vpSame = false;
			} else {
				for (int r = 0; r < 4 && vpSame; ++r)
					for (int c = 0; c < 4; ++c) {
						if (std::abs(curVP[c][r] - m_PrevShadowCascadeVP[i][c][r]) > 1e-5f) {
							vpSame = false;
							break;
						}
					}
			}
			const bool stationary = m_ShadowHzbEnabled && vpSame && m_StaticGpuDataUploaded && !items.empty();
			// 相机没动才更新 HZB(移动帧建了下一帧也用不上);停下的第一帧建好,下一帧开始用。
			shadowHzbBuild[i] = stationary;
			const bool hzbValid = stationary && m_ShadowHzbBuiltLastFrame[i];
			lightCascadeUbo.shadowHzbInfo[i] = glm::vec4(
				static_cast<float>(m_ShadowHzbBaseW[i]), static_cast<float>(m_ShadowHzbBaseH[i]),
				static_cast<float>(m_ShadowHzbMipCount[i]), hzbValid ? 1.0f : 0.0f);
		}
		frame.UpdateShadowUbos(mainCameraUbo, lightCascadeUbo);

		// set 2 两个 binding 都是 dynamic,按 binding 顺序给两个 offset。
		{
			const uint32_t offsets[2] = { 0, 0 };
			commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
				m_PipelineCache->layout(), k_ShadowUboSet, *frame.shadowUboSet(), offsets);
			counters.descriptorSetBinds++;
		}

		// ---- 阴影 GPU-driven:剔除 + finalize(27 个 view),必须在阴影渲染之前 ----
		if (m_StaticGpuDataUploaded && !items.empty()) {
			GpuShadowDrivenFrame& shadowFrame = m_ShadowDrivenFrames[frameSlot];
			const uint32_t meshCount = static_cast<uint32_t>(m_Meshes.size());
			const uint32_t instanceCount = static_cast<uint32_t>(items.size());
			const uint32_t viewCount = m_ShadowViewCount;
			const vk::DeviceSize shadowCountsBytes =
				static_cast<vk::DeviceSize>(viewCount) * meshCount * sizeof(uint32_t);
			const vk::DeviceSize shadowVisibleBytes =
				static_cast<vk::DeviceSize>(viewCount) * instanceCount * sizeof(uint32_t);
			const vk::DeviceSize shadowCommandBytes =
				static_cast<vk::DeviceSize>(viewCount) * meshCount * sizeof(vk::DrawIndexedIndirectCommand);

			auto cullShader = std::dynamic_pointer_cast<VulkanShader>(m_CullShader);
			auto finalizeShader = std::dynamic_pointer_cast<VulkanShader>(m_FinalizeShader);
			FS_CORE_ASSERT(cullShader && cullShader->isCompute(), "cull shader 不是 compute 模块");
			FS_CORE_ASSERT(finalizeShader && finalizeShader->isCompute(),
				"finalize shader 不是 compute 模块");

			vk::raii::Pipeline& cullPipeline = m_PipelineCache->GetOrCreateCompute(
				cullShader->module(), cullShader->computeEntry());
			vk::raii::Pipeline& finalizePipeline = m_PipelineCache->GetOrCreateCompute(
				finalizeShader->module(), finalizeShader->computeEntry());

			// 1) 计数清零(TRANSFER_WRITE),等它对 cull 的原子读写可见。
			commandBuffer.fillBuffer(*shadowFrame.meshCounts.getHandle(), 0, shadowCountsBytes, 0);
			bufferBarrier(commandBuffer, *shadowFrame.meshCounts.getHandle(),
				vk::PipelineStageFlagBits::eTransfer,
				vk::AccessFlags(vk::AccessFlagBits::eTransferWrite),
				vk::PipelineStageFlagBits::eComputeShader,
				vk::AccessFlags(vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite),
				0, shadowCountsBytes);

			// 2) cull:二维 dispatch,x = 实例组,y = view。
			const uint32_t dynamicOffsets[1] = { 0 };
			commandBuffer.bindPipeline(vk::PipelineBindPoint::eCompute, *cullPipeline);
			counters.pipelineBinds++;
			commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
				m_PipelineCache->layout(), k_GpuDrivenSet, *shadowFrame.descriptorSet, dynamicOffsets);
			counters.descriptorSetBinds++;
			const uint32_t cullGroups =
				(instanceCount + k_CullThreadsPerGroup - 1) / k_CullThreadsPerGroup;
			commandBuffer.dispatch(cullGroups, viewCount, 1);

			// cull 的原子写 meshCounts -> finalize 的读。
			bufferBarrier(commandBuffer, *shadowFrame.meshCounts.getHandle(),
				vk::PipelineStageFlagBits::eComputeShader,
				vk::AccessFlags(vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite),
				vk::PipelineStageFlagBits::eComputeShader,
				vk::AccessFlags(vk::AccessFlagBits::eShaderRead),
				0, shadowCountsBytes);

			// 3) finalize:二维 dispatch,x = mesh 组,y = view。
			commandBuffer.bindPipeline(vk::PipelineBindPoint::eCompute, *finalizePipeline);
			counters.pipelineBinds++;
			const uint32_t finalizeGroups =
				(meshCount + k_CullThreadsPerGroup - 1) / k_CullThreadsPerGroup;
			commandBuffer.dispatch(finalizeGroups, viewCount, 1);

			// finalize 写 commands -> drawIndexedIndirect;cull 写 visibleIds -> 阴影 VS。
			bufferBarrier(commandBuffer, *shadowFrame.commands.getHandle(),
				vk::PipelineStageFlagBits::eComputeShader,
				vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
				vk::PipelineStageFlagBits::eDrawIndirect,
				vk::AccessFlags(vk::AccessFlagBits::eIndirectCommandRead),
				0, shadowCommandBytes);
			bufferBarrier(commandBuffer, *shadowFrame.visibleIds.getHandle(),
				vk::PipelineStageFlagBits::eComputeShader,
				vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
				vk::PipelineStageFlagBits::eVertexShader,
				vk::AccessFlags(vk::AccessFlagBits::eShaderRead),
				0, shadowVisibleBytes);

			// 异步回读:和主 pass 一样,拷到本槽 host 可见内存,下一轮复用槽时读。
			if (diag.Active()) {
				const vk::DeviceSize countsRegionMaxBytes =
					static_cast<vk::DeviceSize>(k_MaxShadowViews) * meshCount * sizeof(uint32_t);
				bufferBarrier(commandBuffer, *shadowFrame.meshCounts.getHandle(),
					vk::PipelineStageFlagBits::eComputeShader,
					vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
					vk::PipelineStageFlagBits::eTransfer,
					vk::AccessFlags(vk::AccessFlagBits::eTransferRead),
					0, shadowCountsBytes);
				bufferBarrier(commandBuffer, *shadowFrame.commands.getHandle(),
					vk::PipelineStageFlagBits::eComputeShader,
					vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
					vk::PipelineStageFlagBits::eTransfer,
					vk::AccessFlags(vk::AccessFlagBits::eTransferRead),
					0, shadowCommandBytes);
				commandBuffer.copyBuffer(*shadowFrame.meshCounts.getHandle(),
					*shadowFrame.readback.getHandle(),
					vk::BufferCopy{ .srcOffset = 0, .dstOffset = 0, .size = shadowCountsBytes });
				commandBuffer.copyBuffer(*shadowFrame.commands.getHandle(),
					*shadowFrame.readback.getHandle(),
					vk::BufferCopy{ .srcOffset = 0, .dstOffset = countsRegionMaxBytes,
						.size = shadowCommandBytes });
				shadowFrame.lastRecordedFrame = m_FrameNumber;
				shadowFrame.lastRecordedViewCount = viewCount;
			}
			// 阴影剔除 compute 结束(时间戳 8):下一段是 27 个阴影 pass。
			if (frame.HasTimestamps()) {
				commandBuffer.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe,
					*frame.timestampQueryPool(), 8);
				m_ShadowTimestampMask[frameSlot] |= 1u << 0;
			}
		}

		// ---- 点光静态缓存 LOD 统计/快照:在阴影 pass 之前、和阴影读同一帧槽 lodState ----
		if (pointShadowCacheOn) {
			GpuShadowDrivenFrame& shadowFrame = m_ShadowDrivenFrames[frameSlot];
			auto cacheShader = std::dynamic_pointer_cast<VulkanShader>(m_PointShadowCacheShader);
			FS_CORE_ASSERT(cacheShader && cacheShader->isCompute(), "PointShadowCache shader 不是 compute 模块");
			if (cacheShader && cacheShader->isCompute()) {
				vk::raii::Pipeline& cachePipeline = m_PipelineCache->GetOrCreateCompute(
					cacheShader->module(), cacheShader->computeEntry());
				const uint32_t instanceCount = static_cast<uint32_t>(items.size());
				const vk::DeviceSize cacheStatsBytes = sizeof(uint32_t) * k_MaxPointLights;
				const vk::DeviceSize cacheLodBytes =
					static_cast<vk::DeviceSize>(k_MaxPointLights) * m_PointShadowCacheStride * sizeof(uint32_t);
				commandBuffer.fillBuffer(*m_PointShadowCacheStats[frameSlot].getHandle(), 0, cacheStatsBytes, 0);
				bufferBarrier(commandBuffer, *m_PointShadowCacheStats[frameSlot].getHandle(),
					vk::PipelineStageFlagBits::eTransfer, vk::AccessFlags(vk::AccessFlagBits::eTransferWrite),
					vk::PipelineStageFlagBits::eComputeShader,
					vk::AccessFlags(vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite),
					0, cacheStatsBytes);
				bufferBarrier(commandBuffer, *m_PointShadowCacheLodBuffer.getHandle(),
					vk::PipelineStageFlagBits::eComputeShader, vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
					vk::PipelineStageFlagBits::eComputeShader,
					vk::AccessFlags(vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite),
					0, cacheLodBytes);
				commandBuffer.bindPipeline(vk::PipelineBindPoint::eCompute, *cachePipeline);
				counters.pipelineBinds++;
				const uint32_t uboOffsets[2] = { 0, 0 };
				commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
					m_PipelineCache->layout(), k_ShadowUboSet, *frame.shadowUboSet(), uboOffsets);
				const uint32_t set3Offsets[1] = { 0 };
				commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
					m_PipelineCache->layout(), k_GpuDrivenSet, *shadowFrame.descriptorSet, set3Offsets);
				commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
					m_PipelineCache->layout(), k_AuxSet, *m_AuxSets[frameSlot], nullptr);
				counters.descriptorSetBinds += 3;
				const PointCachePush cachePush{ pointShadowRedrawMask, instanceCount,
					m_PointShadowCacheStride, 0 };
				commandBuffer.pushConstants<PointCachePush>(m_PipelineCache->layout(),
					vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment |
						vk::ShaderStageFlagBits::eCompute |
						vk::ShaderStageFlagBits::eTaskEXT | vk::ShaderStageFlagBits::eMeshEXT,
					0, cachePush);
				counters.pushConstantCalls++;
				commandBuffer.dispatch((instanceCount + 63) / 64, 1, 1);
				bufferBarrier(commandBuffer, *m_PointShadowCacheStats[frameSlot].getHandle(),
					vk::PipelineStageFlagBits::eComputeShader, vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
					vk::PipelineStageFlagBits::eTransfer, vk::AccessFlags(vk::AccessFlagBits::eTransferRead),
					0, cacheStatsBytes);
				commandBuffer.copyBuffer(*m_PointShadowCacheStats[frameSlot].getHandle(),
					*m_PointShadowCacheStatsReadback[frameSlot].getHandle(),
					vk::BufferCopy{ .srcOffset = 0, .dstOffset = 0, .size = cacheStatsBytes });
			}
		}

		// ---- 阴影 pass:3 个级联 + 每盏点光 6 个面,task+mesh 走 cluster(与主 pass 同 LOD) ----
		{
			auto shadowTask = std::dynamic_pointer_cast<VulkanShader>(m_ShadowTaskShader);
			auto shadowMesh = std::dynamic_pointer_cast<VulkanShader>(m_ShadowMeshShader);
			FS_CORE_ASSERT(shadowTask && shadowTask->hasTask(), "ShadowTask shader 不是 task 模块");
			FS_CORE_ASSERT(shadowMesh && shadowMesh->isMesh(), "ShadowMesh shader 不是 mesh 模块");

			constexpr const char* kShadowPassNames[3] = { "ShadowPass0", "ShadowPass1", "ShadowPass2" };

			const PipelineDesc shadowDesc{
				.fragmentModule = nullptr,
				.taskModule     = shadowTask->module(),
				.meshModule     = shadowMesh->module(),
				.taskEntry      = shadowTask->taskEntry(),
				.meshEntry      = shadowMesh->meshEntry(),
				.colorFormat    = vk::Format::eUndefined,
				.depthFormat    = m_ShadowImages[0].getFormat()
			};
			vk::raii::Pipeline& shadowPipeline = m_PipelineCache->GetOrCreateMesh(shadowDesc);
			commandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, *shadowPipeline);
			counters.pipelineBinds++;

			// 阴影相机不乘 k_FlipY,Vulkan 的 y 向下把绕序翻了一次 —— 主 pass 的
			// 正面在这里是 CW。写正面深度:墙有 2m 厚,用背面深度会让阴影离开墙根。
			// 自阴影改由 lit.slang 的法线偏移压。
			commandBuffer.setCullMode(vk::CullModeFlagBits::eBack);
			commandBuffer.setFrontFace(vk::FrontFace::eClockwise);
			commandBuffer.setPolygonModeEXT(vk::PolygonMode::eFill);
			commandBuffer.setLineWidth(1.0f);
			commandBuffer.setDepthTestEnable(vk::True);
			commandBuffer.setDepthWriteEnable(vk::True);

			if (m_StaticGpuDataUploaded && !items.empty()) {
				const uint32_t meshCount = static_cast<uint32_t>(m_Meshes.size());
				GpuShadowDrivenFrame& shadowFrame = m_ShadowDrivenFrames[frameSlot];
				const vk::DeviceSize viewStride =
					static_cast<vk::DeviceSize>(meshCount) * sizeof(vk::DrawIndexedIndirectCommand);

				// set 3 阴影描述符集、set 5 cluster、set 6 LOD 状态只在循环前绑一次。
				const uint32_t offsets[1] = { 0 };
				commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
					m_PipelineCache->layout(), k_GpuDrivenSet, *shadowFrame.descriptorSet, offsets);
				commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
					m_PipelineCache->layout(), k_ClusterSet, *m_ClusterSet, nullptr);
				commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
					m_PipelineCache->layout(), k_AuxSet, *m_AuxSets[frameSlot], nullptr);
				counters.descriptorSetBinds += 3;
				const uint32_t instanceCount = static_cast<uint32_t>(items.size());

				// 3 张阴影 HZB 首次使用前转到 ShaderReadOnly:set 3 binding 8 总被绑定。
				if (!m_ShadowHzbInitialized) {
					for (uint32_t c = 0; c < k_ShadowCascadeCount; ++c) {
						imageBarrier(commandBuffer, *m_ShadowHzbImages[c].getHandle(),
							vk::ImageLayout::eUndefined, vk::ImageLayout::eShaderReadOnlyOptimal,
							vk::PipelineStageFlagBits::eTopOfPipe, vk::AccessFlags(vk::AccessFlagBits::eNone),
							vk::PipelineStageFlagBits::eTaskShaderEXT | vk::PipelineStageFlagBits::eMeshShaderEXT,
							vk::AccessFlags(vk::AccessFlagBits::eShaderRead),
							vk::ImageAspectFlagBits::eColor, 0, m_ShadowHzbMipCount[c]);
					}
					m_ShadowHzbInitialized = true;
				}

				for (uint32_t cascade = 0; cascade < k_ShadowCascadeCount; ++cascade) {
					Image& shadowImage = m_ShadowImages[cascade];
					const uint32_t size = k_ShadowCascadeResolutions[cascade];

					// oldLayout 用 Undefined:上一轮结束在 ShaderReadOnly,但内容反正要清。
					transitionSwapImage(commandBuffer, *shadowImage.getHandle(),
						vk::ImageLayout::eUndefined, vk::ImageLayout::eDepthAttachmentOptimal,
						vk::AccessFlagBits::eNone, vk::AccessFlagBits::eDepthStencilAttachmentWrite,
						vk::PipelineStageFlagBits::eTopOfPipe,
						vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests,
						vk::ImageAspectFlagBits::eDepth);

					vk::RenderingAttachmentInfo shadowDepth{};
					shadowDepth.imageView = *shadowImage.getView();
					shadowDepth.imageLayout = vk::ImageLayout::eDepthAttachmentOptimal;
					shadowDepth.loadOp = vk::AttachmentLoadOp::eClear;
					shadowDepth.storeOp = vk::AttachmentStoreOp::eStore;
					shadowDepth.clearValue = vk::ClearDepthStencilValue(1.0f, 0);

					vk::RenderingInfo shadowRendering{};
					shadowRendering.renderArea = vk::Rect2D{ vk::Offset2D{ 0, 0 },
						vk::Extent2D{ size, size } };
					shadowRendering.layerCount = 1;
					shadowRendering.colorAttachmentCount = 0;
					shadowRendering.pColorAttachments = nullptr;
					shadowRendering.pDepthAttachment = &shadowDepth;

					commandBuffer.beginRendering(shadowRendering);
					BeginDebugLabel(commandBuffer, kShadowPassNames[cascade]);

					vk::Viewport shadowViewport{ 0.0f, 0.0f,
						static_cast<float>(size), static_cast<float>(size), 0.0f, 1.0f };
					commandBuffer.setViewport(0, shadowViewport);
					commandBuffer.setScissor(0, vk::Rect2D{ vk::Offset2D{ 0, 0 },
						vk::Extent2D{ size, size } });

					commandBuffer.pushConstants<uint32_t>(m_PipelineCache->layout(),
						vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment |
							vk::ShaderStageFlagBits::eCompute |
							vk::ShaderStageFlagBits::eTaskEXT | vk::ShaderStageFlagBits::eMeshEXT,
						0, cascade);
					counters.pushConstantCalls++;

					commandBuffer.drawMeshTasksEXT(instanceCount, 1, 1);
					counters.drawnShadow += meshCount;
					CoveragePoints::RenderMeshPath.Hit();

					EndDebugLabel(commandBuffer);
					commandBuffer.endRendering();

					// 主 pass 要从片元着色器采样这张图,写完才能读。
					transitionSwapImage(commandBuffer, *shadowImage.getHandle(),
						vk::ImageLayout::eDepthAttachmentOptimal, vk::ImageLayout::eShaderReadOnlyOptimal,
						vk::AccessFlagBits::eDepthStencilAttachmentWrite, vk::AccessFlagBits::eShaderRead,
						vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests,
						vk::PipelineStageFlagBits::eFragmentShader,
						vk::ImageAspectFlagBits::eDepth);

					// 级联结束(时间戳 9..11)。
					if (frame.HasTimestamps()) {
						commandBuffer.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe,
							*frame.timestampQueryPool(), 9 + cascade);
						m_ShadowTimestampMask[frameSlot] |= static_cast<uint8_t>(1u << (1 + cascade));
					}
				}

				// ---- 点光 cube 阴影:每盏 6 个面;静态缓存命中时整盏跳过 ----
				for (uint32_t lightIndex = 0; lightIndex < pointLightCount; ++lightIndex) {
					const bool renderThisLight = !pointShadowCacheOn ||
						(pointShadowRedrawMask & (1u << lightIndex)) != 0;
					if (renderThisLight) {
					Image& cubeImage = m_PointShadowImages[lightIndex];

					// 整张 cube 图一次转换 6 层。
					transitionSwapImage(commandBuffer, *cubeImage.getHandle(),
						vk::ImageLayout::eUndefined, vk::ImageLayout::eDepthAttachmentOptimal,
						vk::AccessFlagBits::eNone, vk::AccessFlagBits::eDepthStencilAttachmentWrite,
						vk::PipelineStageFlagBits::eTopOfPipe,
						vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests,
						vk::ImageAspectFlagBits::eDepth, k_PointShadowFaceCount);

					for (uint32_t face = 0; face < k_PointShadowFaceCount; ++face) {
						const uint32_t view = 3 + lightIndex * k_PointShadowFaceCount + face;

						vk::RenderingAttachmentInfo pointDepth{};
						pointDepth.imageView = *m_PointShadowFaceViews[lightIndex][face];
						pointDepth.imageLayout = vk::ImageLayout::eDepthAttachmentOptimal;
						pointDepth.loadOp = vk::AttachmentLoadOp::eClear;
						pointDepth.storeOp = vk::AttachmentStoreOp::eStore;
						pointDepth.clearValue = vk::ClearDepthStencilValue(1.0f, 0);

						vk::RenderingInfo pointRendering{};
						pointRendering.renderArea = vk::Rect2D{ vk::Offset2D{ 0, 0 },
							vk::Extent2D{ k_PointShadowResolution, k_PointShadowResolution } };
						pointRendering.layerCount = 1;
						pointRendering.colorAttachmentCount = 0;
						pointRendering.pColorAttachments = nullptr;
						pointRendering.pDepthAttachment = &pointDepth;

						commandBuffer.beginRendering(pointRendering);
						const std::string label = "PointShadow_L" + std::to_string(lightIndex) +
							"_F" + std::to_string(face);
						BeginDebugLabel(commandBuffer, label.c_str());

						vk::Viewport pointViewport{ 0.0f, 0.0f,
							static_cast<float>(k_PointShadowResolution),
							static_cast<float>(k_PointShadowResolution), 0.0f, 1.0f };
						commandBuffer.setViewport(0, pointViewport);
						commandBuffer.setScissor(0, vk::Rect2D{ vk::Offset2D{ 0, 0 },
							vk::Extent2D{ k_PointShadowResolution, k_PointShadowResolution } });
						commandBuffer.setCullMode(vk::CullModeFlagBits::eBack);
						commandBuffer.setFrontFace(vk::FrontFace::eClockwise);
						commandBuffer.setPolygonModeEXT(vk::PolygonMode::eFill);
						commandBuffer.setLineWidth(1.0f);
						commandBuffer.setDepthTestEnable(vk::True);
						commandBuffer.setDepthWriteEnable(vk::True);

						commandBuffer.pushConstants<uint32_t>(m_PipelineCache->layout(),
							vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment |
								vk::ShaderStageFlagBits::eCompute |
								vk::ShaderStageFlagBits::eTaskEXT | vk::ShaderStageFlagBits::eMeshEXT,
							0, view);
						counters.pushConstantCalls++;

						commandBuffer.drawMeshTasksEXT(instanceCount, 1, 1);
						counters.drawnShadow += meshCount;
						CoveragePoints::RenderMeshPath.Hit();

						EndDebugLabel(commandBuffer);
						commandBuffer.endRendering();
					}

					transitionSwapImage(commandBuffer, *cubeImage.getHandle(),
						vk::ImageLayout::eDepthAttachmentOptimal, vk::ImageLayout::eShaderReadOnlyOptimal,
						vk::AccessFlagBits::eDepthStencilAttachmentWrite, vk::AccessFlagBits::eShaderRead,
						vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests,
						vk::PipelineStageFlagBits::eFragmentShader,
						vk::ImageAspectFlagBits::eDepth, k_PointShadowFaceCount);
					}

					// 这盏点光的 6 个面结束(时间戳 12..15);缓存命中时几乎零耗时。
					if (frame.HasTimestamps()) {
						commandBuffer.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe,
							*frame.timestampQueryPool(), 12 + lightIndex);
						m_ShadowTimestampMask[frameSlot] |= static_cast<uint8_t>(1u << (4 + lightIndex));
					}
				}

				// ---- 本帧级联阴影深度 → HZB(max 链),给下一帧 task 遮挡测试用 ----
				if (m_ShadowHzbEnabled) {
					auto hzbBuildShader = std::dynamic_pointer_cast<VulkanShader>(m_ShadowHzbBuildShader);
					FS_CORE_ASSERT(hzbBuildShader && hzbBuildShader->isCompute(), "ShadowHzbBuild shader 不是 compute 模块");
					if (hzbBuildShader && hzbBuildShader->isCompute()) {
						vk::raii::Pipeline& hzbBuildPipeline = m_PipelineCache->GetOrCreateCompute(
							hzbBuildShader->module(), hzbBuildShader->computeEntry());
						commandBuffer.bindPipeline(vk::PipelineBindPoint::eCompute, *hzbBuildPipeline);
						counters.pipelineBinds++;
						for (uint32_t c = 0; c < k_ShadowCascadeCount; ++c) {
							if (!shadowHzbBuild[c])
								continue;
							Image& hzbImage = m_ShadowHzbImages[c];
							const uint32_t baseW = m_ShadowHzbBaseW[c];
							const uint32_t baseH = m_ShadowHzbBaseH[c];
							const uint32_t mips = m_ShadowHzbMipCount[c];
							imageBarrier(commandBuffer, *hzbImage.getHandle(),
								vk::ImageLayout::eShaderReadOnlyOptimal, vk::ImageLayout::eGeneral,
								vk::PipelineStageFlagBits::eTaskShaderEXT | vk::PipelineStageFlagBits::eMeshShaderEXT,
								vk::AccessFlags(vk::AccessFlagBits::eShaderRead),
								vk::PipelineStageFlagBits::eComputeShader,
								vk::AccessFlags(vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite),
								vk::ImageAspectFlagBits::eColor, 0, mips);
							for (uint32_t level = 0; level < mips; ++level) {
								commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
									m_PipelineCache->layout(), k_ShadowHzbSet, *m_ShadowHzbBuildSets[c][level], nullptr);
								counters.descriptorSetBinds++;
								const uint32_t dstW = std::max(1u, baseW >> level);
								const uint32_t dstH = std::max(1u, baseH >> level);
								const uint32_t srcW = (level == 0) ? k_ShadowCascadeResolutions[c] : std::max(1u, baseW >> (level - 1));
								const uint32_t srcH = (level == 0) ? k_ShadowCascadeResolutions[c] : std::max(1u, baseH >> (level - 1));
								const HzbBuildPush push{ level, srcW, srcH, dstW, dstH };
								commandBuffer.pushConstants<HzbBuildPush>(m_PipelineCache->layout(),
									vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment |
										vk::ShaderStageFlagBits::eCompute |
										vk::ShaderStageFlagBits::eTaskEXT | vk::ShaderStageFlagBits::eMeshEXT,
									0, push);
								counters.pushConstantCalls++;
								commandBuffer.dispatch((dstW + 7) / 8, (dstH + 7) / 8, 1);
								if (level + 1 < mips) {
									imageBarrier(commandBuffer, *hzbImage.getHandle(),
										vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral,
										vk::PipelineStageFlagBits::eComputeShader,
										vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
										vk::PipelineStageFlagBits::eComputeShader,
										vk::AccessFlags(vk::AccessFlagBits::eShaderRead),
										vk::ImageAspectFlagBits::eColor, level, 1);
								}
							}
							imageBarrier(commandBuffer, *hzbImage.getHandle(),
								vk::ImageLayout::eGeneral, vk::ImageLayout::eShaderReadOnlyOptimal,
								vk::PipelineStageFlagBits::eComputeShader,
								vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
								vk::PipelineStageFlagBits::eTaskShaderEXT | vk::PipelineStageFlagBits::eMeshShaderEXT,
								vk::AccessFlags(vk::AccessFlagBits::eShaderRead),
								vk::ImageAspectFlagBits::eColor, 0, mips);
						}
					}
				}
			}
		}

		if (frame.HasTimestamps()) {
			commandBuffer.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe,
				*frame.timestampQueryPool(), 1);
		}

		const bool hzbOn = m_HzbEnabled && m_StaticGpuDataUploaded && !items.empty() && m_HzbDescriptorsCreated;
		counters.hzbEnabled = hzbOn ? 1 : 0;
		bool wroteHzbTimestamps = false;

		// ---- GPU-driven 剔除 + finalize:在主 pass 之前写可见列表和间接命令 ----
		if (m_StaticGpuDataUploaded && !items.empty()) {
			GpuDrivenFrame& gpuFrame = m_GpuDrivenFrames[frameSlot];
			const uint32_t meshCount = static_cast<uint32_t>(m_Meshes.size());
			const uint32_t instanceCount = static_cast<uint32_t>(items.size());
			const vk::DeviceSize meshCountsBytes =
				static_cast<vk::DeviceSize>(meshCount) * sizeof(uint32_t);
			const vk::DeviceSize visibleIdsBytes =
				static_cast<vk::DeviceSize>(instanceCount) * sizeof(uint32_t);
			const vk::DeviceSize commandBytes =
				static_cast<vk::DeviceSize>(meshCount) * sizeof(vk::DrawIndexedIndirectCommand);
			const vk::DeviceSize countsStride = AlignStorageRegion(meshCountsBytes);
			const vk::DeviceSize visibleStride = AlignStorageRegion(visibleIdsBytes);
			const vk::DeviceSize commandStride = AlignStorageRegion(commandBytes);

			auto cullShader = std::dynamic_pointer_cast<VulkanShader>(m_CullShader);
			auto finalizeShader = std::dynamic_pointer_cast<VulkanShader>(m_FinalizeShader);
			FS_CORE_ASSERT(cullShader && cullShader->isCompute(), "cull shader 不是 compute 模块");
			FS_CORE_ASSERT(finalizeShader && finalizeShader->isCompute(),
				"finalize shader 不是 compute 模块");

			vk::raii::Pipeline& cullPipeline = m_PipelineCache->GetOrCreateCompute(
				cullShader->module(), cullShader->computeEntry());
			vk::raii::Pipeline& finalizePipeline = m_PipelineCache->GetOrCreateCompute(
				finalizeShader->module(), finalizeShader->computeEntry());
			const uint32_t cullGroups =
				(instanceCount + k_CullThreadsPerGroup - 1) / k_CullThreadsPerGroup;
			const uint32_t finalizeGroups =
				(meshCount + k_CullThreadsPerGroup - 1) / k_CullThreadsPerGroup;
			const uint32_t dynamicOffsets[1] = { 0 };

			if (hzbOn) {
				auto buildShader = std::dynamic_pointer_cast<VulkanShader>(m_HzbBuildShader);
				FS_CORE_ASSERT(buildShader && buildShader->isCompute(), "HZB build shader 不是 compute 模块");

				vk::raii::Pipeline& buildPipeline = m_PipelineCache->GetOrCreateCompute(
					buildShader->module(), buildShader->computeEntry());

				// 首帧/刚 resize 时 HZB 图还没内容,但阶段 1 shader 静态引用了它:
				// 先把 layout 从 UNDEFINED 转到 SHADER_READ_ONLY(阶段 1 的 bit0 关闭不会真读)。
				if (!m_HzbHasContent) {
					imageBarrier(commandBuffer, *m_HzbImage.getHandle(),
						vk::ImageLayout::eUndefined, vk::ImageLayout::eShaderReadOnlyOptimal,
						vk::PipelineStageFlagBits::eTopOfPipe,
						vk::AccessFlags(vk::AccessFlagBits::eNone),
						vk::PipelineStageFlagBits::eComputeShader | vk::PipelineStageFlagBits::eTaskShaderEXT | vk::PipelineStageFlagBits::eMeshShaderEXT,
						vk::AccessFlags(vk::AccessFlagBits::eShaderRead),
						vk::ImageAspectFlagBits::eColor, 0, VK_REMAINING_MIP_LEVELS);
					imageBarrier(commandBuffer, *m_HzbMinImage.getHandle(),
						vk::ImageLayout::eUndefined, vk::ImageLayout::eShaderReadOnlyOptimal,
						vk::PipelineStageFlagBits::eTopOfPipe,
						vk::AccessFlags(vk::AccessFlagBits::eNone),
						vk::PipelineStageFlagBits::eComputeShader | vk::PipelineStageFlagBits::eTaskShaderEXT | vk::PipelineStageFlagBits::eMeshShaderEXT,
						vk::AccessFlags(vk::AccessFlagBits::eShaderRead),
						vk::ImageAspectFlagBits::eColor, 0, VK_REMAINING_MIP_LEVELS);
				}

				// ---- 阶段 1(并入深度预 pass 的 task shader):清零名单 A 计数 ----
				commandBuffer.fillBuffer(*gpuFrame.meshCounts.getHandle(), 0, meshCountsBytes, 0);
				bufferBarrier(commandBuffer, *gpuFrame.meshCounts.getHandle(),
					vk::PipelineStageFlagBits::eTransfer,
					vk::AccessFlags(vk::AccessFlagBits::eTransferWrite),
					vk::PipelineStageFlagBits::eTaskShaderEXT | vk::PipelineStageFlagBits::eMeshShaderEXT,
					vk::AccessFlags(vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite),
					0, meshCountsBytes);

				if (frame.HasTimestamps()) {
					commandBuffer.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe,
						*frame.timestampQueryPool(), 2);
				}

				// ---- 深度预 pass:只写深度、跳过 FS,画名单 A ----
				const vk::Image depthImage = m_SwapChain.GetDepthImage(imageIndex);
				const vk::Extent2D extent = m_SwapChain.extent();
				transitionSwapImage(commandBuffer, depthImage,
					vk::ImageLayout::eUndefined, vk::ImageLayout::eDepthStencilAttachmentOptimal,
					vk::AccessFlagBits::eNone,
					vk::AccessFlagBits::eDepthStencilAttachmentRead | vk::AccessFlagBits::eDepthStencilAttachmentWrite,
					vk::PipelineStageFlagBits::eTopOfPipe,
					vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests,
					vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil);

				vk::RenderingAttachmentInfo prepassDepthAttachment{};
				prepassDepthAttachment.imageView = *m_SwapChain.depthView(imageIndex);
				prepassDepthAttachment.imageLayout = vk::ImageLayout::eDepthStencilAttachmentOptimal;
				prepassDepthAttachment.loadOp = vk::AttachmentLoadOp::eClear;
				prepassDepthAttachment.storeOp = vk::AttachmentStoreOp::eStore;
				prepassDepthAttachment.clearValue = vk::ClearDepthStencilValue(1.0f, 0);

				vk::RenderingInfo prepassRendering{};
				prepassRendering.renderArea = vk::Rect2D{ vk::Offset2D{ 0, 0 }, extent };
				prepassRendering.layerCount = 1;
				prepassRendering.colorAttachmentCount = 0;
				prepassRendering.pColorAttachments = nullptr;
				prepassRendering.pDepthAttachment = &prepassDepthAttachment;

				commandBuffer.beginRendering(prepassRendering);
				BeginDebugLabel(commandBuffer, "MainPrepass");
				vk::Viewport prepassViewport{};
				prepassViewport.width = static_cast<float>(extent.width);
				prepassViewport.height = static_cast<float>(extent.height);
				prepassViewport.minDepth = 0.0f;
				prepassViewport.maxDepth = 1.0f;
				commandBuffer.setViewport(0, prepassViewport);
				commandBuffer.setScissor(0, vk::Rect2D{ vk::Offset2D{ 0, 0 }, extent });
				commandBuffer.setCullMode(vk::CullModeFlagBits::eBack);
				commandBuffer.setFrontFace(vk::FrontFace::eCounterClockwise);
				commandBuffer.setPolygonModeEXT(vk::PolygonMode::eFill);
				commandBuffer.setLineWidth(1.0f);
				commandBuffer.setDepthTestEnable(vk::True);
				commandBuffer.setDepthWriteEnable(vk::True);

				auto prepassTask = std::dynamic_pointer_cast<VulkanShader>(m_PrepassTaskShader);
				auto prepassMesh = std::dynamic_pointer_cast<VulkanShader>(m_PrepassMeshShader);
				FS_CORE_ASSERT(prepassTask && prepassTask->hasTask(), "Prepass task shader 不是 task 模块");
				FS_CORE_ASSERT(prepassMesh && prepassMesh->isMesh(), "Prepass mesh shader 不是 mesh 模块");
				FS_CORE_ASSERT(*m_ClusterSet != nullptr, "cluster 描述符集尚未创建");
				if (prepassTask && prepassTask->hasTask() && prepassMesh && prepassMesh->isMesh() &&
					*m_ClusterSet != nullptr) {
					const PipelineDesc prepassDesc{
						.fragmentModule = nullptr,
						.taskModule     = prepassTask->module(),
						.meshModule     = prepassMesh->module(),
						.taskEntry      = prepassTask->taskEntry(),
						.meshEntry      = prepassMesh->meshEntry(),
						.colorFormat    = vk::Format::eUndefined,
						.depthFormat    = m_SwapChain.GetDepthFormat()
					};
					vk::raii::Pipeline& prepassPipeline = m_PipelineCache->GetOrCreateMesh(prepassDesc);
					commandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, *prepassPipeline);
					counters.pipelineBinds++;
					if (counters.pipelineBinds > 1)
						counters.pipelineSwitches++;
					commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
						m_PipelineCache->layout(), k_GpuDrivenSet, *gpuFrame.descriptorSet, dynamicOffsets);
					commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
						m_PipelineCache->layout(), k_HZBSet, *m_HzbCullSets[frameSlot], dynamicOffsets);
					commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
						m_PipelineCache->layout(), k_ClusterSet, *m_ClusterSet, nullptr);
					counters.descriptorSetBinds += 3;
					commandBuffer.drawMeshTasksEXT(instanceCount, 1, 1);
				}
				EndDebugLabel(commandBuffer);
				commandBuffer.endRendering();

				// task shader 写了名单 A(counts/visibleIds):对主 pass task、诊断回读及后续阶段可见。
				bufferBarrier(commandBuffer, *gpuFrame.meshCounts.getHandle(),
					vk::PipelineStageFlagBits::eTaskShaderEXT | vk::PipelineStageFlagBits::eMeshShaderEXT,
					vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
					vk::PipelineStageFlagBits::eTaskShaderEXT | vk::PipelineStageFlagBits::eMeshShaderEXT |
						vk::PipelineStageFlagBits::eComputeShader | vk::PipelineStageFlagBits::eTransfer,
					vk::AccessFlags(vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eTransferRead),
					0, meshCountsBytes);
				bufferBarrier(commandBuffer, *gpuFrame.visibleIds.getHandle(),
					vk::PipelineStageFlagBits::eTaskShaderEXT | vk::PipelineStageFlagBits::eMeshShaderEXT,
					vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
					vk::PipelineStageFlagBits::eTaskShaderEXT | vk::PipelineStageFlagBits::eComputeShader,
					vk::AccessFlags(vk::AccessFlagBits::eShaderRead),
					0, visibleIdsBytes);
				// 预 pass task 写本帧槽 LOD 状态,主 pass task 读同一槽(保证选级一致)。
				bufferBarrier(commandBuffer, *m_LodStateBuffer.getHandle(),
					vk::PipelineStageFlagBits::eTaskShaderEXT | vk::PipelineStageFlagBits::eMeshShaderEXT,
					vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
					vk::PipelineStageFlagBits::eTaskShaderEXT,
					vk::AccessFlags(vk::AccessFlagBits::eShaderRead),
					static_cast<vk::DeviceSize>(frameSlot) * m_LodStateStride,
					static_cast<vk::DeviceSize>(instanceCount) * sizeof(uint32_t));

				// 预 pass 深度写 -> HZB build 读(同时转 layout)
				transitionSwapImage(commandBuffer, depthImage,
					vk::ImageLayout::eDepthStencilAttachmentOptimal,
					vk::ImageLayout::eShaderReadOnlyOptimal,
					vk::AccessFlagBits::eDepthStencilAttachmentWrite,
					vk::AccessFlagBits::eShaderRead,
					vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests,
					vk::PipelineStageFlagBits::eComputeShader,
					vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil);

				if (frame.HasTimestamps()) {
					commandBuffer.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe,
						*frame.timestampQueryPool(), 3);
				}

				// ---- HZB build:逐 mip dispatch,整图 build 期间保持 GENERAL ----
				const vk::Image hzbImage = *m_HzbImage.getHandle();
				const vk::Image hzbMinImage = *m_HzbMinImage.getHandle();
				const uint32_t mipCount = m_HzbMipCount;
				if (m_HzbHasContent) {
					imageBarrier(commandBuffer, hzbImage,
						vk::ImageLayout::eShaderReadOnlyOptimal, vk::ImageLayout::eGeneral,
						vk::PipelineStageFlagBits::eComputeShader | vk::PipelineStageFlagBits::eTaskShaderEXT | vk::PipelineStageFlagBits::eMeshShaderEXT,
						vk::AccessFlags(vk::AccessFlagBits::eShaderRead),
						vk::PipelineStageFlagBits::eComputeShader,
						vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
						vk::ImageAspectFlagBits::eColor, 0, VK_REMAINING_MIP_LEVELS);
					imageBarrier(commandBuffer, hzbMinImage,
						vk::ImageLayout::eShaderReadOnlyOptimal, vk::ImageLayout::eGeneral,
						vk::PipelineStageFlagBits::eComputeShader | vk::PipelineStageFlagBits::eTaskShaderEXT | vk::PipelineStageFlagBits::eMeshShaderEXT,
						vk::AccessFlags(vk::AccessFlagBits::eShaderRead),
						vk::PipelineStageFlagBits::eComputeShader,
						vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
						vk::ImageAspectFlagBits::eColor, 0, VK_REMAINING_MIP_LEVELS);
				} else {
					imageBarrier(commandBuffer, hzbImage,
						vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral,
						vk::PipelineStageFlagBits::eTopOfPipe,
						vk::AccessFlags(vk::AccessFlagBits::eNone),
						vk::PipelineStageFlagBits::eComputeShader,
						vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
						vk::ImageAspectFlagBits::eColor, 0, VK_REMAINING_MIP_LEVELS);
					imageBarrier(commandBuffer, hzbMinImage,
						vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral,
						vk::PipelineStageFlagBits::eTopOfPipe,
						vk::AccessFlags(vk::AccessFlagBits::eNone),
						vk::PipelineStageFlagBits::eComputeShader,
						vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
						vk::ImageAspectFlagBits::eColor, 0, VK_REMAINING_MIP_LEVELS);
				}

				commandBuffer.bindPipeline(vk::PipelineBindPoint::eCompute, *buildPipeline);
				counters.pipelineBinds++;
				for (uint32_t level = 0; level < mipCount; ++level) {
					const size_t setIndex = static_cast<size_t>(imageIndex) * mipCount + level;
					FS_CORE_ASSERT(setIndex < m_HzbBuildSets.size(), "HZB build 描述符集数组越界");
					commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
						m_PipelineCache->layout(), k_HZBSet, *m_HzbBuildSets[setIndex].set, dynamicOffsets);
					counters.descriptorSetBinds++;

					const uint32_t dstW = std::max(1u, m_HzbBaseW >> level);
					const uint32_t dstH = std::max(1u, m_HzbBaseH >> level);
					const uint32_t srcW = (level == 0) ? m_HzbScreenW : std::max(1u, m_HzbBaseW >> (level - 1));
					const uint32_t srcH = (level == 0) ? m_HzbScreenH : std::max(1u, m_HzbBaseH >> (level - 1));
					const HzbBuildPush push{ level, srcW, srcH, dstW, dstH };
					commandBuffer.pushConstants<HzbBuildPush>(m_PipelineCache->layout(),
						vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment |
							vk::ShaderStageFlagBits::eCompute |
							vk::ShaderStageFlagBits::eTaskEXT | vk::ShaderStageFlagBits::eMeshEXT, 0, push);
					counters.pushConstantCalls++;
					commandBuffer.dispatch((dstW + 7) / 8, (dstH + 7) / 8, 1);
					if (level + 1 < mipCount) {
						imageBarrier(commandBuffer, hzbImage,
							vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral,
							vk::PipelineStageFlagBits::eComputeShader,
							vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
							vk::PipelineStageFlagBits::eComputeShader,
							vk::AccessFlags(vk::AccessFlagBits::eShaderRead),
							vk::ImageAspectFlagBits::eColor, level, 1);
						imageBarrier(commandBuffer, hzbMinImage,
							vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral,
							vk::PipelineStageFlagBits::eComputeShader,
							vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
							vk::PipelineStageFlagBits::eComputeShader,
							vk::AccessFlags(vk::AccessFlagBits::eShaderRead),
							vk::ImageAspectFlagBits::eColor, level, 1);
					}
				}
				imageBarrier(commandBuffer, hzbImage,
					vk::ImageLayout::eGeneral, vk::ImageLayout::eShaderReadOnlyOptimal,
					vk::PipelineStageFlagBits::eComputeShader,
					vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
					vk::PipelineStageFlagBits::eComputeShader | vk::PipelineStageFlagBits::eTaskShaderEXT | vk::PipelineStageFlagBits::eMeshShaderEXT,
					vk::AccessFlags(vk::AccessFlagBits::eShaderRead),
					vk::ImageAspectFlagBits::eColor, 0, VK_REMAINING_MIP_LEVELS);
				imageBarrier(commandBuffer, hzbMinImage,
					vk::ImageLayout::eGeneral, vk::ImageLayout::eShaderReadOnlyOptimal,
					vk::PipelineStageFlagBits::eComputeShader,
					vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
					vk::PipelineStageFlagBits::eComputeShader | vk::PipelineStageFlagBits::eTaskShaderEXT | vk::PipelineStageFlagBits::eMeshShaderEXT,
					vk::AccessFlags(vk::AccessFlagBits::eShaderRead),
					vk::ImageAspectFlagBits::eColor, 0, VK_REMAINING_MIP_LEVELS);
				m_HzbHasContent = true;


				if (frame.HasTimestamps()) {
					commandBuffer.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe,
						*frame.timestampQueryPool(), 4);
				}

				// ---- 名单 B 计数清零(主 pass task 会把通过本帧 HZB 的实例写进 B) ----
				commandBuffer.fillBuffer(*gpuFrame.meshCounts.getHandle(),
					countsStride, meshCountsBytes, 0);
				bufferBarrier(commandBuffer, *gpuFrame.meshCounts.getHandle(),
					vk::PipelineStageFlagBits::eTransfer,
					vk::AccessFlags(vk::AccessFlagBits::eTransferWrite),
					vk::PipelineStageFlagBits::eTaskShaderEXT | vk::PipelineStageFlagBits::eMeshShaderEXT,
					vk::AccessFlags(vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite),
					countsStride, meshCountsBytes);

				if (frame.HasTimestamps()) {
					commandBuffer.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe,
						*frame.timestampQueryPool(), 5);
				}
				wroteHzbTimestamps = true;

				// 深度从只读转回附件,给主 pass 复用预 pass 写好的深度。
				transitionSwapImage(commandBuffer, depthImage,
					vk::ImageLayout::eShaderReadOnlyOptimal,
					vk::ImageLayout::eDepthStencilAttachmentOptimal,
					vk::AccessFlagBits::eShaderRead,
					vk::AccessFlagBits::eDepthStencilAttachmentRead | vk::AccessFlagBits::eDepthStencilAttachmentWrite,
					vk::PipelineStageFlagBits::eComputeShader,
					vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests,
					vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil);
			}
			else {
				// ---- OFF 路径:现有视锥剔除 + finalize,写名单 A(偏移 0)----
				commandBuffer.fillBuffer(*gpuFrame.meshCounts.getHandle(), 0, meshCountsBytes, 0);
				bufferBarrier(commandBuffer, *gpuFrame.meshCounts.getHandle(),
					vk::PipelineStageFlagBits::eTransfer,
					vk::AccessFlags(vk::AccessFlagBits::eTransferWrite),
					vk::PipelineStageFlagBits::eComputeShader,
					vk::AccessFlags(vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite),
					0, meshCountsBytes);

				commandBuffer.bindPipeline(vk::PipelineBindPoint::eCompute, *cullPipeline);
				counters.pipelineBinds++;
				commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
					m_PipelineCache->layout(), k_GpuDrivenSet, *gpuFrame.descriptorSet, dynamicOffsets);
				counters.descriptorSetBinds++;
				commandBuffer.dispatch(cullGroups, 1, 1);

				bufferBarrier(commandBuffer, *gpuFrame.meshCounts.getHandle(),
					vk::PipelineStageFlagBits::eComputeShader,
					vk::AccessFlags(vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite),
					vk::PipelineStageFlagBits::eComputeShader,
					vk::AccessFlags(vk::AccessFlagBits::eShaderRead),
					0, meshCountsBytes);

				commandBuffer.bindPipeline(vk::PipelineBindPoint::eCompute, *finalizePipeline);
				counters.pipelineBinds++;
				commandBuffer.dispatch(finalizeGroups, 1, 1);

				bufferBarrier(commandBuffer, *gpuFrame.commands.getHandle(),
					vk::PipelineStageFlagBits::eComputeShader,
					vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
					vk::PipelineStageFlagBits::eDrawIndirect,
					vk::AccessFlags(vk::AccessFlagBits::eIndirectCommandRead),
					0, commandBytes);
				bufferBarrier(commandBuffer, *gpuFrame.visibleIds.getHandle(),
					vk::PipelineStageFlagBits::eComputeShader,
					vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
					vk::PipelineStageFlagBits::eVertexShader,
					vk::AccessFlags(vk::AccessFlagBits::eShaderRead),
					0, visibleIdsBytes);

				if (diag.Active()) {
					bufferBarrier(commandBuffer, *gpuFrame.meshCounts.getHandle(),
						vk::PipelineStageFlagBits::eComputeShader,
						vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
						vk::PipelineStageFlagBits::eTransfer,
						vk::AccessFlags(vk::AccessFlagBits::eTransferRead),
						0, meshCountsBytes);
					bufferBarrier(commandBuffer, *gpuFrame.commands.getHandle(),
						vk::PipelineStageFlagBits::eComputeShader,
						vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
						vk::PipelineStageFlagBits::eTransfer,
						vk::AccessFlags(vk::AccessFlagBits::eTransferRead),
						0, commandBytes);
					commandBuffer.copyBuffer(*gpuFrame.meshCounts.getHandle(),
						*gpuFrame.readback.getHandle(),
						vk::BufferCopy{ .srcOffset = 0, .dstOffset = 0, .size = meshCountsBytes });
					commandBuffer.copyBuffer(*gpuFrame.commands.getHandle(),
						*gpuFrame.readback.getHandle(),
						vk::BufferCopy{ .srcOffset = 0, .dstOffset = meshCountsBytes, .size = commandBytes });
					gpuFrame.lastRecordedFrame = m_FrameNumber;
					gpuFrame.lastRecordedHzbOn = false;
				}
			}
		}

		if (frame.HasTimestamps() && !wroteHzbTimestamps) {
			commandBuffer.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe,
				*frame.timestampQueryPool(), 2);
			commandBuffer.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe,
				*frame.timestampQueryPool(), 3);
			commandBuffer.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe,
				*frame.timestampQueryPool(), 4);
			commandBuffer.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe,
				*frame.timestampQueryPool(), 5);
		}

		// 主 pass 现在写 16F 离屏图;交换链留给最后的 fxaa pass。
		Image& postHdr = m_PostImages[frameSlot];
		Image& postLdr = m_PostLdrImages[frameSlot];

		transitionSwapImage(commandBuffer, *postHdr.getHandle(),
			vk::ImageLayout::eUndefined, vk::ImageLayout::eColorAttachmentOptimal,
			vk::AccessFlagBits::eNone, vk::AccessFlagBits::eColorAttachmentWrite,
			vk::PipelineStageFlagBits::eTopOfPipe, vk::PipelineStageFlagBits::eColorAttachmentOutput,
			vk::ImageAspectFlagBits::eColor);

		// 深度图每帧从 Undefined 开始;storeOp 是 Store,内容留着给 Hi-Z。
		// HZB ON 时预 pass 已经清过并写满深度,主 pass 之前已转回附件布局,不再清。
		if (!hzbOn) {
			transitionSwapImage(commandBuffer, m_SwapChain.GetDepthImage(imageIndex),
				vk::ImageLayout::eUndefined, vk::ImageLayout::eDepthStencilAttachmentOptimal,
				vk::AccessFlagBits::eNone,
				vk::AccessFlagBits::eDepthStencilAttachmentRead | vk::AccessFlagBits::eDepthStencilAttachmentWrite,
				vk::PipelineStageFlagBits::eTopOfPipe,
				vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests,
				// 没开 separateDepthStencilLayouts,组合格式的 barrier 必须把两个 aspect 都带上
				vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil);
		}

		// 清屏在这里
		vk::RenderingAttachmentInfo colorAttachment{};
		colorAttachment.imageView = *postHdr.getView();
		colorAttachment.imageLayout = vk::ImageLayout::eColorAttachmentOptimal;
		colorAttachment.loadOp = vk::AttachmentLoadOp::eClear;
		colorAttachment.storeOp = vk::AttachmentStoreOp::eStore;
		colorAttachment.clearValue = vk::ClearColorValue(m_ClearColor.r, m_ClearColor.g, m_ClearColor.b, m_ClearColor.a);

		vk::RenderingAttachmentInfo depthAttachment{};
		depthAttachment.imageView = *m_SwapChain.depthView(imageIndex);
		depthAttachment.imageLayout = vk::ImageLayout::eDepthStencilAttachmentOptimal;
		depthAttachment.loadOp = hzbOn ? vk::AttachmentLoadOp::eLoad : vk::AttachmentLoadOp::eClear;
		depthAttachment.storeOp = vk::AttachmentStoreOp::eStore;
		depthAttachment.clearValue = vk::ClearDepthStencilValue(1.0f, 0);

		vk::RenderingInfo renderingInfo{};
		renderingInfo.renderArea = vk::Rect2D{ vk::Offset2D{ 0, 0 }, m_SwapChain.extent() };
		renderingInfo.layerCount = 1;
		renderingInfo.colorAttachmentCount = 1;
		renderingInfo.pColorAttachments = &colorAttachment;
		renderingInfo.pDepthAttachment = &depthAttachment;

		commandBuffer.beginRendering(renderingInfo);
		BeginDebugLabel(commandBuffer, "MainPass");

		const vk::Extent2D extent = m_SwapChain.extent();

		vk::Viewport viewport{};
		viewport.width = static_cast<float>(extent.width);
		viewport.height = static_cast<float>(extent.height);
		viewport.minDepth = 0.0f;
		viewport.maxDepth = 1.0f;
		commandBuffer.setViewport(0, viewport);

		vk::Rect2D scissor{};
		scissor.extent = extent;
		commandBuffer.setScissor(0, scissor);

		// 这几项是动态状态,每帧设一次;命令缓冲每帧 reset,不会跨帧残留。
		// ortho 翻 y 是为了抵消 Vulkan NDC 的 y 向下 —— 两次翻转抵消,屏幕上仍是逆时针。
		commandBuffer.setCullMode(vk::CullModeFlagBits::eBack);
		commandBuffer.setFrontFace(vk::FrontFace::eCounterClockwise);
		commandBuffer.setPolygonModeEXT(vk::PolygonMode::eFill);
		commandBuffer.setLineWidth(1.0f);
		commandBuffer.setDepthTestEnable(vk::True);
		commandBuffer.setDepthWriteEnable(vk::True);

		// 纹理表只绑一次,两条路共用 —— 纹理选择已经是 UBO 里的一个数,
		// 不再是"换一张图就重绑 set 1"。所以它也就没有 per-item 的重绑可省了。
		if (m_TextureTableSet != nullptr) {
			commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
				m_PipelineCache->layout(), k_TextureSet, *m_TextureTableSet, nullptr);
			counters.descriptorSetBinds++;
		}

		// 主相机、光照、级联 VP 都在 set 2 的 UBO 里;主 pass 不再推 push constant。

		// 主 pass:所有静态实例按 mesh 聚成 53 条间接命令,一次 multiDrawIndirect 画完。
		// 实例数据由 set 3 的 StructuredBuffer 提供;可见列表和命令由本帧的 compute pass 写。
		if (m_StaticGpuDataUploaded && !items.empty()) {
			GpuDrivenFrame& gpuFrame = m_GpuDrivenFrames[frameSlot];
			auto shader = std::dynamic_pointer_cast<VulkanShader>(items.front().shader);
			FS_CORE_ASSERT(shader, "Instance.shader 不是 Vulkan 的");
			if (shader) {
				for (const Instance& instance : items)
					FS_CORE_ASSERT(instance.shader == items.front().shader,
						"间接绘制要求所有实例共用同一个材质 shader");

				const uint32_t dynamicOffsets[1] = { 0 };
				vk::raii::DescriptorSet& mainSet = hzbOn ? gpuFrame.finalDescriptorSet : gpuFrame.descriptorSet;

				if (hzbOn) {
					// HZB ON:主 pass 走 task(簇剔除)+ mesh(解码/输出 lit 属性)+ lit 的 fragMain。
					auto mainTask = std::dynamic_pointer_cast<VulkanShader>(m_MainTaskShader);
					auto mainMesh = std::dynamic_pointer_cast<VulkanShader>(m_MainMeshShader);
					FS_CORE_ASSERT(mainTask && mainTask->hasTask(), "MainTask shader 不是 task 模块");
					FS_CORE_ASSERT(mainMesh && mainMesh->isMesh(), "MainMesh shader 不是 mesh 模块");
					FS_CORE_ASSERT(*m_ClusterSet != nullptr, "cluster 描述符集尚未创建");
					const PipelineDesc meshDesc{
						.fragmentModule = shader->module(),
						.fragmentEntry  = shader->fragmentEntry(),
						.taskModule     = mainTask->module(),
						.meshModule     = mainMesh->module(),
						.taskEntry      = mainTask->taskEntry(),
						.meshEntry      = mainMesh->meshEntry(),
						.colorFormat    = vk::Format::eR16G16B16A16Sfloat,
						.depthFormat    = m_SwapChain.GetDepthFormat()
					};
					vk::raii::Pipeline& pipeline = m_PipelineCache->GetOrCreateMesh(meshDesc);
					commandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, *pipeline);
					counters.pipelineBinds++;
					if (counters.pipelineBinds > 1)
						counters.pipelineSwitches++;
					commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
						m_PipelineCache->layout(), k_GpuDrivenSet, *mainSet, dynamicOffsets);
					commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
						m_PipelineCache->layout(), k_HZBSet, *m_HzbCullSets[frameSlot], dynamicOffsets);
					commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
						m_PipelineCache->layout(), k_ClusterSet, *m_ClusterSet, nullptr);
					counters.descriptorSetBinds += 3;
					// 名单 B 按槽位铺满总实例数,一个 task 工作组对应一个槽位;空槽内直接发 0 组。
					commandBuffer.drawMeshTasksEXT(static_cast<uint32_t>(items.size()), 1, 1);
					counters.mainDraws += 1;
					counters.mainInstances = m_CullStatsValid ? m_CullVisible : 0;
					counters.drawnMain += 1;
					CoveragePoints::RenderMeshPath.Hit();
				}
				else {
					PipelineDesc desc{
						.vertexModule   = shader->module(),
						.fragmentModule = shader->module(),
						.vertexEntry    = shader->vertexEntry(),
						.fragmentEntry  = shader->fragmentEntry(),
						.vertexStride   = k_MeshVertexStride,
						.colorFormat    = vk::Format::eR16G16B16A16Sfloat,
						.depthFormat    = m_SwapChain.GetDepthFormat()
					};
					vk::raii::Pipeline& pipeline = m_PipelineCache->GetOrCreate(desc, shader->vertexInput());
					commandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, *pipeline);
					counters.pipelineBinds++;
					if (counters.pipelineBinds > 1)
						counters.pipelineSwitches++;
					commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
						m_PipelineCache->layout(), k_GpuDrivenSet, *mainSet, dynamicOffsets);
					counters.descriptorSetBinds++;

					commandBuffer.bindVertexBuffers(0, *m_ClusterVertexBuffer.getHandle(), { 0 });
					commandBuffer.bindIndexBuffer(*m_LegacyIndexBuffer.getHandle(), 0,
						vk::IndexType::eUint32);

					const uint32_t meshCount = static_cast<uint32_t>(m_Meshes.size());
					commandBuffer.drawIndexedIndirect(*gpuFrame.commands.getHandle(), 0,
						meshCount, static_cast<uint32_t>(sizeof(vk::DrawIndexedIndirectCommand)));
					counters.mainDraws += meshCount;
					counters.mainInstances = m_CullStatsValid ? m_CullVisible : 0;
					counters.drawnMain += meshCount;
					counters.indexedDraws += meshCount;
					CoveragePoints::RenderMeshPath.Hit();
					CoveragePoints::RenderIndexed.Hit();
				}

				// mesh 管线接入冒烟测试:task -> mesh -> fragment,画一个小三角形。
				if (m_MeshSmokeTest && m_MeshSmokeShader) {
					auto smokeShader = std::dynamic_pointer_cast<VulkanShader>(m_MeshSmokeShader);
					if (smokeShader && smokeShader->isMesh()) {
						const PipelineDesc smokeDesc{
							.fragmentModule = smokeShader->module(),
							.fragmentEntry  = smokeShader->fragmentEntry(),
							.taskModule     = smokeShader->hasTask() ? smokeShader->module() : vk::ShaderModule{},
							.meshModule     = smokeShader->module(),
							.taskEntry      = smokeShader->taskEntry(),
							.meshEntry      = smokeShader->meshEntry(),
							.colorFormat    = vk::Format::eR16G16B16A16Sfloat,
							.depthFormat    = m_SwapChain.GetDepthFormat()
						};
						vk::raii::Pipeline& smokePipeline = m_PipelineCache->GetOrCreateMesh(smokeDesc);
						commandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, *smokePipeline);
						counters.pipelineBinds++;
						commandBuffer.setCullMode(vk::CullModeFlagBits::eNone);
						commandBuffer.drawMeshTasksEXT(1, 1, 1);
						commandBuffer.setCullMode(vk::CullModeFlagBits::eBack);
					}
				}
			}
		}

		// 批在 per-item 之后画。两条路并存,顺序是定死的:批里的东西盖在上面。
		RecordBatches(commandBuffer, mainVP);

		EndDebugLabel(commandBuffer);
		commandBuffer.endRendering();

		if (frame.HasTimestamps()) {
			commandBuffer.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe,
				*frame.timestampQueryPool(), 6);
		}

		// HZB ON:主 pass task 已经把名单 B(counts/visibleIds)写好了,异步回读在渲染结束后录。
		if (hzbOn && diag.Active()) {
			GpuDrivenFrame& gf = m_GpuDrivenFrames[frameSlot];
			const vk::DeviceSize cBytes =
				static_cast<vk::DeviceSize>(m_Meshes.size()) * sizeof(uint32_t);
			const vk::DeviceSize cmdBytes =
				static_cast<vk::DeviceSize>(m_Meshes.size()) * sizeof(vk::DrawIndexedIndirectCommand);
			const vk::DeviceSize cStride = AlignStorageRegion(cBytes);
			bufferBarrier(commandBuffer, *gf.meshCounts.getHandle(),
				vk::PipelineStageFlagBits::eTaskShaderEXT | vk::PipelineStageFlagBits::eMeshShaderEXT,
				vk::AccessFlags(vk::AccessFlagBits::eShaderWrite),
				vk::PipelineStageFlagBits::eTransfer,
				vk::AccessFlags(vk::AccessFlagBits::eTransferRead),
				cStride, cBytes);
			// [最终 counts(B)][commands(占位,主 task 不写)][名单 A counts]
			commandBuffer.copyBuffer(*gf.meshCounts.getHandle(), *gf.readback.getHandle(),
				vk::BufferCopy{ .srcOffset = cStride, .dstOffset = 0, .size = cBytes });
			commandBuffer.copyBuffer(*gf.meshCounts.getHandle(), *gf.readback.getHandle(),
				vk::BufferCopy{ .srcOffset = 0, .dstOffset = cBytes + cmdBytes, .size = cBytes });
			gf.lastRecordedFrame = m_FrameNumber;
			gf.lastRecordedHzbOn = true;
		}

		// ---- post pass 1:16F 线性 -> 阈值 + 降采样,写 bloomHalf ----
		transitionSwapImage(commandBuffer, *postHdr.getHandle(),
			vk::ImageLayout::eColorAttachmentOptimal, vk::ImageLayout::eShaderReadOnlyOptimal,
			vk::AccessFlagBits::eColorAttachmentWrite, vk::AccessFlagBits::eShaderRead,
			vk::PipelineStageFlagBits::eColorAttachmentOutput, vk::PipelineStageFlagBits::eFragmentShader,
			vk::ImageAspectFlagBits::eColor);

		Image& bloomHalf = m_BloomHalfImages[frameSlot];
		Image& bloomQuarter = m_BloomQuarterImages[frameSlot];
		const vk::Extent2D halfExtent{ std::max(1u, extent.width / 2),
			std::max(1u, extent.height / 2) };
		const vk::Extent2D quarterExtent{ std::max(1u, halfExtent.width / 2),
			std::max(1u, halfExtent.height / 2) };

		const PostPushConstants postPush{
			.frameSlot = frameSlot,
			.invWidth  = 1.0f / static_cast<float>(extent.width),
			.invHeight = 1.0f / static_cast<float>(extent.height),
			.exposure  = exposure };

		transitionSwapImage(commandBuffer, *bloomHalf.getHandle(),
			vk::ImageLayout::eUndefined, vk::ImageLayout::eColorAttachmentOptimal,
			vk::AccessFlagBits::eNone, vk::AccessFlagBits::eColorAttachmentWrite,
			vk::PipelineStageFlagBits::eTopOfPipe, vk::PipelineStageFlagBits::eColorAttachmentOutput,
			vk::ImageAspectFlagBits::eColor);

		vk::RenderingAttachmentInfo bloomHalfAttachment{};
		bloomHalfAttachment.imageView = *bloomHalf.getView();
		bloomHalfAttachment.imageLayout = vk::ImageLayout::eColorAttachmentOptimal;
		bloomHalfAttachment.loadOp = vk::AttachmentLoadOp::eDontCare;   // 全屏覆盖
		bloomHalfAttachment.storeOp = vk::AttachmentStoreOp::eStore;

		vk::RenderingInfo bloomHalfRendering{};
		bloomHalfRendering.renderArea = vk::Rect2D{ vk::Offset2D{ 0, 0 }, halfExtent };
		bloomHalfRendering.layerCount = 1;
		bloomHalfRendering.colorAttachmentCount = 1;
		bloomHalfRendering.pColorAttachments = &bloomHalfAttachment;

		vk::Viewport halfViewport{};
		halfViewport.width = static_cast<float>(halfExtent.width);
		halfViewport.height = static_cast<float>(halfExtent.height);
		halfViewport.minDepth = 0.0f;
		halfViewport.maxDepth = 1.0f;
		vk::Rect2D halfScissor{};
		halfScissor.extent = halfExtent;

		commandBuffer.beginRendering(bloomHalfRendering);
		BeginDebugLabel(commandBuffer, "PostBloomBright");
		commandBuffer.setViewport(0, halfViewport);
		commandBuffer.setScissor(0, halfScissor);
		commandBuffer.setCullMode(vk::CullModeFlagBits::eNone);
		commandBuffer.setFrontFace(vk::FrontFace::eCounterClockwise);
		commandBuffer.setPolygonModeEXT(vk::PolygonMode::eFill);
		commandBuffer.setLineWidth(1.0f);
		commandBuffer.setDepthTestEnable(vk::False);
		commandBuffer.setDepthWriteEnable(vk::False);

		auto bloomBrightShader = std::dynamic_pointer_cast<VulkanShader>(m_PostBloomBrightShader);
		FS_CORE_ASSERT(bloomBrightShader, "PostBloomBright 不是 Vulkan 的");
		const PipelineDesc bloomBrightDesc{
			.vertexModule   = bloomBrightShader->module(),
			.fragmentModule = bloomBrightShader->module(),
			.vertexEntry    = bloomBrightShader->vertexEntry(),
			.fragmentEntry  = bloomBrightShader->fragmentEntry(),
			.vertexStride   = 0,
			.colorFormat    = vk::Format::eR16G16B16A16Sfloat,
			.depthFormat    = vk::Format::eUndefined
		};
		vk::raii::Pipeline& bloomBrightPipeline =
			m_PipelineCache->GetOrCreate(bloomBrightDesc, bloomBrightShader->vertexInput());
		commandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, *bloomBrightPipeline);
		commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
			m_PipelineCache->layout(), k_TextureSet, *m_TextureTableSet, nullptr);
		commandBuffer.pushConstants<PostPushConstants>(m_PipelineCache->layout(),
			vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment | vk::ShaderStageFlagBits::eCompute | vk::ShaderStageFlagBits::eTaskEXT | vk::ShaderStageFlagBits::eMeshEXT, 0, postPush);
		commandBuffer.draw(3, 1, 0, 0);

		counters.pipelineBinds++;
		counters.descriptorSetBinds++;
		counters.pushConstantCalls++;

		EndDebugLabel(commandBuffer);
		commandBuffer.endRendering();

		transitionSwapImage(commandBuffer, *bloomHalf.getHandle(),
			vk::ImageLayout::eColorAttachmentOptimal, vk::ImageLayout::eShaderReadOnlyOptimal,
			vk::AccessFlagBits::eColorAttachmentWrite, vk::AccessFlagBits::eShaderRead,
			vk::PipelineStageFlagBits::eColorAttachmentOutput, vk::PipelineStageFlagBits::eFragmentShader,
			vk::ImageAspectFlagBits::eColor);

		// ---- post pass 2:bloomHalf -> bloomQuarter(1/4),4 tap 降采样 ----
		transitionSwapImage(commandBuffer, *bloomQuarter.getHandle(),
			vk::ImageLayout::eUndefined, vk::ImageLayout::eColorAttachmentOptimal,
			vk::AccessFlagBits::eNone, vk::AccessFlagBits::eColorAttachmentWrite,
			vk::PipelineStageFlagBits::eTopOfPipe, vk::PipelineStageFlagBits::eColorAttachmentOutput,
			vk::ImageAspectFlagBits::eColor);

		vk::RenderingAttachmentInfo bloomQuarterAttachment{};
		bloomQuarterAttachment.imageView = *bloomQuarter.getView();
		bloomQuarterAttachment.imageLayout = vk::ImageLayout::eColorAttachmentOptimal;
		bloomQuarterAttachment.loadOp = vk::AttachmentLoadOp::eDontCare;   // 全屏覆盖
		bloomQuarterAttachment.storeOp = vk::AttachmentStoreOp::eStore;

		vk::RenderingInfo bloomQuarterRendering{};
		bloomQuarterRendering.renderArea = vk::Rect2D{ vk::Offset2D{ 0, 0 }, quarterExtent };
		bloomQuarterRendering.layerCount = 1;
		bloomQuarterRendering.colorAttachmentCount = 1;
		bloomQuarterRendering.pColorAttachments = &bloomQuarterAttachment;

		vk::Viewport quarterViewport{};
		quarterViewport.width = static_cast<float>(quarterExtent.width);
		quarterViewport.height = static_cast<float>(quarterExtent.height);
		quarterViewport.minDepth = 0.0f;
		quarterViewport.maxDepth = 1.0f;
		vk::Rect2D quarterScissor{};
		quarterScissor.extent = quarterExtent;

		commandBuffer.beginRendering(bloomQuarterRendering);
		BeginDebugLabel(commandBuffer, "PostBloomDown");
		commandBuffer.setViewport(0, quarterViewport);
		commandBuffer.setScissor(0, quarterScissor);
		commandBuffer.setCullMode(vk::CullModeFlagBits::eNone);
		commandBuffer.setFrontFace(vk::FrontFace::eCounterClockwise);
		commandBuffer.setPolygonModeEXT(vk::PolygonMode::eFill);
		commandBuffer.setLineWidth(1.0f);
		commandBuffer.setDepthTestEnable(vk::False);
		commandBuffer.setDepthWriteEnable(vk::False);

		auto bloomDownShader = std::dynamic_pointer_cast<VulkanShader>(m_PostBloomDownShader);
		FS_CORE_ASSERT(bloomDownShader, "PostBloomDown 不是 Vulkan 的");
		const PipelineDesc bloomDownDesc{
			.vertexModule   = bloomDownShader->module(),
			.fragmentModule = bloomDownShader->module(),
			.vertexEntry    = bloomDownShader->vertexEntry(),
			.fragmentEntry  = bloomDownShader->fragmentEntry(),
			.vertexStride   = 0,
			.colorFormat    = vk::Format::eR16G16B16A16Sfloat,
			.depthFormat    = vk::Format::eUndefined
		};
		vk::raii::Pipeline& bloomDownPipeline =
			m_PipelineCache->GetOrCreate(bloomDownDesc, bloomDownShader->vertexInput());
		commandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, *bloomDownPipeline);
		commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
			m_PipelineCache->layout(), k_TextureSet, *m_TextureTableSet, nullptr);
		commandBuffer.pushConstants<PostPushConstants>(m_PipelineCache->layout(),
			vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment | vk::ShaderStageFlagBits::eCompute | vk::ShaderStageFlagBits::eTaskEXT | vk::ShaderStageFlagBits::eMeshEXT, 0, postPush);
		commandBuffer.draw(3, 1, 0, 0);

		counters.pipelineBinds++;
		counters.descriptorSetBinds++;
		counters.pushConstantCalls++;

		EndDebugLabel(commandBuffer);
		commandBuffer.endRendering();

		transitionSwapImage(commandBuffer, *bloomQuarter.getHandle(),
			vk::ImageLayout::eColorAttachmentOptimal, vk::ImageLayout::eShaderReadOnlyOptimal,
			vk::AccessFlagBits::eColorAttachmentWrite, vk::AccessFlagBits::eShaderRead,
			vk::PipelineStageFlagBits::eColorAttachmentOutput, vk::PipelineStageFlagBits::eFragmentShader,
			vk::ImageAspectFlagBits::eColor);

		// ---- post pass 3:16F 线性 + bloom composite -> ACES -> 手动编码,写 UNORM ----
		transitionSwapImage(commandBuffer, *postLdr.getHandle(),
			vk::ImageLayout::eUndefined, vk::ImageLayout::eColorAttachmentOptimal,
			vk::AccessFlagBits::eNone, vk::AccessFlagBits::eColorAttachmentWrite,
			vk::PipelineStageFlagBits::eTopOfPipe, vk::PipelineStageFlagBits::eColorAttachmentOutput,
			vk::ImageAspectFlagBits::eColor);

		vk::RenderingAttachmentInfo tonemapAttachment{};
		tonemapAttachment.imageView = *postLdr.getView();
		tonemapAttachment.imageLayout = vk::ImageLayout::eColorAttachmentOptimal;
		tonemapAttachment.loadOp = vk::AttachmentLoadOp::eDontCare;   // 全屏覆盖
		tonemapAttachment.storeOp = vk::AttachmentStoreOp::eStore;

		vk::RenderingInfo tonemapRendering{};
		tonemapRendering.renderArea = vk::Rect2D{ vk::Offset2D{ 0, 0 }, extent };
		tonemapRendering.layerCount = 1;
		tonemapRendering.colorAttachmentCount = 1;
		tonemapRendering.pColorAttachments = &tonemapAttachment;

		commandBuffer.beginRendering(tonemapRendering);
		BeginDebugLabel(commandBuffer, "PostTonemap");
		commandBuffer.setViewport(0, viewport);
		commandBuffer.setScissor(0, scissor);
		commandBuffer.setCullMode(vk::CullModeFlagBits::eNone);
		commandBuffer.setFrontFace(vk::FrontFace::eCounterClockwise);
		commandBuffer.setPolygonModeEXT(vk::PolygonMode::eFill);
		commandBuffer.setLineWidth(1.0f);
		commandBuffer.setDepthTestEnable(vk::False);
		commandBuffer.setDepthWriteEnable(vk::False);

		auto tonemapShader = std::dynamic_pointer_cast<VulkanShader>(m_PostTonemapShader);
		FS_CORE_ASSERT(tonemapShader, "PostTonemap 不是 Vulkan 的");
		const PipelineDesc tonemapDesc{
			.vertexModule   = tonemapShader->module(),
			.fragmentModule = tonemapShader->module(),
			.vertexEntry    = tonemapShader->vertexEntry(),
			.fragmentEntry  = tonemapShader->fragmentEntry(),
			.vertexStride   = 0,
			.colorFormat    = vk::Format::eR8G8B8A8Unorm,
			.depthFormat    = vk::Format::eUndefined
		};
		vk::raii::Pipeline& tonemapPipeline =
			m_PipelineCache->GetOrCreate(tonemapDesc, tonemapShader->vertexInput());
		commandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, *tonemapPipeline);
		commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
			m_PipelineCache->layout(), k_TextureSet, *m_TextureTableSet, nullptr);
		commandBuffer.pushConstants<PostPushConstants>(m_PipelineCache->layout(),
			vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment | vk::ShaderStageFlagBits::eCompute | vk::ShaderStageFlagBits::eTaskEXT | vk::ShaderStageFlagBits::eMeshEXT, 0, postPush);
		commandBuffer.draw(3, 1, 0, 0);

		counters.pipelineBinds++;
		counters.descriptorSetBinds++;
		counters.pushConstantCalls++;

		EndDebugLabel(commandBuffer);
		commandBuffer.endRendering();

		// ---- post pass 4:编码空间 FXAA,写交换链 ----
		transitionSwapImage(commandBuffer, *postLdr.getHandle(),
			vk::ImageLayout::eColorAttachmentOptimal, vk::ImageLayout::eShaderReadOnlyOptimal,
			vk::AccessFlagBits::eColorAttachmentWrite, vk::AccessFlagBits::eShaderRead,
			vk::PipelineStageFlagBits::eColorAttachmentOutput, vk::PipelineStageFlagBits::eFragmentShader,
			vk::ImageAspectFlagBits::eColor);

		transitionSwapImage(commandBuffer, m_SwapChain.images()[imageIndex],
			vk::ImageLayout::eUndefined, vk::ImageLayout::eColorAttachmentOptimal,
			vk::AccessFlagBits::eNone, vk::AccessFlagBits::eColorAttachmentWrite,
			vk::PipelineStageFlagBits::eTopOfPipe, vk::PipelineStageFlagBits::eColorAttachmentOutput,
			vk::ImageAspectFlagBits::eColor);

		vk::RenderingAttachmentInfo fxaaAttachment{};
		fxaaAttachment.imageView = *m_SwapChain.imageView(imageIndex);
		fxaaAttachment.imageLayout = vk::ImageLayout::eColorAttachmentOptimal;
		fxaaAttachment.loadOp = vk::AttachmentLoadOp::eDontCare;   // 全屏覆盖
		fxaaAttachment.storeOp = vk::AttachmentStoreOp::eStore;

		vk::RenderingInfo fxaaRendering{};
		fxaaRendering.renderArea = vk::Rect2D{ vk::Offset2D{ 0, 0 }, extent };
		fxaaRendering.layerCount = 1;
		fxaaRendering.colorAttachmentCount = 1;
		fxaaRendering.pColorAttachments = &fxaaAttachment;

		commandBuffer.beginRendering(fxaaRendering);
		BeginDebugLabel(commandBuffer, "PostFxaa");
		commandBuffer.setViewport(0, viewport);
		commandBuffer.setScissor(0, scissor);
		commandBuffer.setCullMode(vk::CullModeFlagBits::eNone);
		commandBuffer.setFrontFace(vk::FrontFace::eCounterClockwise);
		commandBuffer.setPolygonModeEXT(vk::PolygonMode::eFill);
		commandBuffer.setLineWidth(1.0f);
		commandBuffer.setDepthTestEnable(vk::False);
		commandBuffer.setDepthWriteEnable(vk::False);

		auto fxaaShader = std::dynamic_pointer_cast<VulkanShader>(m_PostFxaaShader);
		FS_CORE_ASSERT(fxaaShader, "PostFxaa 不是 Vulkan 的");
		const PipelineDesc fxaaDesc{
			.vertexModule   = fxaaShader->module(),
			.fragmentModule = fxaaShader->module(),
			.vertexEntry    = fxaaShader->vertexEntry(),
			.fragmentEntry  = fxaaShader->fragmentEntry(),
			.vertexStride   = 0,
			.colorFormat    = m_SwapChain.imageFormat(),
			.depthFormat    = vk::Format::eUndefined
		};
		vk::raii::Pipeline& fxaaPipeline =
			m_PipelineCache->GetOrCreate(fxaaDesc, fxaaShader->vertexInput());
		commandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, *fxaaPipeline);
		commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
			m_PipelineCache->layout(), k_TextureSet, *m_TextureTableSet, nullptr);
		commandBuffer.pushConstants<PostPushConstants>(m_PipelineCache->layout(),
			vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment | vk::ShaderStageFlagBits::eCompute | vk::ShaderStageFlagBits::eTaskEXT | vk::ShaderStageFlagBits::eMeshEXT, 0, postPush);
		commandBuffer.draw(3, 1, 0, 0);

		counters.pipelineBinds++;
		counters.descriptorSetBinds++;
		counters.pushConstantCalls++;

		EndDebugLabel(commandBuffer);
		commandBuffer.endRendering();

		if (frame.HasStatistics()) {
			commandBuffer.endQuery(*frame.statisticsQueryPool(), 0);
			frame.SetStatisticsPending(true);
		}

		if (takeScreenshot) {
			const vk::Image swapImage = m_SwapChain.images()[imageIndex];

			transitionSwapImage(commandBuffer, swapImage,
				vk::ImageLayout::eColorAttachmentOptimal, vk::ImageLayout::eTransferSrcOptimal,
				vk::AccessFlagBits::eColorAttachmentWrite, vk::AccessFlagBits::eTransferRead,
				vk::PipelineStageFlagBits::eColorAttachmentOutput, vk::PipelineStageFlagBits::eTransfer,
				vk::ImageAspectFlagBits::eColor);

			const vk::BufferImageCopy region{
				.bufferOffset      = 0,
				.bufferRowLength   = 0,
				.bufferImageHeight = 0,
				.imageSubresource  = { .aspectMask = vk::ImageAspectFlagBits::eColor,
					.mipLevel = 0, .baseArrayLayer = 0, .layerCount = 1 },
				.imageOffset       = { 0, 0, 0 },
				.imageExtent       = { screenshotExtent.width, screenshotExtent.height, 1 } };
			commandBuffer.copyImageToBuffer(swapImage, vk::ImageLayout::eTransferSrcOptimal,
				*m_ScreenshotBuffer.getHandle(), region);

			transitionSwapImage(commandBuffer, swapImage,
				vk::ImageLayout::eTransferSrcOptimal, vk::ImageLayout::ePresentSrcKHR,
				vk::AccessFlagBits::eTransferRead, vk::AccessFlagBits::eNone,
				vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eBottomOfPipe,
				vk::ImageAspectFlagBits::eColor);
		}
		else {
			transitionSwapImage(commandBuffer, m_SwapChain.images()[imageIndex],
				vk::ImageLayout::eColorAttachmentOptimal, vk::ImageLayout::ePresentSrcKHR,
				vk::AccessFlagBits::eColorAttachmentWrite, vk::AccessFlagBits::eNone,
				vk::PipelineStageFlagBits::eColorAttachmentOutput, vk::PipelineStageFlagBits::eBottomOfPipe,
				vk::ImageAspectFlagBits::eColor);
		}

		if (frame.HasTimestamps()) {
			commandBuffer.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe,
				*frame.timestampQueryPool(), 7);
			// 下一轮等过本槽 fence 之后才读得到。
			frame.SetTimestampPending(true);
		}

		EndDebugLabel(commandBuffer);
		commandBuffer.end();
		timings.recordNs = Diagnostics::NowNs() - recordStartNs;

		// 记录本帧相机/HZB 状态,供下一帧阶段 1 读上一帧 HZB。
		if (hzbOn && m_HzbHasContent) {
			m_PrevMainVP = mainVP;
			m_PrevEye = ResolvePassCameraPosition(cameraPositions, passCameras, RenderPass::Main);
			m_PrevHzbExtent = m_SwapChain.extent();
			m_PrevHzbValid = true;
		} else {
			m_PrevHzbValid = false;
		}
		// 记录本帧阴影级联 VP,供下一帧的阴影 HZB 遮挡测试判断相机是否没动。
		for (uint32_t i = 0; i < k_ShadowCascadeCount; ++i)
			m_PrevShadowCascadeVP[i] = shadowCascades[i].GetViewProjection();
		m_PrevShadowCascadeValid = m_StaticGpuDataUploaded && !items.empty();
		m_ShadowHzbBuiltLastFrame = shadowHzbBuild;

		vk::Result presentResult = vk::Result::eSuccess;
		{
			FS_PROFILE_SCOPE("Frame::Submit");
			ScopedTimer timer(timings.submitNs);

			vk::PipelineStageFlags waitDestinationStageMask(vk::PipelineStageFlagBits::eColorAttachmentOutput);
			const vk::SubmitInfo submitInfo{
				.waitSemaphoreCount = 1,
				.pWaitSemaphores = &*frame.presentCompleteSemaphore(),
				.pWaitDstStageMask = &waitDestinationStageMask,
				.commandBufferCount = 1,
				.pCommandBuffers = &*commandBuffer,
				.signalSemaphoreCount = 1,
				.pSignalSemaphores = &*m_SwapChain.renderFinishedSemaphore(imageIndex)
			};
			m_DeviceContext->graphicsQueue.submit(submitInfo, *frame.inFlightFence());
		}

		{
			FS_PROFILE_SCOPE("Frame::Present");
			ScopedTimer timer(timings.presentNs);

			const vk::PresentInfoKHR presentInfo{
				.waitSemaphoreCount = 1,
				.pWaitSemaphores = &*m_SwapChain.renderFinishedSemaphore(imageIndex),
				.swapchainCount = 1,
				.pSwapchains = &*m_SwapChain.handle(),
				.pImageIndices = &imageIndex
			};
			presentResult = m_DeviceContext->presentQueue.presentKHR(presentInfo);
		}

		if (presentResult == vk::Result::eErrorOutOfDateKHR ||
			presentResult == vk::Result::eErrorSurfaceLostKHR) {
			CoveragePoints::PresentOutOfDate.Hit();
			m_FramebufferResized = true;
		}
		else if (presentResult == vk::Result::eSuboptimalKHR) {
			CoveragePoints::PresentSuboptimal.Hit();
			m_FramebufferResized = true;
		}
		else if (presentResult != vk::Result::eSuccess) {
			throw std::runtime_error("failed to present swap chain image");
		}

		// 诊断回读:只在指定帧做一次,会在 EndFrame 前把 counters.mainInstances
		// 换成 GPU 实际可见数。
		if (diag.Active() && m_CullReadbackAtFrame != 0 && !m_CullReadbackDone &&
			m_FrameNumber == m_CullReadbackAtFrame && m_StaticGpuDataUploaded) {
			m_CullReadbackDone = true;
			m_DeviceContext->device.waitIdle();
			ValidateCullReadback(frameSlot);
			ValidateShadowCullReadback(frameSlot);
		}

		// EndFrame 必须在 present 之后:RenderDoc 的 .rdc 要包含 present 这一步。
		diag.EndFrame(timings, gpu);

		if (takeScreenshot) {
			m_ScreenshotTaken = true;
			m_DeviceContext->device.waitIdle();

			void* mapped = m_ScreenshotBuffer.map(0, screenshotBytes);
			if (mapped) {
				// 交换链是 BGRA;BMP writer 按 RGBA 取通道,先转一次。
				const bool sourceIsBgra = m_SwapChain.imageFormat() == vk::Format::eB8G8R8A8Srgb ||
					m_SwapChain.imageFormat() == vk::Format::eB8G8R8A8Unorm;
				const auto* source = static_cast<const uint8_t*>(mapped);
				std::vector<uint8_t> rgba(static_cast<size_t>(screenshotBytes));
				for (size_t i = 0; i + 3 < rgba.size(); i += 4) {
					rgba[i + 0] = sourceIsBgra ? source[i + 2] : source[i + 0];
					rgba[i + 1] = source[i + 1];
					rgba[i + 2] = sourceIsBgra ? source[i + 0] : source[i + 2];
					rgba[i + 3] = 255;
				}

				const std::string path = diag.ArtifactPath(
					"screenshot_frame" + std::to_string(m_FrameNumber) + ".bmp");
				std::string error;
				const ImageBuffer image{ rgba.data(), screenshotExtent.width, screenshotExtent.height, 4 };
				if (WriteBmp(image, path, &error)) {
					LifecycleLog::Get().OnEvent("screenshot", path);
				}
				else {
					LifecycleLog::Get().OnEvent("screenshot.failed", error);
				}
				m_ScreenshotBuffer.unmap();
			}
		}

		m_Frames.advance();
	}

}
