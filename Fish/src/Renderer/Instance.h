#pragma once

#include "Core/macro.h"
#include "Renderer/Mesh.h"
#include "Renderer/Texture.h"
#include "glm/glm.hpp"

#include <vector>

namespace Fish {
	class Shader;

	// 场景里的一个实例。几何由 meshId 指向 mesh 表,这里只放逐实例的数据。
	// shader 这轮表示主 pass 的材质 shader;多 pass 时管线选择要移到 pass 层。
	struct Instance
	{
		MeshId      meshId      = k_InvalidMeshId;
		glm::mat4   transform   = glm::mat4(1.0f);
		glm::vec4   color       = glm::vec4(1.0f);
		uint32_t    textureSlot = 0;   // 图像表槽位
		uint32_t    samplerSlot = 0;   // 采样器表槽位
		// 法线贴图。k_InvalidTextureSlot 表示没有,shader 里跳过采样。
		uint32_t    normalmap_slot       = k_InvalidTextureSlot;
		uint32_t    normalmapSamplerSlot = k_InvalidTextureSlot;
		// 材质参数,主 pass 的 GGX 用。默认是粗糙电介质。
		float       roughness   = 0.5f;
		float       metallic    = 0.0f;
		// 自发光颜色(线性),直接加到 lit.slang 输出上,不受光照/阴影影响。
		glm::vec3   emissive    = glm::vec3(0.0f);
		// false 的实例不进阴影 pass,主 pass 照常画。默认投影;
		// 2D 精灵和只接收的平面要显式标 false。
		bool        castsShadow = true;
		Ref<Shader> shader;
	};

	struct SceneInstance
	{
		std::vector<Instance> instances;
	};
}
