#include "Diagnostics/Capture.h"

#include "renderdoc_app.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <cstring>

namespace Fish::Diagnostics {
	namespace {
		using RenderDocApi = RENDERDOC_API_1_5_0;

		RenderDocApi* AsApi(void* api)
		{
			return static_cast<RenderDocApi*>(api);
		}
	}

	Capture& Capture::Get()
	{
		static Capture capture;
		return capture;
	}

	bool Capture::Initialize()
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_initialized)
			return m_available;

		m_initialized = true;

#ifdef _WIN32
		// 只认已经注入的 RenderDoc。手动 LoadLibrary 一个同名 DLL 不会把
		// Vulkan layer 插进去,反而会让 IsAvailable 报假阳性。
		HMODULE module = GetModuleHandleA("renderdoc.dll");
		if (module == nullptr)
			return false;

		const auto getApi = reinterpret_cast<pRENDERDOC_GetAPI>(
			GetProcAddress(module, "RENDERDOC_GetAPI"));
		if (getApi == nullptr)
			return false;

		RenderDocApi* api = nullptr;
		if (getApi(eRENDERDOC_API_Version_1_5_0, reinterpret_cast<void**>(&api)) == 0
			|| api == nullptr)
			return false;

		m_api = api;
		m_available = true;

		if (!m_captureDirectory.empty())
			api->SetCaptureFilePathTemplate((m_captureDirectory + "/capture").c_str());

		return true;
#else
		return false;
#endif
	}

	void Capture::SetCaptureDirectory(const std::string& directory)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_captureDirectory = directory;
		if (m_available)
			AsApi(m_api)->SetCaptureFilePathTemplate((m_captureDirectory + "/capture").c_str());
	}

	bool Capture::BeginFrameCapture()
	{
		if (!Initialize())
			return false;

		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_capturing)
			return false;

		AsApi(m_api)->StartFrameCapture(nullptr, nullptr);
		m_capturing = true;
		return true;
	}

	bool Capture::EndFrameCapture()
	{
		if (!Initialize())
			return false;

		std::lock_guard<std::mutex> lock(m_mutex);
		if (!m_capturing)
			return false;

		RenderDocApi* api = AsApi(m_api);
		const uint32_t ok = api->EndFrameCapture(nullptr, nullptr);
		m_capturing = false;
		if (ok == 0)
			return false;

		const uint32_t count = api->GetNumCaptures();
		if (count == 0)
			return true;

		uint32_t length = 0;
		if (api->GetCapture(count - 1, nullptr, &length, nullptr) == 0 || length == 0)
			return true;

		std::string path(length, '\0');
		if (api->GetCapture(count - 1, path.data(), &length, nullptr) != 0)
			m_lastCapturePath = path.c_str();

		return true;
	}

	bool Capture::TriggerCapture()
	{
		if (!Initialize())
			return false;

		std::lock_guard<std::mutex> lock(m_mutex);
		AsApi(m_api)->TriggerCapture();
		return true;
	}

	bool Capture::IsCapturing() const
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		return m_capturing;
	}

	std::string Capture::LastCapturePath() const
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		return m_lastCapturePath;
	}

	std::string Capture::ApiVersion() const
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (!m_available)
			return {};

		int major = 0;
		int minor = 0;
		int patch = 0;
		AsApi(m_api)->GetAPIVersion(&major, &minor, &patch);
		return std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(patch);
	}

}
