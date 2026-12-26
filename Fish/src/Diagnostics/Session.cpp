#include "Diagnostics/Session.h"

#include "Diagnostics/BuildInfo.h"
#include "Diagnostics/Capture.h"
#include "Diagnostics/Coverage.h"
#include "Diagnostics/CoveragePoints.h"
#include "Diagnostics/JsonWriter.h"
#include "Diagnostics/LifecycleLog.h"
#include "Diagnostics/Profiler.h"
#include "Diagnostics/ValidationLog.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace Fish::Diagnostics {
	namespace {
		std::string UtcNow()
		{
			const std::time_t now = std::chrono::system_clock::to_time_t(
				std::chrono::system_clock::now());
			std::tm utc{};
			gmtime_s(&utc, &now);

			char buffer[32]{};
			std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &utc);
			return buffer;
		}

		std::string MakeRunId()
		{
			const std::time_t now = std::chrono::system_clock::to_time_t(
				std::chrono::system_clock::now());
			std::tm utc{};
			gmtime_s(&utc, &now);

			char timestamp[32]{};
			std::strftime(timestamp, sizeof(timestamp), "%Y%m%d-%H%M%S", &utc);

			std::random_device random;
			char suffix[8]{};
			std::snprintf(suffix, sizeof(suffix), "%04x", random() & 0xffffu);
			return std::string(timestamp) + "-" + suffix;
		}

		bool WriteTextFile(const std::filesystem::path& path, const std::string& text)
		{
			std::ofstream out(path, std::ios::binary | std::ios::trunc);
			if (!out)
				return false;
			out.write(text.data(), static_cast<std::streamsize>(text.size()));
			return static_cast<bool>(out);
		}

		void WriteCsvField(std::ostream& out, const std::string& value)
		{
			bool needsQuotes = false;
			for (char c : value) {
				if (c == ',' || c == '"' || c == '\n' || c == '\r') {
					needsQuotes = true;
					break;
				}
			}
			if (!needsQuotes) {
				out << value;
				return;
			}

			out << '"';
			for (char c : value) {
				if (c == '"')
					out << "\"\"";
				else
					out << c;
			}
			out << '"';
		}

		void WriteCsvRow(std::ofstream& out, const std::vector<std::string>& fields)
		{
			for (size_t i = 0; i < fields.size(); ++i) {
				if (i > 0)
					out << ',';
				WriteCsvField(out, fields[i]);
			}
			out << '\n';
		}

		void WriteFrameHeader(std::ofstream& out)
		{
			WriteCsvRow(out, {
				"frame", "warmup", "wall_ns", "wait_fence_ns", "acquire_ns", "record_ns",
				"submit_ns", "present_ns", "gpu_total_ns",
				"gpu_shadow_ns", "gpu_main_compute_ns", "gpu_main_prepass_ns",
				"gpu_hzb_build_ns", "gpu_main_phase2_ns", "gpu_main_pass_ns", "gpu_post_ns",
				"input_items", "drawn_shadow", "drawn_main", "main_draws", "main_instances",
				"cull_visible", "cull_culled",
				"hzb_enabled", "hzb_phase1_visible", "hzb_phase1_culled", "hzb_phase2_culled",
				"shadow_views", "shadow_cull_visible", "shadow_cull_culled",
				"indexed_draws", "non_indexed_draws",
				"skipped_no_shadow", "skipped_invalid_mesh", "batch_count", "batch_draws",
				"pipeline_binds", "pipeline_switches", "descriptor_binds", "push_constants",
				"barriers", "upload_bytes", "buffer_reallocations",
				"gpu_valid", "input_vertices", "input_primitives", "vs_invocations",
				"fs_invocations", "cs_invocations", "occlusion_samples", "indirect_draw_count",
				"gpu_shadow_compute_ns", "gpu_shadow_cascade0_ns", "gpu_shadow_cascade1_ns",
				"gpu_shadow_cascade2_ns", "gpu_shadow_point0_ns", "gpu_shadow_point1_ns",
				"gpu_shadow_point2_ns", "gpu_shadow_point3_ns" });
		}

		void WriteFrameRow(std::ofstream& out, const FrameRecord& frame)
		{
			const FrameTimings& t = frame.timings;
			const FrameCounters& c = frame.counters;
			const GpuStats& g = frame.gpu;

			WriteCsvRow(out, {
				std::to_string(t.frameIndex),
				frame.warmup ? "1" : "0",
				std::to_string(t.wallIntervalNs),
				std::to_string(t.waitFenceNs),
				std::to_string(t.acquireNs),
				std::to_string(t.recordNs),
				std::to_string(t.submitNs),
				std::to_string(t.presentNs),
				std::to_string(t.gpuTotalNs),
				std::to_string(t.gpuShadowNs),
				std::to_string(t.gpuMainComputeNs),
				std::to_string(t.gpuMainPrepassNs),
				std::to_string(t.gpuHzbBuildNs),
				std::to_string(t.gpuMainPhase2Ns),
				std::to_string(t.gpuMainPassNs),
				std::to_string(t.gpuPostNs),
				std::to_string(c.inputItems),
				std::to_string(c.drawnShadow),
				std::to_string(c.drawnMain),
				std::to_string(c.mainDraws),
				std::to_string(c.mainInstances),
				std::to_string(c.cullVisible),
				std::to_string(c.cullCulled),
				std::to_string(c.hzbEnabled),
				std::to_string(c.hzbPhase1Visible),
				std::to_string(c.hzbPhase1Culled),
				std::to_string(c.hzbPhase2Culled),
				std::to_string(c.shadowViews),
				std::to_string(c.shadowCullVisible),
				std::to_string(c.shadowCullCulled),
				std::to_string(c.indexedDraws),
				std::to_string(c.nonIndexedDraws),
				std::to_string(c.skippedNoShadow),
				std::to_string(c.skippedInvalidMesh),
				std::to_string(c.batchCount),
				std::to_string(c.batchDraws),
				std::to_string(c.pipelineBinds),
				std::to_string(c.pipelineSwitches),
				std::to_string(c.descriptorSetBinds),
				std::to_string(c.pushConstantCalls),
				std::to_string(c.barriers),
				std::to_string(c.uploadBytes),
				std::to_string(c.bufferReallocations),
				g.valid ? "1" : "0",
				std::to_string(g.inputAssemblyVertices),
				std::to_string(g.inputAssemblyPrimitives),
				std::to_string(g.vertexShaderInvocations),
				std::to_string(g.fragmentShaderInvocations),
				std::to_string(g.computeShaderInvocations),
				std::to_string(g.occlusionSamples),
				std::to_string(g.indirectDrawCount),
				std::to_string(t.gpuShadowComputeNs),
				std::to_string(t.gpuShadowCascadeNs[0]),
				std::to_string(t.gpuShadowCascadeNs[1]),
				std::to_string(t.gpuShadowCascadeNs[2]),
				std::to_string(t.gpuShadowPointNs[0]),
				std::to_string(t.gpuShadowPointNs[1]),
				std::to_string(t.gpuShadowPointNs[2]),
				std::to_string(t.gpuShadowPointNs[3]) });
		}

		void WriteBuildInfo(JsonWriter& writer, const BuildInfo& build)
		{
			writer.BeginObject();
			writer.Key("commit"); writer.String(build.commit);
			writer.Key("dirty"); writer.Bool(build.dirty);
			writer.Key("config"); writer.String(build.config);
			writer.Key("compiler"); writer.String(build.compiler);
			writer.Key("validation"); writer.Bool(build.validation);
			writer.Key("buildTimestamp"); writer.String(build.buildTimestamp);
			writer.EndObject();
		}

		void WriteDeviceInfo(JsonWriter& writer, const DeviceInfo& device)
		{
			writer.BeginObject();
			writer.Key("name"); writer.String(device.name);
			writer.Key("vendorId"); writer.Uint(device.vendorId);
			writer.Key("deviceId"); writer.Uint(device.deviceId);
			writer.Key("driverVersion"); writer.String(device.driverVersion);
			writer.Key("driverId"); writer.Uint(device.driverId);
			writer.Key("apiVersion"); writer.String(device.apiVersion);
			writer.Key("timestampPeriod"); writer.Double(device.timestampPeriod);
			writer.Key("timestampValidBits"); writer.Uint(device.timestampValidBits);
			writer.Key("queueFamilyIndex"); writer.Uint(device.queueFamilyIndex);
			writer.Key("queueCount"); writer.Uint(device.queueCount);
			writer.EndObject();
		}

		void WriteRunConfig(JsonWriter& writer, const RunConfig& run)
		{
			writer.BeginObject();
			writer.Key("scene"); writer.String(run.scene);
			writer.Key("testId"); writer.String(run.testId);
			writer.Key("width"); writer.Uint(run.width);
			writer.Key("height"); writer.Uint(run.height);
			writer.Key("presentMode"); writer.String(run.presentMode);
			writer.Key("swapchainFormat"); writer.String(run.swapchainFormat);
			writer.Key("colorSpace"); writer.String(run.colorSpace);
			writer.Key("warmupFrames"); writer.Uint(run.warmupFrames);
			writer.Key("sampleFrames"); writer.Uint(run.sampleFrames);
			writer.Key("repeats"); writer.Uint(run.repeats);
			writer.Key("hitchThresholdNs"); writer.Uint(run.hitchThresholdNs);
			writer.Key("percentileMethod"); writer.String(run.percentileMethod);
			writer.EndObject();
		}

		void WriteSceneSummary(JsonWriter& writer, const SceneSummary& scene)
		{
			writer.BeginObject();
			writer.Key("cameraCount"); writer.Uint(scene.cameraCount);
			writer.Key("instanceCount"); writer.Uint(scene.instanceCount);
			writer.Key("meshCount"); writer.Uint(scene.meshCount);
			writer.Key("vertexCount"); writer.Uint(scene.vertexCount);
			writer.Key("indexCount"); writer.Uint(scene.indexCount);
			writer.Key("triangleCount"); writer.Uint(scene.triangleCount);
			writer.Key("hasCameraVP"); writer.Bool(scene.hasCameraVP);
			writer.Key("cameraVP");
			writer.BeginArray();
			for (double value : scene.cameraVP)
				writer.Double(value);
			writer.EndArray();
			writer.EndObject();
		}

		void WriteStartupStats(JsonWriter& writer, const StartupStats& startup)
		{
			writer.BeginObject();
			writer.Key("pipelineCacheHits"); writer.Uint(startup.pipelineCacheHits);
			writer.Key("pipelineCacheMisses"); writer.Uint(startup.pipelineCacheMisses);
			writer.Key("pipelineCreateNs"); writer.Uint(startup.pipelineCreateNs);
			writer.Key("shaderLoadNs"); writer.Uint(startup.shaderLoadNs);
			writer.Key("pipelineCount"); writer.Uint(startup.pipelineCount);
			writer.EndObject();
		}

		void WriteManifest(JsonWriter& writer, const RunManifest& manifest)
		{
			writer.BeginObject();
			writer.Key("runId"); writer.String(manifest.runId);
			writer.Key("startedAt"); writer.String(manifest.startedAt);
			writer.Key("build"); WriteBuildInfo(writer, manifest.build);
			writer.Key("device"); WriteDeviceInfo(writer, manifest.device);
			writer.Key("run"); WriteRunConfig(writer, manifest.run);
			writer.Key("scene"); WriteSceneSummary(writer, manifest.scene);
			writer.Key("startup"); WriteStartupStats(writer, manifest.startup);
			writer.EndObject();
		}

		void WriteDistribution(JsonWriter& writer, const Distribution& distribution)
		{
			writer.BeginObject();
			writer.Key("count"); writer.Uint(distribution.count);
			writer.Key("min"); writer.Uint(distribution.min);
			writer.Key("p50"); writer.Uint(distribution.p50);
			writer.Key("p90"); writer.Uint(distribution.p90);
			writer.Key("p95"); writer.Uint(distribution.p95);
			writer.Key("p99"); writer.Uint(distribution.p99);
			writer.Key("max"); writer.Uint(distribution.max);
			writer.Key("mean"); writer.Double(distribution.mean);
			writer.Key("stdev"); writer.Double(distribution.stdev);
			writer.EndObject();
		}

		void WriteSummary(JsonWriter& writer, const RunManifest& manifest,
			const FrameSummary& summary, const std::string& endedAt)
		{
			writer.BeginObject();
			writer.Key("runId"); writer.String(manifest.runId);
			writer.Key("startedAt"); writer.String(manifest.startedAt);
			writer.Key("endedAt"); writer.String(endedAt);
			writer.Key("totalFrames"); writer.Uint(summary.totalFrames);
			writer.Key("warmupFrames"); writer.Uint(summary.warmupFrames);
			writer.Key("measuredFrames"); writer.Uint(summary.measuredFrames);
			writer.Key("hitchThresholdNs"); writer.Uint(summary.hitchThresholdNs);
			writer.Key("hitchCount"); writer.Uint(summary.hitchCount);
			writer.Key("longestNs"); writer.Uint(summary.longestNs);
			writer.Key("cpuBusyRatio"); writer.Double(summary.cpuBusyRatio);
			writer.Key("percentileMethod"); writer.String(summary.percentileMethod);

			writer.Key("distributions");
			writer.BeginObject();
			writer.Key("wallInterval"); WriteDistribution(writer, summary.wallInterval);
			writer.Key("waitFence"); WriteDistribution(writer, summary.waitFence);
			writer.Key("acquire"); WriteDistribution(writer, summary.acquire);
			writer.Key("record"); WriteDistribution(writer, summary.record);
			writer.Key("submit"); WriteDistribution(writer, summary.submit);
			writer.Key("present"); WriteDistribution(writer, summary.present);
			writer.Key("gpuTotal"); WriteDistribution(writer, summary.gpuTotal);
			writer.EndObject();

			writer.EndObject();
		}

		void WriteMemorySnapshot(JsonWriter& writer, const MemorySnapshot& snapshot)
		{
			writer.BeginObject();
			writer.Key("currentBytes"); writer.Uint(snapshot.currentBytes);
			writer.Key("peakBytes"); writer.Uint(snapshot.peakBytes);
			writer.Key("allocations"); writer.Uint(snapshot.allocations);
			writer.Key("frees"); writer.Uint(snapshot.frees);
			writer.Key("pendingDestroyBytes"); writer.Uint(snapshot.pendingDestroyBytes);
			writer.Key("descriptorPoolUsed"); writer.Uint(snapshot.descriptorPoolUsed);
			writer.Key("descriptorPoolCapacity"); writer.Uint(snapshot.descriptorPoolCapacity);
			writer.Key("uboRingHighWaterBytes"); writer.Uint(snapshot.uboRingHighWaterBytes);

			writer.Key("currentByKind");
			writer.BeginObject();
			for (size_t i = 0; i < snapshot.currentByKind.size(); ++i)
				writer.Key(MemoryKindName(static_cast<MemoryKind>(i))), writer.Uint(snapshot.currentByKind[i]);
			writer.EndObject();

			writer.Key("peakByKind");
			writer.BeginObject();
			for (size_t i = 0; i < snapshot.peakByKind.size(); ++i)
				writer.Key(MemoryKindName(static_cast<MemoryKind>(i))), writer.Uint(snapshot.peakByKind[i]);
			writer.EndObject();

			writer.Key("currentByMemoryType");
			writer.BeginObject();
			for (const auto& [memoryType, bytes] : snapshot.currentByMemoryType) {
				writer.Key(std::to_string(memoryType));
				writer.Uint(bytes);
			}
			writer.EndObject();

			writer.EndObject();
		}

		void WriteMemory(JsonWriter& writer, const MemorySnapshot& begin, const MemorySnapshot& end)
		{
			writer.BeginObject();
			writer.Key("begin"); WriteMemorySnapshot(writer, begin);
			writer.Key("end"); WriteMemorySnapshot(writer, end);
			writer.EndObject();
		}

		void WriteCoverage(JsonWriter& writer)
		{
			const std::vector<CoveragePoint*> points = CoverageRegistry::Get().Snapshot();
			uint64_t exercised = 0;
			for (const CoveragePoint* point : points) {
				if (point->Hits() > 0)
					exercised++;
			}

			writer.BeginObject();
			writer.Key("totalPoints"); writer.Uint(static_cast<uint64_t>(points.size()));
			writer.Key("exercisedPoints"); writer.Uint(exercised);
			writer.Key("points");
			writer.BeginArray();
			for (const CoveragePoint* point : points) {
				writer.BeginObject();
				writer.Key("id"); writer.String(point->Id());
				writer.Key("hits"); writer.Uint(point->Hits());
				writer.Key("exercised"); writer.Bool(point->Hits() > 0);
				writer.EndObject();
			}
			writer.EndArray();
			writer.EndObject();
		}

		void WriteValidation(JsonWriter& writer)
		{
			const auto counts = ValidationLog::Get().CountsBySeverity();
			const std::vector<ValidationRecord> records = ValidationLog::Get().Snapshot();

			uint64_t total = 0;
			for (uint64_t count : counts)
				total += count;

			writer.BeginObject();
			writer.Key("totalMessages"); writer.Uint(total);
			writer.Key("counts");
			writer.BeginObject();
			for (size_t i = 0; i < counts.size(); ++i) {
				writer.Key(ValidationSeverityName(static_cast<ValidationSeverity>(i)));
				writer.Uint(counts[i]);
			}
			writer.EndObject();

			writer.Key("entries");
			writer.BeginArray();
			for (const ValidationRecord& record : records) {
				writer.BeginObject();
				writer.Key("idName"); writer.String(record.idName);
				writer.Key("idNumber"); writer.Int(record.idNumber);
				writer.Key("severity"); writer.String(ValidationSeverityName(record.severity));
				writer.Key("count"); writer.Uint(record.count);
				writer.Key("firstFrame"); writer.Uint(record.firstFrame);
				writer.Key("firstMessage"); writer.String(record.firstMessage);
				writer.EndObject();
			}
			writer.EndArray();
			writer.EndObject();
		}

		void WriteCaptures(JsonWriter& writer, const std::vector<CaptureRecord>& captures)
		{
			writer.BeginObject();
			writer.Key("count"); writer.Uint(static_cast<uint64_t>(captures.size()));
			writer.Key("captures");
			writer.BeginArray();
			for (const CaptureRecord& capture : captures) {
				writer.BeginObject();
				writer.Key("frame"); writer.Uint(capture.frame);
				writer.Key("path"); writer.String(capture.path);
				writer.EndObject();
			}
			writer.EndArray();
			writer.EndObject();
		}

		void WriteEvents(JsonWriter& writer)
		{
			const std::vector<LifecycleEvent> events = LifecycleLog::Get().Snapshot();
			writer.BeginObject();
			writer.Key("count"); writer.Uint(static_cast<uint64_t>(events.size()));
			writer.Key("events");
			writer.BeginArray();
			for (const LifecycleEvent& event : events) {
				writer.BeginObject();
				writer.Key("frame"); writer.Uint(event.frame);
				writer.Key("kind"); writer.String(event.kind);
				writer.Key("detail"); writer.String(event.detail);
				writer.EndObject();
			}
			writer.EndArray();
			writer.EndObject();
		}

		void WriteStringArray(JsonWriter& writer, const std::vector<std::string>& values)
		{
			writer.BeginArray();
			for (const std::string& value : values)
				writer.String(value);
			writer.EndArray();
		}

		void WriteTestResultJson(JsonWriter& writer, const TestResult& result, const std::string& runId)
		{
			writer.BeginObject();
			writer.Key("runId"); writer.String(runId);
			writer.Key("testId"); writer.String(result.testId);
			writer.Key("suite"); writer.String(result.suite);
			writer.Key("status"); writer.String(result.status);
			writer.Key("failureReason"); writer.String(result.failureReason);
			writer.Key("expected"); writer.String(result.expected);
			writer.Key("actual"); writer.String(result.actual);
			writer.Key("tolerance"); writer.Double(result.tolerance);
			writer.Key("params");
			if (result.paramsJson.empty())
				writer.Null();
			else
				writer.Raw(result.paramsJson);
			writer.Key("seed"); writer.Uint(result.seed);
			writer.Key("startedAt"); writer.String(result.startedAt);
			writer.Key("durationNs"); writer.Uint(result.durationNs);
			writer.Key("exitCode"); writer.Int(result.exitCode);
			writer.Key("repeatIndex"); writer.Uint(result.repeatIndex);

			writer.Key("artifacts");
			writer.BeginArray();
			for (const ArtifactRef& artifact : result.artifacts) {
				writer.BeginObject();
				writer.Key("kind"); writer.String(artifact.kind);
				writer.Key("path"); writer.String(artifact.path);
				writer.EndObject();
			}
			writer.EndArray();

			writer.Key("coverage");
			writer.BeginObject();
			writer.Key("hit"); WriteStringArray(writer, result.coverageHit);
			writer.Key("missed"); WriteStringArray(writer, result.coverageMissed);
			writer.EndObject();

			writer.EndObject();
		}
	}

	Session& Session::Get()
	{
		static Session session;
		return session;
	}

	bool Session::Begin(const RunManifest& manifest, const SessionConfig& config)
	{
		if (m_active)
			return false;

		CoveragePoints::EnsureCoveragePointsRegistered();

		m_manifest = manifest;
		if (m_manifest.build.commit.empty())
			m_manifest.build = GetBuildInfo();
		if (m_manifest.startedAt.empty())
			m_manifest.startedAt = UtcNow();
		if (m_manifest.runId.empty())
			m_manifest.runId = MakeRunId();

		m_config = config;
		if (m_config.hitchThresholdNs == 0)
			m_config.hitchThresholdNs = m_manifest.run.hitchThresholdNs;

		const std::filesystem::path root(m_config.outputRoot);
		const std::filesystem::path outputDir = root / m_manifest.runId;
		const std::filesystem::path artifactsDir = outputDir / "artifacts";

		std::error_code error;
		std::filesystem::create_directories(artifactsDir, error);
		if (error) {
			std::cerr << "diagnostics: failed to create " << artifactsDir.string()
				<< ": " << error.message() << '\n';
			return false;
		}

		m_outputDir = outputDir.string();
		m_artifactsDir = artifactsDir.string();

		JsonWriter manifestWriter;
		WriteManifest(manifestWriter, m_manifest);
		if (!WriteTextFile(outputDir / "manifest.json", manifestWriter.Take())) {
			std::cerr << "diagnostics: failed to write manifest.json\n";
			return false;
		}

		if (m_config.writeFrameCsv) {
			m_framesCsv.open(outputDir / "frames.csv", std::ios::out | std::ios::trunc);
			if (!m_framesCsv) {
				std::cerr << "diagnostics: failed to open frames.csv\n";
				return false;
			}
			WriteFrameHeader(m_framesCsv);
		}

		m_testsJsonl.open(outputDir / "tests.jsonl", std::ios::out | std::ios::trunc);
		if (!m_testsJsonl) {
			std::cerr << "diagnostics: failed to open tests.jsonl\n";
			m_framesCsv.close();
			return false;
		}

		m_frames.Clear();
		m_counters = FrameCounters{};
		// 不覆盖:后端的 shader 可能在 Begin 之前就建好了。
		m_startup.pipelineCacheHits   += m_manifest.startup.pipelineCacheHits;
		m_startup.pipelineCacheMisses += m_manifest.startup.pipelineCacheMisses;
		m_startup.pipelineCreateNs    += m_manifest.startup.pipelineCreateNs;
		m_startup.shaderLoadNs        += m_manifest.startup.shaderLoadNs;
		m_startup.pipelineCount       += m_manifest.startup.pipelineCount;
		m_currentFrame = 0;
		m_flushCounter = 0;
		m_inFrame = false;
		m_sampleCapReached = false;
		m_captures.clear();
		m_lastCapturePath.clear();
		m_captureRequested = false;
		m_captureActive = false;

		Capture::Get().Initialize();
		Capture::Get().SetCaptureDirectory(m_artifactsDir);

		m_memoryBegin = MemoryTracker::Get().Snapshot();
		m_active = true;
		LifecycleLog::Get().OnEvent("session.begin", m_manifest.run.scene);
		ProfileMessage("diagnostics: session begin");
		return true;
	}

	void Session::End()
	{
		if (!m_active)
			return;

		// 正常路径 EndFrame 已经收尾;这里只兜住"抓帧中途关会话"的情况,
		// 避免 RenderDoc 的抓帧状态跨到下一次运行。
		if (m_captureActive) {
			if (Capture::Get().EndFrameCapture()) {
				m_lastCapturePath = Capture::Get().LastCapturePath();
				m_captures.push_back(CaptureRecord{ .frame = m_currentFrame, .path = m_lastCapturePath });
			}
			m_captureActive = false;
		}
		m_captureRequested = false;

		if (m_framesCsv.is_open())
			m_framesCsv.flush();

		LifecycleLog::Get().OnEvent("session.end", "");
		ProfileMessage("diagnostics: session end");

		// manifest 在 Begin 时写过一份(崩溃时也有身份可查)。场景规模和启动统计
		// 是后来填的,这里用最终值重写一次。
		m_manifest.startup = m_startup;
		{
			JsonWriter manifestWriter;
			WriteManifest(manifestWriter, m_manifest);
			WriteTextFile(std::filesystem::path(m_outputDir) / "manifest.json", manifestWriter.Take());
		}

		const FrameSummary summary = m_frames.Summarize(m_config.hitchThresholdNs);
		{
			JsonWriter writer;
			WriteSummary(writer, m_manifest, summary, UtcNow());
			WriteTextFile(std::filesystem::path(m_outputDir) / "summary.json", writer.Take());
		}
		{
			JsonWriter writer;
			WriteMemory(writer, m_memoryBegin, MemoryTracker::Get().Snapshot());
			WriteTextFile(std::filesystem::path(m_outputDir) / "memory.json", writer.Take());
		}
		{
			JsonWriter writer;
			WriteCoverage(writer);
			WriteTextFile(std::filesystem::path(m_outputDir) / "coverage.json", writer.Take());
		}
		{
			JsonWriter writer;
			WriteValidation(writer);
			WriteTextFile(std::filesystem::path(m_outputDir) / "validation.json", writer.Take());
		}
		{
			JsonWriter writer;
			WriteStartupStats(writer, m_startup);
			WriteTextFile(std::filesystem::path(m_outputDir) / "startup.json", writer.Take());
		}
		{
			JsonWriter writer;
			WriteEvents(writer);
			WriteTextFile(std::filesystem::path(m_outputDir) / "events.json", writer.Take());
		}
		{
			JsonWriter writer;
			WriteCaptures(writer, m_captures);
			WriteTextFile(std::filesystem::path(m_outputDir) / "captures.json", writer.Take());
		}

		m_framesCsv.close();
		m_testsJsonl.close();
		m_inFrame = false;
		m_captureRequested = false;
		m_captureActive = false;
		m_active = false;
	}

	void Session::BeginFrame(uint64_t frameIndex)
	{
		if (!m_active)
			return;

		m_currentFrame = frameIndex;
		m_counters = FrameCounters{};
		m_inFrame = true;
		ValidationLog::Get().SetCurrentFrame(frameIndex);
		LifecycleLog::Get().SetCurrentFrame(frameIndex);

		if (m_captureRequested) {
			m_captureActive = Capture::Get().BeginFrameCapture();
			if (m_captureActive) {
				ProfileMessage("RenderDoc: capture begin");
			}
			else {
				LifecycleLog::Get().OnEvent("capture.unavailable", "RenderDoc");
			}
			m_captureRequested = false;
		}
	}

	bool Session::EndFrame(const FrameTimings& timings, const GpuStats& gpu)
	{
		if (!m_active || !m_inFrame)
			return false;

		// 采样上限:原始样本在内存里留全量,跑几十分钟的采集会撑爆。
		// 到了上限就停止记录;渲染继续,summary 只统计已经记下的部分。
		if (m_manifest.run.sampleFrames > 0 &&
			m_currentFrame >= m_manifest.run.warmupFrames + m_manifest.run.sampleFrames) {
			if (!m_sampleCapReached) {
				m_sampleCapReached = true;
				LifecycleLog::Get().OnEvent("diagnostics.sample_cap",
					std::to_string(m_manifest.run.sampleFrames) + " frames");
			}
			m_inFrame = false;
			return false;
		}

		FrameRecord record;
		record.timings = timings;
		record.timings.frameIndex = m_currentFrame;
		record.counters = m_counters;
		record.gpu = gpu;
		record.warmup = m_currentFrame < m_manifest.run.warmupFrames;

		m_frames.Add(record);
		if (m_framesCsv.is_open()) {
			WriteFrameRow(m_framesCsv, record);
			if (++m_flushCounter % 60 == 0)
				m_framesCsv.flush();
		}

		if (m_captureActive) {
			const bool captured = Capture::Get().EndFrameCapture();
			if (captured) {
				m_lastCapturePath = Capture::Get().LastCapturePath();
				m_captures.push_back(CaptureRecord{ .frame = m_currentFrame, .path = m_lastCapturePath });
				LifecycleLog::Get().OnEvent("capture.end", m_lastCapturePath);
				ProfileMessage("RenderDoc: capture end");
			}
			else {
				LifecycleLog::Get().OnEvent("capture.failed", "RenderDoc");
			}
			m_captureActive = false;
		}

		// 诊断层的字段直接进 Tracy 的 plot,不再由调用方手工喂一遍。
		ProfilePlot("Frame/WallNs", static_cast<int64_t>(record.timings.wallIntervalNs));
		ProfilePlot("Frame/WaitFenceNs", static_cast<int64_t>(record.timings.waitFenceNs));
		ProfilePlot("Frame/AcquireNs", static_cast<int64_t>(record.timings.acquireNs));
		ProfilePlot("Frame/RecordNs", static_cast<int64_t>(record.timings.recordNs));
		ProfilePlot("Frame/SubmitNs", static_cast<int64_t>(record.timings.submitNs));
		ProfilePlot("Frame/PresentNs", static_cast<int64_t>(record.timings.presentNs));
		ProfilePlot("Frame/GpuTotalNs", static_cast<int64_t>(record.timings.gpuTotalNs));
		ProfilePlot("Frame/GpuShadowNs", static_cast<int64_t>(record.timings.gpuShadowNs));
		ProfilePlot("Frame/GpuShadowComputeNs", static_cast<int64_t>(record.timings.gpuShadowComputeNs));
		ProfilePlot("Frame/GpuShadowCascade0Ns", static_cast<int64_t>(record.timings.gpuShadowCascadeNs[0]));
		ProfilePlot("Frame/GpuShadowCascade1Ns", static_cast<int64_t>(record.timings.gpuShadowCascadeNs[1]));
		ProfilePlot("Frame/GpuShadowCascade2Ns", static_cast<int64_t>(record.timings.gpuShadowCascadeNs[2]));
		ProfilePlot("Frame/GpuShadowPoint0Ns", static_cast<int64_t>(record.timings.gpuShadowPointNs[0]));
		ProfilePlot("Frame/GpuShadowPoint1Ns", static_cast<int64_t>(record.timings.gpuShadowPointNs[1]));
		ProfilePlot("Frame/GpuShadowPoint2Ns", static_cast<int64_t>(record.timings.gpuShadowPointNs[2]));
		ProfilePlot("Frame/GpuShadowPoint3Ns", static_cast<int64_t>(record.timings.gpuShadowPointNs[3]));
		ProfilePlot("Frame/GpuMainComputeNs", static_cast<int64_t>(record.timings.gpuMainComputeNs));
		ProfilePlot("Frame/GpuMainPassNs", static_cast<int64_t>(record.timings.gpuMainPassNs));
		ProfilePlot("Frame/GpuPostNs", static_cast<int64_t>(record.timings.gpuPostNs));
		ProfilePlot("Frame/CpuBusyRatio", record.timings.wallIntervalNs > 0
			? static_cast<double>(record.timings.CpuBusyNs()) / static_cast<double>(record.timings.wallIntervalNs)
			: 0.0);

		ProfilePlot("Draw/InputItems", static_cast<int64_t>(record.counters.inputItems));
		ProfilePlot("Draw/Shadow", static_cast<int64_t>(record.counters.drawnShadow));
		ProfilePlot("Draw/Main", static_cast<int64_t>(record.counters.drawnMain));
		ProfilePlot("Draw/MainDraws", static_cast<int64_t>(record.counters.mainDraws));
		ProfilePlot("Draw/MainInstances", static_cast<int64_t>(record.counters.mainInstances));
		ProfilePlot("Draw/CullVisible", static_cast<int64_t>(record.counters.cullVisible));
		ProfilePlot("Draw/CullCulled", static_cast<int64_t>(record.counters.cullCulled));
		ProfilePlot("Draw/ShadowViews", static_cast<int64_t>(record.counters.shadowViews));
		ProfilePlot("Draw/ShadowCullVisible", static_cast<int64_t>(record.counters.shadowCullVisible));
		ProfilePlot("Draw/ShadowCullCulled", static_cast<int64_t>(record.counters.shadowCullCulled));
		ProfilePlot("Draw/PipelineSwitches", static_cast<int64_t>(record.counters.pipelineSwitches));
		ProfilePlot("Draw/UploadBytes", static_cast<int64_t>(record.counters.uploadBytes));
		ProfileFrameMark();

		m_inFrame = false;
		return true;
	}

	void Session::WriteTestResult(const TestResult& result)
	{
		if (!m_active || !m_testsJsonl.is_open())
			return;

		JsonWriter writer;
		writer.SetPretty(false);
		WriteTestResultJson(writer, result, m_manifest.runId);
		m_testsJsonl << writer.Take() << '\n';
		m_testsJsonl.flush();
	}

	bool Session::RequestCapture()
	{
		if (!m_active)
			return false;
		if (!Capture::Get().IsAvailable())
			return false;
		if (m_captureActive)
			return false;

		m_captureRequested = true;
		return true;
	}

	bool Session::CaptureAvailable()
	{
		if (!Capture::Get().IsAvailable())
			Capture::Get().Initialize();
		return Capture::Get().IsAvailable();
	}

	std::string Session::ArtifactPath(std::string_view fileName) const
	{
		if (m_artifactsDir.empty())
			return std::string(fileName);
		return (std::filesystem::path(m_artifactsDir) / std::string(fileName)).string();
	}

}
