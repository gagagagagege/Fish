#include "Diagnostics/CoveragePoints.h"

namespace Fish::Diagnostics::CoveragePoints {

	CoveragePoint ImportObj{ "import.obj" };
	CoveragePoint ImportGltf{ "import.gltf" };
	CoveragePoint ImportMissingUv{ "import.missing_uv" };
	CoveragePoint ImportSkinningSkipped{ "import.skinning_skipped" };
	CoveragePoint ImportMeshDedup{ "import.mesh_dedup" };

	CoveragePoint BufferGrow{ "buffer.grow" };
	CoveragePoint BufferDeferredDestroy{ "buffer.deferred_destroy" };
	CoveragePoint ImageMipUpload{ "image.mip_upload" };
	CoveragePoint ImageTransitionLayout{ "image.transition_layout" };

	CoveragePoint ShadowLayerGt1{ "shadow.layer_gt_1" };
	CoveragePoint RenderIndexed{ "render.indexed" };
	CoveragePoint RenderNonIndexed{ "render.non_indexed" };
	CoveragePoint RenderBatchPath{ "render.batch_path" };
	CoveragePoint RenderMeshPath{ "render.mesh_path" };

	CoveragePoint GpuPipelineStatsUnavailable{ "gpu.pipeline_stats_unavailable" };
	CoveragePoint GpuOcclusionQuery{ "gpu.occlusion_query" };

	CoveragePoint SwapchainRecreate{ "swapchain.recreate" };
	CoveragePoint SwapchainRecreateDeferred{ "swapchain.recreate_deferred" };
	CoveragePoint PresentOutOfDate{ "present.out_of_date" };
	CoveragePoint PresentSuboptimal{ "present.suboptimal" };

	CoveragePoint WindowMinimized{ "window.minimized" };
	CoveragePoint WindowRestored{ "window.restored" };
	CoveragePoint ResolvePassVpFallback{ "resolve_pass_vp.fallback" };
	CoveragePoint CameraPerspectiveInput{ "camera.perspective_input" };

	void EnsureCoveragePointsRegistered()
	{
		// 对象本身在静态初始化时已经登记;这里只需要引用它们,
		// 让链接器把这个 TU 拉进来。
		(void)ImportObj;
		(void)ImportGltf;
		(void)ImportMissingUv;
		(void)ImportSkinningSkipped;
		(void)ImportMeshDedup;
		(void)BufferGrow;
		(void)BufferDeferredDestroy;
		(void)ImageMipUpload;
		(void)ImageTransitionLayout;
		(void)ShadowLayerGt1;
		(void)RenderIndexed;
		(void)RenderNonIndexed;
		(void)RenderBatchPath;
		(void)RenderMeshPath;
		(void)GpuPipelineStatsUnavailable;
		(void)GpuOcclusionQuery;
		(void)SwapchainRecreate;
		(void)SwapchainRecreateDeferred;
		(void)PresentOutOfDate;
		(void)PresentSuboptimal;
		(void)WindowMinimized;
		(void)WindowRestored;
		(void)ResolvePassVpFallback;
		(void)CameraPerspectiveInput;
	}

}
