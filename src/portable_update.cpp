#include "portable_update.h"

#include <objbase.h>
#include <wincrypt.h>

#include <fstream>
#include <iterator>
#include <string_view>

#include "portable.h"
#include "resource.h"

namespace {
std::wstring Base64(std::wstring_view text) {
    const auto bytes = reinterpret_cast<const BYTE*>(text.data());
    const auto length = static_cast<DWORD>(text.size() * sizeof(wchar_t));
    constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    DWORD size = 0;
    if (!CryptBinaryToStringW(bytes, length, flags, nullptr, &size))
        return {};
    std::wstring encoded(size, L'\0');
    if (!CryptBinaryToStringW(bytes, length, flags, encoded.data(), &size))
        return {};
    encoded.resize(size);
    return encoded;
}

std::wstring UpdaterScript() {
    const auto resource = FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_PORTABLE_UPDATE), RT_RCDATA);
    if (!resource)
        return {};
    const auto data = static_cast<const char*>(LockResource(LoadResource(nullptr, resource)));
    const auto length = static_cast<int>(SizeofResource(nullptr, resource));
    if (!data || length <= 0)
        return {};
    const auto size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, length, nullptr, 0);
    std::wstring script(size, L'\0');
    if (size)
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, length, script.data(), size);
    return script;
}

// Pass paths and translated text as data, regardless of PowerShell quoting characters.
std::wstring ScriptString(std::wstring_view name, std::wstring_view value) {
    return L"$" + std::wstring(name) + L"=[Text.Encoding]::Unicode.GetString([Convert]::FromBase64String('" +
        Base64(value) + L"'))\n";
}
}

PortableUpdate::~PortableUpdate() {
    Reset();
}

void PortableUpdate::Reset() {
    if (worker_) {
        if (WaitForSingleObject(worker_, 0) == WAIT_TIMEOUT) {
            if (TerminateProcess(worker_, 1))
                WaitForSingleObject(worker_, INFINITE);
        }
        CloseHandle(worker_);
        worker_ = nullptr;
    }
    if (!stage_.empty()) {
        std::error_code error;
        std::filesystem::remove_all(stage_, error);
        stage_.clear();
    }
}

bool PortableUpdate::Check() {
    Reset();
    const auto directory = PortableDataDirectory();
    GUID id{};
    wchar_t name[40]{};
    if (directory.empty() || FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, std::size(name)))
        return false;
    stage_ = directory / L"Updates" / name;
    std::error_code error;
    if (!std::filesystem::create_directories(stage_, error)) {
        stage_.clear();
        return false;
    }
    worker_ = Start(L"check");
    return worker_ != nullptr;
}

bool PortableUpdate::Download() {
    worker_ = Start(L"download");
    return worker_ != nullptr;
}

bool PortableUpdate::Install(const wchar_t* failureMessage) {
    const auto installer = Start(L"install", failureMessage);
    if (!installer)
        return false;
    CloseHandle(installer);
    stage_.clear(); // The installer must stay alive after the editor exits.
    return true;
}

std::optional<DWORD> PortableUpdate::Poll() {
    if (!worker_ || WaitForSingleObject(worker_, 0) == WAIT_TIMEOUT)
        return std::nullopt;
    DWORD status = 1;
    GetExitCodeProcess(worker_, &status);
    CloseHandle(worker_);
    worker_ = nullptr;
    return status;
}

std::wstring PortableUpdate::Tag() const {
    std::wifstream metadata(stage_ / L"release.txt");
    std::wstring tag;
    std::getline(metadata, tag);
    return tag;
}

HANDLE PortableUpdate::Start(const wchar_t* phase, const wchar_t* failureMessage) const {
    const auto script = UpdaterScript();
    const auto executable = ExecutablePath();
    wchar_t system[MAX_PATH]{};
    const auto length = GetSystemDirectoryW(system, std::size(system));
    if (stage_.empty() || script.empty() || executable.empty() || !length || length >= std::size(system))
        return nullptr;
    const auto powershell = std::filesystem::path(system) / L"WindowsPowerShell/v1.0/powershell.exe";
    const std::wstring input = ScriptString(L"stage", stage_.native()) +
        ScriptString(L"executable", executable.native()) + ScriptString(L"phase", phase) +
        ScriptString(L"failureMessage", failureMessage) + L"$ownerPid=" + std::to_wstring(GetCurrentProcessId()) +
        L"\n$currentVersion='" + std::wstring(L"" FEDITOR_VERSION) + L"'\n" + script;
    const auto encoded = Base64(input);
    if (encoded.empty())
        return nullptr;
    std::wstring command = L"\"" + powershell.native() + L"\" -NoLogo -NoProfile -NonInteractive -EncodedCommand " + encoded;

    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(powershell.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, executable.parent_path().c_str(), &startup, &child))
        return nullptr;
    CloseHandle(child.hThread);
    return child.hProcess;
}
