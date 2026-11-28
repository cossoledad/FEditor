#pragma once

#include <windows.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>

struct FileIdentity {
    std::uint64_t volume;
    std::array<unsigned char, 16> id;
    bool operator==(const FileIdentity&) const = default;
};

struct FileVersion {
    std::optional<FileIdentity> identity;
    std::uint64_t size;
    std::uint64_t lastWrite;
    std::int64_t changeTime;
    bool operator==(const FileVersion&) const = default;
};

enum class FileStatus { unavailable, missing, present };

struct FileSnapshot {
    FileStatus status = FileStatus::unavailable;
    FileVersion version{};

    bool Matches(const FileSnapshot& other) const {
        return status == other.status &&
               (status == FileStatus::missing || (status == FileStatus::present && version == other.version));
    }
};

struct CloseFileHandle {
    void operator()(HANDLE file) const noexcept {
        if (file != INVALID_HANDLE_VALUE)
            CloseHandle(file);
    }
};
using FileHandle = std::unique_ptr<void, CloseFileHandle>;

FileSnapshot SnapshotFile(HANDLE file);
FileSnapshot SnapshotFile(const std::filesystem::path& path);
