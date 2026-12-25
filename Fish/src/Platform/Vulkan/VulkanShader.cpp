#include "VulkanShader.h"

#include "VulkanContext.h"
#include "VulkanDescriptorAllocator.h"

#include "Diagnostics/ScopedTimer.h"
#include "Diagnostics/Session.h"

#include <cstring>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace Fish {
	// 只服务下面的构造函数,所以不放进头文件。
	namespace {
		std::vector<char> readFile(const std::string& filename)
		{
			std::ifstream file(filename, std::ios::ate | std::ios::binary);
			if (!file.is_open()) {
				throw std::runtime_error("failed to open file!");
			}

			size_t fileSize = (size_t)file.tellg();
			std::vector<char> buffer(fileSize);
			file.seekg(0);
			file.read(buffer.data(), fileSize);
			file.close();

			return buffer;
		}

		[[nodiscard]] vk::raii::ShaderModule createShaderModule(const std::vector<char>& code, vk::raii::Device& device)
		{
			vk::ShaderModuleCreateInfo createInfo{};
			createInfo.codeSize = code.size();
			createInfo.pCode = reinterpret_cast<const uint32_t*>(code.data());

			return vk::raii::ShaderModule(device, createInfo);
		}
	}

	VulkanShader::VulkanShader(VulkanContext* context, DescriptorAllocator& descriptorAllocator,
		const std::string& name, const std::string& path)
		: m_name(name)
	{
		Diagnostics::ScopedTimer timer(
			Diagnostics::Session::Get().MutableStartupStats().shaderLoadNs);
		const std::vector<char> code = readFile(path);
		if (code.empty())
			throw std::runtime_error("VulkanShader: 读不到 " + path);
		if (code.size() % sizeof(uint32_t) != 0)
			throw std::runtime_error("VulkanShader: " + path + " 的大小不是 4 的倍数,不是 SPIR-V");

		// 反射要的是 uint32_t 的指令流,而 readFile 给的是字节
		std::vector<uint32_t> words(code.size() / sizeof(uint32_t));
		std::memcpy(words.data(), code.data(), code.size());

		descriptorAllocator.AddShaderBindings(context, ReflectDescriptorBindings(words).bindings);

		m_isCompute = ReflectComputeEntry(words, m_computeEntry);
		if (!m_isCompute) {
			std::string meshEntry;
			std::string taskEntry;
			if (ReflectMeshEntries(words, meshEntry, taskEntry)) {
				m_isMesh = !meshEntry.empty();
				m_meshEntry = std::move(meshEntry);
				m_hasTask = !taskEntry.empty();
				m_taskEntry = std::move(taskEntry);
			}
			else {
				m_vertexInput = ReflectVertexInput(words, m_vertexEntry.c_str());
			}
		}

		m_module = createShaderModule(code, context->device);
	}
}
