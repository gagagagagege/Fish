#pragma once
#include <chrono>
#include <cstdint>

namespace Fish::Diagnostics {

	inline uint64_t NowNs()
	{
		return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
			std::chrono::steady_clock::now().time_since_epoch()).count());
	}

	// 把一段区间的耗时累加进 out。用累加而不是覆盖,这样同一项可以分段计时。
	class ScopedTimer
	{
	public:
		explicit ScopedTimer(uint64_t& out) : m_out(out), m_start(NowNs()) {}
		~ScopedTimer() { m_out += NowNs() - m_start; }

		ScopedTimer(const ScopedTimer&) = delete;
		ScopedTimer& operator=(const ScopedTimer&) = delete;

	private:
		uint64_t& m_out;
		uint64_t  m_start;
	};

}
