#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace Fish::Diagnostics {

	struct LifecycleEvent
	{
		uint64_t    frame = 0;
		std::string kind;   // window.resize / swapchain.recreate / app.exit ...
		std::string detail;
	};

	// 状态转换事件。只追加,不清空;Reset 由测试运行器在用例之间调用。
	class LifecycleLog
	{
	public:
		static LifecycleLog& Get();

		void OnEvent(std::string_view kind, std::string_view detail = {});
		void SetCurrentFrame(uint64_t frame) { m_frame.store(frame, std::memory_order_relaxed); }
		uint64_t CurrentFrame() const { return m_frame.load(std::memory_order_relaxed); }

		void Reset();
		std::vector<LifecycleEvent> Snapshot() const;

	private:
		mutable std::mutex          m_mutex;
		std::vector<LifecycleEvent> m_events;
		std::atomic<uint64_t>       m_frame{ 0 };
	};

}
