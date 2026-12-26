#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace Fish::Diagnostics {

	// 一次运行的身份信息。字段只放“能序列化、不依赖 Vulkan 类型”的值,
	// 后端把属性读出来以后填进来。
	struct BuildInfo
	{
		std::string commit;        // git rev-parse --short=12 HEAD
		bool        dirty = false; // 已跟踪文件是否有改动(不含未跟踪文件)
		std::string config;        // Debug / Release
		std::string compiler;      // 编译器 ID + 版本
		bool        validation = false;
		std::string buildTimestamp; // CMake configure 时间,UTC
	};

	struct DeviceInfo
	{
		std::string name;
		uint32_t    vendorId = 0;
		uint32_t    deviceId = 0;
		std::string driverVersion; // 人类可读,由调用方格式化
		uint32_t    driverId = 0;
		std::string apiVersion;    // 人类可读,由调用方格式化
		double      timestampPeriod = 0.0;
		uint32_t    timestampValidBits = 0;
		uint32_t    queueFamilyIndex = 0;
		uint32_t    queueCount = 0;
	};

	struct RunConfig
	{
		std::string scene;
		std::string testId;       // 可选,由测试运行器填
		uint32_t    width = 0;
		uint32_t    height = 0;
		std::string presentMode;  // MAILBOX / FIFO / ...
		std::string swapchainFormat;
		std::string colorSpace;
		uint32_t    warmupFrames = 0;
		uint32_t    sampleFrames = 0;
		uint32_t    repeats = 1;
		uint64_t    hitchThresholdNs = 0; // 0 = 用 2 × p50 现算
		std::string percentileMethod = "nearest-rank";
	};

	struct SceneSummary
	{
		uint32_t cameraCount = 0;
		uint32_t instanceCount = 0;
		uint32_t meshCount = 0;
		uint32_t vertexCount = 0;
		uint32_t indexCount = 0;
		uint32_t triangleCount = 0;
		bool     hasCameraVP = false;
		std::array<double, 16> cameraVP{};
	};

	// 启动期产物。现在只是数据槽,管线缓存/编译计时等接线后再填。
	struct StartupStats
	{
		uint64_t pipelineCacheHits = 0;
		uint64_t pipelineCacheMisses = 0;
		uint64_t pipelineCreateNs = 0;
		uint64_t shaderLoadNs = 0;
		uint32_t pipelineCount = 0;
	};

	struct RunManifest
	{
		std::string runId;
		std::string startedAt; // UTC
		BuildInfo   build;
		DeviceInfo  device;
		RunConfig   run;
		SceneSummary scene;
		StartupStats startup;
	};

	// 每帧的 CPU / GPU 时间。单位一律 ns;0 表示“这项没测”。
	struct FrameTimings
	{
		uint64_t frameIndex = 0;
		uint64_t wallIntervalNs = 0; // 相邻两次帧循环开始的间隔
		uint64_t waitFenceNs = 0;
		uint64_t acquireNs = 0;
		uint64_t recordNs = 0;
		uint64_t submitNs = 0;
		uint64_t presentNs = 0;
		uint64_t gpuTotalNs = 0;
		// 分 pass 的 GPU 时间:同一帧内 16 个 GPU 时间戳的差值,单位 ns。
		uint64_t gpuShadowNs = 0;      // 帧首 -> 阴影段结束(剔除 compute + 27 个阴影 pass)
		// 阴影段细分:没走阴影路径(首帧/无实例)或点光不足 4 盏时未写的项记 0。
		uint64_t gpuShadowComputeNs = 0;    // 帧首 -> 阴影剔除 compute 结束
		uint64_t gpuShadowCascadeNs[3] = {}; // 级联 0/1/2 各自耗时(含 transition)
		uint64_t gpuShadowPointNs[4] = {};   // 点光 0..3 各自 6 面的耗时(含 transition)
		uint64_t gpuMainComputeNs = 0; // 阴影段结束 -> 阶段1(视锥+上一帧HZB)或 OFF 路径主剔除结束
		uint64_t gpuMainPrepassNs = 0; // 阶段1 结束 -> 深度预 pass 结束(HZB ON)
		uint64_t gpuHzbBuildNs = 0;    // 深度预 pass 结束 -> HZB build 结束
		uint64_t gpuMainPhase2Ns = 0;  // HZB build 结束 -> 阶段2 收紧剔除结束
		uint64_t gpuMainPassNs = 0;    // 阶段2 结束 -> 主 pass 结束
		uint64_t gpuPostNs = 0;        // 主 pass 结束 -> 帧尾(后处理)

		uint64_t CpuBusyNs() const { return recordNs + submitNs; }
		uint64_t CpuWaitNs() const { return waitFenceNs + acquireNs + presentNs; }
	};

	// CPU 侧的语义计数。由引擎在提交/录制的地方自己数。
	struct FrameCounters
	{
		uint64_t inputItems = 0;
		uint64_t drawnShadow = 0;
		uint64_t drawnMain = 0;
		uint64_t mainDraws = 0;      // 主 pass 静态实例的间接绘制命令数
		uint64_t mainInstances = 0;  // 主 pass 静态实例实际绘制的实例数(GPU 回读,滞后 k_MaxFramesInFlight 帧;前两帧为 0=未回读到)
		uint64_t cullVisible = 0;    // GPU 视锥剔除后可见实例数(同上,异步回读)
		uint64_t cullCulled = 0;     // GPU 视锥剔除的实例数(同上)
		uint64_t hzbEnabled = 0;     // 本帧是否走 HZB 两阶段路径
		uint64_t hzbPhase1Visible = 0; // 阶段1(视锥+上一帧HZB)后名单 A 可见数(异步回读)
		uint64_t hzbPhase1Culled = 0;  // 总实例 - 名单 A
		uint64_t hzbPhase2Culled = 0;  // 名单 A - 最终可见数(本帧 HZB 收紧掉的)
		uint64_t shadowViews = 0;    // 本帧阴影 view 数(3 级联 + 点光数 x 6)
		uint64_t shadowCullVisible = 0; // 阴影每 view 可见实例数之和(实例-view 对,异步回读)
		uint64_t shadowCullCulled = 0;  // 阴影剔除的实例-view 对数(同上)
		uint64_t indexedDraws = 0;
		uint64_t nonIndexedDraws = 0;
		uint64_t skippedNoShadow = 0;
		uint64_t skippedInvalidMesh = 0;
		uint64_t batchCount = 0;
		uint64_t batchDraws = 0;
		uint64_t pipelineBinds = 0;
		uint64_t pipelineSwitches = 0;
		uint64_t descriptorSetBinds = 0;
		uint64_t pushConstantCalls = 0;
		uint64_t barriers = 0;
		uint64_t uploadBytes = 0;
		uint64_t bufferReallocations = 0;
	};

	// GPU 侧计数。现在只是数据槽,查询后端等接进 DrawFrame 时再建。
	struct GpuStats
	{
		bool     valid = false;
		uint64_t inputAssemblyVertices = 0;
		uint64_t inputAssemblyPrimitives = 0;
		uint64_t vertexShaderInvocations = 0;
		uint64_t fragmentShaderInvocations = 0;
		uint64_t computeShaderInvocations = 0;
		uint64_t occlusionSamples = 0;
		uint64_t indirectDrawCount = 0;
	};

	struct FrameRecord
	{
		FrameTimings  timings;
		FrameCounters counters;
		GpuStats      gpu;
		bool          warmup = false;
	};

	struct Distribution
	{
		uint64_t count = 0;
		uint64_t min = 0;
		uint64_t p50 = 0;
		uint64_t p90 = 0;
		uint64_t p95 = 0;
		uint64_t p99 = 0;
		uint64_t max = 0;
		double   mean = 0.0;
		double   stdev = 0.0;
	};

	struct FrameSummary
	{
		uint64_t totalFrames = 0;
		uint64_t warmupFrames = 0;
		uint64_t measuredFrames = 0;
		uint64_t hitchThresholdNs = 0;
		uint64_t hitchCount = 0;
		uint64_t longestNs = 0;
		double   cpuBusyRatio = 0.0;
		std::string percentileMethod = "nearest-rank";

		Distribution wallInterval;
		Distribution waitFence;
		Distribution acquire;
		Distribution record;
		Distribution submit;
		Distribution present;
		Distribution gpuTotal;
	};

	struct ArtifactRef
	{
		std::string kind;
		std::string path;
	};

	struct CaptureRecord
	{
		uint64_t    frame = 0;
		std::string path;
	};

	// 一次测试执行的结果。Session 只负责按行追加,调度归测试运行器。
	struct TestResult
	{
		std::string testId;
		std::string suite;
		std::string status; // passed / failed / skipped / error
		std::string failureReason;
		std::string expected;
		std::string actual;
		double      tolerance = 0.0;
		std::string paramsJson;
		uint64_t    seed = 0;
		std::string startedAt;
		uint64_t    durationNs = 0;
		int         exitCode = 0;
		uint32_t    repeatIndex = 0;
		std::vector<ArtifactRef> artifacts;
		std::vector<std::string> coverageHit;
		std::vector<std::string> coverageMissed;
	};

}
