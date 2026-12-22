#pragma once

#include <cstddef>
#include <memory>
#include <string>

namespace vext {

struct RegExpImpl;

// Скомпилированное регулярное выражение в семантике VBScript.RegExp.
// Строки и индексы — в UTF-16 code units.
class CompiledRegExp {
public:
	static std::shared_ptr<const CompiledRegExp> compile(
		const std::u16string& pattern,
		bool ignoreCase,
		bool multiline
	);

	std::size_t groupCount() const;

	bool test(const std::u16string& text) const;
	std::u16string replace(
		const std::u16string& text,
		const std::u16string& replacement,
		bool global
	) const;
	std::u16string execute(const std::u16string& text, bool global) const;
	std::u16string split(const std::u16string& text) const;

private:
	explicit CompiledRegExp(std::shared_ptr<const RegExpImpl> impl);
	std::shared_ptr<const RegExpImpl> impl_;
};

// Пределы защищают компоненту от исчерпания памяти и бесконечных результатов.
// Таймаута backtracking у Boost.Regex нет; ограничение длины шаблона/строки
// не защищает от катастрофического backtracking.
constexpr std::size_t kMaxPatternLength = 65536;
constexpr std::size_t kMaxTextLength = 16u * 1024u * 1024u;
constexpr std::size_t kMaxMatches = 1000000;
constexpr std::size_t kMaxResultLength = 64u * 1024u * 1024u;

} // namespace vext
