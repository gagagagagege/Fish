#pragma once
#include"RendererAPI.h"
#include"Renderer/Camera.h"
#include"Shader.h"
#include"Texture.h"
#include"Instance.h"
#include"DrawBatch.h"
#include"Light.h"
#include"glm/glm.hpp"

#include <array>
#include <string>
#include <vector>

namespace Fish {
	struct ClusterizedMeshData;

	class Renderer {
	public:
		static void Init(void* nativeWindow);

		static void Shutdown();

		// 只登记指针,VP 在 DrawFrame 里每帧取一次。相机要活得比 DrawFrame 久。
		// 正常情况下每个相机调一次;重复调会追加,id 不会复用。
		static CameraId AddCamera(Camera& camera);

		// 这个 pass 用哪个相机。id 是 AddCamera 的返回值。
		static void SetPassCamera(RenderPass pass, CameraId camera);

		// 方向光跨帧保留:不调就沿用上一次的值,SceneData 里有一份默认光。
		static void SetLight(const Light& light);

		// 点光整份替换,跨帧保留;超过 k_MaxPointLights 的部分截断并警告一次。
		static void SetPointLights(const std::vector<PointLight>& lights);

		// 阴影级联分界:near, split0, split1, far。不调就用 0.1/8/24/60。
		static void SetShadowSplits(const glm::vec4& splits);

		// 曝光,单位 EV(曝光值):线性系数 = 2^ev。不调就用 0 (系数 1)。
		static void SetExposure(float ev);

		static void EndScene();
		// 旧的每帧提交入口,保留给以后的动态/非持久实例;当前静态实例用 SubmitStatic。
		static void Submit(const Instance& instance);
		// 静态实例注册一次:后端算世界 AABB / 法线矩阵后存进注册表。
		static void SubmitStatic(const Instance& instance);
		static size_t GetStaticInstanceCount();

		static void BatchingSubmit(DrawBatch batch);

		static Ref<Shader>       CreateShader(const std::string& name, const std::string& spvPath);

		// 顶点/索引写进后端的大 buffer,返回 mesh 表里的下标。
		// clusters 非空时使用离线烘焙的 cluster/LOD 数据;为空则由后端按 LOD0 现场切簇。
		static MeshId CreateMesh(const MeshVertex* vertices, uint32_t vertexCount,
			const uint32_t* indices, uint32_t indexCount,
			const ClusterizedMeshData* clusters = nullptr);

		// mesh 的局部空间 AABB。后端不知道时返回 false。
		static bool GetMeshBounds(MeshId id, glm::vec3& outMin, glm::vec3& outMax);

		static Ref<VertexBuffer> CreateVertexBuffer(const void* data, size_t size, uint32_t stride);
		static Ref<IndexBuffer>  CreateIndexBuffer(const uint32_t* indices, uint32_t count);

		// generateMipmaps = true 时按图片尺寸生成到 1×1 的整条链。
		// 法线/粗糙度这类数据贴图要传 RGBA8_UNORM,走 sRGB 会被 gamma 解码。
		static Ref<Texture2D>    CreateTexture2D(const std::string& path,
			bool generateMipmaps = false, TextureFormat format = TextureFormat::RGBA8_SRGB);

		static void SetClearColor(const glm::vec4& color);

		static void DrawFrame();

		// 诊断会话的开始。End 不在这里:它要在后端销毁之后跑,由 Application 直接调
		// Diagnostics::Session::End。
		static void BeginDiagnosticsSession(const std::string& sceneName);

		static void NotifyWindowResized();

		// 等 GPU 空转。销毁应用层持有的 GPU 资源之前调,RendererAPI::WaitIdle。
		static void WaitIdle();
		static RendererAPI::API GetAPI() { return RendererAPI::GetAPI(); }
	private:
		struct SceneData
		{
			SceneData()
			{
				PassCameras.fill(k_InvalidCameraId);
			}

			std::vector<Camera*>                    Cameras;
			std::array<CameraId, k_RenderPassCount> PassCameras;
			Light                                   CurrentLight;
			std::vector<PointLight>                 PointLights;
			glm::vec4                               ShadowSplits{ 0.1f, 8.0f, 24.0f, 60.0f };
			float                                   ExposureEV{ 0.0f };
		};

		static SceneData* s_SceneData;

		static RendererAPI* s_RendererAPI;

		static std::vector<Instance> s_DrawQueue;

	};
}