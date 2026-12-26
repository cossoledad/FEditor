#include "formatter_tools.h"

#include <windows.h>
#include <bcrypt.h>
#include <array>
#include <fstream>

namespace formatter {
namespace {
struct Hash {
    BCRYPT_HASH_HANDLE handle{};
    ~Hash() { if (handle) BCryptDestroyHash(handle); }
};

// Only launch the Windows copies, never an executable found on PATH or next
// to an open document. All arguments other than the working directory are
// constants from our catalog (the directory is passed separately).
Result Run(const Scratch& scratch, const wchar_t* program, const std::wstring& arguments,
           std::stop_token stop, std::atomic<unsigned>* progress = nullptr, unsigned offset = 0) {
    wchar_t system[MAX_PATH]{};
    const auto size = GetSystemDirectoryW(system, MAX_PATH);
    if (!size || size >= MAX_PATH)
        return Result::systemTools;
    const auto executable = Path(system) / program;
    auto command = L"\"" + executable.native() + L"\" " + arguments;
    auto environment = scratch.Environment();
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION child{};
    const auto payload = scratch.path / L"payload";
    if (stop.stop_requested())
        return Result::cancelled;
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, environment.data(),
                        scratch.path.c_str(), &startup, &child))
        return Result::systemTools;
    CloseHandle(child.hThread);
    DWORD wait = WAIT_TIMEOUT;
    while (!stop.stop_requested() && (wait = WaitForSingleObject(child.hProcess, 100)) == WAIT_TIMEOUT) {
        if (progress) {
            std::error_code error;
            const auto bytes = std::filesystem::file_size(payload, error);
            if (!error)
                *progress = offset + static_cast<unsigned>(bytes);
        }
    }
    if (wait != WAIT_OBJECT_0) {
        if (TerminateProcess(child.hProcess, 1))
            WaitForSingleObject(child.hProcess, INFINITE);
    }
    DWORD code = 1;
    GetExitCodeProcess(child.hProcess, &code);
    CloseHandle(child.hProcess);
    if (stop.stop_requested())
        return Result::cancelled;
    if (progress && code == 23) // curl write error
        return Result::storage;
    if (code != 0 || wait != WAIT_OBJECT_0)
        return progress ? Result::download : Result::unpack;
    return Result::complete;
}
}

bool VerifyFile(const Path& file, const Asset& asset, std::stop_token stop) {
    std::error_code error;
    if (std::filesystem::file_size(file, error) != asset.bytes || error)
        return false;
    Hash hash;
    if (BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash.handle, nullptr, 0, nullptr, 0, 0) < 0)
        return false;
    std::ifstream input(file, std::ios::binary);
    std::array<unsigned char, 65536> buffer;
    while (input && !stop.stop_requested()) {
        input.read(reinterpret_cast<char*>(buffer.data()), buffer.size());
        if (input.gcount() && BCryptHashData(hash.handle, buffer.data(), static_cast<ULONG>(input.gcount()), 0) < 0)
            return false;
    }
    unsigned char digest[32];
    if (!input.eof() || input.bad() || stop.stop_requested() ||
        BCryptFinishHash(hash.handle, digest, sizeof(digest), 0) < 0)
        return false;
    constexpr char hex[] = "0123456789abcdef";
    std::string actual;
    for (const auto byte : digest) {
        actual += hex[byte >> 4];
        actual += hex[byte & 15];
    }
    return actual == asset.sha256;
}

Result Install(const Tool& tool, std::atomic<unsigned>& received, std::stop_token stop) try {
    if (stop.stop_requested())
        return Result::cancelled;
    Scratch scratch;
    const auto ready = scratch.path / L"ready";
    const auto payload = scratch.path / L"payload";
    std::filesystem::create_directory(ready);
    unsigned offset = 0;
    for (const auto& asset : tool.assets) {
        const auto args = L"-q --silent --fail --location --proto =https --proto-redir =https "
                          L"--connect-timeout 20 --max-time 900 --max-filesize " + std::to_wstring(asset.bytes) +
                          L" --output payload " + asset.url;
        auto result = Run(scratch, L"curl.exe", args, stop, &received, offset);
        if (result != Result::complete)
            return result;
        offset += asset.bytes;
        received = offset;
        if (!VerifyFile(payload, asset, stop))
            return stop.stop_requested() ? Result::cancelled : Result::checksum;

        if (*asset.member) {
            result = Run(scratch, L"tar.exe", std::wstring(L"-xf payload ") + asset.member, stop);
            if (result != Result::complete)
                return result;
            const Path member(asset.member);
            std::filesystem::rename(scratch.path / member, ready / member.filename());
            std::filesystem::remove(payload);
        } else {
            std::filesystem::rename(payload, ready / tool.executable);
        }
    }
    if (stop.stop_requested())
        return Result::cancelled;

    // Publish the complete directory in one rename on first install. Repairs
    // replace only catalog files, with the version-specific DLL before the exe.
    const auto folder = tool.Directory();
    if (folder.empty())
        return Result::storage;
    if (MoveFileW(ready.c_str(), folder.c_str()))
        return Result::complete;
    const auto attributes = GetFileAttributesW(folder.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        !(attributes & FILE_ATTRIBUTE_DIRECTORY))
        return Result::storage;
    for (const auto& asset : tool.assets) {
        const auto name = asset.FileName(tool.executable);
        if (!MoveFileExW((ready / name).c_str(), (folder / name).c_str(), MOVEFILE_REPLACE_EXISTING))
            return Result::storage;
    }
    return Result::complete;
} catch (const std::exception&) {
    return Result::storage;
}
}
