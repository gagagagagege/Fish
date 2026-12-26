#pragma once

#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan_raii.hpp>
#include <GLFW/glfw3.h>

#include "Renderer/RendererAPI.h"
#include "Renderer/DrawBatch.h"
#include "VulkanValidationLayers.h"
#include "VulkanContext.h"
#include "Renderer/MeshClustering.h"
#include "VulkanSwapChain.h"
#include "VulkanCommandPool.h"
#include "VulkanDescriptorAllocator.h"
#include "VulkanFrameData.h"
#include "VulkanPipelineCache.h"
#include "VulkanTexture.h"

#include "Diagnostics/DiagnosticsTypes.h"

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace Fish {
	inline constexpr uint32_t k_MaxFramesInFlight = 2;

	// 阴影 view:3 个方向光级联 + k_MaxPointLights 盏点光 x 6 面。主 pass 占 view 0。
	inline constexpr uint32_t k_MaxShadowViews = 3 + k_MaxPointLights * 6;
	inline constexpr uint32_t k_MaxCullViews = 1 + k_MaxShadowViews;

	class VulkanRendererAPI : public RendererAPI
	{
	public:
		VulkanRendererAPI() = default;
		~VulkanRendererAPI();

		virtual void Init(void* nativeWindow) override;
		virtual void NotifyWindowResized() override;
		virtual void SetClearColor(const glm::vec4& color) override;
		virtual void WaitIdle() override;
		virtual void DrawFrame(const std::vector<Instance>& items, const Light& light,
			const std::vector<glm::mat4>& cameraVPs,
			const std::vector<glm::vec3>& cameraPositions,
			const std::array<CameraId, k_RenderPassCount>& passCameras,
			const std::array<ShadowCascadeCamera, 3>& shadowCascades,
			float exposure,
			const std::vector<PointLight>& pointLights,
			const PointShadowFrameData& pointShadow) override;
		virtual void SubmitBatch(const DrawBatch& batch) override;

		bool GetMeshBounds(MeshId id, glm::vec3& outMin, glm::vec3& outMax) const override;
		uint32_t GetMeshCount() const override;

		// 建 manifest、开 Session,并把设备/交换链信息填进去。
		// 必须在 device / swapchain 建好之后调;场景规模在析构时补,由 Session 重写 manifest。
		virtual void BeginDiagnosticsSession(const std::string& sceneName) override;

		// 顶点/索引追加进大 buffer,返回 mesh 表下标。去重不在这里做 —— loader 先判。
		// clusters 非空用离线烘焙数据,为空现场按 LOD0 切簇。
		MeshId CreateMesh(const MeshVertex* vertices, uint32_t vertexCount,
			const uint32_t* indices, uint32_t indexCount,
			const ClusterizedMeshData* clusters = nullptr);

		struct BindlessTextureIndices
		{
			uint32_t image   = k_InvalidBindlessIndex;
			uint32_t sampler = k_InvalidBindlessIndex;
		};

		// 往图像表和采样器表里各加一格,返回两个槽位。槽位由这里发号,应用层不管。
		BindlessTextureIndices RegisterTexture(texture& tex);

		// 贴图析构时调。GPU 对象一起交进来,等 k_MaxFramesInFlight 帧再销毁 ——
		// 只还槽位号的话,image/view/sampler 会在在飞的命令缓冲还在采样它的时候被销毁。
		void ReleaseTexture(texture&& gpu, uint32_t imageSlot, uint32_t samplerSlot);

	public:
		vk::raii::Context                m_Context;
		vk::raii::Instance               m_Instance = nullptr;
		vk::raii::DebugUtilsMessengerEXT m_DebugMessenger = nullptr;
		vk::raii::SurfaceKHR             m_Surface = nullptr;

		std::unique_ptr<VulkanContext> m_DeviceContext;

		SwapChain           m_SwapChain;
		DescriptorAllocator m_DescriptorAllocator;
		std::optional<PipelineCache>          m_PipelineCache;
		CommandPool         m_CommandPool;
		CommandPool         m_TransientPool;
		Frames              m_Frames;

	private:
		struct BatchBuffer
		{
			Buffer   buffer;
			void*    mapped = nullptr;
			uint32_t capacity = 0;      // 能装几个顶点
		};

		struct BatchState
		{
			std::vector<BatchVertex> vertices;
			std::vector<BatchBuffer> frames;
			Ref<Shader>              shader;
		};

		void createInstance();
		void EnsureRenderState();
		void RunComputeSmokeTest();

		struct DeferredTexture
		{
			texture  gpu;
			uint32_t imageSlot;
			uint32_t samplerSlot;
			uint64_t frame;      // 交进来时的帧号
		};

		void EnsureBatchBuffer(BatchBuffer& target, uint32_t needed, uint32_t initial);
		void EnsureTextureTable();
		void CreatePostImages();
		void WritePostDescriptors();
		void RecordBatches(vk::raii::CommandBuffer& commandBuffer, const glm::mat4& viewProjection);

		void EnsureMeshCapacity();
		void EnsureStaticGpuData();
		void UploadStaticGpuData();
		void CreateHZBImage();
		void CreateHZBDescriptors();
		void RecordHZBSegment(vk::raii::CommandBuffer& commandBuffer, uint32_t frameSlot,
			uint32_t imageIndex, const glm::mat4& mainVP, const glm::vec3& mainEye,
			uint32_t meshCount, uint32_t instanceCount);
		void ComputeFrustumPlanes(const glm::mat4& viewProj);
		void ConsumeCullReadback(uint32_t frameSlot);
		void ValidateCullReadback(uint32_t frameSlot);
		void ConsumeShadowCullReadback(uint32_t frameSlot);
		void ValidateShadowCullReadback(uint32_t frameSlot);
		void ReclaimBuffers();

		Diagnostics::SceneSummary BuildSceneSummary() const;

		// 帧首、等过当前帧槽的 fence 之后调 —— 那个等待才是"安全"的来源。
		void     ReclaimTextures();
		uint32_t TakeImageSlot();
		uint32_t TakeSamplerSlot();

		std::array<BatchState, k_BatchShapeCount> m_Batches;

		// meshId 是这张表的下标,不回收;扩容只 reserve,元素位置不变。
		std::vector<Mesh> m_Meshes;
		uint32_t          m_MeshCapacity = 0;

		// cluster 化静态数据:CPU 侧累积全部 mesh 的簇/大 VB/大 IB/legacy 索引,
		// UploadStaticGpuData 时一次上传。目前旧 VS 路径仍用上面那对 buffer,
		// 这一步只建数据与 GPU 资源,后续步骤把预 pass/主 pass 切到这些数据上。
		ClusterizedMeshData m_ClusterData;
		Buffer   m_ClusterCullBuffer;
		Buffer   m_ClusterDrawBuffer;
		Buffer   m_LodInfoBuffer;
		Buffer   m_ClusterVertexBuffer;
		Buffer   m_ClusterIndexBuffer;   // u16 局部索引两两打包成 uint32
		Buffer   m_LegacyIndexBuffer;    // LOD0 legacy u32 索引
		Buffer   m_MeshClusterInfoBuffer; // 每 mesh: firstCluster/clusterCount/firstLod/lodCount
		vk::raii::DescriptorSet m_ClusterSet = nullptr;
		std::array<vk::raii::DescriptorSet, k_MaxFramesInFlight> m_AuxSets{ nullptr, nullptr };
		// 点光静态缓存:cacheLod[light*stride+id] = 上次画该灯缓存时该实例的 LOD;
		// stats/readback 每帧槽一份,GPU 算 max|ΔLOD| 异步回读;>=2 触发整盏灯重画。
		Buffer   m_PointShadowCacheLodBuffer;
		uint32_t m_PointShadowCacheStride = 0;
		std::array<Buffer, k_MaxFramesInFlight> m_PointShadowCacheStats{};
		std::array<Buffer, k_MaxFramesInFlight> m_PointShadowCacheStatsReadback{};
		std::array<void*, k_MaxFramesInFlight> m_PointShadowCacheStatsMapped{ nullptr, nullptr };
		bool     m_PointShadowCacheEnabled = true;
		bool     m_PointShadowCacheReady = false;
		uint32_t m_PointShadowRedrawPending = 0;
		uint32_t m_LastPointShadowLightCount = 0xFFFFFFFFu;
		std::array<glm::vec4, k_MaxPointLights> m_LastPointShadowLightPR{};
		Buffer   m_LodStateBuffer;        // 每帧槽一份 per-instance LOD 状态(滞回用)
		uint32_t m_LodStateStride = 0;    // 每槽字节数(对齐后)
		float m_MaxLodError = 0.0f;   // 实例世界尺度下的最大 LOD 几何误差(上一帧 HZB 平移路径余量用)
		bool  m_LodEnabled = true;
		float m_LodThresholdPx = 1.0f;
		int   m_LodForceLevel = -1;   // FS_LOD_FORCE=<k>: -1 = 正常选级

		// GPU-driven 静态数据:构建表上传一次。device-local,实例类在
		// m_DeviceContext 之后声明,先于设备销毁。
		Buffer                  m_InstanceDataBuffer;
		Buffer                  m_BoundsBuffer;
		Buffer                  m_InstanceMeshBuffer;
		Buffer                  m_MeshCullInfoBuffer;

		// 每帧槽的 GPU-driven 数据:计数、可见列表、间接命令、视锥平面 UBO,
		// 以及各自指向这些 buffer 的 set 3 描述符集。
		struct GpuDrivenFrame
		{
			// 每项两段:HZB 路径下 A 段偏移 0(阶段1/预 pass),B 段偏移一半(阶段2/主 pass)。
			Buffer                  meshCounts;
			Buffer                  visibleIds;
			Buffer                  commands;
			Buffer                  frameUbo;
			void*                   frameUboMapped = nullptr;
			Buffer                  readback;
			void*                   readbackMapped = nullptr;
			uint64_t                lastRecordedFrame = 0;
			bool                    lastRecordedHzbOn = false;
			// descriptorSet = A 段视图;finalDescriptorSet = B 段视图(主 pass 用)。
			vk::raii::DescriptorSet descriptorSet = nullptr;
			vk::raii::DescriptorSet finalDescriptorSet = nullptr;
		};
		std::array<GpuDrivenFrame, k_MaxFramesInFlight> m_GpuDrivenFrames{};

		// 阴影 GPU-driven 数据:27 个阴影 view 共用一套按 view 分区的计数/可见列表/命令,
		// 和主 pass 用同一份 set 3 布局的另一个描述符集(binding 0~3 同一份静态缓冲)。
		struct GpuShadowDrivenFrame
		{
			Buffer                  meshCounts;    // k_MaxShadowViews * meshCount
			Buffer                  visibleIds;    // k_MaxShadowViews * instanceCount
			Buffer                  commands;      // k_MaxShadowViews * meshCount 条间接命令
			Buffer                  frameUbo;      // GpuFrameCullUbo:27 个 view 的平面表
			void*                   frameUboMapped = nullptr;
			Buffer                  readback;      // meshCounts(前) + commands(后),异步回读
			void*                   readbackMapped = nullptr;
			uint64_t                lastRecordedFrame = 0;
			uint32_t                lastRecordedViewCount = 0;
			vk::raii::DescriptorSet descriptorSet = nullptr;
		};
		std::array<GpuShadowDrivenFrame, k_MaxFramesInFlight> m_ShadowDrivenFrames{};

		// HZB:全局一张(先单份)图 + 每级 storage view + 描述符集 + 每帧槽参数/计数 A。
		Buffer                  m_SlotMeshBuffer;
		std::array<Buffer, k_MaxFramesInFlight> m_HzbParams{};
		std::array<void*, k_MaxFramesInFlight>  m_HzbParamsMapped{};
		Image                   m_HzbImage;
		Image                   m_HzbMinImage;
		uint32_t                m_HzbScreenW = 0;
		uint32_t                m_HzbScreenH = 0;
		uint32_t                m_HzbBaseW = 0;
		uint32_t                m_HzbBaseH = 0;
		uint32_t                m_HzbMipCount = 0;
		std::vector<vk::raii::ImageView> m_HzbStorageViews;
		std::vector<vk::raii::ImageView> m_HzbMinStorageViews;
		struct HzbBuildSet
		{
			uint32_t imageIndex = 0;
			uint32_t level = 0;
			vk::raii::DescriptorSet set = nullptr;
		};
		std::vector<HzbBuildSet> m_HzbBuildSets;
		std::array<vk::raii::DescriptorSet, k_MaxFramesInFlight> m_HzbCullSets{ nullptr, nullptr };
		bool      m_HzbEnabled = true;
		bool      m_HzbDisablePrev = false;
		bool      m_HzbDisablePrevMove = false;   // FS_HZB_PREV_MOVE=0 退回旧的"平移只做视锥"行为
		bool      m_HzbDescriptorsCreated = false;
		bool      m_HzbHasContent = false;
		bool      m_PrevHzbValid = false;
		glm::mat4 m_PrevMainVP{ 1.0f };
		glm::vec3 m_PrevEye{ 0.0f };
		vk::Extent2D m_PrevHzbExtent{};

		bool m_StaticGpuDataUploaded = false;
		std::array<glm::vec4, 6> m_CurrentFrustumPlanes{};
		// 本帧阴影各 view 的 6 个剔除平面(view 0..2 级联,3 + light*6 + face 点光面)。
		std::array<std::array<glm::vec4, 6>, k_MaxShadowViews> m_ShadowViewPlanes{};
		uint32_t m_ShadowViewCount = 0;
		uint64_t m_CullReadbackAtFrame = 0;
		bool     m_CullReadbackDone = false;

		// 异步回读:最近一次读回的 GPU 剔除总数,滞后 k_MaxFramesInFlight 帧。
		bool     m_CullStatsValid = false;
		uint64_t m_CullStatsSourceFrame = 0;
		uint64_t m_CullVisible = 0;
		uint64_t m_CullCulled = 0;
		uint64_t m_CullPhase1Visible = 0;
		uint64_t m_LastLoggedCullVisible = ~0ull;
		uint64_t m_LastLoggedCullCulled = ~0ull;
		std::vector<uint32_t> m_LastWrittenCullCounts;

		// 阴影异步回读:每 view 可见实例数之和(实例-view 对)与剔除的配对数,滞后 2 帧。
		bool     m_ShadowCullStatsValid = false;
		uint64_t m_ShadowCullSourceFrame = 0;
		uint64_t m_ShadowCullVisiblePairs = 0;
		uint64_t m_ShadowCullCulledPairs = 0;
		uint32_t m_ShadowCullViewCount = 0;
		uint64_t m_LastLoggedShadowVisible = ~0ull;
		uint64_t m_LastLoggedShadowCulled = ~0ull;
		std::vector<uint32_t> m_LastWrittenShadowViewCounts;

		// 扩容换下来的旧 buffer 要等用到它的帧跑完再销毁。
		struct DeferredBuffer
		{
			Buffer   buffer;
			uint64_t frame;
		};
		std::deque<DeferredBuffer> m_DeferredBuffers;

		// 两张表。set 建出来之前只攒着,建出来之后每加一张立刻写对应的一格 ——
		// updateAfterBind 让"表已经录进在飞命令缓冲之后再写它"合法。
		vk::raii::DescriptorSet              m_TextureTableSet = nullptr;
		std::vector<vk::DescriptorImageInfo> m_ImageInfos;     // 下标就是图像槽位
		std::vector<vk::DescriptorImageInfo> m_SamplerInfos;   // 下标就是采样器槽位
		uint32_t m_NextImageSlot   = 0;
		uint32_t m_NextSamplerSlot = 0;
		uint32_t m_ImageCapacity   = 0;
		uint32_t m_SamplerCapacity = 0;

		// 延迟销毁队列。按帧号递增入队,所以队头就是最早交进来的。
		std::deque<DeferredTexture> m_DeferredTextures;
		std::vector<uint32_t>       m_FreeImageSlots;
		std::vector<uint32_t>       m_FreeSamplerSlots;

		// 三张级联阴影图不随交换链重建。格式 D32 只有深度 aspect,barrier 不用带 stencil。
		void                     CreateShadowResources();
		std::array<Image, 3>     m_ShadowImages;
		vk::raii::Sampler        m_ShadowSamplerLinear  = nullptr;
		// 点光 cube 阴影:每盏一张 512² 6 层 D32 图(cube view 在 Image 里),
		// 6 个面 view 单独存在这里给渲染用。
		std::array<Image, k_MaxPointLights> m_PointShadowImages;
		std::array<std::vector<vk::raii::ImageView>, k_MaxPointLights> m_PointShadowFaceViews;
		// 阴影级联 HZB:每档一张 max 链(底图取阴影图半分辨率),上一帧的给本帧 task 做遮挡测试。
		std::array<Image, k_ShadowCascadeCount> m_ShadowHzbImages;
		std::array<std::vector<vk::raii::ImageView>, k_ShadowCascadeCount> m_ShadowHzbStorageViews;
		std::array<uint32_t, k_ShadowCascadeCount> m_ShadowHzbBaseW{};
		std::array<uint32_t, k_ShadowCascadeCount> m_ShadowHzbBaseH{};
		std::array<uint32_t, k_ShadowCascadeCount> m_ShadowHzbMipCount{};
		std::array<std::vector<vk::raii::DescriptorSet>, k_ShadowCascadeCount> m_ShadowHzbBuildSets;
		Ref<Shader>              m_ShadowHzbBuildShader;
		bool     m_ShadowHzbEnabled = true;
		bool     m_ShadowHzbInitialized = false;
		bool     m_PrevShadowCascadeValid = false;
		std::array<bool, k_ShadowCascadeCount> m_ShadowHzbBuiltLastFrame{};
		std::array<glm::mat4, k_ShadowCascadeCount> m_PrevShadowCascadeVP{};
		vk::raii::Sampler        m_PointShadowSampler = nullptr;
		Ref<Shader>              m_ShadowShader;
		Ref<Shader>              m_ShadowTaskShader;   // 阴影 pass task(按实例取名单/LOD)
		Ref<Shader>              m_ShadowMeshShader;   // 阴影 pass mesh(解码 cluster、写阴影深度)
		Ref<Shader>              m_CullShader;
		Ref<Shader>              m_FinalizeShader;
		Ref<Shader>              m_HzbBuildShader;
		Ref<Shader>              m_PointShadowCacheShader; // 点光静态缓存 LOD 统计/快照
		Ref<Shader>              m_HzbPhase1Shader;
		Ref<Shader>              m_HzbPhase2Shader;
		Ref<Shader>              m_PrepassTaskShader;   // 深度预 pass:task(实例剔除,写名单 A)
		Ref<Shader>              m_PrepassMeshShader;   // 深度预 pass:mesh(解码 cluster、写深度)
		Ref<Shader>              m_MainTaskShader;     // 主 pass task(簇剔除)
		Ref<Shader>              m_MainMeshShader;     // 主 pass mesh(解码 cluster、输出 lit 属性)
		Ref<Shader>              m_PostTonemapShader;
		Ref<Shader>              m_PostFxaaShader;
		Ref<Shader>              m_PostBloomBrightShader;
		Ref<Shader>              m_PostBloomDownShader;

		// 最小计算冒烟测试:只在 FS_COMPUTE_SMOKE_TEST 设置时加载并运行一次。
		Ref<Shader>              m_ComputeTestShader;
		bool                     m_ComputeSmokeTest = false;
		// mesh 管线接入冒烟测试:只在 FS_MESH_SMOKE=1 时加载,主 pass 末尾画一个测试三角形。
		Ref<Shader>              m_MeshSmokeShader;
		bool                     m_MeshSmokeTest = false;

		// 离屏后处理目标,每个帧槽一张;swapchain 重建时按新 extent 重建。
		// 16F 给主 pass 写线性 HDR;UNORM 给 tonemap pass 存手动编码的值。
		std::vector<Image>       m_PostImages;
		std::vector<Image>       m_PostLdrImages;
		// Bloom 链:1/2 和 1/4 分辨率,每个帧槽一张。
		std::vector<Image>       m_BloomHalfImages;
		std::vector<Image>       m_BloomQuarterImages;
		vk::raii::Sampler        m_PostSampler = nullptr;

		// 已开始的帧数。只在等过当前帧槽的 fence 之后自增。
		uint64_t m_FrameNumber = 0;

		// 诊断用:帧起点、GPU 时间戳换算、最后一帧的场景规模。
		uint64_t m_LastFrameStartNs = 0;
		float    m_TimestampPeriodNs = 0.0f;
		// 阴影段细分时间戳(查询 8..15)本轮实际写了哪些槽:bit0=剔除 compute,
		// bit1..3=级联 0..2,bit4..7=点光 0..3。首帧/无实例时阴影块不走,没写的槽不能读。
		std::array<uint8_t, k_MaxFramesInFlight> m_ShadowTimestampMask{};
		uint64_t m_LastInputItems = 0;
		uint64_t m_LastCameraCount = 0;
		Diagnostics::SceneSummary m_LastScene;
		uint64_t m_CaptureAtFrame = 0;
		bool     m_CaptureScheduled = false;
		uint64_t m_ScreenshotAtFrame = 0;
		bool     m_ScreenshotTaken = false;
		Buffer   m_ScreenshotBuffer;
		vk::DeviceSize m_ScreenshotBufferSize = 0;

		GLFWwindow* m_Window = nullptr;

		bool m_FramebufferResized = false;

		glm::vec4 m_ClearColor = { 0.0f, 0.0f, 0.0f, 1.0f };
	};
}
