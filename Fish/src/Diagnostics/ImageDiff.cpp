#include "Diagnostics/ImageDiff.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <vector>

namespace Fish::Diagnostics {
	namespace {
		bool ValidImage(const ImageBuffer& image)
		{
			return image.data != nullptr && image.width > 0 && image.height > 0
				&& image.channels >= 1 && image.channels <= 4;
		}

		void WriteU16(std::ofstream& out, uint16_t value)
		{
			const char bytes[2] = {
				static_cast<char>(value & 0xff),
				static_cast<char>((value >> 8) & 0xff) };
			out.write(bytes, 2);
		}

		void WriteU32(std::ofstream& out, uint32_t value)
		{
			const char bytes[4] = {
				static_cast<char>(value & 0xff),
				static_cast<char>((value >> 8) & 0xff),
				static_cast<char>((value >> 16) & 0xff),
				static_cast<char>((value >> 24) & 0xff) };
			out.write(bytes, 4);
		}
	}

	uint64_t HashImage(const ImageBuffer& image)
	{
		if (!ValidImage(image))
			return 0;

		uint64_t hash = 14695981039346656037ull;
		const size_t bytes = static_cast<size_t>(image.width) * image.height * image.channels;
		for (size_t i = 0; i < bytes; ++i) {
			hash ^= image.data[i];
			hash *= 1099511628211ull;
		}
		return hash;
	}

	ImageDiffResult CompareImages(const ImageBuffer& reference, const ImageBuffer& actual,
		uint8_t tolerance)
	{
		ImageDiffResult result;
		result.hash = HashImage(actual);
		result.totalPixels = static_cast<uint64_t>(reference.width) * reference.height;

		if (!ValidImage(reference) || !ValidImage(actual)) {
			result.dimensionMismatch = true;
			return result;
		}
		if (reference.width != actual.width || reference.height != actual.height
			|| reference.channels != actual.channels) {
			result.dimensionMismatch = true;
			return result;
		}

		const size_t pixelCount = static_cast<size_t>(reference.width) * reference.height;
		const size_t channelCount = pixelCount * reference.channels;
		uint64_t channelDeltaSum = 0;

		for (size_t pixel = 0; pixel < pixelCount; ++pixel) {
			bool different = false;
			for (uint32_t channel = 0; channel < reference.channels; ++channel) {
				const size_t index = pixel * reference.channels + channel;
				const uint8_t delta = static_cast<uint8_t>(std::abs(
					static_cast<int>(reference.data[index]) - static_cast<int>(actual.data[index])));
				channelDeltaSum += delta;
				result.maxChannelDelta = std::max(result.maxChannelDelta, delta);
				if (delta > tolerance)
					different = true;
			}
			if (different)
				result.diffPixels++;
		}

		result.meanChannelDelta = channelCount > 0
			? static_cast<double>(channelDeltaSum) / static_cast<double>(channelCount)
			: 0.0;
		result.diffRatio = pixelCount > 0
			? static_cast<double>(result.diffPixels) / static_cast<double>(pixelCount)
			: 0.0;
		return result;
	}

	bool WriteBmp(const ImageBuffer& image, const std::string& path, std::string* error)
	{
		if (!ValidImage(image) || image.channels < 3) {
			if (error)
				*error = "BMP writer expects 3 or 4 channels";
			return false;
		}

		const uint32_t rowBytes = image.width * 3;
		const uint32_t paddedRowBytes = (rowBytes + 3) & ~3u;
		const uint32_t pixelBytes = paddedRowBytes * image.height;
		const uint32_t fileSize = 14 + 40 + pixelBytes;

		std::ofstream out(path, std::ios::binary);
		if (!out) {
			if (error)
				*error = "failed to open " + path;
			return false;
		}

		// BITMAPFILEHEADER
		out.put('B');
		out.put('M');
		WriteU32(out, fileSize);
		WriteU16(out, 0);
		WriteU16(out, 0);
		WriteU32(out, 14 + 40);

		// BITMAPINFOHEADER
		WriteU32(out, 40);
		WriteU32(out, image.width);
		WriteU32(out, image.height);
		WriteU16(out, 1);
		WriteU16(out, 24);
		WriteU32(out, 0); // BI_RGB
		WriteU32(out, pixelBytes);
		WriteU32(out, 2835);
		WriteU32(out, 2835);
		WriteU32(out, 0);
		WriteU32(out, 0);

		std::vector<char> row(paddedRowBytes, 0);
		for (uint32_t y = 0; y < image.height; ++y) {
			const uint32_t sourceY = image.height - 1 - y; // BMP 是自下而上
			for (uint32_t x = 0; x < image.width; ++x) {
				const size_t sourceIndex =
					(static_cast<size_t>(sourceY) * image.width + x) * image.channels;
				row[x * 3 + 0] = static_cast<char>(image.data[sourceIndex + 2]);
				row[x * 3 + 1] = static_cast<char>(image.data[sourceIndex + 1]);
				row[x * 3 + 2] = static_cast<char>(image.data[sourceIndex + 0]);
			}
			out.write(row.data(), row.size());
		}

		if (!out) {
			if (error)
				*error = "failed while writing " + path;
			return false;
		}
		return true;
	}

}
