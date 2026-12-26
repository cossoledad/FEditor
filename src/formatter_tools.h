#pragma once

#include <atomic>
#include <filesystem>
#include <span>
#include <stop_token>
#include <string_view>

namespace formatter {
using Path = std::filesystem::path;

struct Asset {
    const wchar_t* url;
    const char* sha256;
    unsigned bytes;
    const wchar_t* member; // Empty for an uncompressed executable.
    Path FileName(const wchar_t* executable) const {
        return *member ? Path(member).filename() : Path(executable);
    }
};

struct Tool {
    const wchar_t* title;
    const wchar_t* executable;
    std::span<const Asset> assets;
    unsigned DownloadBytes() const;
    Path Directory() const;
    Path Installed() const;
};

std::span<const Tool> Tools();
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

bool VerifyFile(const Path& file, const Asset& asset, std::stop_token stop);
enum class Result { busy, complete, cancelled, download, checksum, unpack, storage, systemTools };
Result Install(const Tool& tool, std::atomic<unsigned>& received, std::stop_token stop);
}
