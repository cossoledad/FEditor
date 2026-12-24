#pragma once

#include <filesystem>
#include <span>
#include <memory>
#include <optional>
#include <cstdint>
#include <stop_token>
#include <string>
#include <string_view>

#include "file_version.h"
#include "text_viewport.h"

namespace Scintilla { class ILoader; }

enum class Encoding { utf8, utf8Bom, utf16LE, utf16BE, gb18030, big5, shiftJis, korean, windows1252, windows1251, mixedUtf8 };

struct OpenOptions {
    std::optional<Encoding> encoding;
    bool binary = false;
};

struct ReleaseLoader {
    void operator()(Scintilla::ILoader* loader) const noexcept;
};
using Loader = std::unique_ptr<Scintilla::ILoader, ReleaseLoader>;

struct LoadResult {
    Loader loader;
    FileSnapshot source;
    std::string rawTail;
    Encoding encoding = Encoding::utf8;
    bool hasBom = false;
    std::optional<std::uint64_t> binarySize;
    int eolMode = 0;
    std::size_t length = 0;
    std::size_t longestLine = 0;
    std::size_t lineCount = 1;
    std::shared_ptr<TextViewportIndex> viewport;
    std::wstring error;
};

enum class SaveStatus { saved, conflict, failed };

struct TextSource {
    std::size_t size = 0;
    std::function<bool(std::size_t, std::span<char>)> read;
};

LoadResult LoadSnapshot(const TextSource& source, Loader loader);

struct SaveResult {
    SaveStatus status = SaveStatus::failed;
    FileSnapshot snapshot;
    std::wstring error;
};

std::string ToUtf8(std::wstring_view text);
std::wstring ToWide(std::string_view text);
const wchar_t* EncodingName(Encoding encoding);
LoadResult LoadText(const std::filesystem::path& path, Loader loader,
                    OpenOptions options, std::stop_token stop, bool indexViewport = false,
                    std::uintmax_t minimumSize = 0, bool growing = false);
std::string DecodeAppend(std::string_view input, Encoding encoding, std::size_t& consumed);
SaveResult SaveStream(const std::filesystem::path& path, const TextSource& source, Encoding encoding,
                      bool writeBom, const FileSnapshot* expected = nullptr);
SaveResult SaveText(const std::filesystem::path& path, std::string_view text, Encoding encoding,
                    bool writeBom = true, const FileSnapshot* expected = nullptr);
