#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace Fish::Diagnostics {

	enum class ValidationSeverity : uint8_t
	{
		Verbose = 0,
		Info = 1,
		Warning = 2,
		Error = 3,
		Count = 4,
	};

	const char* ValidationSeverityName(ValidationSeverity severity);

	struct ValidationRecord
	{
		std::string        idName;
		int32_t            idNumber = 0;
		ValidationSeverity severity = ValidationSeverity::Info;
		uint64_t           count = 0;
		uint64_t           firstFrame = 0;
		std::string        firstMessage;
	};

	// 按 VUID / message id 聚合。0 条也要能写出来,所以它不依赖“有没有消息”。
	class ValidationLog
	{
	public:
		static ValidationLog& Get();

		void OnMessage(ValidationSeverity severity, const char* idName,
			int32_t idNumber, const char* message);
		void SetCurrentFrame(uint64_t frame) { m_frame.store(frame, std::memory_order_relaxed); }
		uint64_t CurrentFrame() const { return m_frame.load(std::memory_order_relaxed); }

		void Reset();

		std::vector<ValidationRecord> Snapshot() const;
		std::array<uint64_t, static_cast<std::size_t>(ValidationSeverity::Count)> CountsBySeverity() const;

	private:
		mutable std::mutex m_mutex;
		std::unordered_map<std::string, ValidationRecord> m_records;
		std::array<uint64_t, static_cast<std::size_t>(ValidationSeverity::Count)> m_counts{};
		std::atomic<uint64_t> m_frame{ 0 };
	};

}
