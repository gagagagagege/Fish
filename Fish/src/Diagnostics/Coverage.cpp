#include "Diagnostics/Coverage.h"

#include <algorithm>
#include <string_view>

namespace Fish::Diagnostics {

	CoveragePoint::CoveragePoint(const char* id)
		: m_id(id != nullptr ? id : "")
	{
		CoverageRegistry::Get().Register(this);
	}

	void CoveragePoint::Hit(uint64_t count) noexcept
	{
		m_hits.fetch_add(count, std::memory_order_relaxed);
	}

	void CoveragePoint::Reset() noexcept
	{
		m_hits.store(0, std::memory_order_relaxed);
	}

	CoverageRegistry& CoverageRegistry::Get()
	{
		static CoverageRegistry registry;
		return registry;
	}

	void CoverageRegistry::Register(CoveragePoint* point)
	{
		if (point == nullptr)
			return;
		std::lock_guard<std::mutex> lock(m_mutex);
		m_points.push_back(point);
	}

	std::vector<CoveragePoint*> CoverageRegistry::Snapshot() const
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		std::vector<CoveragePoint*> points = m_points;
		std::sort(points.begin(), points.end(),
			[](const CoveragePoint* left, const CoveragePoint* right) {
				return std::string_view(left->Id()) < std::string_view(right->Id());
			});
		return points;
	}

	void CoverageRegistry::ResetAllHits()
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		for (CoveragePoint* point : m_points)
			point->Reset();
	}

}
