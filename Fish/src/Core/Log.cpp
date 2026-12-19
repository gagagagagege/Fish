#include"fspch.h"
#include "Log.h"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif
namespace Fish {
	std::shared_ptr<spdlog::logger> Log::s_CoreLogger;
	std::shared_ptr<spdlog::logger> Log::s_ClientLogger;
	void Log::Init(){
		// 日志按 UTF-8 输出(/utf-8);Windows 控制台默认 GBK(代码页 936),
		// 不切到 UTF-8 中文会显示成乱码。
#ifdef _WIN32
		SetConsoleOutputCP(CP_UTF8);
#endif
		spdlog::set_pattern("%^[%T] %n:%v%$");
		s_CoreLogger = spdlog::stdout_color_mt("Fish");
		s_CoreLogger->set_level(spdlog::level::trace);
		
		s_ClientLogger = spdlog::stdout_color_mt("Playground");
		s_ClientLogger->set_level(spdlog::level::trace);
	}
	Log::Log() {

	}
	Log::~Log() {

	}
}