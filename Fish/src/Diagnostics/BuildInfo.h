#pragma once
#include "Diagnostics/DiagnosticsTypes.h"

namespace Fish::Diagnostics {

	// 从 CMake configure 时生成的 FishBuildInfo.h 读出来。
	BuildInfo GetBuildInfo();

}
