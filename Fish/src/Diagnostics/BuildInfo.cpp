#include "Diagnostics/BuildInfo.h"

#include "FishBuildInfo.h"

namespace Fish::Diagnostics {

	BuildInfo GetBuildInfo()
	{
		BuildInfo info;
		info.commit = FS_BUILD_GIT_COMMIT;
		info.dirty = FS_BUILD_GIT_DIRTY != 0;
		info.compiler = FS_BUILD_COMPILER;
		info.buildTimestamp = FS_BUILD_TIMESTAMP;

#ifdef FS_DEBUG
		info.config = "Debug";
#else
		info.config = "Release";
#endif

#ifdef DEBUG
		info.validation = true;
#else
		info.validation = false;
#endif

		return info;
	}

}
