#include <stb_image.h>

#include "VulkanTexture.h"

#include "VulkanBuffer.h"
#include "VulkanCommandPool.h"
#include "VulkanContext.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>

namespace Fish {
	namespace {
		// 通道数写一处,和 stbi_load 的 desired_channels、imageSize 的乘法共用
		constexpr int channels = STBI_rgb_alpha;

		uint32_t CalcFullMipLevels(uint32_t width, uint32_t height)
		{
			uint32_t levels = 1;
			uint32_t size   = std::max(width, height);
			while (size > 1) {
				size >>= 1;
				++levels;
			}
			return levels;
		}
	}

	texture texture::loadFromFile(VulkanContext* context, CommandPool& transientPool, const char* path,
		bool generateMipmaps, uint32_t mipLevels)
	{
		int texWidth = 0, texHeight = 0, texChannels = 0;
		// 和 OpenGLTexture.cpp:12 对齐。stb 默认首行是图片顶部,不翻的话贴图上下颠倒。
		stbi_set_flip_vertically_on_load(1);
		stbi_uc* pixels = stbi_load(path, &texWidth, &texHeight, &texChannels, channels);
		if (!pixels)
		{
			throw std::runtime_error(std::string("failed to load texture image: ") + path);
		}
		// 接住像素,保证下面任何一步抛异常都能释放
		const std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixelGuard(pixels, &stbi_image_free);

		const uint32_t width  = static_cast<uint32_t>(texWidth);
		const uint32_t height = static_cast<uint32_t>(texHeight);

		// 不生成时层数没有意义,填多了只会得到一条没人写的链;生成时 1 表示不生成。
		if (!generateMipmaps && mipLevels != 1)
			throw std::invalid_argument(std::string("mipLevels must be 1 when generateMipmaps is false: ") + path);

		const uint32_t fullMipLevels = CalcFullMipLevels(width, height);
		if (generateMipmaps && (mipLevels == 0 || mipLevels > fullMipLevels))
			throw std::invalid_argument(std::string("mipLevels out of range [1, ") +
				std::to_string(fullMipLevels) + "]: " + path);

		const vk::DeviceSize imageSize = static_cast<vk::DeviceSize>(width) * height * channels;

		Buffer stagingBuffer(imageSize, vk::BufferUsageFlagBits::eTransferSrc,
			vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent, context);

		memcpy(stagingBuffer.map(0, imageSize), pixels, imageSize);
		stagingBuffer.unmap();

		texture tex;
		tex.m_image = Image(TextureDesc{
			.extent = ImageExtent{ width, height },
			.format = TextureFormat::RGBA8_SRGB,
			.mipLevels = mipLevels }, context);

		// 生成时整条链都要先落到 TransferDstOptimal,blit 把每一层当目标写。
		const uint32_t transitionLevels = generateMipmaps ? mipLevels : 1;

		vk::raii::CommandBuffer commandBuffer = beginSingleTimeCommands(context, transientPool);
		tex.m_image.transitionLayout(commandBuffer, vk::ImageLayout::eUndefined,
			vk::ImageLayout::eTransferDstOptimal, transitionLevels);
		tex.m_image.copyFrom(commandBuffer, stagingBuffer.getHandle(), width, height);
		if (generateMipmaps && mipLevels > 1)
			tex.m_image.generateMipmaps(commandBuffer);
		else
			tex.m_image.transitionLayout(commandBuffer, vk::ImageLayout::eTransferDstOptimal,
				vk::ImageLayout::eShaderReadOnlyOptimal, transitionLevels);
		endSingleTimeCommands(context, commandBuffer);

		tex.m_sampler = createSampler(context->physicalDevice, context->device);
		return tex;
	}

	vk::raii::Sampler texture::createSampler(vk::raii::PhysicalDevice& physicalDevice, vk::raii::Device& device)
	{
		// LOD 上限不按层数写死:view 的 levelCount 已经把可采样的层封住了。
		vk::PhysicalDeviceProperties properties = physicalDevice.getProperties();
		vk::SamplerCreateInfo        samplerInfo{ .magFilter = vk::Filter::eLinear,
												 .minFilter = vk::Filter::eLinear,
												 .mipmapMode = vk::SamplerMipmapMode::eLinear,
												 .addressModeU = vk::SamplerAddressMode::eRepeat,
												 .addressModeV = vk::SamplerAddressMode::eRepeat,
												 .addressModeW = vk::SamplerAddressMode::eRepeat,
												 .mipLodBias = 0.0f,
												 .anisotropyEnable = vk::True,
												 .maxAnisotropy = properties.limits.maxSamplerAnisotropy,
												 .compareEnable = vk::False,
												 .compareOp = vk::CompareOp::eAlways,
												 .minLod = 0.0f,
												 .maxLod = vk::LodClampNone,
												 .borderColor = vk::BorderColor::eIntOpaqueBlack,
												 .unnormalizedCoordinates = vk::False };

		return vk::raii::Sampler(device, samplerInfo);
	}
}
