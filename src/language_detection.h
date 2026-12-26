#pragma once

#include <filesystem>
#include <string_view>

// Append new languages to preserve the values stored in existing workspaces.
enum class Language { plain, c, cpp, javascript, python, bash, json, xml, html, sql, java, visualBasic, powerShell, markdown, typeScript, cSharp, go, rust, css, yaml, toml, ini, count };

Language DetectLanguage(const std::filesystem::path& path);
Language GuessLanguage(std::string_view text, bool* preview = nullptr);
