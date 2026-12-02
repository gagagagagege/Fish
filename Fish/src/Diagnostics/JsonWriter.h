#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Fish::Diagnostics {

	// 不引第三方 JSON 库:manifest / summary / ledger 的字段都是扁平的,
	// 一个栈式 writer 足够。缩进 2 空格,输出 UTF-8。
	class JsonWriter
	{
	public:
		// JSONL 要求一行一个对象;其余文件保持缩进便于人读。
		void SetPretty(bool pretty) { m_pretty = pretty; }

		void BeginObject();
		void EndObject();
		void BeginArray();
		void EndArray();
		void Key(std::string_view key);

		void String(std::string_view value);
		void Int(int64_t value);
		void Uint(uint64_t value);
		void Double(double value);
		void Bool(bool value);
		void Null();
		void Raw(std::string_view json);

		std::string Take();

	private:
		struct Level
		{
			bool object = true;
			bool first = true;
		};

		void PrefixValue();
		void Indent(size_t level);
		void WriteEscaped(std::string_view value);

		std::vector<Level> m_stack;
		std::string        m_out;
		bool               m_pretty = true;
	};

}
