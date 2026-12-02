#pragma once
#include "Diagnostics/DiagnosticsTypes.h"

#include <cstdint>
#include <vector>

namespace Fish::Diagnostics {

	Distribution ComputeDistribution(std::vector<uint64_t> values);

	// 保留原始样本;摘要只在 End 时算一次。原始样本允许以后换统计口径重算。
	class FrameSeries
	{
	public:
		void Add(const FrameRecord& record);
		void Clear();

		size_t Size() const { return m_records.size(); }
		const std::vector<FrameRecord>& Records() const { return m_records; }

		// 只统计非预热且 wallIntervalNs > 0 的帧。
		// hitchThresholdNs 为 0 时取 2 × wall p50,并把实际用的值写回摘要。
		FrameSummary Summarize(uint64_t hitchThresholdNs) const;

	private:
		std::vector<FrameRecord> m_records;
	};

}
