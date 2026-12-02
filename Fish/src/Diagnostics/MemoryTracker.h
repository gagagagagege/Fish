#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Fish::Diagnostics {

	enum class MemoryKind : uint8_t
	{
		Buffer = 0,
		Image = 1,
		Other = 2,
		Count = 3,
	};

	const char* MemoryKindName(MemoryKind kind);

	struct MemorySnapshot
	{
		uint64_t currentBytes = 0;
		uint64_t peakBytes = 0;
		uint64_t allocations = 0;
		uint64_t frees = 0;
		uint64_t pendingDestroyBytes = 0;

		std::array<uint64_t, static_cast<std::size_t>(MemoryKind::Count)> currentByKind{};
		std::array<uint64_t, static_cast<std::size_t>(MemoryKind::Count)> peakByKind{};
		std::vector<std::pair<uint32_t, uint64_t>> currentByMemoryType;

		uint64_t descriptorPoolUsed = 0;
		uint64_t descriptorPoolCapacity = 0;
		uint64_t uboRingHighWaterBytes = 0;
	};

	// 进程级账本。分配/释放点显式调用;没有分配器也能用。
	// 记录的是请求的分配大小(vk::MemoryRequirements::size),不是 heap 的实际提交量。
	class MemoryTracker
	{
	public:
		static MemoryTracker& Get();

		void OnAllocate(uint64_t bytes, MemoryKind kind, uint32_t memoryTypeIndex);
		void OnFree(uint64_t bytes, MemoryKind kind, uint32_t memoryTypeIndex);

		void OnDeferredDestroy(uint64_t bytes);
		void OnReclaimed(uint64_t bytes);

		void RecordDescriptorPool(uint64_t used, uint64_t capacity);
		void RecordUboRingHighWater(uint64_t bytes);

		MemorySnapshot Snapshot() const;
		void ResetPeaks();

	private:
		mutable std::mutex m_mutex;
		MemorySnapshot     m_stats;
		std::unordered_map<uint32_t, uint64_t> m_currentByType;
	};

}
