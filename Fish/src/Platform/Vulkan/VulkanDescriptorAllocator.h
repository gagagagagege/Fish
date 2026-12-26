#pragma once

#define VK_USE_PLATFORM_WIN32_KHR

#include <vulkan/vulkan_raii.hpp>

#include <array>
#include <cstdint>
#include <vector>

#include "VulkanContext.h"
#include "VulkanReflection.h"

namespace Fish {
	// 写入侧的约定。layout 不从这里来 —— 它是反射出来的。
	// set 的划分见 texture.slang 的注释。
	inline constexpr uint32_t k_ObjectUboSet     = 0;
	inline constexpr uint32_t k_ObjectUboBinding = 0;
	// GPU-driven 数据,set 3。每帧槽各一份描述符集:静态绑定指向共享 buffer,
	// 每帧绑定指向该槽自己的 buffer。
	inline constexpr uint32_t k_GpuDrivenSet        = 3;
	inline constexpr uint32_t k_InstanceDataBinding = 0;   // StructuredBuffer<InstanceData>
	inline constexpr uint32_t k_BoundsBinding       = 1;   // StructuredBuffer<InstanceBounds>
	inline constexpr uint32_t k_InstanceMeshBinding = 2;   // StructuredBuffer<uint>
	inline constexpr uint32_t k_MeshCullInfoBinding = 3;   // StructuredBuffer<MeshCullInfo>
	inline constexpr uint32_t k_MeshCountsBinding   = 4;   // RWStructuredBuffer<uint>(每帧)
	inline constexpr uint32_t k_VisibleIdsBinding   = 5;   // RW/StructuredBuffer<uint>(每帧)
	inline constexpr uint32_t k_CommandsBinding     = 6;   // RWStructuredBuffer<DrawIndexedIndirectCommand>(每帧)
	inline constexpr uint32_t k_FrameCullUboBinding = 7;   // ConstantBuffer<GpuFrameCullUbo>(每帧)
	inline constexpr uint32_t k_ShadowHzbBinding     = 8;   // Texture2D<float> shadowHzb[3] 级联上一帧 HZB
	// 主相机 + 光/级联,每帧一个 set,两个 UBO 都是 dynamic。
	inline constexpr uint32_t k_ShadowUboSet            = 2;
	inline constexpr uint32_t k_MainCameraUboBinding    = 0;   // MainCameraUbo
	inline constexpr uint32_t k_LightCascadeUboBinding  = 1;   // LightCascadeUbo
	inline constexpr uint32_t k_TextureSet       = 1;
	inline constexpr uint32_t k_TextureImageBinding   = 0;   // Texture2D textures[]
	inline constexpr uint32_t k_TextureSamplerBinding = 1;   // SamplerState samplers[]
	// 三张级联阴影图走描述符数组,不是纹理数组 —— 三档分辨率不同。
	inline constexpr uint32_t k_ShadowImageBinding          = 2;  // Texture2D<float> shadowMaps[3]
	inline constexpr uint32_t k_ShadowSamplerLinearBinding  = 4;  // linear
	// post 的离屏图。每帧槽一个元素,下标是帧槽号。
	inline constexpr uint32_t k_PostColorImagesBinding      = 5;  // 16F,主 pass 写
	inline constexpr uint32_t k_PostLdrImagesBinding        = 6;  // UNORM,tonemap 写
	inline constexpr uint32_t k_PostSamplerBinding          = 7;
	inline constexpr uint32_t k_BloomHalfImagesBinding      = 8;  // 16F,1/2 分辨率 bloom
	inline constexpr uint32_t k_BloomQuarterImagesBinding   = 9;  // 16F,1/4 分辨率 bloom
	// 点光 cube 阴影:4 张 cube 图 + 一个 ClampToEdge 比较采样器。
	inline constexpr uint32_t k_PointShadowImagesBinding    = 10; // TextureCube<float> pointShadowMaps[4]
	inline constexpr uint32_t k_PointShadowSamplerBinding   = 11;
	// HZB 专用 set 4,和材质/阴影贴图分开。
	inline constexpr uint32_t k_HZBSet                    = 4;
	inline constexpr uint32_t k_HZBSampledBinding         = 0;   // Texture2D<float> hzb(全 mip 链)
	inline constexpr uint32_t k_HZBSceneDepthBinding      = 1;   // Texture2D<float> sceneDepth(depth aspect)
	inline constexpr uint32_t k_HZBSrcBinding             = 2;   // RWTexture2D<float> hzbSrc
	inline constexpr uint32_t k_HZBDstBinding             = 3;   // RWTexture2D<float> hzbDst
	inline constexpr uint32_t k_HZBPrevVisibleIdsBinding  = 4;   // StructuredBuffer<uint> 名单 A
	inline constexpr uint32_t k_HZBPrevMeshCountsBinding  = 5;   // StructuredBuffer<uint> 计数 A
	inline constexpr uint32_t k_HZBSlotMeshBinding        = 6;   // StructuredBuffer<uint> slot -> meshId
	inline constexpr uint32_t k_HZBParamsBinding          = 7;   // ConstantBuffer<HzbParams>(dynamic)
	inline constexpr uint32_t k_HZBMinSampledBinding      = 8;   // Texture2D<float> hzbMin(全 mip 链,阶段 1 平移路径)
	inline constexpr uint32_t k_HZBMinSrcBinding          = 9;   // RWTexture2D<float> hzbMinSrc(build 用)
	inline constexpr uint32_t k_HZBMinDstBinding          = 10;  // RWTexture2D<float> hzbMinDst(build 用)
	inline constexpr uint32_t k_HZBLodStateBinding        = 11;  // RWStructuredBuffer<uint> 每实例上一帧 LOD(滞回状态)
	// cluster 静态数据,set 5(全局一份,不随帧槽变)。
	inline constexpr uint32_t k_ClusterSet              = 5;
	inline constexpr uint32_t k_ClusterCullBinding      = 0;   // StructuredBuffer<ClusterCull>
	inline constexpr uint32_t k_ClusterDrawBinding      = 1;   // StructuredBuffer<ClusterDraw>
	inline constexpr uint32_t k_LodInfoBinding          = 2;   // StructuredBuffer<LodInfo>
	inline constexpr uint32_t k_ClusterVertexBinding    = 3;   // StructuredBuffer<float4> 顶点词(每顶点 2 个 float4)
	inline constexpr uint32_t k_ClusterIndexBinding     = 4;   // StructuredBuffer<uint> u16 局部索引两两打包
	inline constexpr uint32_t k_MeshClusterInfoBinding  = 5;   // StructuredBuffer<MeshClusterInfo>
	// 阴影 mesh pass 用的辅助集:每帧槽 LOD 状态 + 静态 slotMesh + 点光缓存统计。
	inline constexpr uint32_t k_AuxSet                  = 6;
	inline constexpr uint32_t k_AuxLodStateBinding      = 0;   // StructuredBuffer/RWStructuredBuffer<uint>
	inline constexpr uint32_t k_AuxSlotMeshBinding      = 1;   // StructuredBuffer<uint> slot -> meshId
	inline constexpr uint32_t k_AuxCacheLodBinding      = 2;   // RWStructuredBuffer<uint> 点光缓存 c_i[light*stride+id]
	inline constexpr uint32_t k_AuxCacheStatsBinding    = 3;   // RWStructuredBuffer<uint> 4 盏灯 max|ΔLOD|
	// 阴影级联 HZB 构建专用 set 7(build 一次只用一个 mip 的 src/dst)。
	inline constexpr uint32_t k_ShadowHzbSet            = 7;
	inline constexpr uint32_t k_ShadowHzbDepthBinding   = 0;   // Texture2D<float> 级联阴影深度图
	inline constexpr uint32_t k_ShadowHzbSrcBinding     = 1;   // RWTexture2D<float> 上一级 HZB
	inline constexpr uint32_t k_ShadowHzbDstBinding     = 2;   // RWTexture2D<float> 当前级 HZB

	// 两张表的格数上界。实际各取 min(设备 limit, 这个数),见 sampledImageTableSize()
	// / samplerTableSize()。shader 写的是运行时数组,不带长度 —— 这些数只出现在
	// layout 里,不用和 shader 对齐(以前 64 要在两处手工对齐)。
	inline constexpr uint32_t k_MaxBindlessTextures = 4096;
	inline constexpr uint32_t k_MaxBindlessSamplers = 4096;

	inline constexpr uint32_t k_DescriptorSetBudget = 128;

	// 表只有一套,池也就只要装一个 set。不能沿用 k_DescriptorSetBudget ——
	// updateAfterBind 池的描述符总量受 maxUpdateAfterBindDescriptorsInAllPools
	// 约束,按 128 倍预留会直接建池失败。
	inline constexpr uint32_t k_TextureTableSetCount = 1;

	class DescriptorAllocator
	{
	public:
		DescriptorAllocator() = default;

		DescriptorAllocator(const DescriptorAllocator&) = delete;
		DescriptorAllocator& operator=(const DescriptorAllocator&) = delete;
		DescriptorAllocator(DescriptorAllocator&&) = default;
		DescriptorAllocator& operator=(DescriptorAllocator&&) = default;

		void AddShaderBindings(VulkanContext* context,
			const std::vector<ReflectedDescriptorBindings::Binding>& bindings);

		bool hasLayout() const { return !m_layouts.empty(); }

		vk::raii::DescriptorSet allocateSet(uint32_t set);
		// 释放一个由 allocateSet 分配的 set,并同步池占用计数(resize 重建 HZB 描述符集用)。
		void releaseSet(uint32_t set, vk::raii::DescriptorSet& descriptorSet);

		// 两张表各能装几格。layout 的 descriptorCount 和槽位分配器读的是同一个数。
		// 没登记过 shader 时没有设备可查,直接抛。
		uint32_t sampledImageTableSize();
		uint32_t samplerTableSize();

		void writeUniformBuffer(vk::raii::DescriptorSet& set, uint32_t binding,
			const vk::DescriptorBufferInfo& info) const;
		void writeStorageBuffer(vk::raii::DescriptorSet& set, uint32_t binding,
			const vk::DescriptorBufferInfo& info) const;
		void writeSampledImages(vk::raii::DescriptorSet& set, uint32_t binding,
			uint32_t firstElement, const std::vector<vk::DescriptorImageInfo>& infos) const;
		void writeSamplers(vk::raii::DescriptorSet& set, uint32_t binding,
			uint32_t firstElement, const std::vector<vk::DescriptorImageInfo>& infos) const;
		void writeStorageImages(vk::raii::DescriptorSet& set, uint32_t binding,
			uint32_t firstElement, const std::vector<vk::DescriptorImageInfo>& infos) const;

		// 按 set 号升序的整套 layout。建 pipeline layout 时整份拿去。
		// 非 const:调一次就把 layout 冻住 —— 交出去的是裸句柄,调用方会一直留着。
		std::vector<vk::DescriptorSetLayout> layoutHandles();

	private:
		void     BuildLayout();
		void     BuildPool(uint32_t set, uint32_t maxSets);
		uint32_t DescriptorCount(const ReflectedDescriptorBindings::Binding& binding);
		uint32_t ComputeTableSize(vk::DescriptorType type);
		void     RecordPoolUsage() const;

		// 哪些 set 走 updateAfterBind 那一套。shader 里表达不了这个 ——
		// SPIR-V 只有 binding 号,没有"这个 binding 可以绑定后再改"。
		static constexpr bool IsUpdateAfterBindSet(uint32_t set) { return set == k_TextureSet; }
		static constexpr uint32_t PoolIndex(uint32_t set) { return IsUpdateAfterBindSet(set) ? 1u : 0u; }

		std::vector<vk::raii::DescriptorSetLayout> m_layouts;
		std::array<vk::raii::DescriptorPool, 2>    m_pools{ nullptr, nullptr };
		std::array<uint32_t, 2>                    m_poolMaxSets{};
		std::array<uint32_t, 2>                    m_allocatedSets{};
		VulkanContext* m_context = nullptr;

		// 0 表示还没算过。算一次就够 —— 设备在进程生命周期里不会换。
		uint32_t m_sampledImageTableSize = 0;
		uint32_t m_samplerTableSize      = 0;

		// layout 一旦被引用出去就不能再重建:裸句柄会悬空,而 pipeline / set
		// 里引用的 VkDescriptorSetLayout 更不会自己更新。
		// 两条置位路径:allocateSet(池建出来 = 已经有 set 引用它了)、
		// layoutHandles / layout(句柄交出去了)。
		bool m_layoutFrozen = false;

		std::vector<ReflectedDescriptorBindings::Binding> m_bindings;
	};
}
