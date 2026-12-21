#ifdef USE_BOOST

#include "RegExpVBScriptComponent.h"

std::vector<std::u16string> RegExpVBScriptComponent::names = {
	AddComponent(u"RegExp", []() { return new RegExpVBScriptComponent; }),
};

RegExpVBScriptComponent::RegExpVBScriptComponent()
{
	AddProperty(u"Pattern", u"Шаблон",
		[this](VH var) { var = this->getPattern(); },
		[this](VH var) { this->setPattern(var.asString()); }
	);
	AddProperty(u"IgnoreCase", u"ИгнорироватьРегистр",
		[this](VH var) { var = this->getIgnoreCase(); },
		[this](VH var) { this->setIgnoreCase(var.asBool()); }
	);
	AddProperty(u"Multiline", u"Многострочный",
		[this](VH var) { var = this->getMultiline(); },
		[this](VH var) { this->setMultiline(var.asBool()); }
	);
	AddProperty(u"Global", u"Глобальный",
		[this](VH var) { var = this->getGlobal(); },
		[this](VH var) { this->setGlobal(var.asBool()); }
	);

	AddFunction(u"Test", u"Проверить",
		[this](VH text) { this->result = this->test(text.asString()); }
	);
	AddFunction(u"Replace", u"Заменить",
		[this](VH text, VH replacement) { this->result = this->replace(text.asString(), replacement.asString()); }
	);
	AddFunction(u"Execute", u"Выполнить",
		[this](VH text) { this->result = this->execute(text.asString()); }
	);
	AddFunction(u"Split", u"Разделить",
		[this](VH text) { this->result = this->split(text.asString()); }
	);
}

std::u16string RegExpVBScriptComponent::getPattern() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return pattern_;
}

void RegExpVBScriptComponent::setPattern(const std::u16string& value)
{
	std::lock_guard<std::mutex> lock(mutex_);
	pattern_ = value;
	cacheValid_ = false;
	cache_.reset();
}

bool RegExpVBScriptComponent::getIgnoreCase() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return ignoreCase_;
}

void RegExpVBScriptComponent::setIgnoreCase(bool value)
{
	std::lock_guard<std::mutex> lock(mutex_);
	ignoreCase_ = value;
	cacheValid_ = false;
	cache_.reset();
}

bool RegExpVBScriptComponent::getMultiline() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return multiline_;
}

void RegExpVBScriptComponent::setMultiline(bool value)
{
	std::lock_guard<std::mutex> lock(mutex_);
	multiline_ = value;
	cacheValid_ = false;
	cache_.reset();
}

bool RegExpVBScriptComponent::getGlobal() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return global_;
}

void RegExpVBScriptComponent::setGlobal(bool value)
{
	std::lock_guard<std::mutex> lock(mutex_);
	global_ = value;
}

RegExpVBScriptComponent::Snapshot RegExpVBScriptComponent::snapshot() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	Snapshot state;
	state.pattern = pattern_;
	state.ignoreCase = ignoreCase_;
	state.multiline = multiline_;
	state.global = global_;
	return state;
}

std::shared_ptr<const vext::CompiledRegExp> RegExpVBScriptComponent::compiledFor(const Snapshot& state) const
{
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (cacheValid_
			&& cacheIgnoreCase_ == state.ignoreCase
			&& cacheMultiline_ == state.multiline
			&& cachePattern_ == state.pattern) {
			return cache_;
		}
	}
	auto compiled = vext::CompiledRegExp::compile(state.pattern, state.ignoreCase, state.multiline);
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (pattern_ == state.pattern && ignoreCase_ == state.ignoreCase && multiline_ == state.multiline) {
			cache_ = compiled;
			cachePattern_ = state.pattern;
			cacheIgnoreCase_ = state.ignoreCase;
			cacheMultiline_ = state.multiline;
			cacheValid_ = true;
		}
	}
	return compiled;
}

bool RegExpVBScriptComponent::test(const std::u16string& text) const
{
	const Snapshot state = snapshot();
	const auto compiled = compiledFor(state);
	return compiled->test(text);
}

std::u16string RegExpVBScriptComponent::replace(const std::u16string& text, const std::u16string& replacement) const
{
	const Snapshot state = snapshot();
	const auto compiled = compiledFor(state);
	return compiled->replace(text, replacement, state.global);
}

std::u16string RegExpVBScriptComponent::execute(const std::u16string& text) const
{
	const Snapshot state = snapshot();
	const auto compiled = compiledFor(state);
	return compiled->execute(text, state.global);
}

std::u16string RegExpVBScriptComponent::split(const std::u16string& text) const
{
	const Snapshot state = snapshot();
	const auto compiled = compiledFor(state);
	return compiled->split(text);
}

#endif // USE_BOOST
