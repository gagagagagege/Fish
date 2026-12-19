#include"fspch.h"
#include"Renderer.h"
#include"Platform/OpenGL/OpenGLRendererAPI.h"
#include"Platform/Vulkan/VulkanRendererAPI.h"
#include"Platform/Vulkan/VulkanContext.h"
#include"Platform/Vulkan/VulkanShader.h"
#include"Platform/Vulkan/VulkanVertexBuffer.h"
#include"Platform/Vulkan/VulkanTexture2D.h"

#include "Diagnostics/Profiler.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

namespace Fish {

	namespace {
		// 同一个 (name, path) 只建一份 shader。
		std::map<std::pair<std::string, std::string>, Ref<Shader>> s_ShaderCache;
	}

	RendererAPI* Renderer::s_RendererAPI = nullptr;

	Renderer::SceneData* Renderer::s_SceneData = new Renderer::SceneData;

	std::vector<Instance> Renderer::s_DrawQueue;

	void Renderer::Init(void* nativeWindow)
	{
		// 整个引擎里唯一知道具体后端的地方
		if (s_RendererAPI == nullptr) {
			switch (RendererAPI::GetAPI()) {
			case RendererAPI::API::OpenGL: s_RendererAPI = new OpenGLRendererAPI; break;
			case RendererAPI::API::Vulkan: s_RendererAPI = new VulkanRendererAPI; break;
			default:
				FS_CORE_ASSERT(false, "Unknown RendererAPI!");
				return;
			}
		}
		s_RendererAPI->Init(nativeWindow);
	}

	void Renderer::Shutdown()
	{
		// 实例表里的 Instance 持有 Ref<Shader>;必须在销毁后端设备之前清掉,
		// 否则 shader 模块会在 vkDestroyDevice 之后才析构。
		if (s_RendererAPI)
			s_RendererAPI->ClearStaticInstances();
		s_DrawQueue.clear();
		s_ShaderCache.clear();

		// 置空是为了让 Init 里那句 != nullptr 判断保持能重进的形状,单进程只会走一次。
		delete s_RendererAPI;
		s_RendererAPI = nullptr;

		delete s_SceneData;
		s_SceneData = nullptr;
	}

	CameraId Renderer::AddCamera(Camera& camera)
	{
		s_SceneData->Cameras.push_back(&camera);
		return static_cast<CameraId>(s_SceneData->Cameras.size() - 1);
	}

	void Renderer::SetPassCamera(RenderPass pass, CameraId camera)
	{
		const size_t index = static_cast<size_t>(pass);
		FS_CORE_ASSERT(index < k_RenderPassCount, "RenderPass 越界");
		if (index < k_RenderPassCount)
			s_SceneData->PassCameras[index] = camera;
	}

	void Renderer::SetLight(const Light& light)
	{
		s_SceneData->CurrentLight = light;
	}

	void Renderer::SetPointLights(const std::vector<PointLight>& lights)
	{
		if (lights.size() > k_MaxPointLights) {
			static bool warned = false;
			if (!warned) {
				FS_CORE_WARN("SetPointLights: 点光数量 {} 超过上限 {},多余的已忽略",
					lights.size(), k_MaxPointLights);
				warned = true;
			}
		}
		const size_t count = lights.size() < k_MaxPointLights
			? lights.size() : static_cast<size_t>(k_MaxPointLights);
		s_SceneData->PointLights.assign(lights.begin(), lights.begin() + count);
	}

	void Renderer::SetShadowSplits(const glm::vec4& splits)
	{
		s_SceneData->ShadowSplits = splits;
	}

	void Renderer::SetExposure(float ev)
	{
		s_SceneData->ExposureEV = ev;
	}

	void Renderer::EndScene()
	{}

	void Renderer::Submit(const Instance& instance)
	{
		s_DrawQueue.push_back(instance);
	}

	void Renderer::SubmitStatic(const Instance& instance)
	{
		FS_CORE_ASSERT(s_RendererAPI, "SubmitStatic 需要已初始化的 RendererAPI");
		if (s_RendererAPI)
			s_RendererAPI->RegisterStaticInstance(instance);
	}

	size_t Renderer::GetStaticInstanceCount()
	{
		return s_RendererAPI ? s_RendererAPI->GetStaticInstanceCount() : 0;
	}

	void Renderer::BatchingSubmit(DrawBatch batch)
	{
		s_RendererAPI->SubmitBatch(batch);
	}

	void Renderer::SetClearColor(const glm::vec4& color)
	{
		s_RendererAPI->SetClearColor(color);
	}

	void Renderer::DrawFrame()
	{
		FS_PROFILE_SCOPE("Renderer::DrawFrame");

		FS_CORE_ASSERT(s_RendererAPI, "RendererAPI 还没初始化");
		// 旧的每帧 Submit 入口保留给以后的动态/非持久实例;当前静态实例走 SubmitStatic。
		FS_CORE_ASSERT(s_DrawQueue.empty(),
			"当前只支持静态实例:每帧 Submit(DrawQueue)尚未接入,静态实例请用 SubmitStatic");
		s_DrawQueue.clear();
		s_RendererAPI->BuildInstanceTable();
		const std::vector<Instance>& items = s_RendererAPI->InstanceTable();

		// 每帧解析一次。存指针而不是存矩阵,所以相机移动、resize 之后这里取到的
		// 都是当前值;拷完这份后端就不再碰 Camera 对象。
		std::vector<glm::mat4> cameraVPs;
		std::vector<glm::vec3> cameraPositions;
		cameraVPs.reserve(s_SceneData->Cameras.size());
		cameraPositions.reserve(s_SceneData->Cameras.size());
		for (const Camera* camera : s_SceneData->Cameras) {
			cameraVPs.push_back(camera->GetViewProjectionMatrix());
			cameraPositions.push_back(camera->GetPosition());
		}

		std::array<ShadowCascadeCamera, 3>   shadowCascades{};
		std::array<std::vector<uint32_t>, 3> shadowLists;

		const CameraId mainCameraId =
			s_SceneData->PassCameras[static_cast<size_t>(RenderPass::Main)];
		if (mainCameraId != k_InvalidCameraId && mainCameraId < s_SceneData->Cameras.size()) {
			const Camera& mainCamera = *s_SceneData->Cameras[mainCameraId];
			shadowCascades = s_RendererAPI->FitShadowCascades(
				mainCamera, s_SceneData->CurrentLight.direction, s_SceneData->ShadowSplits);
			s_RendererAPI->CullShadowCasters(shadowCascades, shadowLists);
		}

		PointShadowFrameData pointShadow;
		const uint32_t pointLightCount = static_cast<uint32_t>(
			std::min(s_SceneData->PointLights.size(), static_cast<size_t>(k_MaxPointLights)));
		for (uint32_t i = 0; i < pointLightCount; ++i) {
			s_RendererAPI->FitPointLightFaces(s_SceneData->PointLights[i],
				pointShadow.faceVPs[i]);
		}
		s_RendererAPI->CullPointShadowCasters(s_SceneData->PointLights,
			pointShadow.casterLists);

		s_RendererAPI->DrawFrame(items, s_SceneData->CurrentLight,
			cameraVPs, cameraPositions, s_SceneData->PassCameras, shadowCascades, shadowLists,
			std::exp2(s_SceneData->ExposureEV), s_SceneData->PointLights, pointShadow);
	}

	void Renderer::BeginDiagnosticsSession(const std::string& sceneName)
	{
		if (s_RendererAPI)
			s_RendererAPI->BeginDiagnosticsSession(sceneName);
	}

	void Renderer::NotifyWindowResized()
	{
		s_RendererAPI->NotifyWindowResized();
	}

	void Renderer::WaitIdle()
	{
		if (s_RendererAPI) {
			s_RendererAPI->WaitIdle();
		}
	}

	Ref<Shader> Renderer::CreateShader(const std::string& name, const std::string& spvPath)
	{
		const std::pair<std::string, std::string> key{ name, spvPath };
		if (const auto it = s_ShaderCache.find(key); it != s_ShaderCache.end())
			return it->second;

		auto* vulkan = dynamic_cast<VulkanRendererAPI*>(s_RendererAPI);
		FS_CORE_ASSERT(vulkan, "CreateShader 需要 Vulkan 后端");
		if (!vulkan)
			return nullptr;

		Ref<Shader> shader = std::make_shared<VulkanShader>(vulkan->m_DeviceContext.get(),
			vulkan->m_DescriptorAllocator, name, spvPath);
		s_ShaderCache.emplace(key, shader);
		return shader;
	}

	MeshId Renderer::CreateMesh(const MeshVertex* vertices, uint32_t vertexCount,
		const uint32_t* indices, uint32_t indexCount)
	{
		auto* vulkan = dynamic_cast<VulkanRendererAPI*>(s_RendererAPI);
		FS_CORE_ASSERT(vulkan, "CreateMesh 需要 Vulkan 后端");
		if (!vulkan)
			return k_InvalidMeshId;

		return vulkan->CreateMesh(vertices, vertexCount, indices, indexCount);
	}

	bool Renderer::GetMeshBounds(MeshId id, glm::vec3& outMin, glm::vec3& outMax)
	{
		return s_RendererAPI != nullptr
			&& s_RendererAPI->GetMeshBounds(id, outMin, outMax);
	}

	Ref<VertexBuffer> Renderer::CreateVertexBuffer(const void* data, size_t size, uint32_t stride)
	{
		auto* vulkan = dynamic_cast<VulkanRendererAPI*>(s_RendererAPI);
		FS_CORE_ASSERT(vulkan, "CreateVertexBuffer 需要 Vulkan 后端");
		if (!vulkan)
			return nullptr;

		return std::make_shared<VulkanVertexBuffer>(vulkan->m_DeviceContext.get(),
			vulkan->m_TransientPool, data, size, stride);
	}

	Ref<IndexBuffer> Renderer::CreateIndexBuffer(const uint32_t* indices, uint32_t count)
	{
		auto* vulkan = dynamic_cast<VulkanRendererAPI*>(s_RendererAPI);
		FS_CORE_ASSERT(vulkan, "CreateIndexBuffer 需要 Vulkan 后端");
		if (!vulkan)
			return nullptr;

		return std::make_shared<VulkanIndexBuffer>(vulkan->m_DeviceContext.get(),
			vulkan->m_TransientPool, indices, count);
	}

	Ref<Texture2D> Renderer::CreateTexture2D(const std::string& path,
		bool generateMipmaps, TextureFormat format)
	{
		auto* vulkan = dynamic_cast<VulkanRendererAPI*>(s_RendererAPI);
		FS_CORE_ASSERT(vulkan, "CreateTexture2D 需要 Vulkan 后端");
		if (!vulkan)
			return nullptr;

		// 后端指针要传进去 —— 贴图析构时由它把槽位收回去。
		auto texture = std::make_shared<VulkanTexture2D>(vulkan->m_DeviceContext.get(),
			vulkan->m_TransientPool, vulkan, path, generateMipmaps, format);

		// 槽位由后端发号,应用层不管 —— 也就没有"槽位撞了"和"登记得太晚"两种错。
		const VulkanRendererAPI::BindlessTextureIndices indices =
			vulkan->RegisterTexture(texture->getTexture());
		texture->SetBindlessIndices(indices.image, indices.sampler);

		return texture;
	}
}
