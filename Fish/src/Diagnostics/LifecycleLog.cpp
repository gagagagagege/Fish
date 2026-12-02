#include "Diagnostics/LifecycleLog.h"

#include "Diagnostics/Profiler.h"

namespace Fish::Diagnostics {

	LifecycleLog& LifecycleLog::Get()
	{
		static LifecycleLog log;
		return log;
	}

	void LifecycleLog::OnEvent(std::string_view kind, std::string_view detail)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_events.push_back(LifecycleEvent{
			.frame = CurrentFrame(),
			.kind = std::string(kind),
			.detail = std::string(detail) });

		std::string message = std::string("lifecycle: ") + std::string(kind);
		if (!detail.empty())
			message += ": " + std::string(detail);
		ProfileMessage(message.c_str());
	}

	void LifecycleLog::Reset()
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_events.clear();
		m_frame.store(0, std::memory_order_relaxed);
	}

	std::vector<LifecycleEvent> LifecycleLog::Snapshot() const
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		return m_events;
	}

}
