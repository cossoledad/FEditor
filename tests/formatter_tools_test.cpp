#include "formatter_tools.h"
#include "portable.h"
#include "document_format.h"

#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace formatter;

namespace {
void Check(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void TestPortableTools(bool download) {
    const auto tools = Tools();
    Check(tools.size() == 4, "Incomplete catalog");
    for (const auto& tool : tools) {
        Check(tool.Installed().empty(), "Unexpected tool");
        for (const auto& file : tool.assets) {
            Check(std::wstring_view(file.url).starts_with(L"https://") && file.bytes > 0 &&
                  std::string_view(file.sha256).size() == 64, "Missing download pin");
            Check(!Path(file.member).has_root_path() && std::wstring_view(file.member).find(L"..") == std::wstring_view::npos,
                  "Unsafe archive member");
        }
        std::stop_source cancel;
        cancel.request_stop();
        std::atomic<unsigned> received{};
        Check(Install(tool, received, cancel.get_token()) == Result::cancelled, "Ignored cancellation");
        if (download) {
            std::wcout << tool.executable << std::endl;
            const auto status = Install(tool, received, {});
            if (status != Result::complete)
                std::cerr << "Install status " << static_cast<int>(status) << ", bytes " << received << '\n';
            Check(status == Result::complete && received == tool.DownloadBytes(), "Download failed");
            Check(InstalledTool(tool.executable) == tool.Directory() / tool.executable, "Tool not discovered");
        }
    }
    if (download) {
        const auto checkFormat = [](Language language, const char* input, const char* expected) {
            const auto result = FormatDocument(language, {}, input, "\n", {});
            Check(result.error.empty() && result.text == expected, "Downloaded formatter failed");
        };
        checkFormat(Language::python, "x=1", "x = 1\n");
        checkFormat(Language::bash, "echo    'ok'", "echo 'ok'\n");
        checkFormat(Language::go, "package main\nvar x=1", "package main\n\nvar x = 1\n");
        checkFormat(Language::rust, "fn main(){let x=1;}", "fn main() {\n    let x = 1;\n}\n");
        return;
    }

    Path temp;
    {
        Scratch scratch;
        temp = scratch.path;
        const auto file = temp / "payload";
        const Asset pin{L"", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", 3, L""};
        std::ofstream(file) << "abc";
        Check(VerifyFile(file, pin, {}), "Valid checksum rejected");
        std::ofstream(file) << "abd";
        Check(!VerifyFile(file, pin, {}), "Tampered download accepted");
        std::ofstream(file) << "ab";
        Check(!VerifyFile(file, pin, {}), "Partial download accepted");
    }
    Check(!std::filesystem::exists(temp), "Staging directory leaked");

    Check(ExecutablePath().filename() == L"便携 测试.exe", "Run in the isolated copy only");
    const auto& rust = tools.back();
    std::filesystem::create_directory(rust.Directory());
    std::filesystem::copy_file(ExecutablePath(), rust.Directory() / rust.executable);
    Check(rust.Installed().empty(), "Incomplete Rust installation exposed");

    const auto& python = tools.front();
    std::filesystem::create_directory(python.Directory());
    std::filesystem::copy_file(ExecutablePath(), python.Directory() / python.executable);
    std::filesystem::copy_file(ExecutablePath(), ExecutablePath().parent_path() / python.executable);
    const auto formatted = FormatDocument(Language::python, {}, "x=1", "\n", {});
    Check(formatted.error.empty() && formatted.text == "x = 1\n", "Portable formatter invocation failed");
}
}

int wmain(int argc, wchar_t** argv) try {
    const auto exe = ExecutablePath();
    if (exe.filename() == L"ruff.exe") {
        wchar_t temp[32768]{}, home[32768]{};
        if (GetEnvironmentVariableW(L"PATH", nullptr, 0) || !GetEnvironmentVariableW(L"TEMP", temp, 32768) || !GetEnvironmentVariableW(L"HOME", home, 32768) ||
            Path(temp) != Path(home) || Path(temp).parent_path() != exe.parent_path().parent_path())
            return 2;
        std::cout << "x = 1\n";
        return 0;
    }
    if (argc == 2 && std::wstring_view(argv[1]) == L"--download") {
        TestPortableTools(true); // Opt-in only, in a fresh copy of the test directory.
        return 0;
    }
    if (argc == 2 && std::wstring_view(argv[1]) == L"--isolated") {
        TestPortableTools(false);
        return 0;
    }
    Scratch scratch;
    const auto copy = scratch.path / L"便携 测试.exe";
    std::filesystem::copy_file(exe, copy);
    auto command = L"\"" + copy.native() + L"\" --isolated";
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION child{};
    Check(CreateProcessW(copy.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                         scratch.path.c_str(), &startup, &child), "Could not launch test copy");
    CloseHandle(child.hThread);
    WaitForSingleObject(child.hProcess, INFINITE);
    DWORD status = 1;
    GetExitCodeProcess(child.hProcess, &status);
    CloseHandle(child.hProcess);
    return static_cast<int>(status);
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
