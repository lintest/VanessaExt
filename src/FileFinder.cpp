#include "FileFinder.h"

#include <iostream>
#include <fstream>
#include <algorithm>
#include <sstream>
#include <fstream>
#include <codecvt>

#ifndef _WINDOWS
// boost::filesystem::path на Linux строит путь из std::wstring через
// std::codecvt<wchar_t, char> текущей локали. В контейнере CI локаль "C",
// поэтому кириллица в пути (например, "Вложенная папка") бросала
// std::range_error, и НайтиФайлы возвращал Undefined вместо JSON.
// Работаем с путями в UTF-8 и конвертируем сами. wchar_t на Linux 32-битный,
// поэтому используем codecvt_utf8<wchar_t>, а не codecvt_utf8_utf16.
static std::string ToUtf8(const std::wstring& text)
{
	std::wstring_convert<std::codecvt_utf8<wchar_t>> conv;
	return conv.to_bytes(text);
}

static std::wstring FromUtf8(const std::string& text)
{
	std::wstring_convert<std::codecvt_utf8<wchar_t>> conv;
	return conv.from_bytes(text);
}
#endif //!_WINDOWS

// Понижение регистра без зависимости от локали. Раньше образец понижался
// через std::locale() (C), а содержимое файлов — через locale_ru (ru_RU).
// Наборы символов не совпадали: в C-локали кириллица не понижается, поэтому
// поиск без учёта регистра не находил ничего. Обрабатываем ASCII и кириллицу
// вручную — одинаково с обеих сторон на любой платформе.
static wchar_t lowerChar(wchar_t c)
{
	if (c >= L'A' && c <= L'Z') return static_cast<wchar_t>(c + 32);
	if (c >= L'\u0410' && c <= L'\u042F') return static_cast<wchar_t>(c + 32);
	if (c == L'\u0401') return L'\u0451';
	return c;
}

static void wstr_tolower(std::wstring& text)
{
	for (auto& c : text) c = lowerChar(c);
}

FileFinder::FileFinder(const std::wstring& text, bool ignoreCase, bool recurseDirs, bool includeDirs)
	: m_text(text), m_ignoreCase(ignoreCase), m_recurseDirs(recurseDirs), m_includeDirs(includeDirs)
{
	if (ignoreCase) {
		wstr_tolower(m_text);
	}
}

bool FileFinder::search(const std::wstring& path)
{
	if (m_text.empty()) {
		return true;
	}
#ifdef _WINDOWS
	std::wifstream wif(path);
#else
	std::wifstream wif(ToUtf8(path));
#endif
	// locale_ru — безопасный глобальный (см. MakeLocaleRu в AddInNative.cpp):
	// ru_RU.UTF-8, иначе "", иначе classic. Жёсткий std::locale("ru_RU.UTF-8")
	// бросал std::runtime_error там, где локали нет (ubuntu-раннер CI), и
	// НайтиФайлы возвращал Undefined вместо JSON.
	wif.imbue(std::locale(std::locale(), new std::codecvt_utf8<wchar_t>));
	const size_t text_len = m_text.length();
	const size_t buf_size = 8192;
	wchar_t buf[buf_size];
	size_t offset = 0;
	while (true) {
		wif.read(buf + offset, buf_size - offset);
		auto read = wif.gcount();
		if (read == 0) return false;
		wchar_t* end = buf + offset + read;
		if (m_ignoreCase) {
			for (wchar_t* p = buf + offset; p != end; ++p) *p = lowerChar(*p);
		}
		auto it = std::search(buf, end, m_text.begin(), m_text.end());
		if (it != end) return true;
		offset = text_len;
		std::memmove(buf, end - offset, offset * sizeof(wchar_t));
	}
}

#ifdef _WINDOWS

#include <windows.h>
#include <tchar.h>
#include <stdio.h>

std::string time2str(FILETIME& time) {
	SYSTEMTIME st;
	FileTimeToSystemTime(&time, &st);
	char* format = "%d-%02d-%02dT%02d:%02d:%02dZ";
	char buffer[255];
	wsprintfA(buffer,
		format,
		st.wYear,
		st.wMonth,
		st.wDay,
		st.wHour,
		st.wMinute,
		st.wSecond);
	return buffer;
}

void FileFinder::files(const std::wstring& root, const std::wstring& mask)
{
	std::wstring tmp = root + L"\\" + mask;
	WIN32_FIND_DATA file;
	HANDLE hFind = FindFirstFileEx(tmp.c_str(), FindExInfoStandard, &file, FindExSearchNameMatch, NULL, 0);
	if (hFind == INVALID_HANDLE_VALUE) return;
	do {
		std::wstring path = root + L"\\" + std::wstring(file.cFileName);
		if (file.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
			if (lstrcmpW(file.cFileName, L".") == 0) continue;
			if (lstrcmpW(file.cFileName, L"..") == 0) continue;
			if (m_includeDirs) {
				nlohmann::json j;
				j["path"] = WC2MB(path);
				j["name"] = WC2MB(file.cFileName);
				j["date"] = time2str(file.ftLastWriteTime);
				j["dir"] = true;
				m_json.push_back(j);
			}
		}
		else {
			if (search(path)) {
				nlohmann::json j;
				j["path"] = WC2MB(path);
				j["name"] = WC2MB(file.cFileName);
				j["size"] = (static_cast<ULONGLONG>(file.nFileSizeHigh) << sizeof(file.nFileSizeLow) * 8) | file.nFileSizeLow;
				j["date"] = time2str(file.ftLastWriteTime);
				m_json.push_back(j);
			}
		}
	} while (FindNextFileW(hFind, &file));
	FindClose(hFind);
}

void FileFinder::dirs(const std::wstring& root, const std::wstring& mask)
{
	files(root, mask);
	std::wstring tmp = root + L"\\*";
	WIN32_FIND_DATA file;
	HANDLE hFind = FindFirstFileEx(tmp.c_str(), FindExInfoStandard, &file, FindExSearchNameMatch, NULL, 0);
	if (hFind == INVALID_HANDLE_VALUE) return;
	do {
		if (file.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
			if (lstrcmpW(file.cFileName, L".") == 0) continue;
			if (lstrcmpW(file.cFileName, L"..") == 0) continue;
			std::wstring path = root + L"\\" + std::wstring(file.cFileName);
			if (m_recurseDirs) {
				dirs(path, mask);
			}
		}
	} while (FindNextFileW(hFind, &file));
	FindClose(hFind);
}

std::string FileFinder::find(const std::wstring& path, const std::wstring& mask)
{
	dirs(path, mask);
	return m_json.dump();
}

#else //_WINDOWS

#ifdef USE_BOOST

#include <boost/regex.hpp>
#include <boost/filesystem.hpp>
#include <boost/algorithm/string/replace.hpp>
#include <boost/system/error_code.hpp>

// Все операции ниже выполняются над узкими строками в UTF-8: boost::filesystem
// на POSIX не умеет надёжно конвертировать wchar_t-пути без UTF-8 локали.
static void EscapeRegex(std::string& regex)
{
	// Escape all regex special chars
	boost::replace_all(regex, "\\", "\\\\");
	boost::replace_all(regex, "^", "\\^");
	boost::replace_all(regex, ".", "\\.");
	boost::replace_all(regex, "$", "\\$");
	boost::replace_all(regex, "|", "\\|");
	boost::replace_all(regex, "(", "\\(");
	boost::replace_all(regex, ")", "\\)");
	boost::replace_all(regex, "{", "\\{");
	boost::replace_all(regex, "}", "\\}");
	boost::replace_all(regex, "[", "\\[");
	boost::replace_all(regex, "]", "\\]");
	boost::replace_all(regex, "+", "\\+");
	boost::replace_all(regex, "?", "\\?");
	boost::replace_all(regex, "*", "\\*");
	boost::replace_all(regex, "/", "\\/");

	// Convert chars '*?' back to their regex equivalents. Символ '*' сначала
	// экранируется в "\*" (см. выше), иначе здесь нечего было бы заменять,
	// и маска вида "*.*" превращалась бы в невалидный regex "*\.*".
	boost::replace_all(regex, "\\?", ".");
	boost::replace_all(regex, "\\*", ".*");
}

#include <unistd.h>
#include <sys/stat.h>

static std::string time2str(time_t t)
{
	struct tm lt;
	localtime_r(&t, &lt);
	char buffer[80];
	strftime(buffer, sizeof(buffer), "%FT%T", &lt);
	return buffer;
}

template<typename T>
class FileIterator {
private:
	FileFinder& m_owner;
	JSON& m_json;
	bool m_includeDirs;
public:
	FileIterator(FileFinder& owner, JSON& json, bool includeDirs)
		: m_owner(owner), m_json(json), m_includeDirs(includeDirs) {}
	void find(const std::string& root, boost::regex& pattern) {
		T end_itr; // Default ctor yields past-the-end
		for (T i(root); i != end_itr; ++i) {
			boost::system::error_code ec;
			auto status = i->status(ec);
			if (ec) continue;
			if (boost::filesystem::is_regular_file(status)) {
				std::string filepath = i->path().string();
				std::string filename = i->path().filename().string();
				if (!boost::regex_match(filename, pattern)) continue;
				if (m_owner.search(FromUtf8(filepath))) {
					nlohmann::json j;
					j["path"] = filepath;
					j["name"] = filename;
					j["size"] = (int32_t)boost::filesystem::file_size(i->path(), ec);
					j["date"] = time2str(boost::filesystem::last_write_time(i->path(), ec));
					m_json.push_back(j);
				}
			}
			else if (m_includeDirs && boost::filesystem::is_directory(status)) {
				std::string filepath = i->path().string();
				std::string filename = i->path().filename().string();
				if (!boost::regex_match(filename, pattern)) continue;
				nlohmann::json j;
				j["path"] = filepath;
				j["name"] = filename;
				j["date"] = time2str(boost::filesystem::last_write_time(i->path(), ec));
				j["dir"] = true;
				m_json.push_back(j);
			}
		}
	}
};

void FileFinder::dirs(const std::wstring& root, const std::wstring& mask)
{
	boost::regex pattern(ToUtf8(mask), m_ignoreCase ? boost::regex::icase : boost::regex::normal);
	const std::string utf8root = ToUtf8(root);
	if (m_recurseDirs) {
		FileIterator<boost::filesystem::recursive_directory_iterator>(*this, m_json, m_includeDirs).find(utf8root, pattern);
	}
	else {
		FileIterator<boost::filesystem::directory_iterator>(*this, m_json, m_includeDirs).find(utf8root, pattern);
	}
}

std::string FileFinder::find(const std::wstring& path, const std::wstring& mask)
{
	// Даже если обход каталога прервётся ошибкой файловой системы, метод должен
	// вернуть корректную JSON-строку, а не Undefined.
	try {
		std::string regex = ToUtf8(mask);
		EscapeRegex(regex);
		dirs(path, FromUtf8("^" + regex + "$"));
	}
	catch (...) {
	}
	return m_json.dump();
}

#else //USE_BOOST

std::string FileFinder::find(const std::wstring& path, const std::wstring& mask) { return m_json.dump(); }

void FileFinder::dirs(const std::wstring& root, const std::wstring& mask) {}

#endif //USE_BOOST

void FileFinder::files(const std::wstring& root, const std::wstring& mask) {}

#endif //_WINDOWS
