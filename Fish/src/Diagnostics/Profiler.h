#pragma once
#include <cstdint>
#include <cstring>

// CPU profiling 的统一入口。Tracy 没编进来时全部退化成 no-op,
// 调用点不需要 #ifdef。
#if defined(TRACY_ENABLE)
#include <tracy/Tracy.hpp>

#define FS_PROFILE_SCOPE(name) ZoneScopedN(name)
#define FS_PROFILE_FUNCTION() ZoneScoped
#define FS_PROFILE_FRAME() FrameMark
#define FS_PROFILE_PLOT(name, value) TracyPlot(name, value)
// 用带长度的版本:TracyMessageL 只存指针,临时 std::string::c_str() 会悬空。
#define FS_PROFILE_MESSAGE(text) TracyMessage(text, std::strlen(text))
#else
#define FS_PROFILE_SCOPE(name) ((void)0)
#define FS_PROFILE_FUNCTION() ((void)0)
#define FS_PROFILE_FRAME() ((void)0)
#define FS_PROFILE_PLOT(name, value) ((void)0)
#define FS_PROFILE_MESSAGE(text) ((void)0)
#endif

namespace Fish::Diagnostics {

	// 给诊断层自己用的运行时入口:名字/值可以来自变量,
	// 不像 FS_PROFILE_SCOPE 那样要求静态字符串。
	bool ProfilerCompiledIn();
	void ProfilePlot(const char* name, int64_t value);
	void ProfilePlot(const char* name, double value);
	void ProfileMessage(const char* text);
	void ProfileFrameMark();

}
