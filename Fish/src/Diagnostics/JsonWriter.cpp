#include "Diagnostics/JsonWriter.h"

#include <cmath>
#include <cstdio>
#include <iomanip>
#include <sstream>
#include <utility>

namespace Fish::Diagnostics {

	void JsonWriter::PrefixValue()
	{
		if (m_stack.empty())
			return;

		Level& top = m_stack.back();
		if (top.object)
			return; // Key() 已经把前缀写好了

		if (top.first) {
			if (m_pretty)
				m_out += '\n';
			top.first = false;
		}
		else {
			m_out += ',';
			if (m_pretty)
				m_out += '\n';
		}
		Indent(m_stack.size());
	}

	void JsonWriter::Indent(size_t level)
	{
		if (m_pretty)
			m_out.append(level * 2, ' ');
	}

	void JsonWriter::WriteEscaped(std::string_view value)
	{
		m_out += '"';
		for (unsigned char c : value) {
			switch (c) {
			case '"':  m_out += "\\\""; break;
			case '\\': m_out += "\\\\"; break;
			case '\b': m_out += "\\b"; break;
			case '\f': m_out += "\\f"; break;
			case '\n': m_out += "\\n"; break;
			case '\r': m_out += "\\r"; break;
			case '\t': m_out += "\\t"; break;
			default:
				if (c < 0x20) {
					char escaped[7]{};
					std::snprintf(escaped, sizeof(escaped), "\\u%04x", static_cast<unsigned>(c));
					m_out += escaped;
				}
				else {
					m_out += static_cast<char>(c);
				}
			}
		}
		m_out += '"';
	}

	void JsonWriter::BeginObject()
	{
		PrefixValue();
		m_out += '{';
		m_stack.push_back(Level{ .object = true, .first = true });
	}

	void JsonWriter::EndObject()
	{
		if (m_stack.empty())
			return;

		const Level level = m_stack.back();
		m_stack.pop_back();
		if (!level.first && m_pretty) {
			m_out += '\n';
			Indent(m_stack.size());
		}
		m_out += '}';
	}

	void JsonWriter::BeginArray()
	{
		PrefixValue();
		m_out += '[';
		m_stack.push_back(Level{ .object = false, .first = true });
	}

	void JsonWriter::EndArray()
	{
		if (m_stack.empty())
			return;

		const Level level = m_stack.back();
		m_stack.pop_back();
		if (!level.first && m_pretty) {
			m_out += '\n';
			Indent(m_stack.size());
		}
		m_out += ']';
	}

	void JsonWriter::Key(std::string_view key)
	{
		if (m_stack.empty() || !m_stack.back().object)
			return;

		Level& top = m_stack.back();
		if (top.first) {
			if (m_pretty)
				m_out += '\n';
			top.first = false;
		}
		else {
			m_out += ',';
			if (m_pretty)
				m_out += '\n';
		}
		Indent(m_stack.size());
		WriteEscaped(key);
		m_out += m_pretty ? ": " : ":";
	}

	void JsonWriter::String(std::string_view value)
	{
		PrefixValue();
		WriteEscaped(value);
	}

	void JsonWriter::Int(int64_t value)
	{
		PrefixValue();
		m_out += std::to_string(value);
	}

	void JsonWriter::Uint(uint64_t value)
	{
		PrefixValue();
		m_out += std::to_string(value);
	}

	void JsonWriter::Double(double value)
	{
		PrefixValue();
		if (!std::isfinite(value)) {
			m_out += "null";
			return;
		}
		std::ostringstream stream;
		stream << std::setprecision(17) << value;
		m_out += stream.str();
	}

	void JsonWriter::Bool(bool value)
	{
		PrefixValue();
		m_out += value ? "true" : "false";
	}

	void JsonWriter::Null()
	{
		PrefixValue();
		m_out += "null";
	}

	void JsonWriter::Raw(std::string_view json)
	{
		PrefixValue();
		m_out += json;
	}

	std::string JsonWriter::Take()
	{
		return std::move(m_out);
	}

}
