#pragma once

#include <filesystem>
#include <string_view>

enum class Language { plain, c, cpp, javascript, python, bash, json, xml };

Language DetectLanguage(const std::filesystem::path& path);
Language GuessLanguage(std::string_view text);
