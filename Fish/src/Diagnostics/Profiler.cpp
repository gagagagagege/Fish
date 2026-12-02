#include "Diagnostics/Profiler.h"

#if defined(TRACY_ENABLE)
#include <tracy/Tracy.hpp>
#endif

namespace Fish::Diagnostics {

	bool ProfilerCompiledIn()
	{
#if defined(TRACY_ENABLE)
		return true;
#else
		return false;
#endif
	}

	void ProfilePlot(const char* name, int64_t value)
	{
#if defined(TRACY_ENABLE)
		if (name != nullptr)
			TracyPlot(name, value);
#else
		(void)name;
		(void)value;
#endif
	}

	void ProfilePlot(const char* name, double value)
	{
#if defined(TRACY_ENABLE)
		if (name != nullptr)
			TracyPlot(name, value);
#else
		(void)name;
		(void)value;
#endif
	}

	void ProfileMessage(const char* text)
	{
#if defined(TRACY_ENABLE)
		// TracyMessageL 存的是指针;这里可能是临时 string 的 c_str(),必须用
		// 带长度的 TracyMessage 让它当场拷贝。
		if (text != nullptr)
			TracyMessage(text, std::strlen(text));
#else
		(void)text;
#endif
	}

	void ProfileFrameMark()
	{
#if defined(TRACY_ENABLE)
		FrameMark;
#endif
	}

}
