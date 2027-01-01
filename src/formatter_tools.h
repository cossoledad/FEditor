#pragma once

#include <atomic>
#include <filesystem>
#include <span>
#include <vector>
#include <string>
#include <stop_token>
#include <string_view>

namespace formatter {
using Path = std::filesystem::path;

struct Asset {
    std::wstring url;
    std::string sha256;
    unsigned bytes;
    std::wstring member; // Empty for an uncompressed executable.
    Path FileName(const wchar_t* executable) const {
        return !member.empty() ? Path(member).filename() : Path(executable);
    }
};

struct Tool {
    const wchar_t* title;
    const wchar_t* executable;
    std::vector<Asset> assets;
    std::string version; // Rust uses the matching stable toolchain version.
    std::string component; // rustfmt has a separate version number.
    unsigned DownloadBytes() const;
    Path Directory() const;
    Path Installed() const;
};

std::span<const Tool> Tools();
bool IsVersion(std::string_view version);
bool Newer(std::string_view candidate, std::string_view current);
bool IsDriver(std::wstring_view name);
std::string InstalledVersion(const Tool& tool, std::string* component = nullptr); // Empty if absent, "?" if unmanaged.
Path InstalledTool(std::wstring_view name);

// Unique per download or invocation, always on the portable data volume.
class Scratch {
public:
    Scratch();
    ~Scratch();
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    Path path;
    std::wstring Environment() const;
};

Path PortableToolRoot();
bool VerifyFile(const Path& file, const Asset& asset, std::stop_token stop);
enum class Result { busy, complete, cancelled, download, checksum, unpack, storage, systemTools };
Result PrepareWebViewRuntime(const Scratch& scratch, const Path& directory, std::stop_token stop);
Result FetchPackage(const Scratch& scratch, const Asset& asset, std::wstring_view members,
                    std::atomic<unsigned>& progress, std::stop_token stop, unsigned offset = 0);
const wchar_t* ReleaseFeed(const Tool& tool);
bool ParseRelease(Tool& tool, std::string_view body);
Result CheckLatest(Tool& tool, std::stop_token stop);
Result Uninstall(const Tool& tool);
Result Install(const Tool& tool, std::atomic<unsigned>& received, std::stop_token stop);
}
