#pragma once
#include <cstdint>
#include <string>

namespace Fish::Diagnostics {

	// 紧密打包的 8 位图像。channels 支持 1..4;所有通道都参与 diff 和 hash。
	struct ImageBuffer
	{
		const uint8_t* data = nullptr;
		uint32_t       width = 0;
		uint32_t       height = 0;
		uint32_t       channels = 0;
	};

	struct ImageDiffResult
	{
		bool     dimensionMismatch = false;
		uint64_t hash = 0;
		uint64_t totalPixels = 0;
		uint64_t diffPixels = 0;
		uint8_t  maxChannelDelta = 0;
		double   meanChannelDelta = 0.0;
		double   diffRatio = 0.0;
	};

	// FNV-1a 64。用于同一台机器上的回归比较,不是加密哈希。
	uint64_t HashImage(const ImageBuffer& image);

	// tolerance 是允许的单通道差;任一通道超过它,该像素算不同。
	ImageDiffResult CompareImages(const ImageBuffer& reference, const ImageBuffer& actual,
		uint8_t tolerance = 0);

	// 没有 stb_image_write。BMP 24 位足够做 diff 图/参考图,Windows 自带查看器能开。
	bool WriteBmp(const ImageBuffer& image, const std::string& path, std::string* error = nullptr);

}
