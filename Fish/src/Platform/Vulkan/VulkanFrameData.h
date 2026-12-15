#pragma once
#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan_raii.hpp>

#include "VulkanBuffer.h"

#include "Renderer/Light.h"
#include "glm/glm.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace Fish {
	class VulkanContext;
	class CommandPool;
	class DescriptorAllocator;

	struct ObjectUbo
	{
		glm::mat4 model;
		glm::vec4 color;
		uint32_t  texId;           // 图像表的槽位
		uint32_t  samplerId;       // 采样器表的槽位
		uint32_t  normalTexId;     // 法线贴图槽位,~0u 表示没有
		uint32_t  normalSamplerId;
		float     roughness;       // GGX 粗糙度
		float     metallic;        // 0 电介质,1 金属

		// std140 里 mat4 要 16B 对齐,104 补到 112。glm::mat4 默认 alignof 是 4,
		// 不写 alignas 它会落在 104,和 shader 那份错开。
		alignas(16) glm::mat4 normalMatrix;   // transpose(inverse(mat3(model)))
		alignas(16) glm::vec3 emissive = glm::vec3(0.0f);   // 自发光颜色,加到输出
	};

	// 字段顺序和 offset 不能改:lit.slang / texture.slang / flat_color.slang 里那份
	// ObjectUbo 必须逐字段对齐。而 AddShaderBindings 只比 set/binding/type,**不比 block 大小**,
	// 错开是查不出来的 —— 这几条是唯一拦得住的地方。
	// texture.slang / flat_color.slang 不声明 normalMatrix,只读前 88B,合法。
	static_assert(offsetof(ObjectUbo, color) == 64, "ObjectUbo.color 不在 offset 64");
	static_assert(offsetof(ObjectUbo, texId) == 80, "ObjectUbo.texId 不在 offset 80");
	static_assert(offsetof(ObjectUbo, samplerId) == 84, "ObjectUbo.samplerId 不在 offset 84");
	static_assert(offsetof(ObjectUbo, normalTexId) == 88, "ObjectUbo.normalTexId 不在 offset 88");
	static_assert(offsetof(ObjectUbo, normalSamplerId) == 92, "ObjectUbo.normalSamplerId 不在 offset 92");
	static_assert(offsetof(ObjectUbo, roughness) == 96, "ObjectUbo.roughness 不在 offset 96");
	static_assert(offsetof(ObjectUbo, metallic) == 100, "ObjectUbo.metallic 不在 offset 100");
	static_assert(offsetof(ObjectUbo, normalMatrix) == 112, "ObjectUbo.normalMatrix 不在 offset 112");
	static_assert(offsetof(ObjectUbo, emissive) == 176, "ObjectUbo.emissive 不在 offset 176");
	static_assert(sizeof(ObjectUbo) == 192, "ObjectUbo 不是 192 字节");

	// 主相机的逐帧数据。set 2 binding 0。
	struct MainCameraUbo
	{
		glm::mat4 viewProj;
		glm::vec4 cameraPosition;   // xyz = 世界空间相机位置,GGX 的 V 用它
	};
	static_assert(sizeof(MainCameraUbo) == 80, "MainCameraUbo 不是 80 字节");

	// 点光在 UBO 里的形状:两个 vec4 保证 std140 步长是 32 字节。
	struct PointLightUbo
	{
		alignas(16) glm::vec4 positionRadius; // xyz = 世界空间位置,w = 半径
		alignas(16) glm::vec4 color;          // rgb = 颜色(强度已乘进来),w = 1
	};
	static_assert(sizeof(PointLightUbo) == 32, "PointLightUbo 不是 32 字节");

	// 三档级联 + 光 + 点光。set 2 binding 1。字段顺序必须和 lit.slang / shadow.slang 一致。
	struct alignas(16) LightCascadeUbo
	{
		glm::mat4 cascadeVP[3];   // 192
		glm::vec4 splits;         // near, split0, split1, far
		glm::vec4 texelSizes;     // 三档纹素的世界尺寸
		glm::vec4 invResolutions; // 1 / 分辨率,PCF 的 uv 偏移用
		glm::vec4 lightDirection; // xyz = 世界空间光传播方向
		glm::vec4 lightColor;
		glm::vec4 ambientColor;   // 272,结束于 288

		// 以下只允许追加在尾部(shadow.slang 的原前缀不动)。
		uint32_t pointLightCount = 0;
		uint32_t pointLightPadding[3] = { 0, 0, 0 };
		PointLightUbo pointLights[k_MaxPointLights];
		glm::mat4 pointFaceVP[k_MaxPointLights * 6];
	};
	static_assert(offsetof(LightCascadeUbo, pointLightCount) == 288,
		"pointLightCount 不在 offset 288");
	static_assert(offsetof(LightCascadeUbo, pointLights) == 304,
		"pointLights 不在 offset 304");
	static_assert(offsetof(LightCascadeUbo, pointFaceVP) == 432,
		"pointFaceVP 不在 offset 432");
	static_assert(sizeof(LightCascadeUbo) == 1968, "LightCascadeUbo 不是 1968 字节");

	// 阴影 pass 只剩一个级联编号。
	struct PushConstants
	{
		uint32_t cascadeIndex;
	};
	static_assert(sizeof(PushConstants) == 4, "PushConstants 不是 4 字节");

	// 两个 post pass 共用:帧槽号选数组元素,分辨率倒数给 FXAA 算 texel。
	// pipeline layout 的 range 按这个大小登记,阴影只写前 4B 也在范围内。
	struct PostPushConstants
	{
		uint32_t frameSlot = 0;
		float    invWidth  = 0.0f;
		float    invHeight = 0.0f;
		float    exposure  = 1.0f;   // 线性曝光系数,CPU 端已由 EV 转成 exp2(ev)
	};
	static_assert(sizeof(PostPushConstants) == 16, "PostPushConstants 不是 16 字节");

	// 环形缓冲的起始容量
	inline constexpr uint32_t k_InitialObjectsPerFrame = 128;

	class FrameData
	{
	public:
		FrameData() = default;
		FrameData(VulkanContext* context, CommandPool& commandPool);
		~FrameData() = default;

		vk::raii::CommandBuffer& commandBuffer() { return m_commandBuffer; }
		vk::raii::DescriptorSet& descriptorSet() { return m_descriptorSet; }
		vk::raii::DescriptorSet& shadowUboSet() { return m_shadowUboSet; }
		vk::raii::Semaphore&     presentCompleteSemaphore() { return m_presentCompleteSemaphore; }
		vk::raii::Fence&         inFlightFence() { return m_inFlightFence; }

		// 只分配 set 0(逐物体 UBO)和 set 2(主相机 + 级联 UBO)。贴图那张表
		// 只有一份,归 VulkanRendererAPI —— 它和帧槽无关。
		void EnsureDescriptorSet(DescriptorAllocator& descriptorAllocator);

		// 每帧拟合完级联之后调。两个 buffer 是 host-visible + coherent。
		void UpdateShadowUbos(const MainCameraUbo& mainCamera, const LightCascadeUbo& lightCascade);

		void EnsureUboCapacity(DescriptorAllocator& descriptorAllocator, uint32_t objectCount);

		void ResetObjects() { m_objectCount = 0; }

		// GPU timestamp:每槽两个查询(帧首 / 帧尾)。设备或队列族不支持时池是空句柄,
		// 调用方看 HasTimestamps() 决定要不要录 writeTimestamp。
		bool HasTimestamps() const { return *m_timestampQueryPool != nullptr; }
		vk::raii::QueryPool& timestampQueryPool() { return m_timestampQueryPool; }
		uint32_t TimestampValidBits() const { return m_timestampValidBits; }

		// 上一轮写进去的结果是否还没读。只有等过 fence 之后才允许读。
		bool TimestampPending() const { return m_timestampPending; }
		void SetTimestampPending(bool pending) { m_timestampPending = pending; }

		// pipeline statistics:一次查询带回五个计数,顺序由创建时的 flag 决定。
		bool HasStatistics() const { return *m_statisticsQueryPool != nullptr; }
		vk::raii::QueryPool& statisticsQueryPool() { return m_statisticsQueryPool; }
		bool StatisticsPending() const { return m_statisticsPending; }
		void SetStatisticsPending(bool pending) { m_statisticsPending = pending; }

		uint32_t PushObjectUbo(const glm::mat4& model, const glm::vec4& color,
			uint32_t texId, uint32_t samplerId,
			uint32_t normalTexId, uint32_t normalSamplerId,
			float roughness, float metallic,
			const glm::vec3& emissive = glm::vec3(0.0f));


		FrameData(const FrameData&) = delete;
		FrameData& operator=(const FrameData&) = delete;
		FrameData(FrameData&&) = default;
		FrameData& operator=(FrameData&&) = default;

	private:
		void CreateUbo(uint32_t capacity);

		Buffer                  m_uniformBuffer;
		Buffer                  m_mainCameraUbo;
		Buffer                  m_lightCascadeUbo;
		vk::raii::DescriptorSet m_descriptorSet = nullptr;
		vk::raii::DescriptorSet m_shadowUboSet = nullptr;
		void*                   m_mainCameraMapped = nullptr;
		void*                   m_lightCascadeMapped = nullptr;
		vk::raii::CommandBuffer m_commandBuffer = nullptr;
		vk::raii::Semaphore     m_presentCompleteSemaphore = nullptr;
		vk::raii::Fence         m_inFlightFence = nullptr;
		vk::raii::QueryPool     m_timestampQueryPool = nullptr;
		uint32_t                m_timestampValidBits = 0;
		bool                    m_timestampPending = false;
		vk::raii::QueryPool     m_statisticsQueryPool = nullptr;
		bool                    m_statisticsPending = false;

		VulkanContext* m_context = nullptr;

		// 整个环形缓冲在创建时映射一次
		void*    m_uboMappedBase = nullptr;
		uint32_t m_uboStride = 0;      // 对齐后的每物体跨度
		uint32_t m_uboCapacity = 0;    // 能装几个物体
		uint32_t m_objectCount = 0;    // 本帧写到第几个
	};

	class Frames
	{
	public:
		Frames() = default;
		Frames(uint32_t frameCount, VulkanContext* context, CommandPool& commandPool);

		FrameData&       current() { return m_frames[m_current]; }

		// 批的顶点缓冲每槽一份,写的时候要挑当前这槽 —— 见 VulkanRendererAPI::BatchBuffer。
		uint32_t         currentIndex() const { return m_current; }

		void advance() { m_current = (m_current + 1) % static_cast<uint32_t>(m_frames.size()); }

		void EnsureDescriptorSets(DescriptorAllocator& descriptorAllocator);

		void EnsureUboCapacities(DescriptorAllocator& descriptorAllocator, uint32_t objectCount);

	private:
		std::vector<FrameData> m_frames;
		uint32_t               m_current = 0;
	};
}
