#include "RegExpEngine.h"

#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using vext::CompiledRegExp;

namespace {

int g_failures = 0;
int g_checks = 0;

std::string toUtf8(const std::u16string& value)
{
	std::string result;
	result.reserve(value.size());
	for (char16_t c : value) {
		const uint16_t code = static_cast<uint16_t>(c);
		if (code < 0x80) {
			result.push_back(static_cast<char>(code));
		} else if (code < 0x800) {
			result.push_back(static_cast<char>(0xC0 | (code >> 6)));
			result.push_back(static_cast<char>(0x80 | (code & 0x3F)));
		} else {
			result.push_back(static_cast<char>(0xE0 | (code >> 12)));
			result.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
			result.push_back(static_cast<char>(0x80 | (code & 0x3F)));
		}
	}
	return result;
}

void check(bool condition, const std::string& name)
{
	++g_checks;
	if (!condition) {
		++g_failures;
		std::cerr << "FAIL: " << name << "\n";
	}
}

void checkEqual(const std::u16string& actual, const std::u16string& expected, const std::string& name)
{
	++g_checks;
	if (actual != expected) {
		++g_failures;
		std::cerr << "FAIL: " << name << "\n  actual:   " << toUtf8(actual) << "\n  expected: " << toUtf8(expected) << "\n";
	}
}

void checkEqual(const std::string& actual, const std::string& expected, const std::string& name)
{
	++g_checks;
	if (actual != expected) {
		++g_failures;
		std::cerr << "FAIL: " << name << "\n  actual:   " << actual << "\n  expected: " << expected << "\n";
	}
}

std::shared_ptr<const CompiledRegExp> compile(const std::u16string& pattern, bool ignoreCase = false, bool multiline = false)
{
	return CompiledRegExp::compile(pattern, ignoreCase, multiline);
}

bool test(const std::u16string& pattern, const std::u16string& text, bool ignoreCase = false, bool multiline = false)
{
	return compile(pattern, ignoreCase, multiline)->test(text);
}

void expectCompileError(const std::u16string& pattern, const std::string& name)
{
	++g_checks;
	try {
		compile(pattern);
		++g_failures;
		std::cerr << "FAIL: expected compile error: " << name << "\n";
	} catch (const std::u16string&) {
	} catch (...) {
		++g_failures;
		std::cerr << "FAIL: expected u16string error: " << name << "\n";
	}
}

void testTranslationAndSyntax()
{
	check(test(u"", u""), "empty pattern empty text");
	check(test(u"", u"abc"), "empty pattern text");
	expectCompileError(u"(", "unclosed group");
	expectCompileError(u")", "unexpected close");
	expectCompileError(u"*a", "quantifier without atom");
	expectCompileError(u"a++", "possessive quantifier");
	expectCompileError(u"a**", "double quantifier");
	expectCompileError(u"a{2}{3}", "double brace quantifier");
	expectCompileError(u"a{999999999999,100001}", "huge min greater than max");
	check(test(u"^a{100001}$", std::u16string(100001, u'a')), "large quantifier within text limit");
	check(!test(u"a{999999999999}", u"a"), "huge exact quantifier never matches");
	check(!test(u"a{999999999999,}", u"a"), "huge minimum quantifier never matches");
	check(test(u"^a{2,999999999999}$", u"aa"), "huge maximum quantifier treated as unbounded");
	check(test(u"^a{0,999999999999}$", u""), "huge maximum quantifier allows empty");
	expectCompileError(u"[a", "unclosed class");
	expectCompileError(u"[]", "empty class");
	expectCompileError(u"[^]", "empty negated class");
	expectCompileError(u"[z-a]", "invalid class range");
	expectCompileError(u"(?<=a)", "lookbehind");
	expectCompileError(u"(?<x>a)", "named group");
	expectCompileError(u"(?'x'a)", "named group quote");
	expectCompileError(u"(?i)a", "inline flags");
	expectCompileError(u"(?>a)", "atomic group");
	expectCompileError(u"\\", "trailing backslash");
	expectCompileError(u"^*a", "quantifier after start anchor");
	expectCompileError(u"$+a", "quantifier after end anchor");
	expectCompileError(u"\\b*a", "quantifier after word boundary");

	check(test(u"^\\p{L}$", u"p{L}"), "identity escape p");
	check(!test(u"^\\p{L}$", u"A"), "identity escape is not letter");
	check(test(u"^\\A\\Z\\z\\e\\K\\Q$", u"AZzeKQ"), "identity escapes");
	check(test(u"^\\Qx\\E$", u"QxE"), "Q and E are literals");
	check(test(u"^a{,}$", u"a{,}"), "invalid brace is literal");
	check(test(u"^\\x{41}$", std::u16string(41, u'x').c_str()), "invalid x is literal x before quantifier");
	check(test(u"^\\u41$", u"u41"), "short u escape");
	check(test(u"^\\x41$", u"A"), "x escape");
	check(test(u"^\\u0410$", u"\u0410"), "u escape");
	check(compile(u"^\\x41$")->groupCount() == 0, "group count without groups");
	check(compile(u"^(a)(?:b)(?=(c))c$")->groupCount() == 2, "group count with noncapture and lookahead");
}

void testUtf16AndDot()
{
	const std::u16string emoji = {u'\xD83D', u'\xDE00'};
	check(!compile(u"^.$")->test(emoji), "dot matches one code unit only");
	check(test(u"^..$", emoji.c_str()), "two dots match surrogate pair");
	check(test(u"^.$", u"\r"), "dot matches CR");
	check(!test(u"^.$", u"\n"), "dot excludes LF");
	check(test(u"^.$", u"\v"), "dot matches VT");
	check(test(u"^.$", u"\f"), "dot matches FF");
	check(test(u"^.$", u"\u2028"), "dot matches LS");
	check(test(u"^.$", u"\u00A0"), "dot matches NBSP");

	std::u16string expected = u"[{\"Value\":\"";
	expected.push_back(emoji[0]);
	expected += u"\",\"FirstIndex\":0,\"Length\":1,\"SubMatches\":[]},{\"Value\":\"";
	expected.push_back(emoji[1]);
	expected += u"\",\"FirstIndex\":1,\"Length\":1,\"SubMatches\":[]}]";
	checkEqual(compile(u".")->execute(emoji, true), expected, "execute dot on surrogate pair");
}

void testShortcutsAndClasses()
{
	check(test(u"^\\w+$", u"abc_09"), "word class ascii");
	check(!test(u"^\\w+$", u"\u0430"), "word class does not include cyrillic");
	check(test(u"^\\w$", u"\u0130"), "word class includes dotted I as in VBScript");
	check(!test(u"^[A-Za-z0-9_]$", u"\u0130"), "explicit word class excludes dotted I");
	check(!test(u"^\\W$", u"\u0130"), "not-word excludes dotted I");
	check(test(u"^\\d+$", u"0123456789"), "digit class");
	check(!test(u"^\\d$", u"\u0661"), "digit class ascii only");
	check(test(u"^\\s$", u"\t"), "space tab");
	check(test(u"^\\s$", u"\r"), "space cr");
	check(test(u"^\\s$", u"\v"), "space vt");
	check(test(u"^\\s$", u"\f"), "space ff");
	check(!test(u"^\\s$", u"\u00A0"), "space excludes NBSP");
	check(test(u"^[\\s\\S]$", u"\n"), "class with predefined complement");
	check(test(u"^[a-]$", u"-"), "dash at end");
	check(test(u"^[-a]$", u"-"), "dash at start");
	check(test(u"^[\\B]$", u"B"), "backslash B in class is B");
	check(test(u"^[\\b]$", std::u16string(1, u'\x08').c_str()), "backslash b in class is backspace");
	check(test(u"^\\bfoo\\b$", u"foo"), "word boundary");
	check(!test(u"^\\bfoo\\b$", u"_foo"), "word boundary rejects underscore prefix");
	check(test(u"^\\bfoo\\b", u"foo bar"), "word boundary search");
	check(!test(u"^\\b\\w+\\b$", u"\u043f\u0440\u0438\u0432\u0435\u0442"), "word boundary ascii only");
	check(test(u"\\Bfoo\\B", u"afoob"), "non-boundary");
	check(test(u"^(?=(\\x41))\\1$", u"A"), "lookahead capture");
	check(test(u"(?=a)+a", u"a"), "quantified lookahead");
	check(test(u"^a.*?b$", u"axbxb"), "lazy quantifier");
	check(test(u"^(a)(?:b)(?=(c))c$", u"abc"), "noncapturing and lookahead");
	check(test(u"^(a)\\1$", u"aa"), "backref");
	check(test(u"^(?:(a)|b)+$", u"aba"), "repeated group with empty capture");
	check(test(u"^[]]$", u"]"), "leading bracket in class");
	check(test(u"^[]a]$", u"]"), "leading bracket with char 1");
	check(test(u"^[]a]$", u"a"), "leading bracket with char 2");
	check(test(u"^[^]a]$", u"b"), "negated class with leading bracket");
	check(!test(u"^[^]a]$", u"]"), "negated class with leading bracket excludes");
	check(test(u"^[\\c%]$", u"%"), "invalid control escape in class takes next char");
	check(!test(u"^[\\c%]$", u"c"), "invalid control escape in class is not c");
	check(test(u"^[\\c1]$", u"1"), "invalid control escape in class takes digit");
	check(test(u"^[\\cA]$", std::u16string(1, u'\x01')), "control escape in class");
	check(test(u"^[\\c]$", u"]"), "control escape before class close");
	check(test(u"^[\\c]]$", u"]]"), "control escape before class close and literal bracket");
	check(test(u"^[\\400]$", u" "), "octal overflow in class first char");
	check(test(u"^[\\400]$", u"0"), "octal overflow in class remainder");
	check(test(u"^[\\777]$", u"?"), "octal 777 in class first char");
	check(test(u"^[\\777]$", u"7"), "octal 777 in class remainder");
}

void testEscapesAndBackrefs()
{
	check(test(u"^\\cA$", std::u16string(1, u'\x01').c_str()), "control escape");
	check(test(u"^\\101$", u"A"), "octal escape");
	check(test(u"^\\10$", std::u16string(1, u'\x08').c_str()), "octal ten without groups");
	check(test(u"^(\\x41)\\10$", u"AA0"), "backref one plus literal zero");
	check(test(u"^\\1(a)$", std::u16string(1, u'\x01') + u"a"), "forward backref is octal");
	check(test(u"^(a)(b)(c)(d)(e)(f)(g)(h)(i)(j)\\10$", u"abcdefghijj"), "backref group ten");
	check(test(u"^\\08$", std::u16string(1, u'\x00') + u"8"), "null octal followed by digit");
	check(test(u"^(a)?\\1b$", u"b"), "backref to unmatched group is empty");
	check(test(u"^(a\\1)$", u"a"), "backref to open group is empty");
	check(test(u"^(?:(a)|\\1b)$", u"b"), "backref in unmatched alternative is empty");
	check(test(u"^(a)\\101$", u"aA"), "three digit octal has priority over backref");
	check(!test(u"^(a)\\101$", u"aa01"), "three digit octal is not backref");
	check(test(u"^\\400$", u" 0"), "octal stops before overflow");
	check(!test(u"^\\400$", std::u16string(1, u'\x00')), "octal overflow does not wrap");
	check(test(u"^\\456$", u"%6"), "octal 456");
	check(test(u"^\\777$", u"?7"), "octal 777");
	check(test(u"\\c", std::u16string(1, u'\x00')), "trailing control escape is NUL");
	check(!test(u"\\c", u"c"), "trailing control escape is not literal c");
	check(!test(u"^\\c$", std::u16string(1, u'\x00')), "control escape before end anchor is impossible");
}

void testIgnoreCase()
{
	check(test(u"^HELLO$", u"hello", true), "latin ignore case");
	check(test(u"^\u041F\u0420\u0418\u0412\u0415\u0422$", u"\u041F\u0440\u0438\u0432\u0435\u0442", true), "cyrillic ignore case");
	check(test(u"^[a-z]+$", u"Z", true), "latin range ignore case");
	check(test(u"^[\u0410-\u042F]$", u"\u044f", true), "cyrillic uppercase range ignore case");
	check(!test(u"^[\u0430-\u044F]$", u"\u0401", true), "yo outside lowercase range");
	check(test(u"^\u0401$", u"\u0451", true), "literal yo ignore case");
	check(!compile(u"^\u00DF$", true)->test(u"SS"), "sharp s does not fold to ss");
	check(compile(u"^i$", true)->test(u"\u0130"), "dotted I folds to i");
	check(!compile(u"^\u0131$", true)->test(u"I"), "dotless i does not fold to I");
	check(test(u"^\u03C3$", u"\u03A3", true), "greek sigma ignore case");
	check(!test(u"^\u03C2$", u"\u03A3", true), "greek final sigma does not fold to sigma");
	check(test(u"^\u0441\u0442\u0440\u043E\u043A\u0430$", u"\u0421\u0422\u0420\u041E\u041A\u0410", true), "russian uppercase");
}

void testAnchors()
{
	check(test(u"^a$", u"a"), "anchors simple");
	check(!test(u"^a$", u"a\n"), "dollar is exact end without multiline");
	check(!test(u"a$b", u"a$b"), "dollar in middle is anchor");
	check(!test(u"^a$", u"b\na"), "start and end without multiline");
	check(test(u"^a$", u"b\na", false, true), "multiline line match");
	check(test(u"^a$", u"a\r\n", false, true), "multiline before crlf");
	checkEqual(compile(u"^", false, true)->replace(u"a\r\nb", u"X", true), u"Xa\rX\nXb", "multiline start anchors crlf");
	checkEqual(compile(u"$", false, true)->replace(u"a\r\nb", u"X", true), u"aX\rX\nbX", "multiline end anchors crlf");
	checkEqual(compile(u"^", false, false)->replace(u"abc", u"X", true), u"Xabc", "start anchor non multiline global");
	checkEqual(compile(u"\\b")->replace(u"ab", u"X", true), u"XabX", "global word boundary uses previous char");
	check(test(u"^a", u"\u2028a", false, true), "multiline start after LS");
	check(test(u"a$", u"a\u2029b", false, true), "multiline end before PS");
}

void testReplace()
{
	checkEqual(compile(u"(a)(b)")->replace(u"ab", u"$1-$2", false), u"a-b", "replace groups");
	checkEqual(compile(u"(a)(b)")->replace(u"ab", u"$01/$02/$00/$0/${1}", false), u"a/b/$00/$0/${1}", "replace numeric tokens");
	checkEqual(compile(u"(a)(b)")->replace(u"ab", u"$10/$20/$99/$3", false), u"a0/b0/$99/$3", "replace two digit tokens");
	checkEqual(compile(u"(a)(b)")->replace(u"ab", u"[$&][$+][$$][$_][$`][$']", false), u"[ab][b][$][ab][][]", "replace special tokens");
	checkEqual(compile(u"(a)|(b)")->replace(u"a", u"<$+>", false), u"<>", "replace last group unmatched");
	checkEqual(compile(u"a")->replace(u"a", u"<$+>", false), u"<a>", "replace plus without groups");
	checkEqual(compile(u"a")->replace(u"aaa", u"X", false), u"Xaa", "replace non global");
	checkEqual(compile(u"a")->replace(u"aaa", u"X", true), u"XXX", "replace global");
	checkEqual(compile(u"a*")->replace(u"bab", u"X", true), u"XbXXbX", "replace empty matches star");
	checkEqual(compile(u"a?")->replace(u"b", u"X", true), u"XbX", "replace empty matches question");
	checkEqual(compile(u"")->replace(u"abc", u"X", true), u"XaXbXcX", "replace empty pattern global");
	checkEqual(compile(u"a")->replace(u"aa", u"\\$&", true), u"\\a\\a", "replace backslash literal");
	checkEqual(compile(u"b")->replace(u"ab ab", u"[$`]", true), u"a[a] a[ab a]", "replace prefix token");
	checkEqual(compile(u"a")->replace(u"ab ab", u"[$']", true), u"[b ab]b [b]b", "replace suffix token");
	checkEqual(compile(u"(a)(b)?")->replace(u"ab a", u"<$2>", true), u"<b> <>", "replace unmatched group");
}

void testExecute()
{
	checkEqual(
		compile(u"(a)(b)?")->execute(u"a", true),
		u"[{\"Value\":\"a\",\"FirstIndex\":0,\"Length\":1,\"SubMatches\":[\"a\",null]}]",
		"execute optional group"
	);
	checkEqual(
		compile(u"(a)(b)?")->execute(u"ab a", true),
		u"[{\"Value\":\"ab\",\"FirstIndex\":0,\"Length\":2,\"SubMatches\":[\"a\",\"b\"]},{\"Value\":\"a\",\"FirstIndex\":3,\"Length\":1,\"SubMatches\":[\"a\",null]}]",
		"execute global"
	);
	checkEqual(
		compile(u"(a)(b)?")->execute(u"ab a", false),
		u"[{\"Value\":\"ab\",\"FirstIndex\":0,\"Length\":2,\"SubMatches\":[\"a\",\"b\"]}]",
		"execute non global"
	);
	checkEqual(compile(u"a")->execute(u"a", true), u"[{\"Value\":\"a\",\"FirstIndex\":0,\"Length\":1,\"SubMatches\":[]}]", "execute no groups");
	checkEqual(compile(u"a")->execute(u"b", true), u"[]", "execute no matches");
	checkEqual(compile(u"(a)()")->execute(u"a", true), u"[{\"Value\":\"a\",\"FirstIndex\":0,\"Length\":1,\"SubMatches\":[\"a\",\"\"]}]", "execute empty participating group");
	checkEqual(
		compile(u"^(?:(a){999999999999}|(b))$")->execute(u"b", true),
		u"[{\"Value\":\"b\",\"FirstIndex\":0,\"Length\":1,\"SubMatches\":[null,\"b\"]}]",
		"huge quantifier preserves group numbering"
	);
	checkEqual(compile(u"a+?")->execute(u"aaa", true),
		u"[{\"Value\":\"a\",\"FirstIndex\":0,\"Length\":1,\"SubMatches\":[]},{\"Value\":\"a\",\"FirstIndex\":1,\"Length\":1,\"SubMatches\":[]},{\"Value\":\"a\",\"FirstIndex\":2,\"Length\":1,\"SubMatches\":[]}]",
		"execute lazy global");
	std::u16string source = u"a\"b\\c";
	source.push_back(u'\x01');
	source.push_back(u'\n');
	checkEqual(
		compile(u"^[\\s\\S]+$")->execute(source, true),
		u"[{\"Value\":\"a\\\"b\\\\c\\u0001\\n\",\"FirstIndex\":0,\"Length\":7,\"SubMatches\":[]}]",
		"execute json escaping"
	);
}

void testSplit()
{
	checkEqual(compile(u"\\s+")->split(u"a b\tc"), u"[\"a\",\"b\",\"c\"]", "split whitespace");
	checkEqual(compile(u",")->split(u"a,,b"), u"[\"a\",\"\",\"b\"]", "split empty elements");
	checkEqual(compile(u"")->split(u"abc"), u"[\"\",\"a\",\"b\",\"c\",\"\"]", "split empty pattern");
	checkEqual(compile(u"a*")->split(u"aa"), u"[\"\",\"\",\"\"]", "split empty matches star");
	checkEqual(compile(u"z")->split(u"abc"), u"[\"abc\"]", "split no matches");
	checkEqual(compile(u"(,)")->split(u"a,b"), u"[\"a\",\"b\"]", "split excludes capturing groups");
	checkEqual(compile(u",")->split(u"\u0430,\u0431"), u"[\"\u0430\",\"\u0431\"]", "split cyrillic");
}

void testLimits()
{
	expectCompileError(std::u16string(vext::kMaxPatternLength + 1, u'a'), "too long pattern");
	expectCompileError(
		std::u16string(301, u'(') + u"a" + std::u16string(301, u')'),
		"too deep nesting"
	);
	std::u16string complexPattern;
	for (int i = 0; i < 20000; ++i) complexPattern += u"\\b";
	expectCompileError(complexPattern, "too complex translated pattern");
}

} // namespace

int main()
{
	testTranslationAndSyntax();
	testUtf16AndDot();
	testShortcutsAndClasses();
	testEscapesAndBackrefs();
	testIgnoreCase();
	testAnchors();
	testReplace();
	testExecute();
	testSplit();
	testLimits();

	if (g_failures != 0) {
		std::cerr << g_failures << " of " << g_checks << " checks failed\n";
		return 1;
	}
	std::cout << "RegExpTest: " << g_checks << " checks passed\n";
	return 0;
}
