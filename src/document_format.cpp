#include "document_format.h"
#include "formatter_tools.h"
#include "portable.h"
#include "localization.h"

#include <objbase.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <memory>
#include <ranges>
#include <utility>
#include <vector>

namespace {
using Path = std::filesystem::path;

struct Cancelled {};
struct InvalidJson { std::size_t offset; };

class JsonFormatter {
public:
    JsonFormatter(std::string_view input, std::string_view eol, std::stop_token stop, int indent)
        : input_(input), eol_(eol), stop_(stop), indent_(indent) {}

    std::string Run() {
        output_.reserve(input_.size());
        Value(0);
        SkipSpace();
        if (pos_ != input_.size())
            Invalid();
        return std::move(output_);
    }

private:
    std::string_view input_;
    std::string_view eol_;
    std::stop_token stop_;
    int indent_;
    std::string output_;
    std::size_t pos_ = 0;

    [[noreturn]] void Invalid() const { throw InvalidJson{pos_}; }
    char Peek() const { return pos_ < input_.size() ? input_[pos_] : '\0'; }
    static bool Digit(char c) { return c >= '0' && c <= '9'; }
    static bool Hex(char c) { return Digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

    void SkipSpace() {
        while (Peek() == ' ' || Peek() == '\r' || Peek() == '\n' || Peek() == '\t')
            ++pos_;
    }

    bool Take(char token) {
        if (Peek() != token)
            return false;
        ++pos_;
        output_ += token;
        return true;
    }

    void Line(std::size_t depth) {
        output_ += eol_;
        output_.append(depth * indent_, ' ');
    }

    void String() {
        const auto from = pos_;
        if (Peek() != '"')
            Invalid();
        ++pos_;
        while (pos_ < input_.size()) {
            const auto c = input_[pos_++];
            if (c == '"') {
                output_ += input_.substr(from, pos_ - from);
                return;
            }
            if (static_cast<unsigned char>(c) < 0x20)
                Invalid();
            if (c != '\\')
                continue;
            const auto escape = Peek();
            if (escape == '\0' || std::string_view("\"\\/bfnrtu").find(escape) == std::string_view::npos)
                Invalid();
            ++pos_;
            if (escape == 'u') {
                for (int digit = 0; digit < 4; ++digit) {
                    if (!Hex(Peek()))
                        Invalid();
                    ++pos_;
                }
            }
        }
        Invalid();
    }

    void Digits() {
        if (!Digit(Peek()))
            Invalid();
        while (Digit(Peek()))
            ++pos_;
    }

    void Number() {
        const auto from = pos_;
        if (Peek() == '-')
            ++pos_;
        if (Peek() == '0')
            ++pos_;
        else
            Digits();
        if (Peek() == '.') {
            ++pos_;
            Digits();
        }
        if (Peek() == 'e' || Peek() == 'E') {
            ++pos_;
            if (Peek() == '+' || Peek() == '-')
                ++pos_;
            Digits();
        }
        output_ += input_.substr(from, pos_ - from);
    }

    void Literal(std::string_view literal) {
        if (!input_.substr(pos_).starts_with(literal))
            Invalid();
        output_ += literal;
        pos_ += literal.size();
    }

    void Container(std::size_t depth, bool object) {
        const char end = object ? '}' : ']';
        Take(object ? '{' : '[');
        SkipSpace();
        if (Take(end))
            return;
        do {
            Line(depth + 1);
            SkipSpace();
            if (object) {
                String();
                SkipSpace();
                if (!Take(':'))
                    Invalid();
                output_ += ' ';
            }
            Value(depth + 1);
            SkipSpace();
        } while (Take(','));
        Line(depth);
        if (!Take(end))
            Invalid();
    }

    void Value(std::size_t depth) {
        if (stop_.stop_requested())
            throw Cancelled{};
        if (depth > 512)
            throw std::wstring(Tr(L"JSON nesting exceeds 512 levels."));
        SkipSpace();
        switch (Peek()) {
        case '{': Container(depth, true); break;
        case '[': Container(depth, false); break;
        case '"': String(); break;
        case 't': Literal("true"); break;
        case 'f': Literal("false"); break;
        case 'n': Literal("null"); break;
        default: Number(); break;
        }
    }
};

struct CloseHandleOnExit {
    void operator()(HANDLE handle) const noexcept { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleOnExit>;

std::wstring Environment(const wchar_t* name) {
    const auto length = GetEnvironmentVariableW(name, nullptr, 0);
    if (!length)
        return {};
    std::wstring value(length, L'\0');
    const auto written = GetEnvironmentVariableW(name, value.data(), length);
    if (written >= length)
        return {};
    value.resize(written);
    return value;
}

bool IsFile(const Path& path) {
    std::error_code error;
    return std::filesystem::is_regular_file(path, error);
}

bool HasClangStyle(const Path& filename) {
    for (auto directory = filename.parent_path(); !directory.empty();) {
        if (IsFile(directory / L".clang-format") || IsFile(directory / L"_clang-format"))
            return true;
        auto parent = directory.parent_path();
        if (parent == directory)
            break;
        directory = std::move(parent);
    }
    return false;
}

std::wstring ClangStyle(const Path& filename, Language language, int indent) {
    if (HasClangStyle(filename))
        return L"--style=file";
    const auto width = std::to_wstring(indent);
    const auto base = language == Language::java ? L"Google" : language == Language::cSharp ? L"Microsoft" : L"LLVM";
    const auto style = std::wstring(L"--style={BasedOnStyle: ") + base + L", IndentWidth: " + width +
                       L", UseTab: Never, SortIncludes: Never, ";
    if (language == Language::java)
        return style + L"ColumnLimit: 100}";
    if (language == Language::cSharp)
        return style + L"ColumnLimit: 0}";
    if (language == Language::javascript || language == Language::typeScript)
        return style + L"ContinuationIndentWidth: " + width +
               L", ColumnLimit: 0, JavaScriptQuotes: Leave, JavaScriptWrapImports: false}";
    return style + L"BreakBeforeBraces: Allman, AllowShortFunctionsOnASingleLine: None, "
           L"AllowShortIfStatementsOnASingleLine: Never, IndentCaseLabels: false, ColumnLimit: 0}";
}

Path FormatterExecutable(std::wstring_view name) {
    // Only use explicitly installed tools. Opening a document never adds its folder to the search.
    if (auto installed = formatter::InstalledTool(name); !installed.empty())
        return installed;
    const auto executable = ExecutablePath();
    if (!executable.empty()) {
        const auto adjacent = executable.parent_path() / name;
        if (IsFile(adjacent))
            return adjacent;
    }
    const auto path = Environment(L"PATH");
    for (const auto part : std::views::split(std::wstring_view(path), L';')) {
        const std::wstring_view entry(part.begin(), part.end());
        const Path directory(entry.size() > 1 && entry.front() == L'"' && entry.back() == L'"'
                             ? entry.substr(1, entry.size() - 2) : entry);
        if (directory.is_absolute() && IsFile(directory / name))
            return directory / name;
    }

    if (name == L"clang-format.exe") {
        const auto home = Environment(L"USERPROFILE");
        if (home.empty())
            return {};
        const auto directory = Path(home) / L".vscode" / L"extensions";
        std::error_code error;
        Path selected;
        std::wstring selectedFolder;
        for (auto it = std::filesystem::directory_iterator(directory, error);
             !error && it != std::filesystem::directory_iterator(); it.increment(error)) {
            auto folder = it->path().filename().wstring();
            if (!folder.starts_with(L"ms-vscode.cpptools-"))
                continue;
            const auto candidate = it->path() / L"LLVM" / L"bin" / name;
            if (IsFile(candidate) && folder > selectedFolder) {
                selectedFolder = std::move(folder);
                selected = candidate;
            }
        }
        return selected;
    }
    return {};
}

std::wstring Quote(std::wstring_view argument) {
    std::wstring result(1, L'"');
    std::size_t slashes = 0;
    for (const auto ch : argument) {
        if (ch == L'\\') {
            ++slashes;
            continue;
        }
        result.append(ch == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        result += ch;
    }
    result.append(slashes * 2, L'\\');
    return result + L'"';
}

Handle RedirectedStream(const Path& directory) {
    GUID id{};
    wchar_t name[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, 40))
        throw std::wstring(Tr(L"Could not create a temporary formatter stream."));
    const auto path = directory / (std::wstring(name) + L".tmp");
    SECURITY_ATTRIBUTES access{sizeof(access), nullptr, TRUE};
    const auto stream = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, &access, CREATE_NEW,
                                    FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (stream == INVALID_HANDLE_VALUE)
        throw std::wstring(Tr(L"Could not open a temporary formatter stream."));
    return Handle(stream);
}

void Rewind(HANDLE stream) {
    if (!SetFilePointerEx(stream, {}, nullptr, FILE_BEGIN))
        throw std::wstring(Tr(L"Could not rewind a formatter stream."));
}

std::string ReadOutput(HANDLE stream, std::size_t limit) {
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(stream, &size) || size.QuadPart < 0)
        throw std::wstring(Tr(L"Could not read the formatter output."));
    std::string output(static_cast<std::size_t>(std::min<std::uint64_t>(size.QuadPart, limit)), '\0');
    Rewind(stream);
    DWORD read = 0;
    if (!output.empty() &&
        (!ReadFile(stream, output.data(), static_cast<DWORD>(output.size()), &read, nullptr) ||
         read != output.size()))
        throw std::wstring(Tr(L"Could not read the formatter output."));
    return output;
}

struct ProcessAttributes {
    std::vector<std::byte> storage;
    LPPROC_THREAD_ATTRIBUTE_LIST list = nullptr;

    explicit ProcessAttributes(HANDLE (&handles)[3]) {
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        storage.resize(size);
        auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(attributes, 1, 0, &size))
            throw std::wstring(Tr(L"Could not configure the formatter process."));
        if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                       handles, sizeof(handles), nullptr, nullptr)) {
            DeleteProcThreadAttributeList(attributes);
            throw std::wstring(Tr(L"Could not redirect formatter streams."));
        }
        list = attributes;
    }

    ~ProcessAttributes() { DeleteProcThreadAttributeList(list); }
};

FormatResult RunFormatter(const Path& executable, const std::vector<std::wstring>& arguments,
                          std::string_view text, std::stop_token stop) {
    if (stop.stop_requested())
        throw Cancelled{};
    if (text.size() >= std::numeric_limits<int>::max())
        return {{}, Tr(L"File too large for the formatter.")};
    formatter::Scratch scratch;
    const bool managed = executable == formatter::InstalledTool(executable.filename().native()) ||
        (executable.filename() == L"clang-format.exe" && executable.parent_path() == ExecutablePath().parent_path());
    auto environment = managed ? scratch.Environment() : std::wstring{};
    const auto input = RedirectedStream(scratch.path);
    const auto output = RedirectedStream(scratch.path);
    const auto diagnostics = RedirectedStream(scratch.path);
    DWORD written = 0;
    if (!WriteFile(input.get(), text.data(), static_cast<DWORD>(text.size()), &written, nullptr) ||
        written != text.size())
        return {{}, Tr(L"Could not send text to the formatter.")};
    Rewind(input.get());

    std::wstring command = Quote(executable.native());
    for (const auto& argument : arguments)
        command += L" " + Quote(argument);
    HANDLE inherited[]{input.get(), output.get(), diagnostics.get()};
    ProcessAttributes attributes(inherited);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = inherited[0];
    startup.StartupInfo.hStdOutput = inherited[1];
    startup.StartupInfo.hStdError = inherited[2];
    startup.lpAttributeList = attributes.list;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
                        EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                        managed ? environment.data() : nullptr,
                        executable.parent_path().c_str(), &startup.StartupInfo, &process))
        return {{}, Tr(L"Could not start ") + executable.filename().wstring() + L"."};
    const Handle processHandle(process.hProcess), threadHandle(process.hThread);
    const auto started = GetTickCount64();
    DWORD wait = WAIT_TIMEOUT;
    while (!stop.stop_requested() && GetTickCount64() - started < 60000 &&
           (wait = WaitForSingleObject(processHandle.get(), 20)) == WAIT_TIMEOUT) {}
    if (wait != WAIT_OBJECT_0) {
        TerminateProcess(processHandle.get(), 1);
        if (stop.stop_requested())
            throw Cancelled{};
        return {{}, wait == WAIT_FAILED ? Tr(L"Could not wait for the formatter.") : Tr(L"The formatter timed out.")};
    }

    DWORD status = 0;
    if (!GetExitCodeProcess(processHandle.get(), &status) || status != 0) {
        auto error = Tr(L"Formatting failed in ") + executable.filename().wstring() + L".";
        const auto info = ReadOutput(diagnostics.get(), 4096);
        if (!info.empty()) {
            const auto count = MultiByteToWideChar(CP_UTF8, 0, info.data(), static_cast<int>(info.size()), nullptr, 0);
            std::wstring message(count, L'\0');
            MultiByteToWideChar(CP_UTF8, 0, info.data(), static_cast<int>(info.size()), message.data(), count);
            error += L"\n\n" + message;
        }
        return {{}, std::move(error)};
    }
    constexpr auto maxOutput = std::numeric_limits<int>::max();
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(output.get(), &size) || size.QuadPart >= maxOutput)
        return {{}, Tr(L"The formatted document is too large.")};
    auto formatted = ReadOutput(output.get(), maxOutput);
    if (!formatted.empty() &&
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, formatted.data(),
                             static_cast<int>(formatted.size()), nullptr, 0))
        return {{}, Tr(L"Formatter output is invalid UTF-8.")};
    return {std::move(formatted), {}};
}

std::string NormalizeLineEndings(std::string text, std::string_view eol) {
    if (eol == "\n" && text.find('\r') == std::string::npos)
        return text;
    const std::string_view view(text);
    std::string result;
    result.reserve(text.size());
    for (std::size_t pos = 0; pos < text.size();) {
        const auto next = view.find_first_of("\r\n", pos);
        result += view.substr(pos, next == std::string_view::npos ? next : next - pos);
        if (next == std::string_view::npos)
            break;
        result += eol;
        pos = next + (view.substr(next, 2) == "\r\n" ? 2 : 1);
    }
    return result;
}
}

bool CanFormat(Language language) {
    return HasLayoutFormatter(language) || language == Language::c || language == Language::cpp || language == Language::javascript ||
           language == Language::python || language == Language::bash || language == Language::json ||
           language == Language::typeScript || language == Language::java || language == Language::cSharp ||
           language == Language::xml || language == Language::go || language == Language::rust;
}

FormatResult FormatDocument(Language language, const Path& path, std::string text,
                            std::string_view eol, std::stop_token stop, int indent) {
    try {
        if (indent < 1 || indent > 8)
            indent = jsonIndentWidth;
        if (stop.stop_requested())
            return {};
        if (language == Language::json) {
            if (text.find_first_not_of(" \t\r\n") == std::string::npos)
                return {std::move(text), {}};
            return {JsonFormatter(text, eol, stop, indent).Run(), {}};
        }
        if (HasLayoutFormatter(language))
            return FormatLayout(language, text, eol, stop, indent);
        if (language == Language::xml)
            return FormatXml(text, eol, stop, indent);
        std::wstring_view tool;
        std::error_code pathError;
        const Path source = path.empty() ? Path(Tr(L"Untitled")) : path;
        auto filename = std::filesystem::absolute(source, pathError);
        if (pathError)
            filename = source;
        std::vector<std::wstring> arguments;
        switch (language) {
        case Language::c:
        case Language::cpp:
        case Language::typeScript:
        case Language::java:
        case Language::cSharp:
        case Language::javascript:
            tool = L"clang-format.exe";
            if (language == Language::javascript)
                filename.replace_extension(L".js");
            else if (language == Language::typeScript)
                filename.replace_extension(source.extension() == L".tsx" ? L".tsx" : L".ts");
            else if (language == Language::java)
                filename.replace_extension(L".java");
            else if (language == Language::cSharp)
                filename.replace_extension(L".cs");
            else if (DetectLanguage(source) != language)
                filename.replace_extension(language == Language::c ? L".c" : L".cpp");
            arguments = {ClangStyle(filename, language, indent), L"--fail-on-incomplete-format",
                         L"--assume-filename=" + filename.wstring()};
            break;
        case Language::go:
            tool = L"gofmt.exe";
            break;
        case Language::rust:
            tool = L"rustfmt.exe";
            arguments = {L"--emit", L"stdout", L"--edition", L"2021"};
            break;
        case Language::python:
            tool = L"ruff.exe";
            if (DetectLanguage(source) != language)
                filename.replace_extension(L".py");
            arguments = {L"format", L"--no-cache", L"--stdin-filename", filename.wstring(), L"-"};
            break;
        case Language::bash:
            tool = L"shfmt.exe";
            if (DetectLanguage(source) != language)
                filename.replace_extension(L".sh");
            arguments = {L"-filename", filename.wstring()};
            break;
        default:
            return {{}, Tr(L"No formatter for this file type.")};
        }
        const auto executable = FormatterExecutable(tool);
        if (executable.empty())
            return {{}, tool == L"clang-format.exe" ?
                Tr(L"Restore clang-format.exe from the portable package.") :
                TrFormat(L"Download {} in Help → About FEditor → Formatting tools.", tool)};
        auto result = RunFormatter(executable, arguments, text, stop);
        if (result.error.empty())
            result.text = NormalizeLineEndings(std::move(result.text), eol);
        return result;
    } catch (const Cancelled&) {
        return {};
    } catch (const InvalidJson& error) {
        return {{}, Tr(L"Invalid JSON near UTF-8 byte ") + std::to_wstring(error.offset + 1) + L"."};
    } catch (const std::wstring& error) {
        return {{}, error};
    } catch (const std::exception&) {
        return {{}, Tr(L"Could not finish formatting the document.")};
    }
}
