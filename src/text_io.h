#pragma once

#include <filesystem>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>

namespace Scintilla { class ILoader; }

enum class Encoding { utf8, utf8Bom, utf16LE, utf16BE, gb18030 };

struct ReleaseLoader {
    void operator()(Scintilla::ILoader* loader) const noexcept;
};
using Loader = std::unique_ptr<Scintilla::ILoader, ReleaseLoader>;

struct LoadResult {
    Loader loader;
    Encoding encoding = Encoding::utf8;
    int eolMode = 0;
    std::size_t length = 0;
    std::size_t longestLine = 0;
    std::wstring error;
};

std::string ToUtf8(std::wstring_view text);
std::wstring ToWide(std::string_view text);
const wchar_t* EncodingName(Encoding encoding);
LoadResult LoadText(const std::filesystem::path& path, Loader loader,
                    bool useGb18030, std::stop_token stop);
std::wstring SaveText(const std::filesystem::path& path, std::string_view text, Encoding encoding);
