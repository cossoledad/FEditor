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

namespace {
std::string HashFile(const Path& file, unsigned expected, std::stop_token stop) {
    std::error_code error;
    const auto size = std::filesystem::file_size(file, error);
    if (error || !size || (expected ? size != expected : size > 256 * 1024 * 1024))
        return {};
    Hash hash;
    if (BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash.handle, nullptr, 0, nullptr, 0, 0) < 0)
        return {};
    std::ifstream input(file, std::ios::binary);
    std::array<unsigned char, 65536> buffer;
    while (input && !stop.stop_requested()) {
        input.read(reinterpret_cast<char*>(buffer.data()), buffer.size());
        if (input.gcount() && BCryptHashData(hash.handle, buffer.data(), static_cast<ULONG>(input.gcount()), 0) < 0)
            return {};
    }
    unsigned char digest[32];
    if (!input.eof() || input.bad() || stop.stop_requested() ||
        BCryptFinishHash(hash.handle, digest, sizeof(digest), 0) < 0)
        return {};
    constexpr char hex[] = "0123456789abcdef";
    std::string actual;
    for (const auto byte : digest) {
        actual += hex[byte >> 4];
        actual += hex[byte & 15];
    }
    return actual;
}

struct Record {
    std::string version;
    std::string driver;
    std::string hash;
    std::string component;
};

// The first portable release had no metadata. Only recognize its exact
// executable bytes, never infer an installed version from the latest catalog.
Record ReadRecord(const Tool& tool) {
    const auto folder = tool.Directory();
    if (folder.empty() || GetFileAttributesW(folder.c_str()) == INVALID_FILE_ATTRIBUTES)
        return {};
    const Record unknown{"?"};
    if (GetFileAttributesW(folder.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT)
        return unknown;
    const auto exe = folder / tool.executable;
    const auto attr = GetFileAttributesW(exe.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES)
        return std::filesystem::exists(folder / L"FEditor.version") ? unknown : Record{};
    if (attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))
        return unknown;
    const auto hash = HashFile(exe, 0, {});
    const auto record = folder / L"FEditor.version";
    const auto flags = GetFileAttributesW(record.c_str());
    Record data;
    if (flags != INVALID_FILE_ATTRIBUTES) {
        if ((flags & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
            std::filesystem::file_size(record) > 256)
            return unknown;
        std::ifstream input(record);
        if (!(input >> data.version >> data.hash) || !IsVersion(data.version) || data.hash != hash)
            return unknown;
        if (tool.assets.size() > 1 && (!(input >> data.driver >> data.component) || !IsVersion(data.component)))
            return unknown;
    } else {
        const std::wstring_view name(tool.executable);
        if (name == L"ruff.exe" && hash == "0391f88796936e274b9bd441e96ee71339d7cf55f7528c310d432ea3a6d1d59e")
            data.version = "0.17.8";
        else if (name == L"shfmt.exe" && hash == "78a8d36b2e43fb791f47e34a8185f0252da0111dba89f86bc66482d0815859a5")
            data.version = "3.15.0";
        else if (name == L"gofmt.exe" && hash == "5258ef06520097f8ec3642de634d3b9a747af0c2d726bbb284a3667b191b756d")
            data.version = "1.27.5";
        else if (name == L"rustfmt.exe" && hash == "583d5cc6ffefbc4f37814c5a838429b442f7c33e9d816c351bc07b2cd961fa35")
            data = {"1.101.0", "rustc_driver-b695d68a1764dd57.dll", {}, "1.12.0"};
        else
            return unknown;
    }
    if (!data.driver.empty()) {
        if (!IsDriver(std::wstring(data.driver.begin(), data.driver.end())))
            return unknown;
        const auto driver = GetFileAttributesW((folder / data.driver).c_str());
        if (driver == INVALID_FILE_ATTRIBUTES || driver & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
            return unknown;
    }
    return data;
}

struct Lock {
    HANDLE handle;
    ~Lock() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
};

// Commit only complete, verified sets. Move managed files to a private backup
// first and undo partial changes on sharing violations. Leave unrelated files alone.
Result Commit(const Tool& tool, Scratch& scratch, const Path& ready) {
    const auto folder = tool.Directory();
    if (folder.empty())
        return Result::storage;
    const auto lock = folder.parent_path() / L"install.lock";
    Lock guard{CreateFileW(lock.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_FLAG_DELETE_ON_CLOSE, nullptr)};
    if (guard.handle == INVALID_HANDLE_VALUE)
        return Result::storage;
    const auto old = ReadRecord(tool);
    if (old.version == "?" || (!ready.empty() && Newer(old.version, tool.version)))
        return Result::storage;
    if (old.version.empty() && ready.empty())
        return Result::complete;
    if (old.version.empty() && MoveFileW(ready.c_str(), folder.c_str()))
        return Result::complete;

    const auto backup = scratch.path / L"previous";
    std::filesystem::create_directory(backup);
    std::vector<std::pair<Path, Path>> moves;
    if (!old.version.empty()) {
        for (const auto& file : {Path(tool.executable), Path(old.driver), Path(L"FEditor.version")}) {
            if (!file.empty() && std::filesystem::exists(folder / file))
                moves.emplace_back(folder / file, backup / file);
        }
    }
    if (!ready.empty()) {
        for (const auto& item : std::filesystem::directory_iterator(ready))
            if (item.path().filename() != tool.executable)
                moves.emplace_back(item.path(), folder / item.path().filename());
        moves.emplace_back(ready / tool.executable, folder / tool.executable);
    }
    for (size_t i = 0; i < moves.size(); ++i) {
        if (MoveFileW(moves[i].first.c_str(), moves[i].second.c_str()))
            continue;
        while (i) {
            --i;
            if (!MoveFileW(moves[i].second.c_str(), moves[i].first.c_str()))
                scratch.path.clear(); // Keep the backup if Windows cannot restore it.
        }
        return Result::storage;
    }
    if (ready.empty())
        RemoveDirectoryW(folder.c_str()); // Succeeds only if empty.
    return Result::complete;
}
}

std::string InstalledVersion(const Tool& tool, std::string* component) try {
    const auto record = ReadRecord(tool);
    if (component)
        *component = record.component;
    return record.version;
} catch (...) {
    return "?";
}

Result Uninstall(const Tool& tool) try {
    Scratch scratch;
    return Commit(tool, scratch, {});
} catch (...) {
    return Result::storage;
}

bool VerifyFile(const Path& file, const Asset& asset, std::stop_token stop) {
    return !asset.sha256.empty() && HashFile(file, asset.bytes, stop) == asset.sha256;
}

Result CheckLatest(Tool& tool, std::stop_token stop) try {
    Scratch scratch;
    const auto args = std::wstring(L"-q --silent --fail --location --proto =https --proto-redir =https "
        L"--connect-timeout 10 --max-time 30 --max-filesize 4194304 --output payload ") + ReleaseFeed(tool);
    std::atomic<unsigned> progress{};
    const auto result = Run(scratch, L"curl.exe", args, stop, &progress);
    if (result != Result::complete)
        return result;
    const auto file = scratch.path / L"payload";
    const auto size = std::filesystem::file_size(file);
    if (!size || size > 4194304)
        return Result::download;
    std::string body(static_cast<size_t>(size), '\0');
    if (!std::ifstream(file, std::ios::binary).read(body.data(), size))
        return Result::download;
    return ParseRelease(tool, body) ? Result::complete : Result::download;
} catch (...) {
    return Result::download;
}

Result PrepareWebViewRuntime(const Scratch& scratch, const Path& directory, std::stop_token stop) {
    // The fixed runtime's Windows 10 AppContainer needs RX on the extracted
    // runtime only. Windows 11 already supports the runtime's default ACLs.
    OSVERSIONINFOW os{sizeof(os)};
    using GetVersionFn = LONG (WINAPI*)(OSVERSIONINFOW*);
    const auto getVersion = reinterpret_cast<GetVersionFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
    if (getVersion && getVersion(&os) == 0 && os.dwBuildNumber >= 22000)
        return Result::complete;
    return Run(scratch, L"icacls.exe", directory.filename().wstring() +
               L" /grant *S-1-15-2-1:(OI)(CI)(RX) *S-1-15-2-2:(OI)(CI)(RX)", stop);
}

Result FetchPackage(const Scratch& scratch, const Asset& asset, std::wstring_view members,
                    std::atomic<unsigned>& progress, std::stop_token stop, unsigned offset) {
    const auto payload = scratch.path / L"payload";
    const auto args = L"-q --silent --fail --location --proto =https --proto-redir =https "
                      L"--connect-timeout 20 --max-time 900 --max-filesize " + std::to_wstring(asset.bytes ? asset.bytes : 256 * 1024 * 1024) +
                      L" --output payload " + asset.url;
    auto result = Run(scratch, L"curl.exe", args, stop, &progress, offset);
    if (result != Result::complete)
        return result;
    offset += asset.bytes;
    progress = offset;
    if (!VerifyFile(payload, asset, stop))
        return stop.stop_requested() ? Result::cancelled : Result::checksum;

    if (!members.empty()) {
        result = Run(scratch, L"tar.exe", std::wstring(L"-xf payload ") + std::wstring(members), stop);
        if (result != Result::complete)
            return result;
    }
    return Result::complete;
}

Result Install(const Tool& tool, std::atomic<unsigned>& received, std::stop_token stop) try {
    if (stop.stop_requested())
        return Result::cancelled;
    Scratch scratch;
    const auto ready = scratch.path / L"ready";
    const auto payload = scratch.path / L"payload";
    std::filesystem::create_directory(ready);
    std::string driver;
    unsigned offset = 0;
    for (const auto& asset : tool.assets) {
        const auto result = FetchPackage(scratch, asset, asset.member, received, stop, offset);
        if (result != Result::complete)
            return result;
        offset += asset.bytes;
        if (!asset.member.empty()) {
            Path member = scratch.path / asset.member;
            if (asset.member.ends_with(L".dll")) {
                for (const auto& entry : std::filesystem::directory_iterator(member.parent_path())) {
                    if (!driver.empty() || !IsDriver(entry.path().filename().native()))
                        return Result::unpack;
                    driver = entry.path().filename().string();
                    member = entry.path();
                }
                if (driver.empty())
                    return Result::unpack;
            }
            std::filesystem::rename(member, ready / member.filename());
            std::filesystem::remove(payload);
        } else {
            std::filesystem::rename(payload, ready / tool.executable);
        }
    }
    if (stop.stop_requested())
        return Result::cancelled;

    const auto hash = HashFile(ready / tool.executable, 0, stop);
    if (stop.stop_requested())
        return Result::cancelled;
    if (hash.empty() || !IsVersion(tool.version))
        return Result::unpack;
    std::ofstream record(ready / L"FEditor.version", std::ios::binary);
    record << tool.version << '\n' << hash << '\n' << driver << '\n' << tool.component << '\n';
    record.close();
    if (!record)
        return Result::storage;
    return Commit(tool, scratch, ready);
} catch (const std::exception&) {
    return Result::storage;
}
}
