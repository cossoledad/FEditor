#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>

enum class SearchMode { literal, wildcards, regex };

std::optional<std::wstring> PrepareSearchPattern(SearchMode mode, std::wstring_view input,
                                                 bool utf8Regex = false);
std::wstring QuoteSearchSelection(SearchMode mode, std::wstring_view input);
std::wstring EscapeSearchFieldBreaks(std::wstring_view input, std::wstring_view eol);
std::wstring NormalizeSearchFieldBreaks(std::wstring_view input, std::wstring_view eol);
std::wstring EscapeSearchText(std::wstring_view input);
std::wstring DecodeSearchEscapes(std::wstring_view input);
std::string ExpandRegexReplacement(std::string_view input,
                                   const std::function<void(unsigned, std::string&)>& appendCapture);
