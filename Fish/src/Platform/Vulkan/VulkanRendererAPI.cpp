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
#include <string>
#include <utility>
#include <vector>

namespace Fish {

	namespace {
		const std::vector<const char*> k_ValidationLayers = { "VK_LAYER_KHRONOS_validation" };
		const std::vector<const char*> k_DeviceExtensions = {
			VK_KHR_SWAPCHAIN_EXTENSION_NAME,
			VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME,
			VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME
		};
		constexpr uint32_t k_MaxFramesInFlight = 2;
		constexpr uint32_t k_PointShadowResolution = 512;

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

		// 四个 post pass 各一个 shader,片元入口都叫 fragMain。
		m_PostTonemapShader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
			m_DescriptorAllocator, "PostTonemap", "Fish/src/Platform/Vulkan/shaders/post_tonemap.spv");
		m_PostFxaaShader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
			m_DescriptorAllocator, "PostFxaa", "Fish/src/Platform/Vulkan/shaders/post_fxaa.spv");
		m_PostBloomBrightShader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
			m_DescriptorAllocator, "PostBloomBright", "Fish/src/Platform/Vulkan/shaders/post_bloom_bright.spv");
		m_PostBloomDownShader = std::make_shared<VulkanShader>(m_DeviceContext.get(),
			m_DescriptorAllocator, "PostBloomDown", "Fish/src/Platform/Vulkan/shaders/post_bloom_down.spv");

		// 批的顶点缓冲每帧槽一份,槽数跟着帧在飞数走。真正的 Buffer 推迟到
		// 第一次画那个批时才建 —— 那时才知道要多大。
		for (BatchState& batch : m_Batches) {
			batch.frames.resize(k_MaxFramesInFlight);
		}

		m_Meshes.reserve(k_InitialMeshCount);
		m_MeshCapacity = k_InitialMeshCount;

		// 抓帧触发:FS_DIAG_CAPTURE_FRAME=<帧号>。设成 0 表示不抓。
		if (const char* captureFrame = std::getenv("FS_DIAG_CAPTURE_FRAME")) {
			m_CaptureAtFrame = std::strtoull(captureFrame, nullptr, 10);
		}
		if (const char* screenshotFrame = std::getenv("FS_DIAG_SCREENSHOT_FRAME")) {
			m_ScreenshotAtFrame = std::strtoull(screenshotFrame, nullptr, 10);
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

	void VulkanRendererAPI::EnsureVertexCapacity(uint32_t needed)
	{
		if (needed <= m_VertexCapacity)
			return;

		const uint32_t capacity = std::max(needed,
			std::max(k_InitialMeshVertices, m_VertexCapacity * 3 / 2));

		Buffer newBuffer(static_cast<vk::DeviceSize>(capacity) * k_MeshVertexStride,
			vk::BufferUsageFlagBits::eVertexBuffer |
			vk::BufferUsageFlagBits::eTransferSrc |
			vk::BufferUsageFlagBits::eTransferDst,
			vk::MemoryPropertyFlagBits::eDeviceLocal,
			m_DeviceContext.get());

		// 旧 buffer 可能还被在飞的帧引用,交进延迟队列,等帧号过两帧再销毁。
		if (m_VertexCapacity > 0) {
			const vk::DeviceSize oldBytes =
				static_cast<vk::DeviceSize>(m_VertexCapacity) * k_MeshVertexStride;
			newBuffer.copyBuffer(m_MeshVertexBuffer.getHandle(), 0, 0, oldBytes, m_TransientPool);
			m_DeferredBuffers.push_back(DeferredBuffer{
				.buffer = std::move(m_MeshVertexBuffer), .frame = m_FrameNumber });
		}

		m_MeshVertexBuffer = std::move(newBuffer);
		m_VertexCapacity = capacity;

		Diagnostics::CoveragePoints::BufferGrow.Hit();
		Diagnostics::Session::Get().Counters().bufferReallocations++;
	}

	void VulkanRendererAPI::EnsureIndexCapacity(uint32_t needed)
	{
		if (needed <= m_IndexCapacity)
			return;

		const uint32_t capacity = std::max(needed,
			std::max(k_InitialMeshIndices, m_IndexCapacity * 3 / 2));

		Buffer newBuffer(static_cast<vk::DeviceSize>(capacity) * sizeof(uint32_t),
			vk::BufferUsageFlagBits::eIndexBuffer |
			vk::BufferUsageFlagBits::eTransferSrc |
			vk::BufferUsageFlagBits::eTransferDst,
			vk::MemoryPropertyFlagBits::eDeviceLocal,
			m_DeviceContext.get());

		if (m_IndexCapacity > 0) {
			const vk::DeviceSize oldBytes =
				static_cast<vk::DeviceSize>(m_IndexCapacity) * sizeof(uint32_t);
			newBuffer.copyBuffer(m_MeshIndexBuffer.getHandle(), 0, 0, oldBytes, m_TransientPool);
			m_DeferredBuffers.push_back(DeferredBuffer{
				.buffer = std::move(m_MeshIndexBuffer), .frame = m_FrameNumber });
		}

		m_MeshIndexBuffer = std::move(newBuffer);
		m_IndexCapacity = capacity;

		Diagnostics::CoveragePoints::BufferGrow.Hit();
		Diagnostics::Session::Get().Counters().bufferReallocations++;
	}

	void VulkanRendererAPI::UploadVertices(const MeshVertex* vertices, uint32_t count, uint32_t firstVertex)
	{
		const vk::DeviceSize bytes = static_cast<vk::DeviceSize>(count) * sizeof(MeshVertex);

		Buffer staging(bytes, vk::BufferUsageFlagBits::eTransferSrc,
			vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
			m_DeviceContext.get());

		memcpy(staging.map(0, bytes), vertices, static_cast<size_t>(bytes));
		staging.unmap();

		m_MeshVertexBuffer.copyBuffer(staging.getHandle(), 0,
			static_cast<vk::DeviceSize>(firstVertex) * k_MeshVertexStride, bytes, m_TransientPool);
	}

	void VulkanRendererAPI::UploadIndices(const uint32_t* indices, uint32_t count, uint32_t firstIndex)
	{
		const vk::DeviceSize bytes = static_cast<vk::DeviceSize>(count) * sizeof(uint32_t);

		Buffer staging(bytes, vk::BufferUsageFlagBits::eTransferSrc,
			vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
			m_DeviceContext.get());

		memcpy(staging.map(0, bytes), indices, static_cast<size_t>(bytes));
		staging.unmap();

		m_MeshIndexBuffer.copyBuffer(staging.getHandle(), 0,
			static_cast<vk::DeviceSize>(firstIndex) * sizeof(uint32_t), bytes, m_TransientPool);
	}

	MeshId VulkanRendererAPI::CreateMesh(const MeshVertex* vertices, uint32_t vertexCount,
		const uint32_t* indices, uint32_t indexCount)
	{
		if (vertices == nullptr || vertexCount == 0)
			return k_InvalidMeshId;
		if (indexCount > 0 && indices == nullptr)
			return k_InvalidMeshId;

		EnsureVertexCapacity(m_VertexCount + vertexCount);
		EnsureIndexCapacity(m_IndexCount + indexCount);

		UploadVertices(vertices, vertexCount, m_VertexCount);
		if (indexCount > 0)
			UploadIndices(indices, indexCount, m_IndexCount);

		Mesh mesh{};
		mesh.firstVertex = m_VertexCount;
		mesh.vertexCount = vertexCount;
		mesh.firstIndex  = m_IndexCount;
		mesh.indexCount  = indexCount;
		mesh.aabbMin = vertices[0].position;
		mesh.aabbMax = vertices[0].position;
		for (uint32_t i = 1; i < vertexCount; ++i) {
			mesh.aabbMin = glm::min(mesh.aabbMin, vertices[i].position);
			mesh.aabbMax = glm::max(mesh.aabbMax, vertices[i].position);
		}

		m_VertexCount += vertexCount;
		m_IndexCount  += indexCount;

		EnsureMeshCapacity();
		m_Meshes.push_back(mesh);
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
				.stageFlags = vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment,
				.offset = 0,
				.size = sizeof(PostPushConstants) } });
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
				vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment, 0,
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

	//TODO: item循环里的dynamic_cast
	void VulkanRendererAPI::DrawFrame(const std::vector<Instance>& items, const Light& light,
		const std::vector<glm::mat4>& cameraVPs,
		const std::vector<glm::vec3>& cameraPositions,
		const std::array<CameraId, k_RenderPassCount>& passCameras,
		const std::array<ShadowCascadeCamera, 3>& shadowCascades,
		const std::array<std::vector<uint32_t>, 3>& shadowLists,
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

		const glm::mat4 mainVP = ResolvePassVP(cameraVPs, passCameras, RenderPass::Main);

		m_LastScene.hasCameraVP = true;
		for (int column = 0; column < 4; ++column)
			for (int row = 0; row < 4; ++row)
				m_LastScene.cameraVP[column * 4 + row] = mainVP[column][row];

		if (m_FramebufferResized) {
			m_FramebufferResized = false;
			m_SwapChain.recreate();
			CreatePostImages();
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

		// 等过这一槽的 fence 之后,上一轮写进去的时间戳才可读。读的是"上一轮"
		// 的 GPU 时间 —— GPU 通常比 CPU 慢一两帧,这是时间戳查询的固有延迟。
		if (diag.Active() && frame.HasTimestamps() && frame.TimestampPending()) {
			uint64_t values[2] = { 0, 0 };
			const vk::Result queryResult = frame.timestampQueryPool().getResults(
				0, 2, sizeof(values), values, sizeof(uint64_t), vk::QueryResultFlagBits::e64);
			if (queryResult == vk::Result::eSuccess) {
				const uint32_t validBits = frame.TimestampValidBits();
				const uint64_t mask = validBits >= 64 ? ~0ull : ((1ull << validBits) - 1ull);
				const uint64_t beginTicks = values[0] & mask;
				const uint64_t endTicks   = values[1] & mask;
				if (endTicks >= beginTicks) {
					timings.gpuTotalNs = static_cast<uint64_t>(
						static_cast<double>(endTicks - beginTicks) * m_TimestampPeriodNs);
				}
			}
			frame.SetTimestampPending(false);
		}

		GpuStats gpu;
		if (frame.HasStatistics() && frame.StatisticsPending()) {
			if (diag.Active()) {
				// 五个值按创建时 flag 的顺序排列。
				uint64_t values[5] = { 0, 0, 0, 0, 0 };
				const vk::Result queryResult = frame.statisticsQueryPool().getResults(
					0, 1, sizeof(values), values, sizeof(uint64_t), vk::QueryResultFlagBits::e64);
				if (queryResult == vk::Result::eSuccess) {
					gpu.valid = true;
					gpu.inputAssemblyVertices      = values[0];
					gpu.inputAssemblyPrimitives    = values[1];
					gpu.vertexShaderInvocations    = values[2];
					gpu.fragmentShaderInvocations  = values[3];
					gpu.computeShaderInvocations   = values[4];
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

		// 阴影 pass 和主 pass 共用同一个逐物体 UBO 环。阴影列表按级联剔除,
		// 同一实例可能同时落进多个级联,所以不能按 items.size() * 2 估。
		// 点光 cube 每个面复用同一批 offset,所以每盏灯只按列表大小算一次。
		uint32_t objectPushes = static_cast<uint32_t>(items.size());
		for (const std::vector<uint32_t>& list : shadowLists)
			objectPushes += static_cast<uint32_t>(list.size());
		for (uint32_t i = 0; i < pointLightCount; ++i)
			objectPushes += static_cast<uint32_t>(pointShadow.casterLists[i].size());
		frame.EnsureUboCapacity(m_DescriptorAllocator, objectPushes);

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

		vk::raii::CommandBuffer& commandBuffer = frame.commandBuffer();
		commandBuffer.reset();
		const uint64_t recordStartNs = Diagnostics::NowNs();
		commandBuffer.begin(vk::CommandBufferBeginInfo{});

		if (frame.HasTimestamps()) {
			commandBuffer.resetQueryPool(*frame.timestampQueryPool(), 0, 2);
			commandBuffer.writeTimestamp(vk::PipelineStageFlagBits::eTopOfPipe,
				*frame.timestampQueryPool(), 0);
		}
		if (frame.HasStatistics()) {
			commandBuffer.resetQueryPool(*frame.statisticsQueryPool(), 0, 1);
			commandBuffer.beginQuery(*frame.statisticsQueryPool(), 0);
		}
		BeginDebugLabel(commandBuffer, "Frame");

		// 环形缓冲的写游标归零。放在两条 pass 之前是安全的:到这个点已经等过
		// 这个帧槽的 fence,GPU 不再读它那块 UBO 了。
		frame.ResetObjects();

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
		frame.UpdateShadowUbos(mainCameraUbo, lightCascadeUbo);

		// set 2 两个 binding 都是 dynamic,按 binding 顺序给两个 offset。
		{
			const uint32_t offsets[2] = { 0, 0 };
			commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
				m_PipelineCache->layout(), k_ShadowUboSet, *frame.shadowUboSet(), offsets);
			counters.descriptorSetBinds++;
		}

		// ---- 阴影 pass:三个级联,各自一张深度图 ----
		{
			auto shadowShader = std::dynamic_pointer_cast<VulkanShader>(m_ShadowShader);
			FS_CORE_ASSERT(shadowShader, "阴影 shader 不是 Vulkan 的");

			constexpr const char* kShadowPassNames[3] = { "ShadowPass0", "ShadowPass1", "ShadowPass2" };

			const PipelineDesc shadowDesc{
				.vertexModule   = shadowShader->module(),
				.fragmentModule = shadowShader->module(),
				.vertexEntry    = shadowShader->vertexEntry(),
				.fragmentEntry  = shadowShader->fragmentEntry(),
				.vertexStride   = k_MeshVertexStride,
				.colorFormat    = vk::Format::eUndefined,
				.depthFormat    = m_ShadowImages[0].getFormat()
			};
			vk::raii::Pipeline& shadowPipeline =
				m_PipelineCache->GetOrCreate(shadowDesc, shadowShader->vertexInput());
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

			bool shadowBuffersBound = false;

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
					vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment,
					0, cascade);
				counters.pushConstantCalls++;

				for (uint32_t index : shadowLists[cascade]) {
					const Instance& instance = items[index];
					if (instance.meshId >= m_Meshes.size()) {
						counters.skippedInvalidMesh++;
						continue;
					}
					const Mesh& mesh = m_Meshes[instance.meshId];

					const uint32_t dynamicOffset = frame.PushObjectUbo(instance.transform,
						instance.color, instance.textureSlot, instance.samplerSlot,
						instance.normalmap_slot, instance.normalmapSamplerSlot,
						instance.roughness, instance.metallic, instance.emissive);
					commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
						m_PipelineCache->layout(), k_ObjectUboSet, *frame.descriptorSet(), dynamicOffset);
					counters.descriptorSetBinds++;

					if (!shadowBuffersBound) {
						commandBuffer.bindVertexBuffers(0, *m_MeshVertexBuffer.getHandle(), { 0 });
						commandBuffer.bindIndexBuffer(*m_MeshIndexBuffer.getHandle(), 0,
							vk::IndexType::eUint32);
						shadowBuffersBound = true;
					}

					CoveragePoints::RenderMeshPath.Hit();
					if (mesh.indexCount > 0) {
						commandBuffer.drawIndexed(mesh.indexCount, 1, mesh.firstIndex,
							static_cast<int32_t>(mesh.firstVertex), 0);
						counters.indexedDraws++;
						CoveragePoints::RenderIndexed.Hit();
					}
					else {
						commandBuffer.draw(mesh.vertexCount, 1, mesh.firstVertex, 0);
						counters.nonIndexedDraws++;
						CoveragePoints::RenderNonIndexed.Hit();
					}
					counters.drawnShadow++;
				}

				EndDebugLabel(commandBuffer);
				commandBuffer.endRendering();

				// 主 pass 要从片元着色器采样这张图,写完才能读。
				transitionSwapImage(commandBuffer, *shadowImage.getHandle(),
					vk::ImageLayout::eDepthAttachmentOptimal, vk::ImageLayout::eShaderReadOnlyOptimal,
					vk::AccessFlagBits::eDepthStencilAttachmentWrite, vk::AccessFlagBits::eShaderRead,
					vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests,
					vk::PipelineStageFlagBits::eFragmentShader,
					vk::ImageAspectFlagBits::eDepth);
			}

			// ---- 点光 cube 阴影:每盏 6 个面 ----
			for (uint32_t lightIndex = 0; lightIndex < pointLightCount; ++lightIndex) {
				Image& cubeImage = m_PointShadowImages[lightIndex];

				// 整张 cube 图一次转换 6 层。
				transitionSwapImage(commandBuffer, *cubeImage.getHandle(),
					vk::ImageLayout::eUndefined, vk::ImageLayout::eDepthAttachmentOptimal,
					vk::AccessFlagBits::eNone, vk::AccessFlagBits::eDepthStencilAttachmentWrite,
					vk::PipelineStageFlagBits::eTopOfPipe,
					vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests,
					vk::ImageAspectFlagBits::eDepth, k_PointShadowFaceCount);

				// 同一实例的 ObjectUbo 6 个面共用一份,只推一次。
				struct PushedCaster { uint32_t instanceIndex; uint32_t offset; };
				std::vector<PushedCaster> casters;
				casters.reserve(pointShadow.casterLists[lightIndex].size());
				for (uint32_t instanceIndex : pointShadow.casterLists[lightIndex]) {
					const Instance& instance = items[instanceIndex];
					if (instance.meshId >= m_Meshes.size()) {
						counters.skippedInvalidMesh++;
						continue;
					}
					const uint32_t offset = frame.PushObjectUbo(instance.transform,
						instance.color, instance.textureSlot, instance.samplerSlot,
						instance.normalmap_slot, instance.normalmapSamplerSlot,
						instance.roughness, instance.metallic, instance.emissive);
					casters.push_back({ instanceIndex, offset });
				}

				for (uint32_t face = 0; face < k_PointShadowFaceCount; ++face) {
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
					BeginDebugLabel(commandBuffer, "PointShadow");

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

					const uint32_t matrixIndex =
						3 + lightIndex * k_PointShadowFaceCount + face;
					commandBuffer.pushConstants<uint32_t>(m_PipelineCache->layout(),
						vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment,
						0, matrixIndex);
					counters.pushConstantCalls++;

					for (const PushedCaster& caster : casters) {
						const Instance& instance = items[caster.instanceIndex];
						const Mesh& mesh = m_Meshes[instance.meshId];
						commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
							m_PipelineCache->layout(), k_ObjectUboSet, *frame.descriptorSet(),
							caster.offset);
						counters.descriptorSetBinds++;

						if (!shadowBuffersBound) {
							commandBuffer.bindVertexBuffers(0, *m_MeshVertexBuffer.getHandle(), { 0 });
							commandBuffer.bindIndexBuffer(*m_MeshIndexBuffer.getHandle(), 0,
								vk::IndexType::eUint32);
							shadowBuffersBound = true;
						}

						CoveragePoints::RenderMeshPath.Hit();
						if (mesh.indexCount > 0) {
							commandBuffer.drawIndexed(mesh.indexCount, 1, mesh.firstIndex,
								static_cast<int32_t>(mesh.firstVertex), 0);
							counters.indexedDraws++;
							CoveragePoints::RenderIndexed.Hit();
						}
						else {
							commandBuffer.draw(mesh.vertexCount, 1, mesh.firstVertex, 0);
							counters.nonIndexedDraws++;
							CoveragePoints::RenderNonIndexed.Hit();
						}
						counters.drawnShadow++;
					}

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
		}

		// 主 pass 现在写 16F 离屏图;交换链留给最后的 fxaa pass。
		Image& postHdr = m_PostImages[frameSlot];
		Image& postLdr = m_PostLdrImages[frameSlot];

		transitionSwapImage(commandBuffer, *postHdr.getHandle(),
			vk::ImageLayout::eUndefined, vk::ImageLayout::eColorAttachmentOptimal,
			vk::AccessFlagBits::eNone, vk::AccessFlagBits::eColorAttachmentWrite,
			vk::PipelineStageFlagBits::eTopOfPipe, vk::PipelineStageFlagBits::eColorAttachmentOutput,
			vk::ImageAspectFlagBits::eColor);

		// 深度图每帧从 Undefined 开始;storeOp 是 Store,内容留着给以后的 Hi-Z。
		transitionSwapImage(commandBuffer, m_SwapChain.GetDepthImage(imageIndex),
			vk::ImageLayout::eUndefined, vk::ImageLayout::eDepthStencilAttachmentOptimal,
			vk::AccessFlagBits::eNone,
			vk::AccessFlagBits::eDepthStencilAttachmentRead | vk::AccessFlagBits::eDepthStencilAttachmentWrite,
			vk::PipelineStageFlagBits::eTopOfPipe,
			vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests,
			// 没开 separateDepthStencilLayouts,组合格式的 barrier 必须把两个 aspect 都带上
			vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil);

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
		depthAttachment.loadOp = vk::AttachmentLoadOp::eClear;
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

		vk::Pipeline boundPipeline = nullptr;
		bool         meshBuffersBound = false;

		for (const Instance& instance : items) {
			auto shader = std::dynamic_pointer_cast<VulkanShader>(instance.shader);
			FS_CORE_ASSERT(shader, "Instance.shader 不是 Vulkan 的");
			if (!shader) {
				counters.skippedInvalidMesh++;
				continue;
			}

			if (instance.meshId >= m_Meshes.size()) {
				counters.skippedInvalidMesh++;
				FS_CORE_ASSERT(false, "Instance.meshId 超出 mesh 表");
				continue;
			}
			const Mesh& mesh = m_Meshes[instance.meshId];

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
			if (*pipeline != boundPipeline) {
				commandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, *pipeline);
				boundPipeline = *pipeline;
				counters.pipelineBinds++;
				if (counters.pipelineBinds > 1)
					counters.pipelineSwitches++;
			}

			const uint32_t dynamicOffset = frame.PushObjectUbo(instance.transform, instance.color,
				instance.textureSlot, instance.samplerSlot,
				instance.normalmap_slot, instance.normalmapSamplerSlot,
				instance.roughness, instance.metallic, instance.emissive);
			commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
				m_PipelineCache->layout(), k_ObjectUboSet, *frame.descriptorSet(), dynamicOffset);
			counters.descriptorSetBinds++;

			// 所有 mesh 共用一份顶点/索引缓冲,这里只绑一次。
			if (!meshBuffersBound) {
				commandBuffer.bindVertexBuffers(0, *m_MeshVertexBuffer.getHandle(), { 0 });
				commandBuffer.bindIndexBuffer(*m_MeshIndexBuffer.getHandle(), 0,
					vk::IndexType::eUint32);
				meshBuffersBound = true;
			}

			CoveragePoints::RenderMeshPath.Hit();
			if (mesh.indexCount > 0) {
				commandBuffer.drawIndexed(mesh.indexCount, 1, mesh.firstIndex,
					static_cast<int32_t>(mesh.firstVertex), 0);
				counters.indexedDraws++;
				CoveragePoints::RenderIndexed.Hit();
			}
			else {
				commandBuffer.draw(mesh.vertexCount, 1, mesh.firstVertex, 0);
				counters.nonIndexedDraws++;
				CoveragePoints::RenderNonIndexed.Hit();
			}
			counters.drawnMain++;
		}

		// 批在 per-item 之后画。两条路并存,顺序是定死的:批里的东西盖在上面。
		RecordBatches(commandBuffer, mainVP);

		EndDebugLabel(commandBuffer);
		commandBuffer.endRendering();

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
			vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment, 0, postPush);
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
			vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment, 0, postPush);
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
			vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment, 0, postPush);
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
			vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment, 0, postPush);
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
				*frame.timestampQueryPool(), 1);
			// 下一轮等过本槽 fence 之后才读得到。
			frame.SetTimestampPending(true);
		}

		EndDebugLabel(commandBuffer);
		commandBuffer.end();
		timings.recordNs = Diagnostics::NowNs() - recordStartNs;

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
