#include "VulkanFrameData.h"

#include "VulkanContext.h"
#include "VulkanCommandPool.h"
#include "VulkanDescriptorAllocator.h"

#include <cstring>
#include <utility>

namespace Fish {
	FrameData::FrameData(VulkanContext* context, CommandPool& commandPool)
	{
		m_mainCameraUbo = Buffer(sizeof(MainCameraUbo), vk::BufferUsageFlagBits::eUniformBuffer,
			vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
			context);
		m_mainCameraMapped = m_mainCameraUbo.map(0, sizeof(MainCameraUbo));

		m_lightCascadeUbo = Buffer(sizeof(LightCascadeUbo), vk::BufferUsageFlagBits::eUniformBuffer,
			vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
			context);
		m_lightCascadeMapped = m_lightCascadeUbo.map(0, sizeof(LightCascadeUbo));

		m_commandBuffer = commandPool.allocateBuffer();

		m_presentCompleteSemaphore = vk::raii::Semaphore(context->device, vk::SemaphoreCreateInfo{});

		// fence 建出来必须已经是 signaled,否则第一帧死等
		vk::FenceCreateInfo fenceInfo{ .flags = vk::FenceCreateFlagBits::eSignaled };
		m_inFlightFence = vk::raii::Fence(context->device, fenceInfo);

		// queue family 报 0 位有效位时写进去的时间戳没有意义,干脆不建池。
		// "有 timestampPeriod 但 validBits 为 0"的设备确实存在(D3D12 翻译层)。
		const QueueFamilyIndices indices =
			QueueFamilyIndices::findQueueFamilies(context->physicalDevice, context->surface);
		const std::vector<vk::QueueFamilyProperties> families =
			context->physicalDevice.getQueueFamilyProperties();
		if (indices.graphicsFamily.has_value()) {
			const uint32_t validBits = families[*indices.graphicsFamily].timestampValidBits;
			const float period = context->physicalDevice.getProperties().limits.timestampPeriod;
			if (validBits > 0 && period > 0.0f) {
				m_timestampValidBits = validBits;
				vk::QueryPoolCreateInfo queryInfo{
					.queryType  = vk::QueryType::eTimestamp,
					.queryCount = 8 };
				m_timestampQueryPool = vk::raii::QueryPool(context->device, queryInfo);
			}
		}

		// pipeline statistics 是可选 feature,设备创建时只在支持时才打开。
		if (context->physicalDevice.getFeatures().pipelineStatisticsQuery) {
			vk::QueryPoolCreateInfo statisticsInfo{
				.queryType = vk::QueryType::ePipelineStatistics,
				.queryCount = 1,
				.pipelineStatistics =
					vk::QueryPipelineStatisticFlagBits::eInputAssemblyVertices |
					vk::QueryPipelineStatisticFlagBits::eInputAssemblyPrimitives |
					vk::QueryPipelineStatisticFlagBits::eVertexShaderInvocations |
					vk::QueryPipelineStatisticFlagBits::eFragmentShaderInvocations |
					vk::QueryPipelineStatisticFlagBits::eComputeShaderInvocations };
			m_statisticsQueryPool = vk::raii::QueryPool(context->device, statisticsInfo);
		}
	}

	void FrameData::EnsureDescriptorSet(DescriptorAllocator& descriptorAllocator)
	{
		if (*m_shadowUboSet == nullptr) {
			m_shadowUboSet = descriptorAllocator.allocateSet(k_ShadowUboSet);

			descriptorAllocator.writeUniformBuffer(m_shadowUboSet, k_MainCameraUboBinding,
				vk::DescriptorBufferInfo{ .buffer = m_mainCameraUbo.getHandle(), .offset = 0,
					.range = sizeof(MainCameraUbo) });
			descriptorAllocator.writeUniformBuffer(m_shadowUboSet, k_LightCascadeUboBinding,
				vk::DescriptorBufferInfo{ .buffer = m_lightCascadeUbo.getHandle(), .offset = 0,
					.range = sizeof(LightCascadeUbo) });
		}
	}

	void FrameData::UpdateShadowUbos(const MainCameraUbo& mainCamera, const LightCascadeUbo& lightCascade)
	{
		memcpy(m_mainCameraMapped, &mainCamera, sizeof(mainCamera));
		memcpy(m_lightCascadeMapped, &lightCascade, sizeof(lightCascade));
	}

	Frames::Frames(uint32_t frameCount, VulkanContext* context, CommandPool& commandPool)
	{
		// reserve 掉,避免扩容时移动已有元素
		m_frames.reserve(frameCount);
		for (uint32_t i = 0; i < frameCount; i++) {
			m_frames.emplace_back(context, commandPool);
		}
	}

	void Frames::EnsureDescriptorSets(DescriptorAllocator& descriptorAllocator)
	{
		for (FrameData& frame : m_frames) {
			frame.EnsureDescriptorSet(descriptorAllocator);
		}
	}

}
