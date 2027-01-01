#include "component_manager.h"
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

void TestCatalog() {
    Check(Newer("1.10.0", "1.9.99") && !Newer("2.0", "2.0.0") && !IsVersion("1.3.2-beta") &&
          !IsVersion("1.2/../file") && !IsVersion("0.1.2.3"), "Invalid version ordering");
    const std::string hash(64, 'a');
    const std::string github = R"({"tag_name":"v9.0.0","draft":false,"prerelease":false,"assets":[{"name":"shfmt_v9.0.0_windows_amd64.exe","size":256,"digest":"sha256:)" + hash + R"("}]})";
    const std::string go = R"([{"version":"go8.12.0","stable":true,"files":[{"filename":"go8.12.0.windows-amd64.zip","size":100,"sha256":")" + hash + R"("}]}])";
    for (int pass = 0; pass < 3; ++pass) {
        auto shell = Tools()[1];
        Check(ParseRelease(shell, github) && shell.version == "9.0.0" && shell.assets[0].bytes == 256,
              "Release metadata rejected");
        auto malformed = github;
        malformed[malformed.find(hash)] = 'x';
        Check(!ParseRelease(shell, malformed) && shell.version == "9.0.0", "Invalid digest accepted");
        auto compiler = Tools()[2];
        Check(ParseRelease(compiler, go) && compiler.version == "8.12.0", "Go metadata rejected");
    }
    auto rust = Tools().back();
    const auto manifest = [&](std::string version) {
        std::string text = "manifest-version = \"2\"\ndate = \"2026-12-22\"\n[pkg.rustfmt-preview]\nversion = \"2.2.1\"\n";
        for (const std::string part : {"rustc", "rustfmt-preview"}) {
            const auto stem = part == "rustc" ? "rustc-2.0.0" : "rustfmt-" + version;
            text += "[pkg." + part + ".target.x86_64-pc-windows-msvc]\nurl = \"https://static.rust-lang.org/dist/2026-12-22/" +
                    stem + "-x86_64-pc-windows-msvc.tar.gz\"\nhash = \"" + hash + "\"\n";
        }
        return text;
    };
    Check(!ParseRelease(rust, manifest("2.0.1")), "Mismatched Rust runtime accepted");
    Check(ParseRelease(rust, manifest("2.0.0")) && rust.component == "2.2.1" &&
          rust.assets.size() == 2 && rust.assets.front().member.ends_with(L"rustc_driver-*.dll"),
          "Rust package not found");
}

void TestPortableTools(bool download, bool latest = false) {
    TestCatalog();
    auto catalog = components::Catalog();
    Check(catalog.size() == Tools().size() + 2 && catalog[0].Bundled() && catalog[1].Bundled() &&
          !catalog[0].installed.label.empty() && !catalog[1].remove, "Invalid bundled components");
    Check(components::Pending(catalog).empty(), "Clean package should not trigger downloads");
    catalog[2].installed.number = "?";
    catalog[3].installed.number = "0.0.1";
    catalog[4].installed.number = catalog[4].available.number;
    catalog[5].installed.number = "99.0.0";
    const auto pending = components::Pending(catalog);
    Check(pending.size() == 1 && pending.front() == &catalog[3], "Incorrect update selection");
    Check(catalog[5].bytes == Tools().back().DownloadBytes(), "Missing runtime dependency");
    const auto tools = Tools();
    Check(tools.size() == 4, "Incomplete catalog");
    for (auto tool : tools) {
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
            if (latest) {
                tool.version = "0.0.1";
                Check(CheckLatest(tool, {}) == Result::complete && tool.version != "0.0.1", "Update lookup failed");
            }
            const auto status = Install(tool, received, {});
            if (status != Result::complete)
                std::cerr << "Install status " << static_cast<int>(status) << ", bytes " << received << '\n';
            Check(status == Result::complete && received == tool.DownloadBytes(), "Download failed");
            Check(InstalledVersion(tool) == tool.version, "Unknown version after installation");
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

    Check(InstalledVersion(rust) == "?" && Uninstall(rust) == Result::storage &&
          std::filesystem::exists(rust.Directory() / rust.executable), "Removed unknown executable");

    const auto& shell = tools[1];
    const auto folder = shell.Directory();
    std::filesystem::create_directory(folder);
    const auto metadata = folder / "FEditor.version";
    const auto exe = folder / shell.executable;
    std::ofstream(exe) << "abc";
    std::ofstream(metadata) << "2.0.0\nba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\n";
    std::ofstream(folder / "notes.txt") << "user data";
    Check(InstalledVersion(shell) == "2.0.0", "Installed version was confused with latest");
    auto locked = CreateFileW(metadata.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    Check(locked != INVALID_HANDLE_VALUE, "Lock failed");
    Check(Uninstall(shell) == Result::storage && std::filesystem::exists(exe), "Rollback failed");
    CloseHandle(locked);
    Check(Uninstall(shell) == Result::complete && !std::filesystem::exists(exe) &&
          !std::filesystem::exists(metadata) && std::filesystem::exists(folder / "notes.txt") &&
          Uninstall(shell) == Result::complete, "Uninstall changed unrelated files");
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
    if (argc == 2 && std::wstring_view(argv[1]) == L"--check") {
        int failures = 0;
        for (auto tool : Tools()) {
            const auto status = CheckLatest(tool, {});
            std::cout << tool.version << " " << int(status) << std::endl;
            failures += status != Result::complete;
        }
        return failures;
    }
    if (argc == 2 && std::wstring_view(argv[1]) == L"--latest") {
        TestPortableTools(true, true);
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
