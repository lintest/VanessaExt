#include "RegExpEngine.h"

#ifdef USE_BOOST

#include <boost/regex.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace vext {

namespace {

constexpr std::size_t kMaxTranslatedPatternLength = 4u * 1024u * 1024u;

struct FoldPair {
	uint16_t from;
	uint16_t to;
};

const FoldPair kFoldPairs[] = {
#include "RegExpCaseFold.inc"
};

uint16_t foldCodeUnit(uint16_t code)
{
	const std::size_t count = sizeof(kFoldPairs) / sizeof(kFoldPairs[0]);
	std::size_t lo = 0;
	std::size_t hi = count;
	while (lo < hi) {
		const std::size_t mid = lo + (hi - lo) / 2;
		if (kFoldPairs[mid].from < code) lo = mid + 1;
		else hi = mid;
	}
	if (lo < count && kFoldPairs[lo].from == code) return kFoldPairs[lo].to;
	return code;
}

[[noreturn]] void fail(const std::u16string& message)
{
	throw message;
}

bool isAsciiDigit(char16_t c)
{
	return c >= u'0' && c <= u'9';
}

bool isAsciiHex(char16_t c)
{
	return (c >= u'0' && c <= u'9')
		|| (c >= u'a' && c <= u'f')
		|| (c >= u'A' && c <= u'F');
}

int hexValue(char16_t c)
{
	if (c >= u'0' && c <= u'9') return int(c - u'0');
	if (c >= u'a' && c <= u'f') return int(c - u'a') + 10;
	return int(c - u'A') + 10;
}

bool isAsciiLetter(char16_t c)
{
	return (c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z');
}

bool isOctal(char16_t c)
{
	return c >= u'0' && c <= u'7';
}

uint16_t readOctal(char16_t first, const std::u16string& source, std::size_t& pos)
{
	int value = int(first - u'0');
	int count = 1;
	while (count < 3 && pos < source.size() && isOctal(source[pos])) {
		const int next = value * 8 + int(source[pos] - u'0');
		if (next > 0xFF) break;
		value = next;
		++pos;
		++count;
	}
	return static_cast<uint16_t>(value);
}

char16_t toUpperAscii(char16_t c)
{
	if (c >= u'a' && c <= u'z') return char16_t(c - u'a' + u'A');
	return c;
}

std::wstring hexEscape(uint16_t code)
{
	static const wchar_t digits[] = L"0123456789ABCDEF";
	std::wstring result;
	result.reserve(8);
	result += L"\\x{";
	result += digits[(code >> 12) & 0xF];
	result += digits[(code >> 8) & 0xF];
	result += digits[(code >> 4) & 0xF];
	result += digits[code & 0xF];
	result += L"}";
	return result;
}

const std::wstring& anyClass()
{
	static const std::wstring value = L"[\\x{0000}-\\x{FFFF}]";
	return value;
}

const std::wstring& wordClass()
{
	static const std::wstring value = L"[\\x{0030}-\\x{0039}\\x{0041}-\\x{005A}\\x{005F}\\x{0061}-\\x{007A}\\x{0130}]";
	return value;
}

const std::wstring& notWordClass()
{
	static const std::wstring value = L"[^\\x{0030}-\\x{0039}\\x{0041}-\\x{005A}\\x{005F}\\x{0061}-\\x{007A}\\x{0130}]";
	return value;
}

const std::wstring& spaceClass()
{
	static const std::wstring value = L"[\\x{0009}-\\x{000D}\\x{0020}]";
	return value;
}

const std::wstring& notSpaceClass()
{
	static const std::wstring value = L"[^\\x{0009}-\\x{000D}\\x{0020}]";
	return value;
}

const std::wstring& digitClass()
{
	static const std::wstring value = L"[\\x{0030}-\\x{0039}]";
	return value;
}

const std::wstring& notDigitClass()
{
	static const std::wstring value = L"[^\\x{0030}-\\x{0039}]";
	return value;
}

const std::wstring& lineBreakClass()
{
	static const std::wstring value = L"[\\x{000A}\\x{000D}\\x{2028}\\x{2029}]";
	return value;
}

void addRange(std::vector<uint8_t>& bits, uint32_t from, uint32_t to)
{
	if (from > 0xFFFF) return;
	if (to > 0xFFFF) to = 0xFFFF;
	for (uint32_t c = from; c <= to; ++c) bits[c] = 1;
}

bool isVbWord(uint32_t c)
{
	return (c >= 0x30 && c <= 0x39)
		|| (c >= 0x41 && c <= 0x5A)
		|| c == 0x5F
		|| (c >= 0x61 && c <= 0x7A)
		|| c == 0x0130;
}

bool isVbSpace(uint32_t c)
{
	return c == 0x20 || (c >= 0x09 && c <= 0x0D);
}

void addPredefined(std::vector<uint8_t>& bits, char16_t kind)
{
	switch (kind) {
	case u'd':
		addRange(bits, 0x30, 0x39);
		break;
	case u'D':
		for (uint32_t c = 0; c <= 0xFFFF; ++c) {
			if (!(c >= 0x30 && c <= 0x39)) bits[c] = 1;
		}
		break;
	case u'w':
		addRange(bits, 0x30, 0x39);
		addRange(bits, 0x41, 0x5A);
		bits[0x5F] = 1;
		addRange(bits, 0x61, 0x7A);
		bits[0x0130] = 1;
		break;
	case u'W':
		for (uint32_t c = 0; c <= 0xFFFF; ++c) {
			if (!isVbWord(c)) bits[c] = 1;
		}
		break;
	case u's':
		addRange(bits, 0x09, 0x0D);
		bits[0x20] = 1;
		break;
	case u'S':
		for (uint32_t c = 0; c <= 0xFFFF; ++c) {
			if (!isVbSpace(c)) bits[c] = 1;
		}
		break;
	default:
		break;
	}
}

std::wstring classFromBits(const std::vector<uint8_t>& bits)
{
	std::wstring result;
	result.reserve(64);
	result += L"[";
	bool any = false;
	std::size_t i = 0;
	while (i < bits.size()) {
		if (!bits[i]) {
			++i;
			continue;
		}
		const std::size_t start = i;
		while (i + 1 < bits.size() && bits[i + 1]) ++i;
		const std::size_t finish = i;
		result += hexEscape(static_cast<uint16_t>(start));
		if (finish != start) {
			result += L'-';
			result += hexEscape(static_cast<uint16_t>(finish));
		}
		any = true;
		++i;
	}
	result += L"]";
	if (!any) return L"[^\\x{0000}-\\x{FFFF}]";
	return result;
}

class Translator {
public:
	Translator(const std::u16string& source, bool ignoreCase, bool multiline)
		: source_(source), ignoreCase_(ignoreCase), multiline_(multiline)
	{
	}

	std::wstring translate()
	{
		std::wstring result = parseAlternation();
		if (!eof()) {
			fail(u"Некорректный шаблон регулярного выражения: лишняя закрывающая скобка");
		}
		return result;
	}

	std::size_t groupCount() const
	{
		return groupCount_;
	}

private:
	const std::u16string& source_;
	std::size_t pos_ = 0;
	bool ignoreCase_ = false;
	bool multiline_ = false;
	std::size_t groupCount_ = 0;
	std::size_t classCount_ = 0;
	std::size_t depth_ = 0;

	bool eof() const
	{
		return pos_ >= source_.size();
	}

	char16_t take()
	{
		return source_[pos_++];
	}

	std::wstring literal(uint16_t code) const
	{
		if (ignoreCase_) code = foldCodeUnit(code);
		return hexEscape(code);
	}

	std::wstring startAnchor() const
	{
		if (!multiline_) {
			std::wstring result = L"(?<!";
			result += anyClass();
			result += L")";
			return result;
		}
		std::wstring result = L"(?:(?<!";
		result += anyClass();
		result += L")|(?<=";
		result += lineBreakClass();
		result += L"))";
		return result;
	}

	std::wstring endAnchor() const
	{
		if (!multiline_) {
			std::wstring result = L"(?!";
			result += anyClass();
			result += L")";
			return result;
		}
		std::wstring result = L"(?:(?!";
		result += anyClass();
		result += L")|(?=";
		result += lineBreakClass();
		result += L"))";
		return result;
	}

	std::wstring wordBoundary(bool positive) const
	{
		const std::wstring& word = wordClass();
		std::wstring result;
		if (positive) {
			result = L"(?:(?<=";
			result += word;
			result += L")(?!";
			result += word;
			result += L")|(?<!";
			result += word;
			result += L")(?=";
			result += word;
			result += L"))";
		} else {
			result = L"(?:(?<=";
			result += word;
			result += L")(?=";
			result += word;
			result += L")|(?<!";
			result += word;
			result += L")(?!";
			result += word;
			result += L"))";
		}
		return result;
	}

	struct BraceInfo {
		std::size_t end = 0;
		std::size_t min = 0;
		std::size_t max = 0;
		bool hasComma = false;
		bool hasMaxDigits = false;
		bool minOver = false;
		bool maxOver = false;
		bool minGreater = false;
	};

	bool digitsGreater(
		std::size_t aBegin, std::size_t aEnd,
		std::size_t bBegin, std::size_t bEnd
	) const
	{
		while (aBegin < aEnd && source_[aBegin] == u'0') ++aBegin;
		while (bBegin < bEnd && source_[bBegin] == u'0') ++bBegin;
		const std::size_t aLength = aEnd - aBegin;
		const std::size_t bLength = bEnd - bBegin;
		if (aLength != bLength) return aLength > bLength;
		for (std::size_t i = 0; i < aLength; ++i) {
			if (source_[aBegin + i] != source_[bBegin + i]) {
				return source_[aBegin + i] > source_[bBegin + i];
			}
		}
		return false;
	}

	std::size_t parseDecimal(
		std::size_t begin, std::size_t end, bool& over
	) const
	{
		const std::size_t cap = kMaxTextLength + 1;
		std::size_t value = 0;
		over = false;
		for (std::size_t i = begin; i < end; ++i) {
			if (over) continue;
			const int digit = int(source_[i] - u'0');
			value = value * 10 + static_cast<std::size_t>(digit);
			if (value > kMaxTextLength) {
				value = cap;
				over = true;
			}
		}
		return value;
	}

	bool parseBraceQuantifier(std::size_t start, BraceInfo& info) const
	{
		if (start >= source_.size() || source_[start] != u'{') return false;
		std::size_t i = start + 1;
		const std::size_t minBegin = i;
		while (i < source_.size() && isAsciiDigit(source_[i])) ++i;
		if (i == minBegin) return false;
		const std::size_t minEnd = i;
		info.min = parseDecimal(minBegin, minEnd, info.minOver);
		if (i < source_.size() && source_[i] == u'}') {
			info.max = info.min;
			info.hasMaxDigits = true;
			info.maxOver = info.minOver;
			info.end = i + 1;
			return true;
		}
		if (i >= source_.size() || source_[i] != u',') return false;
		info.hasComma = true;
		++i;
		const std::size_t maxBegin = i;
		while (i < source_.size() && isAsciiDigit(source_[i])) ++i;
		const std::size_t maxEnd = i;
		info.hasMaxDigits = maxEnd > maxBegin;
		if (info.hasMaxDigits) {
			info.max = parseDecimal(maxBegin, maxEnd, info.maxOver);
			info.minGreater = digitsGreater(minBegin, minEnd, maxBegin, maxEnd);
		}
		if (i >= source_.size() || source_[i] != u'}') return false;
		info.end = i + 1;
		return true;
	}

	bool isBraceQuantifierAt(std::size_t start) const
	{
		BraceInfo info;
		return parseBraceQuantifier(start, info);
	}

	struct AtomResult {
		std::wstring text;
		bool canQuantify = true;
	};

	bool isQuantifierStartAt(std::size_t start) const
	{
		if (start >= source_.size()) return false;
		const char16_t c = source_[start];
		return c == u'*' || c == u'+' || c == u'?' || (c == u'{' && isBraceQuantifierAt(start));
	}

	std::wstring parseAlternation()
	{
		std::wstring result = parseSequence();
		while (!eof() && source_[pos_] == u'|') {
			++pos_;
			result += L'|';
			result += parseSequence();
		}
		return result;
	}

	std::wstring parseSequence()
	{
		std::wstring result;
		while (!eof() && source_[pos_] != u'|' && source_[pos_] != u')') {
			const char16_t c = source_[pos_];
			if (c == u'*' || c == u'+' || c == u'?') {
				fail(u"Некорректный шаблон регулярного выражения: квантификатор без элемента");
			}
			if (c == u'{' && isBraceQuantifierAt(pos_)) {
				fail(u"Некорректный шаблон регулярного выражения: квантификатор без элемента");
			}
			AtomResult atom = parseAtom();
			result += parseQuantifiers(std::move(atom));
		}
		return result;
	}

	AtomResult parseAtom()
	{
		const char16_t c = take();
		switch (c) {
		case u'(':
			--pos_;
			return AtomResult{parseGroup(), true};
		case u'[':
			--pos_;
			return AtomResult{parseClass(), true};
		case u'.':
			return AtomResult{L"[^\\x{000A}]", true};
		case u'^':
			return AtomResult{startAnchor(), false};
		case u'$':
			return AtomResult{endAnchor(), false};
		case u'\\': {
			--pos_;
			const bool isBoundary = pos_ + 1 < source_.size()
				&& (source_[pos_ + 1] == u'b' || source_[pos_ + 1] == u'B');
			return AtomResult{parseEscape(), !isBoundary};
		}
		default:
			return AtomResult{literal(static_cast<uint16_t>(c)), true};
		}
	}

	std::wstring parseQuantifiers(AtomResult atomResult)
	{
		if (!atomResult.canQuantify && isQuantifierStartAt(pos_)) {
			fail(u"Некорректный шаблон регулярного выражения: квантификатор после якоря");
		}
		std::wstring atom = std::move(atomResult.text);
		bool quantified = false;
		bool impossible = false;
		if (!eof()) {
			const char16_t c = source_[pos_];
			if (c == u'*' || c == u'+' || c == u'?') {
				atom += static_cast<wchar_t>(c);
				++pos_;
				quantified = true;
			} else if (c == u'{') {
				BraceInfo info;
				if (parseBraceQuantifier(pos_, info)) {
					if (info.minGreater) {
						fail(u"Некорректный диапазон квантификатора");
					}
					if (info.minOver) {
						atom += L"[^\\x{0000}-\\x{FFFF}]";
						impossible = true;
					} else if (!info.hasComma) {
						atom += L"{" + std::to_wstring(info.min) + L"}";
					} else if (!info.hasMaxDigits || info.maxOver) {
						atom += L"{" + std::to_wstring(info.min) + L",}";
					} else {
						atom += L"{" + std::to_wstring(info.min) + L"," + std::to_wstring(info.max) + L"}";
					}
					pos_ = info.end;
					quantified = true;
				}
			}
		}
		if (quantified) {
			if (!eof() && source_[pos_] == u'?') {
				if (!impossible) atom += L'?';
				++pos_;
			}
			if (!eof()) {
				const char16_t next = source_[pos_];
				if (next == u'*' || next == u'+' || next == u'?') {
					fail(u"Некорректный шаблон регулярного выражения: повтор квантификатора");
				}
				if (next == u'{' && isBraceQuantifierAt(pos_)) {
					fail(u"Некорректный шаблон регулярного выражения: повтор квантификатора");
				}
			}
		}
		return atom;
	}

	std::wstring parseGroup()
	{
		++pos_; // '('
		if (++depth_ > 200) {
			fail(u"Слишком глубокая вложенность групп в шаблоне");
		}
		if (!eof() && source_[pos_] == u'?') {
			++pos_;
			if (eof()) fail(u"Некорректная группа");
			const char16_t kind = take();
			std::wstring prefix;
			if (kind == u':') prefix = L"(?:";
			else if (kind == u'=') prefix = L"(?=";
			else if (kind == u'!') prefix = L"(?!";
			else fail(u"Некорректный шаблон регулярного выражения: неподдерживаемая конструкция");
			std::wstring inner = parseAlternation();
			if (eof() || source_[pos_] != u')') {
				fail(u"Некорректный шаблон регулярного выражения: не закрыта группа");
			}
			++pos_;
			--depth_;
			return prefix + inner + L")";
		}

		++groupCount_;
		std::wstring inner = parseAlternation();
		if (eof() || source_[pos_] != u')') {
			fail(u"Некорректный шаблон регулярного выражения: не закрыта группа");
		}
		++pos_;
		--depth_;
		return L"(" + inner + L")";
	}

	struct ClassAtom {
		bool isChar = false;
		uint16_t ch = 0;
		char16_t predefined = 0;
	};

	ClassAtom parseClassAtom()
	{
		if (eof()) fail(u"Некорректный шаблон регулярного выражения: незакрытый класс");
		const char16_t c = take();
		if (c != u'\\') {
			ClassAtom atom;
			atom.isChar = true;
			atom.ch = static_cast<uint16_t>(c);
			return atom;
		}
		if (eof()) fail(u"Некорректный шаблон регулярного выражения: незавершенная escape-последовательность");
		const char16_t escape = take();
		ClassAtom atom;
		switch (escape) {
		case u'd':
		case u'D':
		case u'w':
		case u'W':
		case u's':
		case u'S':
			atom.predefined = escape;
			return atom;
		case u'b':
			atom.isChar = true;
			atom.ch = 0x08;
			return atom;
		case u'B':
			atom.isChar = true;
			atom.ch = static_cast<uint16_t>(u'B');
			return atom;
		case u'f':
			atom.isChar = true;
			atom.ch = 0x0C;
			return atom;
		case u'n':
			atom.isChar = true;
			atom.ch = 0x0A;
			return atom;
		case u'r':
			atom.isChar = true;
			atom.ch = 0x0D;
			return atom;
		case u't':
			atom.isChar = true;
			atom.ch = 0x09;
			return atom;
		case u'v':
			atom.isChar = true;
			atom.ch = 0x0B;
			return atom;
		case u'x':
			if (pos_ + 1 < source_.size() && isAsciiHex(source_[pos_]) && isAsciiHex(source_[pos_ + 1])) {
				const int value = hexValue(source_[pos_]) * 16 + hexValue(source_[pos_ + 1]);
				pos_ += 2;
				atom.isChar = true;
				atom.ch = static_cast<uint16_t>(value);
				return atom;
			}
			atom.isChar = true;
			atom.ch = static_cast<uint16_t>(u'x');
			return atom;
		case u'u':
			if (pos_ + 3 < source_.size()
				&& isAsciiHex(source_[pos_]) && isAsciiHex(source_[pos_ + 1])
				&& isAsciiHex(source_[pos_ + 2]) && isAsciiHex(source_[pos_ + 3])) {
				const int value = (hexValue(source_[pos_]) << 12)
					+ (hexValue(source_[pos_ + 1]) << 8)
					+ (hexValue(source_[pos_ + 2]) << 4)
					+ hexValue(source_[pos_ + 3]);
				pos_ += 4;
				atom.isChar = true;
				atom.ch = static_cast<uint16_t>(value);
				return atom;
			}
			atom.isChar = true;
			atom.ch = static_cast<uint16_t>(u'u');
			return atom;
		case u'c':
			if (!eof() && isAsciiLetter(source_[pos_])) {
				const char16_t upper = toUpperAscii(take());
				atom.isChar = true;
				atom.ch = static_cast<uint16_t>(upper & 0x1F);
				return atom;
			}
			if (!eof()) {
				atom.isChar = true;
				atom.ch = static_cast<uint16_t>(take());
				return atom;
			}
			atom.isChar = true;
			atom.ch = static_cast<uint16_t>(u'c');
			return atom;
		default:
			if (escape >= u'0' && escape <= u'7') {
				atom.isChar = true;
				atom.ch = readOctal(escape, source_, pos_);
				return atom;
			}
			atom.isChar = true;
			atom.ch = static_cast<uint16_t>(escape);
			return atom;
		}
	}

	std::wstring parseClass()
	{
		if (++classCount_ > 1024) {
			fail(u"Слишком много классов символов в шаблоне");
		}
		++pos_; // '['
		bool negated = false;
		if (!eof() && source_[pos_] == u'^') {
			negated = true;
			++pos_;
		}
		std::vector<uint8_t> bits(65536, 0);
		std::size_t items = 0;
		bool firstMember = true;
		bool closedByEscape = false;
		while (!eof()) {
			if (!firstMember && source_[pos_] == u']') break;
			if (source_[pos_] == u'\\' && pos_ + 2 < source_.size()
				&& source_[pos_ + 1] == u'c' && source_[pos_ + 2] == u']') {
				pos_ += 3;
				bits[static_cast<uint16_t>(u']')] = 1;
				++items;
				closedByEscape = true;
				break;
			}
			ClassAtom first = parseClassAtom();
			firstMember = false;
			if (!first.isChar) {
				addPredefined(bits, first.predefined);
				++items;
				continue;
			}
			if (!eof() && source_[pos_] == u'-' && pos_ + 1 < source_.size() && source_[pos_ + 1] != u']') {
				++pos_;
				ClassAtom second = parseClassAtom();
				if (!second.isChar) {
					fail(u"Некорректный шаблон регулярного выражения: диапазон с классом символов");
				}
				if (first.ch > second.ch) {
					fail(u"Некорректный шаблон регулярного выражения: диапазон символов задан неверно");
				}
				addRange(bits, first.ch, second.ch);
				++items;
			} else {
				bits[first.ch] = 1;
				++items;
			}
		}
		if (eof() && !closedByEscape) fail(u"Некорректный шаблон регулярного выражения: незакрытый класс");
		if (!closedByEscape) ++pos_; // ']'
		if (items == 0) fail(u"Некорректный шаблон регулярного выражения: пустой класс");
		if (ignoreCase_) {
			std::vector<uint8_t> folded(65536, 0);
			for (std::size_t i = 0; i < bits.size(); ++i) {
				if (bits[i]) folded[foldCodeUnit(static_cast<uint16_t>(i))] = 1;
			}
			bits.swap(folded);
		}
		if (negated) {
			for (std::size_t i = 0; i < bits.size(); ++i) bits[i] = bits[i] ? 0 : 1;
		}
		return classFromBits(bits);
	}

	std::wstring backref(std::size_t number) const
	{
		const std::wstring ref = (number <= 9)
			? (L"\\" + std::to_wstring(number))
			: (L"\\g{" + std::to_wstring(number) + L"}");
		return L"(?(" + std::to_wstring(number) + L")" + ref + L"|)";
	}

	std::wstring parseEscapeNumber(char16_t first)
	{
		if (first == u'0') {
			return literal(readOctal(first, source_, pos_));
		}
		const int firstDigit = int(first - u'0');
		if (firstDigit <= 7 && pos_ + 1 < source_.size()
			&& isOctal(source_[pos_]) && isOctal(source_[pos_ + 1])) {
			return literal(readOctal(first, source_, pos_));
		}
		if (!eof() && isAsciiDigit(source_[pos_])) {
			const int secondDigit = int(source_[pos_] - u'0');
			const int twoDigit = firstDigit * 10 + secondDigit;
			if (twoDigit >= 10 && static_cast<std::size_t>(twoDigit) <= groupCount_) {
				++pos_;
				return backref(static_cast<std::size_t>(twoDigit));
			}
		}
		if (static_cast<std::size_t>(firstDigit) <= groupCount_) {
			return backref(static_cast<std::size_t>(firstDigit));
		}
		if (firstDigit <= 7) {
			return literal(readOctal(first, source_, pos_));
		}
		return literal(static_cast<uint16_t>(first));
	}

	std::wstring parseEscape()
	{
		++pos_; // '\\'
		if (eof()) fail(u"Некорректный шаблон регулярного выражения: обратная косая черта в конце");
		const char16_t escape = take();
		switch (escape) {
		case u'd': return digitClass();
		case u'D': return notDigitClass();
		case u'w': return wordClass();
		case u'W': return notWordClass();
		case u's': return spaceClass();
		case u'S': return notSpaceClass();
		case u'b': return wordBoundary(true);
		case u'B': return wordBoundary(false);
		case u'f': return literal(0x0C);
		case u'n': return literal(0x0A);
		case u'r': return literal(0x0D);
		case u't': return literal(0x09);
		case u'v': return literal(0x0B);
		case u'x':
			if (pos_ + 1 < source_.size() && isAsciiHex(source_[pos_]) && isAsciiHex(source_[pos_ + 1])) {
				const int value = hexValue(source_[pos_]) * 16 + hexValue(source_[pos_ + 1]);
				pos_ += 2;
				return literal(static_cast<uint16_t>(value));
			}
			return literal(static_cast<uint16_t>(u'x'));
		case u'u':
			if (pos_ + 3 < source_.size()
				&& isAsciiHex(source_[pos_]) && isAsciiHex(source_[pos_ + 1])
				&& isAsciiHex(source_[pos_ + 2]) && isAsciiHex(source_[pos_ + 3])) {
				const int value = (hexValue(source_[pos_]) << 12)
					+ (hexValue(source_[pos_ + 1]) << 8)
					+ (hexValue(source_[pos_ + 2]) << 4)
					+ hexValue(source_[pos_ + 3]);
				pos_ += 4;
				return literal(static_cast<uint16_t>(value));
			}
			return literal(static_cast<uint16_t>(u'u'));
		case u'c':
			if (eof()) return literal(0);
			if (isAsciiLetter(source_[pos_])) {
				const char16_t upper = toUpperAscii(take());
				return literal(static_cast<uint16_t>(upper & 0x1F));
			}
			return L"[^\\x{0000}-\\x{FFFF}]";
		default:
			if (escape >= u'0' && escape <= u'9') return parseEscapeNumber(escape);
			return literal(static_cast<uint16_t>(escape));
		}
	}
};

std::wstring widenCodeUnits(const std::u16string& text)
{
	std::wstring result;
	result.resize(text.size());
	for (std::size_t i = 0; i < text.size(); ++i) {
		result[i] = static_cast<wchar_t>(static_cast<uint16_t>(text[i]));
	}
	return result;
}

std::wstring widenAndFold(const std::u16string& text, bool ignoreCase)
{
	std::wstring result = widenCodeUnits(text);
	if (ignoreCase) {
		for (std::size_t i = 0; i < result.size(); ++i) {
			const uint16_t folded = foldCodeUnit(static_cast<uint16_t>(result[i]));
			result[i] = static_cast<wchar_t>(folded);
		}
	}
	return result;
}

std::u16string toU16(std::size_t value)
{
	const std::string ascii = std::to_string(value);
	std::u16string result;
	result.reserve(ascii.size());
	for (char c : ascii) result.push_back(static_cast<char16_t>(static_cast<unsigned char>(c)));
	return result;
}

void appendJsonString(std::u16string& out, const std::u16string& value, std::size_t pos = 0, std::size_t length = std::u16string::npos)
{
	static const char16_t hexDigits[] = u"0123456789ABCDEF";
	if (length == std::u16string::npos || pos + length > value.size()) length = value.size() - pos;
	out.push_back(u'"');
	for (std::size_t i = 0; i < length; ++i) {
		const uint16_t c = static_cast<uint16_t>(value[pos + i]);
		switch (c) {
		case 0x22:
			out += u"\\\"";
			break;
		case 0x5C:
			out += u"\\\\";
			break;
		case 0x08:
			out += u"\\b";
			break;
		case 0x0C:
			out += u"\\f";
			break;
		case 0x0A:
			out += u"\\n";
			break;
		case 0x0D:
			out += u"\\r";
			break;
		case 0x09:
			out += u"\\t";
			break;
		default:
			if (c < 0x20) {
				out += u"\\u00";
				out.push_back(hexDigits[(c >> 4) & 0xF]);
				out.push_back(hexDigits[c & 0xF]);
			} else {
				out.push_back(value[pos + i]);
			}
			break;
		}
	}
	out.push_back(u'"');
}

} // namespace

struct RegExpImpl {
	boost::wregex regex;
	std::size_t groupCount = 0;
	bool ignoreCase = false;
	bool multiline = false;

	RegExpImpl(const std::wstring& pattern, std::size_t groups, bool ic, bool ml)
		: regex(pattern, boost::regex_constants::perl), groupCount(groups), ignoreCase(ic), multiline(ml)
	{
	}
};

namespace {

struct GroupMatch {
	bool matched = false;
	std::size_t pos = 0;
	std::size_t length = 0;
};

struct RawMatch {
	std::size_t pos = 0;
	std::size_t length = 0;
	std::vector<GroupMatch> groups;
};

std::vector<RawMatch> findMatches(const RegExpImpl& impl, const std::u16string& text, bool global)
{
	if (text.size() > kMaxTextLength) {
		fail(u"Слишком длинная строка для регулярного выражения");
	}
	const std::wstring haystack = widenAndFold(text, impl.ignoreCase);
	const wchar_t* const base = haystack.data();
	const wchar_t* const finish = base + haystack.size();
	const std::size_t length = haystack.size();
	std::vector<RawMatch> matches;
	std::size_t searchPos = 0;
	while (searchPos <= length) {
		boost::match_results<const wchar_t*> match;
		boost::match_flag_type flags = boost::match_default;
		if (searchPos > 0) {
			flags = static_cast<boost::match_flag_type>(
				static_cast<int>(flags) | static_cast<int>(boost::regex_constants::match_prev_avail)
			);
		}
		const wchar_t* const first = base + searchPos;
		bool found = false;
		try {
			found = boost::regex_search(first, finish, match, impl.regex, flags, base);
		} catch (const boost::regex_error&) {
			fail(u"Слишком сложный шаблон регулярного выражения");
		}
		if (!found) break;

		RawMatch item;
		item.pos = static_cast<std::size_t>(match[0].first - base);
		item.length = static_cast<std::size_t>(match[0].second - match[0].first);
		item.groups.resize(impl.groupCount);
		for (std::size_t g = 1; g <= impl.groupCount; ++g) {
			if (g < match.size() && match[g].matched) {
				GroupMatch& group = item.groups[g - 1];
				group.matched = true;
				group.pos = static_cast<std::size_t>(match[g].first - base);
				group.length = static_cast<std::size_t>(match[g].second - match[g].first);
			}
		}
		matches.push_back(std::move(item));
		if (matches.size() > kMaxMatches) {
			fail(u"Слишком много совпадений регулярного выражения");
		}
		if (!global) break;
		const RawMatch& saved = matches.back();
		if (saved.length == 0) {
			if (saved.pos >= length) break;
			searchPos = saved.pos + 1;
		} else {
			searchPos = saved.pos + saved.length;
		}
	}
	return matches;
}

void appendGroup(std::u16string& out, const std::u16string& original, const RawMatch& match, std::size_t groupNumber)
{
	if (groupNumber == 0 || groupNumber > match.groups.size()) return;
	const GroupMatch& group = match.groups[groupNumber - 1];
	if (group.matched && group.length > 0) {
		out.append(original, group.pos, group.length);
	}
}

void appendReplacement(
	std::u16string& out,
	const std::u16string& replacement,
	const std::u16string& original,
	const RawMatch& match,
	std::size_t groupCount
)
{
	std::size_t i = 0;
	while (i < replacement.size()) {
		if (replacement[i] != u'$' || i + 1 >= replacement.size()) {
			out.push_back(replacement[i]);
			++i;
			continue;
		}
		const char16_t token = replacement[i + 1];
		if (token == u'$') {
			out.push_back(u'$');
			i += 2;
			continue;
		}
		if (token == u'&') {
			out.append(original, match.pos, match.length);
			i += 2;
			continue;
		}
		if (token == u'`') {
			out.append(original, 0, match.pos);
			i += 2;
			continue;
		}
		if (token == u'\'') {
			out.append(original, match.pos + match.length, original.size() - (match.pos + match.length));
			i += 2;
			continue;
		}
		if (token == u'_') {
			out.append(original);
			i += 2;
			continue;
		}
		if (token == u'+') {
			if (groupCount == 0) out.append(original, match.pos, match.length);
			else appendGroup(out, original, match, groupCount);
			i += 2;
			continue;
		}
		if (isAsciiDigit(token)) {
			if (token == u'0') {
				if (i + 2 < replacement.size() && replacement[i + 2] >= u'1' && replacement[i + 2] <= u'9') {
					const std::size_t group = static_cast<std::size_t>(replacement[i + 2] - u'0');
					if (group <= groupCount) {
						appendGroup(out, original, match, group);
						i += 3;
						continue;
					}
				}
				out.push_back(u'$');
				++i;
				continue;
			}
			const int firstDigit = int(token - u'0');
			const bool hasSecond = i + 2 < replacement.size() && isAsciiDigit(replacement[i + 2]);
			if (hasSecond) {
				const int secondDigit = int(replacement[i + 2] - u'0');
				const int twoDigit = firstDigit * 10 + secondDigit;
				if (static_cast<std::size_t>(twoDigit) <= groupCount) {
					appendGroup(out, original, match, static_cast<std::size_t>(twoDigit));
					i += 3;
					continue;
				}
				if (static_cast<std::size_t>(firstDigit) <= groupCount) {
					appendGroup(out, original, match, static_cast<std::size_t>(firstDigit));
					out.push_back(replacement[i + 2]);
					i += 3;
					continue;
				}
				out.push_back(u'$');
				++i;
				continue;
			}
			if (static_cast<std::size_t>(firstDigit) <= groupCount) {
				appendGroup(out, original, match, static_cast<std::size_t>(firstDigit));
				i += 2;
				continue;
			}
			out.push_back(u'$');
			++i;
			continue;
		}
		out.push_back(u'$');
		++i;
	}
}

void checkResultLength(const std::u16string& result)
{
	if (result.size() > kMaxResultLength) {
		fail(u"Слишком большой результат регулярного выражения");
	}
}

} // namespace

CompiledRegExp::CompiledRegExp(std::shared_ptr<const RegExpImpl> impl)
	: impl_(std::move(impl))
{
}

std::shared_ptr<const CompiledRegExp> CompiledRegExp::compile(
	const std::u16string& pattern,
	bool ignoreCase,
	bool multiline
)
{
	if (pattern.size() > kMaxPatternLength) {
		fail(u"Слишком длинный шаблон регулярного выражения");
	}
	Translator translator(pattern, ignoreCase, multiline);
	const std::wstring translated = translator.translate();
	if (translated.size() > kMaxTranslatedPatternLength) {
		fail(u"Шаблон регулярного выражения слишком сложен");
	}
	try {
		auto impl = std::make_shared<RegExpImpl>(translated, translator.groupCount(), ignoreCase, multiline);
		return std::shared_ptr<const CompiledRegExp>(new CompiledRegExp(std::move(impl)));
	} catch (const boost::regex_error&) {
		fail(u"Некорректный шаблон регулярного выражения");
	}
}

std::size_t CompiledRegExp::groupCount() const
{
	return impl_->groupCount;
}

bool CompiledRegExp::test(const std::u16string& text) const
{
	return !findMatches(*impl_, text, false).empty();
}

std::u16string CompiledRegExp::replace(
	const std::u16string& text,
	const std::u16string& replacement,
	bool global
) const
{
	const std::vector<RawMatch> matches = findMatches(*impl_, text, global);
	std::u16string result;
	result.reserve(text.size());
	std::size_t lastEnd = 0;
	for (const RawMatch& match : matches) {
		if (match.pos > lastEnd) result.append(text, lastEnd, match.pos - lastEnd);
		appendReplacement(result, replacement, text, match, impl_->groupCount);
		checkResultLength(result);
		lastEnd = match.pos + match.length;
	}
	if (lastEnd < text.size()) result.append(text, lastEnd, text.size() - lastEnd);
	checkResultLength(result);
	return result;
}

std::u16string CompiledRegExp::execute(const std::u16string& text, bool global) const
{
	const std::vector<RawMatch> matches = findMatches(*impl_, text, global);
	std::u16string result = u"[";
	for (std::size_t i = 0; i < matches.size(); ++i) {
		if (i > 0) result.push_back(u',');
		const RawMatch& match = matches[i];
		result += u"{\"Value\":";
		appendJsonString(result, text, match.pos, match.length);
		result += u",\"FirstIndex\":";
		result += toU16(match.pos);
		result += u",\"Length\":";
		result += toU16(match.length);
		result += u",\"SubMatches\":[";
		for (std::size_t g = 0; g < match.groups.size(); ++g) {
			if (g > 0) result.push_back(u',');
			const GroupMatch& group = match.groups[g];
			if (group.matched) {
				appendJsonString(result, text, group.pos, group.length);
			} else {
				result += u"null";
			}
		}
		result += u"]}";
		checkResultLength(result);
	}
	result += u"]";
	checkResultLength(result);
	return result;
}

std::u16string CompiledRegExp::split(const std::u16string& text) const
{
	const std::vector<RawMatch> matches = findMatches(*impl_, text, true);
	std::u16string result = u"[";
	bool first = true;
	auto emit = [&](std::size_t start, std::size_t length) {
		if (!first) result.push_back(u',');
		first = false;
		appendJsonString(result, text, start, length);
		checkResultLength(result);
	};
	std::size_t lastEnd = 0;
	for (const RawMatch& match : matches) {
		const std::size_t pos = match.pos < lastEnd ? lastEnd : match.pos;
		emit(lastEnd, pos - lastEnd);
		const std::size_t end = match.pos + match.length;
		if (end > lastEnd) lastEnd = end;
	}
	emit(lastEnd, text.size() - lastEnd);
	result += u"]";
	checkResultLength(result);
	return result;
}

} // namespace vext

#endif // USE_BOOST
