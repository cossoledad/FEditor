#include "file_version.h"

#include <algorithm>

FileSnapshot SnapshotFile(HANDLE file) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        return {};

    FileVersion version{};
    const auto combine = [](DWORD high, DWORD low) { return (std::uint64_t{high} << 32) | low; };
    version.size = combine(info.nFileSizeHigh, info.nFileSizeLow);
    version.lastWrite = combine(info.ftLastWriteTime.dwHighDateTime, info.ftLastWriteTime.dwLowDateTime);
    FILE_BASIC_INFO basic{};
    if (GetFileInformationByHandleEx(file, FileBasicInfo, &basic, sizeof(basic)))
        version.changeTime = basic.ChangeTime.QuadPart;

    FILE_ID_INFO identity{};
    if (GetFileInformationByHandleEx(file, FileIdInfo, &identity, sizeof(identity))) {
        FileIdentity fileId{identity.VolumeSerialNumber, {}};
        std::ranges::copy(identity.FileId.Identifier, fileId.id.begin());
        version.identity = fileId;
    } else if (info.nFileIndexHigh || info.nFileIndexLow) {
        FileIdentity fileId{info.dwVolumeSerialNumber, {}};
        auto index = combine(info.nFileIndexHigh, info.nFileIndexLow);
        for (auto& byte : fileId.id) {
            byte = static_cast<unsigned char>(index);
            index >>= 8;
        }
        version.identity = fileId;
    }
    return {FileStatus::present, version};
}

FileSnapshot SnapshotFile(const std::filesystem::path& path) {
    const FileHandle file(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                     nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (file.get() != INVALID_HANDLE_VALUE)
        return SnapshotFile(file.get());
    const auto error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
        return {FileStatus::missing, {}};
    return {};
}
