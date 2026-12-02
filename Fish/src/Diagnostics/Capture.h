#pragma once
#include <cstdint>
#include <mutex>
#include <string>

namespace Fish::Diagnostics {

	// RenderDoc in-app API。RenderDoc 没注入进程时 Initialize 返回 false,
	// 所有调用都是 no-op;不把 RenderDoc 变成运行期硬依赖。
	class Capture
	{
	public:
		static Capture& Get();

		bool Initialize();
		bool IsAvailable() const { return m_available; }

		// 目录不带扩展名;RenderDoc 会拼成 <dir>/capture_frameNNN.rdc。
		void SetCaptureDirectory(const std::string& directory);

		bool BeginFrameCapture();
		bool EndFrameCapture();
		bool TriggerCapture();

		bool IsCapturing() const;
		std::string LastCapturePath() const;
		std::string ApiVersion() const;

	private:
		Capture() = default;

		void*       m_api = nullptr;
		bool        m_initialized = false;
		bool        m_available = false;
		bool        m_capturing = false;
		std::string m_captureDirectory;
		std::string m_lastCapturePath;
		mutable std::mutex m_mutex;
	};

}
