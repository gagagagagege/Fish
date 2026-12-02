#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

namespace Fish::Diagnostics {

	// 一个稳定的场景/分支 ID。全局对象在构造时登记,没命中的点也会出现在报表里。
	class CoveragePoint
	{
	public:
		explicit CoveragePoint(const char* id);

		void Hit(uint64_t count = 1) noexcept;
		void Reset() noexcept;
		const char* Id() const noexcept { return m_id; }
		uint64_t Hits() const noexcept { return m_hits.load(std::memory_order_relaxed); }

	private:
		const char*            m_id = "";
		std::atomic<uint64_t>  m_hits{ 0 };
	};

	class CoverageRegistry
	{
	public:
		static CoverageRegistry& Get();

		void Register(CoveragePoint* point);
		std::vector<CoveragePoint*> Snapshot() const;
		void ResetAllHits();

	private:
		mutable std::mutex             m_mutex;
		std::vector<CoveragePoint*>    m_points;
	};

}
