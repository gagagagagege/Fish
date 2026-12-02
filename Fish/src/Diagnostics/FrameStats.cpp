#include "Diagnostics/FrameStats.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace Fish::Diagnostics {
	namespace {
		size_t NearestRankIndex(size_t count, double percentile)
		{
			if (count == 0)
				return 0;

			size_t rank = static_cast<size_t>(
				std::ceil(percentile / 100.0 * static_cast<double>(count)));
			if (rank < 1)
				rank = 1;
			if (rank > count)
				rank = count;
			return rank - 1;
		}

	}

	Distribution ComputeDistribution(std::vector<uint64_t> values)
	{
		Distribution result;
		if (values.empty())
			return result;

		std::sort(values.begin(), values.end());
		result.count = static_cast<uint64_t>(values.size());
		result.min = values.front();
		result.max = values.back();
		result.p50 = values[NearestRankIndex(values.size(), 50.0)];
		result.p90 = values[NearestRankIndex(values.size(), 90.0)];
		result.p95 = values[NearestRankIndex(values.size(), 95.0)];
		result.p99 = values[NearestRankIndex(values.size(), 99.0)];

		double sum = 0.0;
		for (uint64_t value : values)
			sum += static_cast<double>(value);
		result.mean = sum / static_cast<double>(values.size());

		if (values.size() > 1) {
			double variance = 0.0;
			for (uint64_t value : values) {
				const double delta = static_cast<double>(value) - result.mean;
				variance += delta * delta;
			}
			result.stdev = std::sqrt(variance / static_cast<double>(values.size() - 1));
		}

		return result;
	}

	void FrameSeries::Add(const FrameRecord& record)
	{
		m_records.push_back(record);
	}

	void FrameSeries::Clear()
	{
		m_records.clear();
	}

	FrameSummary FrameSeries::Summarize(uint64_t hitchThresholdNs) const
	{
		FrameSummary summary;
		summary.totalFrames = static_cast<uint64_t>(m_records.size());
		summary.percentileMethod = "nearest-rank";

		std::vector<uint64_t> wall;
		std::vector<uint64_t> waitFence;
		std::vector<uint64_t> acquire;
		std::vector<uint64_t> record;
		std::vector<uint64_t> submit;
		std::vector<uint64_t> present;
		std::vector<uint64_t> gpuTotal;

		wall.reserve(m_records.size());
		waitFence.reserve(m_records.size());
		acquire.reserve(m_records.size());
		record.reserve(m_records.size());
		submit.reserve(m_records.size());
		present.reserve(m_records.size());
		gpuTotal.reserve(m_records.size());

		uint64_t busyTotal = 0;
		uint64_t wallTotal = 0;

		for (const FrameRecord& frame : m_records) {
			if (frame.warmup) {
				summary.warmupFrames++;
				continue;
			}
			if (frame.timings.wallIntervalNs == 0)
				continue;

			summary.measuredFrames++;
			wall.push_back(frame.timings.wallIntervalNs);
			waitFence.push_back(frame.timings.waitFenceNs);
			acquire.push_back(frame.timings.acquireNs);
			record.push_back(frame.timings.recordNs);
			submit.push_back(frame.timings.submitNs);
			present.push_back(frame.timings.presentNs);
			if (frame.timings.gpuTotalNs > 0)
				gpuTotal.push_back(frame.timings.gpuTotalNs);

			busyTotal += frame.timings.CpuBusyNs();
			wallTotal += frame.timings.wallIntervalNs;
		}

		summary.wallInterval = ComputeDistribution(std::move(wall));
		summary.waitFence = ComputeDistribution(std::move(waitFence));
		summary.acquire = ComputeDistribution(std::move(acquire));
		summary.record = ComputeDistribution(std::move(record));
		summary.submit = ComputeDistribution(std::move(submit));
		summary.present = ComputeDistribution(std::move(present));
		summary.gpuTotal = ComputeDistribution(std::move(gpuTotal));

		if (wallTotal > 0)
			summary.cpuBusyRatio = static_cast<double>(busyTotal) / static_cast<double>(wallTotal);

		summary.longestNs = summary.wallInterval.max;
		summary.hitchThresholdNs = hitchThresholdNs;
		if (summary.hitchThresholdNs == 0 && summary.wallInterval.p50 > 0)
			summary.hitchThresholdNs = summary.wallInterval.p50 * 2;

		if (summary.hitchThresholdNs > 0) {
			for (const FrameRecord& frame : m_records) {
				if (frame.warmup || frame.timings.wallIntervalNs == 0)
					continue;
				if (frame.timings.wallIntervalNs > summary.hitchThresholdNs)
					summary.hitchCount++;
			}
		}

		return summary;
	}

}
