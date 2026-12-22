#pragma once

#ifdef USE_BOOST

#include "stdafx.h"
#include "AddInNative.h"
#include "RegExpEngine.h"

#include <memory>
#include <mutex>
#include <string>

class RegExpVBScriptComponent : public AddInNative {
private:
	static std::vector<std::u16string> names;

	struct Snapshot {
		std::u16string pattern;
		bool ignoreCase = false;
		bool multiline = false;
		bool global = false;
	};

	std::u16string getPattern() const;
	void setPattern(const std::u16string& value);
	bool getIgnoreCase() const;
	void setIgnoreCase(bool value);
	bool getMultiline() const;
	void setMultiline(bool value);
	bool getGlobal() const;
	void setGlobal(bool value);

	Snapshot snapshot() const;
	std::shared_ptr<const vext::CompiledRegExp> compiledFor(const Snapshot& state) const;

	bool test(const std::u16string& text) const;
	std::u16string replace(const std::u16string& text, const std::u16string& replacement) const;
	std::u16string execute(const std::u16string& text) const;
	std::u16string split(const std::u16string& text) const;

	RegExpVBScriptComponent();

	mutable std::mutex mutex_;
	std::u16string pattern_;
	bool ignoreCase_ = false;
	bool multiline_ = false;
	bool global_ = false;

	mutable bool cacheValid_ = false;
	mutable std::u16string cachePattern_;
	mutable bool cacheIgnoreCase_ = false;
	mutable bool cacheMultiline_ = false;
	mutable std::shared_ptr<const vext::CompiledRegExp> cache_;
};

#endif // USE_BOOST
