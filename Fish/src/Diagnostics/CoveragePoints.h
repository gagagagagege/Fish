#pragma once
#include "Diagnostics/Coverage.h"

// 覆盖点清单。新增一条路径时,这里和 CoveragePoints.cpp 各加一行。
// 点的 ID 是写进结果文件的稳定名字,改名字等于让历史数据断掉。
namespace Fish::Diagnostics::CoveragePoints {

	extern CoveragePoint ImportObj;
	extern CoveragePoint ImportGltf;
	extern CoveragePoint ImportMissingUv;
	extern CoveragePoint ImportSkinningSkipped;
	extern CoveragePoint ImportMeshDedup;

	extern CoveragePoint BufferGrow;
	extern CoveragePoint BufferDeferredDestroy;
	extern CoveragePoint ImageMipUpload;
	extern CoveragePoint ImageTransitionLayout;

	extern CoveragePoint ShadowLayerGt1;
	extern CoveragePoint RenderIndexed;
	extern CoveragePoint RenderNonIndexed;
	extern CoveragePoint RenderBatchPath;
	extern CoveragePoint RenderMeshPath;

	extern CoveragePoint GpuPipelineStatsUnavailable;
	extern CoveragePoint GpuOcclusionQuery;

	extern CoveragePoint SwapchainRecreate;
	extern CoveragePoint SwapchainRecreateDeferred;
	extern CoveragePoint PresentOutOfDate;
	extern CoveragePoint PresentSuboptimal;

	extern CoveragePoint WindowMinimized;
	extern CoveragePoint WindowRestored;
	extern CoveragePoint ResolvePassVpFallback;
	extern CoveragePoint CameraPerspectiveInput;

	// Session 调一次。静态库只链接被引用到的目标文件,调用这个函数
	// 才能保证 CoveragePoints.cpp 连同它的全局对象一起进来。
	void EnsureCoveragePointsRegistered();

}
