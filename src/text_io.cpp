#include "text_io.h"
#include "localization.h"

#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <stdexcept>

#include "ILoader.h"
#include "Scintilla.h"

namespace {
constexpr std::size_t chunkSize = 256 * 1024;
constexpr UINT gb18030 = 54936;

struct TextError { const wchar_t* message; };

UINT LegacyCodePage(Encoding encoding) {
    switch (encoding) {
    case Encoding::gb18030: return gb18030;
    case Encoding::big5: return 950;
    case Encoding::shiftJis: return 932;
    case Encoding::korean: return 949;
    case Encoding::windows1252: return 1252;
    case Encoding::windows1251: return 1251;
    default: return 0;
    }
}

std::wstring Decode(std::string_view text, UINT codePage) {
    if (text.empty())
        return {};
    const auto length = static_cast<int>(text.size());
    const int count = MultiByteToWideChar(codePage, MB_ERR_INVALID_CHARS, text.data(), length, nullptr, 0);
    if (!count)
        throw TextError{Tr(L"Invalid bytes for the selected encoding.")};
    std::wstring wide(count, L'\0');
    MultiByteToWideChar(codePage, MB_ERR_INVALID_CHARS, text.data(), length, wide.data(), count);
    return wide;
}

std::string Encode(std::wstring_view text, UINT codePage) {
    if (text.empty())
        return {};
    const auto length = static_cast<int>(text.size());
    const bool unicode = codePage == CP_UTF8 || codePage == gb18030;
    const DWORD flags = unicode ? WC_ERR_INVALID_CHARS : WC_NO_BEST_FIT_CHARS;
    BOOL substituted = FALSE;
    const int count = WideCharToMultiByte(codePage, flags, text.data(), length,
                                          nullptr, 0, nullptr, unicode ? nullptr : &substituted);
    if (!count || substituted)
        throw TextError{Tr(L"Some characters require another encoding.")};
    std::string bytes(count, '\0');
    WideCharToMultiByte(codePage, flags, text.data(), length, bytes.data(), count, nullptr, nullptr);
    return bytes;
}

std::string_view Bom(Encoding encoding) {
    switch (encoding) {
    case Encoding::utf8Bom: return "\xEF\xBB\xBF";
    case Encoding::utf16LE: return "\xFF\xFE";
    case Encoding::utf16BE: return "\xFE\xFF";
    default: return {};
    }
}

bool IsContinuation(char byte) {
    return (static_cast<unsigned char>(byte) & 0xC0) == 0x80;
}

std::size_t CompleteBytes(std::string_view text, Encoding encoding, bool final) {
    if (final || text.empty())
        return text.size();
    if (encoding == Encoding::utf16LE || encoding == Encoding::utf16BE) {
        auto size = text.size() & ~std::size_t{1};
        if (size >= 2) {
            const auto highByte = static_cast<unsigned char>(text[size - (encoding == Encoding::utf16LE ? 1 : 2)]);
            if (highByte >= 0xD8 && highByte <= 0xDB)
                size -= 2;
        }
        return size;
    }
    if (const auto codePage = LegacyCodePage(encoding)) {
        if (codePage == 1251 || codePage == 1252)
            return text.size();
        std::size_t pos = 0;
        while (pos < text.size()) {
            std::size_t width = 1;
            const auto first = static_cast<unsigned char>(text[pos]);
            if (codePage == gb18030 ? first >= 0x81 && first <= 0xFE : IsDBCSLeadByteEx(codePage, first)) {
                if (pos + 1 == text.size())
                    break;
                const char second = text[pos + 1];
                width = codePage == gb18030 && second >= '0' && second <= '9' ? 4 : 2;
            }
            if (width > text.size() - pos)
                break;
            pos += width;
        }
        return pos;
    }
    auto start = text.size() - 1;
    while (start > 0 && text.size() - start < 4 && IsContinuation(text[start]))
        --start;
    const auto first = static_cast<unsigned char>(text[start]);
    const unsigned width = first >= 0xF0 ? 4 : first >= 0xE0 ? 3 : first >= 0xC0 ? 2 : 1;
    return text.size() - start < width ? start : text.size();
}

std::string DecodeChunk(std::string_view bytes, Encoding encoding) {
    if (const auto codePage = LegacyCodePage(encoding))
        return ToUtf8(Decode(bytes, codePage));
    if (encoding == Encoding::utf8 || encoding == Encoding::utf8Bom) {
        if (!bytes.empty() && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                                  bytes.data(), static_cast<int>(bytes.size()), nullptr, 0))
            throw TextError{Tr(L"Invalid UTF-8. Reopen with another encoding or in hex.")};
        return std::string(bytes);
    }
    if (bytes.size() % 2)
        throw TextError{Tr(L"Incomplete UTF-16 at end of file.")};
    std::wstring text(bytes.size() / 2, L'\0');
    const bool bigEndian = encoding == Encoding::utf16BE;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto low = static_cast<unsigned char>(bytes[2 * i + bigEndian]);
        const auto high = static_cast<unsigned char>(bytes[2 * i + !bigEndian]);
        text[i] = static_cast<wchar_t>((high << 8) | low);
    }
    return ToUtf8(text);
}

struct LineInfo {
    bool pendingCR = false;
    bool foundEol = false;
    std::size_t lineLength = 0;

    void Scan(std::string_view bytes, LoadResult& result) {
        for (const char byte : bytes) {
            if (!foundEol && pendingCR) {
                result.eolMode = byte == '\n' ? SC_EOL_CRLF : SC_EOL_CR;
                foundEol = true;
            }
            if (byte == '\r' || byte == '\n') {
                if (byte != '\n' || !pendingCR)
                    ++result.lineCount;
                result.longestLine = std::max(result.longestLine, lineLength);
                lineLength = 0;
                if (byte == '\n' && !foundEol) {
                    result.eolMode = SC_EOL_LF;
                    foundEol = true;
                }
            } else {
                ++lineLength;
            }
            pendingCR = byte == '\r';
        }
    }
};

struct TemporaryFile {
    std::filesystem::path path;
    HANDLE handle = INVALID_HANDLE_VALUE;

    ~TemporaryFile() {
        Close();
        if (!path.empty())
            DeleteFileW(path.c_str());
    }

    bool Close() noexcept {
        if (handle == INVALID_HANDLE_VALUE)
            return true;
        const bool ok = CloseHandle(handle);
        handle = INVALID_HANDLE_VALUE;
        return ok;
    }

    void Write(std::string_view text) const {
        if (text.empty())
            return;
        DWORD written = 0;
        if (!WriteFile(handle, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) ||
            written != text.size())
            throw TextError{Tr(L"Could not write the temporary file.")};
    }
};
}

void ReleaseLoader::operator()(Scintilla::ILoader* loader) const noexcept { loader->Release(); }

std::string ToUtf8(std::wstring_view text) { return Encode(text, CP_UTF8); }
std::wstring ToWide(std::string_view text) { return Decode(text, CP_UTF8); }

const wchar_t* EncodingName(Encoding encoding) {
    switch (encoding) {
    case Encoding::utf8: return L"UTF-8";
    case Encoding::utf8Bom: return L"UTF-8 BOM";
    case Encoding::utf16LE: return L"UTF-16 LE";
    case Encoding::utf16BE: return L"UTF-16 BE";
    case Encoding::gb18030: return L"GB18030";
    case Encoding::big5: return L"Big5";
    case Encoding::shiftJis: return L"Shift-JIS";
    case Encoding::korean: return Tr(L"Korean (CP949)");
    case Encoding::windows1252: return L"Windows-1252";
    case Encoding::windows1251: return L"Windows-1251";
    case Encoding::mixedUtf8: return Tr(L"UTF-8 (mixed bytes)");
    }
    return L"";
}

std::string DecodeAppend(std::string_view input, Encoding encoding, std::size_t& consumed) {
    consumed = CompleteBytes(input, encoding, false);
    return DecodeChunk(input.substr(0, consumed), encoding);
}

LoadResult LoadText(const std::filesystem::path& path, Loader loader,
                    OpenOptions options, std::stop_token stop, bool indexViewport, std::uintmax_t minimumSize,
                    bool growing) {
    LoadResult result;
    try {
        const FileHandle input(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE |
                                           FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        if (input.get() == INVALID_HANDLE_VALUE)
            throw TextError{Tr(L"Could not open the file.")};
        result.source = SnapshotFile(input.get());
        if (result.source.status != FileStatus::present)
            throw TextError{Tr(L"Could not read the file's version.")};
        if (result.source.version.size < minimumSize)
            throw TextError{Tr(L"File changed while opening. Reopen it.")};
        const auto verifySource = [&] {
            const auto current = SnapshotFile(path);
            const auto& initial = result.source.version;
            if (growing && !options.binary && initial.identity && current.version.identity == initial.identity &&
                current.version.size > initial.size)
                return;
            if (!result.source.Matches(current))
                throw TextError{Tr(L"File changed while opening. Reopen it.")};
        };

        LineInfo lines;
        if (indexViewport)
            result.viewport = std::make_shared<TextViewportIndex>();
        std::string buffer(std::min<std::size_t>(chunkSize, result.source.version.size) + 4, '\0');
        std::size_t carry = 0;
        auto remaining = result.source.version.size;
        bool first = true;
        bool eof = false;
        do {
            if (stop.stop_requested())
                return result;
            DWORD read = 0;
            const auto wanted = static_cast<DWORD>(std::min<std::uint64_t>(chunkSize, remaining));
            if (!ReadFile(input.get(), buffer.data() + carry, wanted, &read, nullptr) || read != wanted)
                throw TextError{Tr(L"Could not read the file completely.")};
            remaining -= read;
            eof = remaining == 0;
            std::string_view bytes(buffer.data(), carry + read);
            if (first) {
                result.encoding = options.encoding.value_or(Encoding::utf8);
                if (!options.binary) {
                    for (const auto encoding : {Encoding::utf8Bom, Encoding::utf16LE, Encoding::utf16BE}) {
                        if ((!options.encoding || options.encoding == encoding ||
                             (options.encoding == Encoding::utf8 && encoding == Encoding::utf8Bom)) &&
                            bytes.starts_with(Bom(encoding))) {
                            result.encoding = encoding;
                            result.hasBom = true;
                            bytes.remove_prefix(Bom(encoding).size());
                            break;
                        }
                    }
                }
                if (options.binary || (!options.encoding && !result.hasBom &&
                                       bytes.find('\0') != std::string_view::npos)) {
                    verifySource();
                    result.binarySize = result.source.version.size;
                    return result;
                }
                first = false;
            }
            const auto complete = CompleteBytes(bytes, result.encoding, eof && !growing);
            if (complete >= 128)
                result.rawTail.assign(bytes.substr(complete - 128, 128));
            else {
                result.rawTail.append(bytes.substr(0, complete));
                if (result.rawTail.size() > 128)
                    result.rawTail.erase(0, result.rawTail.size() - 128);
            }
            const auto text = result.encoding == Encoding::mixedUtf8 ? std::string(bytes.substr(0, complete)) :
                              DecodeChunk(bytes.substr(0, complete), result.encoding);
            lines.Scan(text, result);
            if (result.viewport)
                result.viewport->Append(text);
            if (!text.empty() && loader->AddData(text.data(), text.size()) != SC_STATUS_OK)
                throw TextError{Tr(L"Scintilla could not allocate memory for the file.")};
            result.length += text.size();
            const auto tail = bytes.substr(complete);
            carry = tail.size();
            if (carry)
                std::char_traits<char>::move(buffer.data(), tail.data(), carry);
        } while (!eof);
        verifySource();
        result.source.version.size -= carry;
        if (!lines.foundEol && lines.pendingCR)
            result.eolMode = SC_EOL_CR;
        result.longestLine = std::max(result.longestLine, lines.lineLength);
        if (result.viewport)
            result.viewport->Finish();
        result.loader = std::move(loader);
    } catch (const TextError& failure) {
        result.error = failure.message;
    } catch (const std::exception&) {
        result.error = Tr(L"Could not finish loading the file.");
    }
    return result;
}

LoadResult LoadSnapshot(const TextSource& source, Loader loader) {
    LoadResult result;
    result.viewport = std::make_shared<TextViewportIndex>();
    LineInfo lines;
    std::string buffer(std::min(source.size, chunkSize), '\0');
    while (result.length < source.size) {
        const auto size = std::min(buffer.size(), source.size - result.length);
        if (!source.read(result.length, std::span(buffer).first(size)))
            return {};
        const auto count = CompleteBytes({buffer.data(), size}, Encoding::mixedUtf8,
                                         result.length + size == source.size);
        const std::string_view bytes(buffer.data(), count);
        if (!count || loader->AddData(bytes.data(), bytes.size()) != SC_STATUS_OK)
            return {};
        lines.Scan(bytes, result);
        result.viewport->Append(bytes);
        result.length += count;
    }
    result.longestLine = std::max(result.longestLine, lines.lineLength);
    result.viewport->Finish();
    result.loader = std::move(loader);
    return result;
}

SaveResult SaveText(const std::filesystem::path& path, std::string_view text, Encoding encoding,
                    bool writeBom, const FileSnapshot* expected) {
    return SaveStream(path, {text.size(), [text](std::size_t offset, std::span<char> bytes) {
        text.copy(bytes.data(), bytes.size(), offset);
        return true;
    }}, encoding, writeBom, expected);
}

SaveResult SaveStream(const std::filesystem::path& path, const TextSource& source, Encoding encoding,
                      bool writeBom, const FileSnapshot* expected) {
    try {
        if (expected) {
            const auto current = SnapshotFile(path);
            if (!expected->Matches(current))
                return {SaveStatus::conflict, current, {}};
        }
        TemporaryFile file;
        GUID id{};
        wchar_t name[40]{};
        if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, 40))
            throw TextError{Tr(L"Could not create a temporary file name.")};
        auto temporary = path.parent_path() / (std::wstring(L".feditor-") + name + L".tmp");
        file.handle = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file.handle == INVALID_HANDLE_VALUE)
            throw TextError{Tr(L"Could not create a temporary file.")};
        file.path.swap(temporary);
        if (writeBom)
            file.Write(Bom(encoding));

        std::vector<char> buffer(std::min(chunkSize + 1, source.size));
        for (std::size_t offset = 0; offset < source.size;) {
            const auto requested = std::min(chunkSize + 1, source.size - offset);
            if (!source.read(offset, std::span(buffer).first(requested)))
                throw TextError{Tr(L"Could not read the document to save it.")};
            const std::string_view text(buffer.data(), requested);
            auto length = std::min(chunkSize, requested);
            while (encoding != Encoding::mixedUtf8 && length < requested && length > 0 && IsContinuation(text[length]))
                --length;
            if (!length)
                throw TextError{Tr(L"The document contains invalid Unicode text.")};
            const auto bytes = text.substr(0, length);
            if (encoding == Encoding::utf8 || encoding == Encoding::utf8Bom || encoding == Encoding::mixedUtf8) {
                file.Write(bytes);
            } else {
                const auto wide = ToWide(bytes);
                if (const auto codePage = LegacyCodePage(encoding)) {
                    file.Write(Encode(wide, codePage));
                } else {
                    std::string utf16(wide.size() * 2, '\0');
                    const bool bigEndian = encoding == Encoding::utf16BE;
                    for (std::size_t i = 0; i < wide.size(); ++i) {
                        const auto unit = static_cast<unsigned>(wide[i]);
                        utf16[2 * i + bigEndian] = static_cast<char>(unit & 0xFF);
                        utf16[2 * i + !bigEndian] = static_cast<char>(unit >> 8);
                    }
                    file.Write(utf16);
                }
            }
            offset += length;
        }
        if (!FlushFileBuffers(file.handle) || !file.Close())
            throw TextError{Tr(L"Could not finish writing the temporary file.")};
        const FileHandle saved(CreateFileW(file.path.c_str(), FILE_READ_ATTRIBUTES,
                                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                          nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (saved.get() == INVALID_HANDLE_VALUE)
            throw TextError{Tr(L"Could not verify the temporary file.")};
        DWORD flags = MOVEFILE_WRITE_THROUGH;
        if (expected) {
            const auto current = SnapshotFile(path);
            if (!expected->Matches(current))
                return {SaveStatus::conflict, current, {}};
            if (current.status == FileStatus::present)
                flags |= MOVEFILE_REPLACE_EXISTING;
        } else {
            flags |= MOVEFILE_REPLACE_EXISTING;
        }
        if (!MoveFileExW(file.path.c_str(), path.c_str(), flags)) {
            if (expected) {
                const auto current = SnapshotFile(path);
                if (!expected->Matches(current))
                    return {SaveStatus::conflict, current, {}};
            }
            throw TextError{Tr(L"Could not replace the file.")};
        }
        file.path.clear();
        return {SaveStatus::saved, SnapshotFile(saved.get()), {}};
    } catch (const TextError& failure) {
        return {SaveStatus::failed, {}, failure.message};
    } catch (const std::exception&) {
        return {SaveStatus::failed, {}, Tr(L"Could not save the document.")};
    }
}
