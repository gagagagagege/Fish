#include "VulkanFrameData.h"

#include "VulkanContext.h"
#include "VulkanCommandPool.h"
#include "VulkanDescriptorAllocator.h"

#include "glm/gtc/matrix_inverse.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

namespace Fish {
	namespace {
		uint32_t AlignUp(uint32_t value, uint32_t alignment)
		{
			return (value + alignment - 1) / alignment * alignment;
		}
	}

	FrameData::FrameData(VulkanContext* context, CommandPool& commandPool)
		: m_context(context)
	{
		// dynamic offset 必须是这个值的倍数,否则验证层报
		// VUID-vkCmdBindDescriptorSets-pDynamicOffsets-01779
		const uint32_t alignment = static_cast<uint32_t>(
			context->physicalDevice.getProperties().limits.minUniformBufferOffsetAlignment);
		m_uboStride = AlignUp(static_cast<uint32_t>(sizeof(ObjectUbo)), alignment);

		CreateUbo(k_InitialObjectsPerFrame);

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
					.queryCount = 2 };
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

	void FrameData::CreateUbo(uint32_t capacity)
	{
		m_uniformBuffer = Buffer(static_cast<vk::DeviceSize>(m_uboStride) * capacity,
			vk::BufferUsageFlagBits::eUniformBuffer,
			vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
			m_context);

		m_uboMappedBase = m_uniformBuffer.map(0, m_uniformBuffer.getSize());
		m_uboCapacity = capacity;
	}

	void FrameData::EnsureDescriptorSet(DescriptorAllocator& descriptorAllocator)
	{
		if (*m_descriptorSet == nullptr) {
			m_descriptorSet = descriptorAllocator.allocateSet(k_ObjectUboSet);

			descriptorAllocator.writeUniformBuffer(m_descriptorSet, k_ObjectUboBinding,
				vk::DescriptorBufferInfo{ .buffer = m_uniformBuffer.getHandle(), .offset = 0,
					.range = sizeof(ObjectUbo) });
		}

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

	void FrameData::EnsureUboCapacity(DescriptorAllocator& descriptorAllocator, uint32_t objectCount)
	{
		if (objectCount <= m_uboCapacity)
			return;

		CreateUbo(std::max(objectCount, m_uboCapacity * 2));

		if (*m_descriptorSet != nullptr) {
			descriptorAllocator.writeUniformBuffer(m_descriptorSet, k_ObjectUboBinding,
				vk::DescriptorBufferInfo{ .buffer = m_uniformBuffer.getHandle(), .offset = 0,
					.range = sizeof(ObjectUbo) });
		}
	}

	uint32_t FrameData::PushObjectUbo(const glm::mat4& model, const glm::vec4& color,
		uint32_t texId, uint32_t samplerId,
		uint32_t normalTexId, uint32_t normalSamplerId,
		float roughness, float metallic,
		const glm::vec3& emissive)
	{
		// 法线矩阵每物体每帧算一次。mat4 只是容器,shader 只用左上 3×3。
		const glm::mat4 normalMatrix = glm::mat4(glm::inverseTranspose(glm::mat3(model)));
		const ObjectUbo data{ .model = model, .color = color, .texId = texId,
			.samplerId = samplerId, .normalTexId = normalTexId,
			.normalSamplerId = normalSamplerId,
			.roughness = roughness, .metallic = metallic,
			.normalMatrix = normalMatrix, .emissive = emissive };
		memcpy(static_cast<char*>(m_uboMappedBase) + m_objectCount * m_uboStride,
			&data, sizeof(data));

		return m_objectCount++ * m_uboStride;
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

	void Frames::EnsureUboCapacities(DescriptorAllocator& descriptorAllocator, uint32_t objectCount)
	{
		for (FrameData& frame : m_frames) {
			frame.EnsureUboCapacity(descriptorAllocator, objectCount);
		}
	}
}
