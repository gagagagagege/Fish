// 诊断采集层的自检,不是测试运行器。
// 它只验证:Session 能落盘、帧统计/覆盖/验证/内存/图像 diff 的数据能串起来。
// 运行目录必须是仓库根,输出在 out/diagnostics-smoke/。
#include "Diagnostics/Diagnostics.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <thread>

namespace {

	int g_failures = 0;

	void Check(bool condition, const char* message)
	{
		if (!condition) {
			std::cerr << "FAIL: " << message << '\n';
			g_failures++;
		}
	}

	bool FileExistsAndNonEmpty(const std::filesystem::path& path)
	{
		std::error_code error;
		const auto size = std::filesystem::file_size(path, error);
		return !error && size > 0;
	}

	std::string ReadFile(const std::filesystem::path& path)
	{
		std::ifstream in(path, std::ios::binary);
		return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	}

}

int main()
{
	using namespace Fish::Diagnostics;

	RunManifest manifest;
	manifest.runId = "smoke";
	manifest.run.scene = "diagnostics-smoke";
	manifest.run.width = 320;
	manifest.run.height = 180;
	manifest.run.presentMode = "MAILBOX";
	manifest.run.warmupFrames = 1;
	manifest.run.sampleFrames = 3;
	manifest.run.hitchThresholdNs = 33'000'000;
	manifest.device.name = "smoke-device";
	manifest.device.timestampPeriod = 1.0;
	manifest.device.timestampValidBits = 64;
	manifest.scene.cameraCount = 2;
	manifest.scene.instanceCount = 4;
	manifest.scene.meshCount = 4;
	manifest.scene.triangleCount = 36;
	manifest.scene.hasCameraVP = true;
	for (size_t i = 0; i < manifest.scene.cameraVP.size(); ++i)
		manifest.scene.cameraVP[i] = static_cast<double>(i);
	manifest.startup.pipelineCacheHits = 3;
	manifest.startup.pipelineCacheMisses = 1;
	manifest.startup.pipelineCount = 4;
	manifest.startup.pipelineCreateNs = 2'000'000;

	SessionConfig config;
	config.outputRoot = "out/diagnostics-smoke";

	Session& session = Session::Get();
	Check(session.Begin(manifest, config), "Session::Begin");
	Check(session.Active(), "session active after Begin");
	session.SetStartupStats(manifest.startup);

	std::cout << "Tracy compiled in: " << (ProfilerCompiledIn() ? "yes" : "no") << '\n';
	std::cout << "RenderDoc capture: "
		<< (session.CaptureAvailable() ? "available" : "not injected") << '\n';

	// RenderDoc 没注入时返回 false;这里只验证调用不崩,不要求本机装了 RenderDoc。
	(void)session.RequestCapture();

	// 验证 Tracy 时用:tracy-capture 先监听,再让这个进程在 Session 活跃期间多停一会儿。
	if (const char* wait = std::getenv("FS_DIAG_SMOKE_WAIT_MS")) {
		const int milliseconds = std::atoi(wait);
		if (milliseconds > 0)
			std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
	}

	const uint64_t frameWalls[4] = { 16'000'000, 16'000'000, 40'000'000, 16'000'000 };
	FS_PROFILE_SCOPE("smoke.frames");
	for (uint64_t frame = 0; frame < 4; ++frame) {
		session.BeginFrame(frame);
		FrameCounters& counters = session.Counters();
		counters.inputItems = 4;
		counters.drawnMain = 4;
		counters.indexedDraws = 4;
		counters.batchCount = 1;
		counters.pipelineBinds = 2;
		counters.pipelineSwitches = 1;
		counters.descriptorSetBinds = 2;
		counters.pushConstantCalls = 3;
		counters.barriers = 5;
		counters.uploadBytes = 4096;

		FrameTimings timings;
		timings.wallIntervalNs = frameWalls[frame];
		timings.waitFenceNs = 1'000'000;
		timings.acquireNs = 2'000'000;
		timings.recordNs = 3'000'000;
		timings.submitNs = 1'000'000;
		timings.presentNs = 500'000;
		timings.gpuTotalNs = 10'000'000;

		GpuStats gpu;
		gpu.valid = true;
		gpu.inputAssemblyVertices = 36;
		gpu.inputAssemblyPrimitives = 12;
		gpu.vertexShaderInvocations = 36;
		gpu.fragmentShaderInvocations = 1000;

		Check(session.EndFrame(timings, gpu), "Session::EndFrame");
	}

	CoveragePoints::ImportGltf.Hit(3);
	CoveragePoints::RenderIndexed.Hit(10);

	LifecycleLog::Get().SetCurrentFrame(2);
	LifecycleLog::Get().OnEvent("window.resize", "320x180");
	LifecycleLog::Get().OnEvent("swapchain.recreate", "2 images");

	ValidationLog::Get().SetCurrentFrame(2);
	ValidationLog::Get().OnMessage(ValidationSeverity::Error, "VUID-test-00001", 1, "first error");
	ValidationLog::Get().OnMessage(ValidationSeverity::Error, "VUID-test-00001", 1, "second error");
	ValidationLog::Get().OnMessage(ValidationSeverity::Warning, "VUID-test-00002", 2, "a warning");

	MemoryTracker::Get().OnAllocate(1000, MemoryKind::Buffer, 0);
	MemoryTracker::Get().OnAllocate(2000, MemoryKind::Image, 1);
	MemoryTracker::Get().OnFree(1000, MemoryKind::Buffer, 0);

	TestResult result;
	result.testId = "smoke-session";
	result.suite = "diagnostics";
	result.status = "passed";
	result.expected = "files exist";
	result.actual = "files exist";
	result.paramsJson = "{\"frameCount\":4}";
	result.coverageHit = { "import.gltf", "render.indexed" };

	const std::string bmpPath = session.ArtifactPath("actual.bmp");
	const uint8_t referencePixels[2 * 2 * 3] = {
		0, 0, 0, 0, 0, 0,
		0, 0, 0, 0, 0, 0 };
	const uint8_t actualPixels[2 * 2 * 3] = {
		255, 0, 0, 0, 0, 0,
		0, 0, 0, 0, 0, 0 };
	const ImageBuffer reference{ referencePixels, 2, 2, 3 };
	const ImageBuffer actual{ actualPixels, 2, 2, 3 };

	const ImageDiffResult diff = CompareImages(reference, actual, 0);
	Check(!diff.dimensionMismatch, "image dimensions match");
	Check(diff.diffPixels == 1, "one pixel differs");
	Check(diff.maxChannelDelta == 255, "max channel delta is 255");
	Check(diff.hash != 0, "actual image hash is non-zero");

	std::string bmpError;
	Check(WriteBmp(actual, bmpPath, &bmpError), "WriteBmp");
	if (!bmpError.empty())
		std::cerr << "bmp error: " << bmpError << '\n';

	result.artifacts.push_back({ "screenshot", bmpPath });
	session.WriteTestResult(result);

	session.End();
	Check(!session.Active(), "session inactive after End");

	const std::filesystem::path outputDir = std::filesystem::path(config.outputRoot) / "smoke";
	Check(FileExistsAndNonEmpty(outputDir / "manifest.json"), "manifest.json");
	Check(FileExistsAndNonEmpty(outputDir / "frames.csv"), "frames.csv");
	Check(FileExistsAndNonEmpty(outputDir / "summary.json"), "summary.json");
	Check(FileExistsAndNonEmpty(outputDir / "memory.json"), "memory.json");
	Check(FileExistsAndNonEmpty(outputDir / "coverage.json"), "coverage.json");
	Check(FileExistsAndNonEmpty(outputDir / "validation.json"), "validation.json");
	Check(FileExistsAndNonEmpty(outputDir / "startup.json"), "startup.json");
	Check(FileExistsAndNonEmpty(outputDir / "events.json"), "events.json");
	Check(FileExistsAndNonEmpty(outputDir / "captures.json"), "captures.json");
	Check(FileExistsAndNonEmpty(outputDir / "tests.jsonl"), "tests.jsonl");
	Check(FileExistsAndNonEmpty(bmpPath), "artifact bmp");

	const std::string summary = ReadFile(outputDir / "summary.json");
	Check(summary.find("\"hitchCount\": 1") != std::string::npos, "summary hitchCount is 1");
	Check(summary.find("\"measuredFrames\": 3") != std::string::npos, "summary measured frames is 3");
	Check(summary.find("\"cpuBusyRatio\"") != std::string::npos, "summary has cpuBusyRatio");

	const std::string frames = ReadFile(outputDir / "frames.csv");
	Check(frames.find("wall_ns") != std::string::npos, "frames.csv header");
	Check(frames.find("16000000") != std::string::npos, "frames.csv has sample data");

	const std::string coverage = ReadFile(outputDir / "coverage.json");
	Check(coverage.find("import.gltf") != std::string::npos, "coverage has import.gltf");
	Check(coverage.find("\"exercised\": false") != std::string::npos, "coverage has unexercised point");

	const std::string validation = ReadFile(outputDir / "validation.json");
	Check(validation.find("VUID-test-00001") != std::string::npos, "validation has VUID");
	Check(validation.find("\"count\": 2") != std::string::npos, "validation VUID count is 2");

	const std::string events = ReadFile(outputDir / "events.json");
	Check(events.find("window.resize") != std::string::npos, "events has resize");
	Check(events.find("session.begin") != std::string::npos, "events has session.begin");

	const std::string manifestText = ReadFile(outputDir / "manifest.json");
	Check(manifestText.find("\"pipelineCacheHits\": 3") != std::string::npos, "manifest startup stats");

	const std::string startup = ReadFile(outputDir / "startup.json");
	Check(startup.find("\"pipelineCacheHits\": 3") != std::string::npos, "startup.json stats");

	if (g_failures == 0) {
		std::cout << "diagnostics smoke test passed: " << outputDir.string() << '\n';
		return 0;
	}

	std::cerr << "diagnostics smoke test failed: " << g_failures << " check(s)\n";
	return 1;
}
