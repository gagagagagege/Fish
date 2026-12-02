#pragma once
#include "Diagnostics/DiagnosticsTypes.h"
#include "Diagnostics/FrameStats.h"
#include "Diagnostics/MemoryTracker.h"

#include <cstdint>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace Fish::Diagnostics {

	struct SessionConfig
	{
		std::string outputRoot = "out/diagnostics";
		bool        writeFrameCsv = true;
		uint64_t    hitchThresholdNs = 0; // 0 时用 manifest.run.hitchThresholdNs
	};

	// 一次运行的采集会话。Start/End 显式调用;
	// 没有 Begin 时所有采集 API 都退化成 no-op,不写文件。
	//
	// Begin 不重置 ValidationLog / LifecycleLog / CoverageRegistry:
	// 设备创建期的消息和覆盖点可能发生在 Begin 之前。一个进程跑多个用例时,
	// 用例之间由测试运行器显式 Reset。
	class Session
	{
	public:
		static Session& Get();

		bool Begin(const RunManifest& manifest, const SessionConfig& config = {});
		void End();

		bool Active() const { return m_active; }
		const std::string& RunId() const { return m_manifest.runId; }
		const std::string& OutputDir() const { return m_outputDir; }
		const std::string& ArtifactsDir() const { return m_artifactsDir; }
		const RunManifest& Manifest() const { return m_manifest; }

		void BeginFrame(uint64_t frameIndex);
		FrameCounters& Counters() { return m_counters; }
		bool EndFrame(const FrameTimings& timings, const GpuStats& gpu = GpuStats{});

		void WriteTestResult(const TestResult& result);
		std::string ArtifactPath(std::string_view fileName) const;

		// 下一次 BeginFrame 开始抓帧,EndFrame 结束并记进 captures.json。
		// RenderDoc 没注入时返回 false,不会留一个永远等不到的请求。
		bool RequestCapture();
		bool CaptureAvailable();
		const std::string& LastCapturePath() const { return m_lastCapturePath; }
		const std::vector<CaptureRecord>& Captures() const { return m_captures; }

		// 管线、shader 的创建发生在 Begin 前后都可能(后端在 Init 里就建了阴影 shader)。
		// 所以 startup 统计是累加的:Begin 只把 manifest 里的值并进来,不覆盖已记下的。
		StartupStats& MutableStartupStats() { return m_startup; }
		void SetStartupStats(const StartupStats& stats) { m_startup = stats; }

		// 场景规模要等所有 layer 挂载、资源导入完才知道,而 manifest 在 Begin 时就写了。
		// 这里只改内存里的 manifest,End 时重写 manifest.json。
		void SetSceneSummary(const SceneSummary& scene) { m_manifest.scene = scene; }

	private:
		Session() = default;

		RunManifest  m_manifest;
		SessionConfig m_config;
		std::string  m_outputDir;
		std::string  m_artifactsDir;

		std::ofstream m_framesCsv;
		std::ofstream m_testsJsonl;
		FrameSeries   m_frames;
		FrameCounters m_counters;
		MemorySnapshot m_memoryBegin;
		StartupStats  m_startup;
		std::vector<CaptureRecord> m_captures;
		std::string   m_lastCapturePath;
		bool          m_captureRequested = false;
		bool          m_captureActive = false;

		uint64_t m_currentFrame = 0;
		uint64_t m_flushCounter = 0;
		bool     m_inFrame = false;
		bool     m_active = false;
		bool     m_sampleCapReached = false;
	};

}
