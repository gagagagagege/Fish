#include "Diagnostics/MemoryTracker.h"

#include "Diagnostics/Profiler.h"

#include <algorithm>

namespace Fish::Diagnostics {

	const char* MemoryKindName(MemoryKind kind)
	{
		switch (kind) {
		case MemoryKind::Buffer: return "buffer";
		case MemoryKind::Image:  return "image";
		case MemoryKind::Other:  return "other";
		default:                 return "unknown";
		}
	}

	MemoryTracker& MemoryTracker::Get()
	{
		static MemoryTracker tracker;
		return tracker;
	}

	void MemoryTracker::OnAllocate(uint64_t bytes, MemoryKind kind, uint32_t memoryTypeIndex)
	{
		std::lock_guard<std::mutex> lock(m_mutex);

		m_stats.currentBytes += bytes;
		m_stats.peakBytes = std::max(m_stats.peakBytes, m_stats.currentBytes);
		m_stats.allocations++;

		const size_t index = static_cast<size_t>(kind);
		if (index < m_stats.currentByKind.size()) {
			m_stats.currentByKind[index] += bytes;
			m_stats.peakByKind[index] = std::max(m_stats.peakByKind[index], m_stats.currentByKind[index]);
		}

		m_currentByType[memoryTypeIndex] += bytes;

		ProfilePlot("Memory/CurrentBytes", static_cast<int64_t>(m_stats.currentBytes));
		ProfilePlot("Memory/PeakBytes", static_cast<int64_t>(m_stats.peakBytes));
	}

	void MemoryTracker::OnFree(uint64_t bytes, MemoryKind kind, uint32_t memoryTypeIndex)
	{
		std::lock_guard<std::mutex> lock(m_mutex);

		// 账不平就夹到 0,不把无符号数减回一个巨大的值。
		m_stats.currentBytes = m_stats.currentBytes >= bytes ? m_stats.currentBytes - bytes : 0;
		m_stats.frees++;

		const size_t index = static_cast<size_t>(kind);
		if (index < m_stats.currentByKind.size()) {
			uint64_t& current = m_stats.currentByKind[index];
			current = current >= bytes ? current - bytes : 0;
		}

		auto it = m_currentByType.find(memoryTypeIndex);
		if (it != m_currentByType.end()) {
			it->second = it->second >= bytes ? it->second - bytes : 0;
			if (it->second == 0)
				m_currentByType.erase(it);
		}

		ProfilePlot("Memory/CurrentBytes", static_cast<int64_t>(m_stats.currentBytes));
	}

	void MemoryTracker::OnDeferredDestroy(uint64_t bytes)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_stats.pendingDestroyBytes += bytes;
	}

	void MemoryTracker::OnReclaimed(uint64_t bytes)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_stats.pendingDestroyBytes = m_stats.pendingDestroyBytes >= bytes
			? m_stats.pendingDestroyBytes - bytes
			: 0;
	}

	void MemoryTracker::RecordDescriptorPool(uint64_t used, uint64_t capacity)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_stats.descriptorPoolUsed = used;
		m_stats.descriptorPoolCapacity = capacity;
		ProfilePlot("Memory/DescriptorSetsUsed", static_cast<int64_t>(used));
	}

	void MemoryTracker::RecordUboRingHighWater(uint64_t bytes)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_stats.uboRingHighWaterBytes = std::max(m_stats.uboRingHighWaterBytes, bytes);
		ProfilePlot("Memory/UboRingHighWaterBytes", static_cast<int64_t>(m_stats.uboRingHighWaterBytes));
	}

	MemorySnapshot MemoryTracker::Snapshot() const
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		MemorySnapshot snapshot = m_stats;
		snapshot.currentByMemoryType.assign(m_currentByType.begin(), m_currentByType.end());
		std::sort(snapshot.currentByMemoryType.begin(), snapshot.currentByMemoryType.end(),
			[](const auto& left, const auto& right) { return left.first < right.first; });
		return snapshot;
	}

	void MemoryTracker::ResetPeaks()
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_stats.peakBytes = m_stats.currentBytes;
		m_stats.peakByKind = m_stats.currentByKind;
		m_stats.uboRingHighWaterBytes = 0;
	}

}
