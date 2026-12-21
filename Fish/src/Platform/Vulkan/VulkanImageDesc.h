#pragma once

#include <vulkan/vulkan_raii.hpp>

#include "Renderer/Texture.h"

#include <cstdint>

namespace Fish {
    // extent 用自己的类型;PostMapDesc 的 usage 直接给 vk 的 flag。
    struct ImageExtent
    {
        uint32_t width  = 0;
        uint32_t height = 0;
    };

    // TextureFormat 在 Renderer/Texture.h —— 应用层创建贴图时要选它。

    enum class ShadowFormat
    {
        D24_UNORM_S8,
        D32_SFLOAT
    };

    // 采样用的色彩图。usage / tiling / 采样数 / 内存属性由 Image 按类型写死。
    //
    // mipLevels > 1 时由 texture::loadFromFile 从第 0 层 blit 生成;
    // 文件自带的 mip 链仍未导入,上传只写第 0 层(见 Image::copyFrom)。
    struct TextureDesc
    {
        ImageExtent   extent;
        TextureFormat format;          // 不给默认值:默认成 sRGB 会让法线图悄悄按 sRGB 解码
        uint32_t      mipLevels = 1;
    };

    // 阴影用的深度图。mip 固定 1 层,只有层数可配。
    struct ShadowMapDesc
    {
        ImageExtent  extent;
        ShadowFormat format;
        uint32_t     layerCount = 1;
        bool         cube = false;   // true 时 layerCount 必须为 6,view 建成 eCube
    };

    // 离屏目标图:主 pass 写颜色 / post 采样 / HZB 等。mip 可配,layer 固定 1。
    struct PostMapDesc
    {
        ImageExtent         extent;
        TextureFormat       format = TextureFormat::RGBA16_SFLOAT;
        vk::ImageUsageFlags usage =
            vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled;
        uint32_t            mipLevels = 1;
    };
}
