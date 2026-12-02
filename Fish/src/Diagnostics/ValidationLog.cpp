#include "Diagnostics/ValidationLog.h"

#include "Diagnostics/Profiler.h"

#include <algorithm>

namespace Fish::Diagnostics {

	const char* ValidationSeverityName(ValidationSeverity severity)
	{
		switch (severity) {
		case ValidationSeverity::Verbose: return "verbose";
		case ValidationSeverity::Info:    return "info";
		case ValidationSeverity::Warning: return "warning";
		case ValidationSeverity::Error:   return "error";
		default:                          return "unknown";
		}
	}

	ValidationLog& ValidationLog::Get()
	{
		static ValidationLog log;
		return log;
	}

	void ValidationLog::OnMessage(ValidationSeverity severity, const char* idName,
		int32_t idNumber, const char* message)
	{
		const std::string name = idName != nullptr ? idName : "";
		const std::string text = message != nullptr ? message : "";

		// 没有 VUID 的消息用消息前缀当 key,避免所有匿名消息合成一条。
		std::string key;
		if (!name.empty())
			key = name + "#" + std::to_string(idNumber);
		else
			key = "msg:" + text.substr(0, std::min<std::size_t>(text.size(), 96));

		std::lock_guard<std::mutex> lock(m_mutex);
		const std::size_t severityIndex = static_cast<std::size_t>(severity);
		if (severityIndex < m_counts.size())
			m_counts[severityIndex]++;

		auto [it, inserted] = m_records.try_emplace(key);
		ValidationRecord& record = it->second;
		if (inserted) {
			record.idName = name;
			record.idNumber = idNumber;
			record.severity = severity;
			record.firstFrame = CurrentFrame();
			record.firstMessage = text;

			// 只报第一条,避免同一个 VUID 每帧刷屏。
			if (severity == ValidationSeverity::Error || severity == ValidationSeverity::Warning) {
				const std::string message = std::string("validation: ")
					+ (name.empty() ? text : name);
				ProfileMessage(message.c_str());
			}
		}
		record.count++;
	}

	void ValidationLog::Reset()
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_records.clear();
		m_counts.fill(0);
		m_frame.store(0, std::memory_order_relaxed);
	}

	std::vector<ValidationRecord> ValidationLog::Snapshot() const
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		std::vector<ValidationRecord> records;
		records.reserve(m_records.size());
		for (const auto& [key, record] : m_records)
			records.push_back(record);

		std::sort(records.begin(), records.end(),
			[](const ValidationRecord& left, const ValidationRecord& right) {
				if (left.count != right.count)
					return left.count > right.count;
				if (left.idName != right.idName)
					return left.idName < right.idName;
				return left.idNumber < right.idNumber;
			});
		return records;
	}

	std::array<uint64_t, static_cast<std::size_t>(ValidationSeverity::Count)> ValidationLog::CountsBySeverity() const
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		return m_counts;
	}

}
