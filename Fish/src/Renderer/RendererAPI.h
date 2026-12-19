#pragma once
#include"glm/glm.hpp"
#include "VertexArray.h"
#include "Instance.h"
#include "InstanceRegistry.h"
#include "DrawBatch.h"
#include "Light.h"
#include "Camera.h"
#include "ShadowCascadeCamera.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Fish {
	// 一帧里要录几条 pass。Main 是交换链那条,Shadow 是深度-only 那条。
	enum class RenderPass : uint32_t
	{
		Main   = 0,
		Shadow = 1,
		Count  = 2
	};

	inline constexpr size_t k_RenderPassCount = static_cast<size_t>(RenderPass::Count);

	// 每个点光 cube 阴影的 6 个面。
	inline constexpr uint32_t k_PointShadowFaceCount = 6;

	// 点光 cube 阴影每帧的 CPU 侧数据:每盏 6 个面 VP + 该灯的投影实例列表。
	struct PointShadowFrameData
	{
		std::array<std::array<glm::mat4, k_PointShadowFaceCount>, k_MaxPointLights> faceVPs{};
		std::array<std::vector<uint32_t>, k_MaxPointLights> casterLists;
	};

	// AddCamera 返回的下标,也是 cameraVPs 的下标。
	using CameraId = uint32_t;
	inline constexpr CameraId k_InvalidCameraId = ~0u;

	class RendererAPI
	{
	public:
		enum class API {
			None = 0, OpenGL = 1, Vulkan = 2
		};

		// 必须有,而且必须有 virtual。Renderer 存的是指向派生类的 RendererAPI*,
		// 非虚析构下 delete 只跑基类那一层 —— 2026-09-23 实测:去掉 virtual 后
		// 派生类析构不执行、整套 vk::raii 不销毁,而进程照样 exit=0、验证层 0 输出。
		virtual ~RendererAPI() = default;

		// 用 void* 而不是 GLFWwindow* 是为了不把 GLFW 头带进 Renderer/RendererAPI
		virtual void Init(void* nativeWindow) = 0;

		// 原来叫 setViewport 且收四个参数。Vulkan 侧 viewport 是录制时按交换链 extent 设的,
		// 一个参数都用不上,所以改成纯通知。
		virtual void NotifyWindowResized() {}

		virtual void SetClearColor(const glm::vec4& color) = 0;

		// 等 GPU 空转。销毁应用层持有的 GPU 资源之前必须调 —— 最后一帧的命令
		// 缓冲还引用着顶点缓冲和贴图,不等它们用完就销毁,验证层会报
		// VUID-vkDestroyBuffer-buffer-00922 / VUID-vkDestroySampler-sampler-01082。
		//
		// 放在 RendererAPI 上而不是让 Application 直接碰 device:那是后端细节,
		// Application 不该知道是 Vulkan。空实现给待删的 OpenGLRendererAPI 用。
		virtual void WaitIdle() {}

		// mesh 的局部空间 AABB。剔除在基类里做,但 mesh 表在后端 —— 由后端覆盖。
		// 返回 false 时剔除按"可见"处理。
		virtual bool GetMeshBounds(MeshId id, glm::vec3& outMin, glm::vec3& outMax) const
		{
			(void)id;
			(void)outMin;
			(void)outMax;
			return false;
		}

		// mesh 表里的 mesh 数量。注册表构建分桶时按它分配 meshBase/meshTotal。
		virtual uint32_t GetMeshCount() const { return 0; }

		// 静态实例注册:查 GetMeshBounds 算世界 AABB(失败用保守包围盒)和法线矩阵,
		// 存进注册表。构建表之后再调会抛 std::runtime_error。
		void RegisterStaticInstance(const Instance& instance);

		// 按 meshId 稳定分桶,生成构建表(meshBase/meshTotal/并行数组)。幂等。
		void BuildInstanceTable();

		// 构建表里的实例数组(分桶后的渲染顺序),画帧前必须先 BuildInstanceTable。
		const std::vector<Instance>& InstanceTable() const { return m_InstanceRegistry.instances(); }

		// 构建表其余字段(normalMatrices / meshBase / meshTotal / built)的只读访问。
		const InstanceRegistry& Registry() const { return m_InstanceRegistry; }

		size_t GetStaticInstanceCount() const { return m_InstanceRegistry.size(); }

		// 在销毁后端设备之前清空注册表/构建表(实例里持有 Ref<Shader>)。
		void ClearStaticInstances() { m_InstanceRegistry.Clear(); }

		// 分界是 near/split0/split1/far 四个值。分辨率在这条路线里写死 2048/1024/512。
		// 放在基类是因为它只依赖 Camera 和数学,和后端无关。
		std::array<ShadowCascadeCamera, 3> FitShadowCascades(
			const Camera& mainCamera, const glm::vec3& lightDirection, const glm::vec4& splits) const;

		// 每个投影实例的 AABB 对三档光锥，输出三份实例下标列表。
		// 下标指向构建表(InstanceTable())。
		void CullShadowCasters(
			const std::array<ShadowCascadeCamera, 3>& cascades,
			std::array<std::vector<uint32_t>, 3>& outLists) const;

		// 点光 cube 的 6 个面 VP(90° 透视,near=0.1,far=radius,GL cube 朝向约定)。
		void FitPointLightFaces(const PointLight& light,
			std::array<glm::mat4, k_PointShadowFaceCount>& outFaces) const;

		// 每盏点光按球-AABB 剔除投影实例。下标指向构建表。
		void CullPointShadowCasters(
			const std::vector<PointLight>& pointLights,
			std::array<std::vector<uint32_t>, k_MaxPointLights>& outLists) const;

		// 一帧的全部:acquire -> 录 -> submit -> present。Clear() 没有单独的调用 ——
		// 动态渲染下清屏是 beginRendering 的 clearValue,用 SetClearColor 的值。
		//
		// items 是各 layer 这一帧 Submit 攒下的,每项自带 shader / 缓冲 / 贴图 /
		// 颜色 / 变换。相机不在 item 上:每个 pass 用 passCameras 查到的相机,
		// 所以同一份 items 会被录进多条 pass。
		//
		// cameraVPs 的下标是 CameraId;passCameras 是 pass → CameraId。
		// 都是每帧由 Renderer 从 Camera* 数组解析出来的值。
		//
		// light 是全局方向光,跨帧保留;它不是 Instance 的属性,所以走参数而不是塞进 items。
		//
		// shadowCascades / shadowLists 是每帧拟合和剔除的结果，后端据此录三个阴影 pass。
		//
		// 非纯虚是为了待删的 OpenGLRendererAPI 还能实例化。
		virtual void DrawFrame(const std::vector<Instance>& items, const Light& light,
			const std::vector<glm::mat4>& cameraVPs,
			const std::vector<glm::vec3>& cameraPositions,
			const std::array<CameraId, k_RenderPassCount>& passCameras,
			const std::array<ShadowCascadeCamera, 3>& shadowCascades,
			const std::array<std::vector<uint32_t>, 3>& shadowLists,
			float exposure,
			const std::vector<PointLight>& pointLights,
			const PointShadowFrameData& pointShadow)
		{
			(void)items;
			(void)light;
			(void)cameraVPs;
			(void)cameraPositions;
			(void)passCameras;
			(void)shadowCascades;
			(void)shadowLists;
			(void)exposure;
			(void)pointLights;
			(void)pointShadow;
		}

		// 诊断采集。空实现给待删的 OpenGLRendererAPI 用 —— 它没有设备/交换链的概念。
		virtual void BeginDiagnosticsSession(const std::string& sceneName) { (void)sceneName; }

		// 批处理那条路的提交口。和 Submit 一样只入队 —— 攒进后端持有的某个批里,
		// 真正的绘制在 DrawFrame 的批处理段。非纯虚,理由同 DrawFrame:
		// 待删的 OpenGLRendererAPI 还得能实例化。
		virtual void SubmitBatch(const DrawBatch& batch)
		{
			(void)batch;
		}

		// 老的立即绘制接口。Submit 改成只入队之后引擎里没有调用者了,
		// 只剩 OpenGL 侧那个 override —— 等 Platform/OpenGL/ 整批下线时一起删。
		// 空实现而不是纯虚,理由同 Shader::Bind。
		virtual void DrawIndexed(const Ref<VertexArray>& vertexArray) {}

		static const API GetAPI() { return s_API; }
	private:
		static API s_API;

		InstanceRegistry m_InstanceRegistry;
	};
}


