#pragma once

#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan_raii.hpp>

#include "Renderer/Shader.h"
#include "VulkanReflection.h"

#include <string>

namespace Fish {
	class VulkanContext;
	class DescriptorAllocator;

	class VulkanShader : public Shader
	{
	public:
		VulkanShader(VulkanContext* context, DescriptorAllocator& descriptorAllocator,
			const std::string& name, const std::string& path);

		const std::string& GetName() const override { return m_name; }

		vk::ShaderModule            module() const { return *m_module; }
		std::string_view            vertexEntry() const { return m_vertexEntry; }
		std::string_view            fragmentEntry() const { return m_fragmentEntry; }
		const ReflectedVertexInput& vertexInput() const { return m_vertexInput; }
		bool                        isCompute() const { return m_isCompute; }
		std::string_view            computeEntry() const { return m_computeEntry; }
		bool                        isMesh() const { return m_isMesh; }
		std::string_view            meshEntry() const { return m_meshEntry; }
		bool                        hasTask() const { return m_hasTask; }
		std::string_view            taskEntry() const { return m_taskEntry; }

	private:
		std::string            m_name;
		vk::raii::ShaderModule m_module = nullptr;
		ReflectedVertexInput   m_vertexInput;
		bool                   m_isCompute = false;
		std::string            m_computeEntry;
		bool                   m_isMesh = false;
		bool                   m_hasTask = false;
		std::string            m_meshEntry;
		std::string            m_taskEntry;

		// 存成 string 而不是 string_view:PipelineDesc 里那两个字段是
		// string_view,指向的必须是长命的内存。
		std::string m_vertexEntry = "vertMain";
		std::string m_fragmentEntry = "fragMain";
	};
}
