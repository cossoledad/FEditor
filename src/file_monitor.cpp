#include "file_monitor.h"

#include <algorithm>

FileUpdate CheckFile(const std::filesystem::path& path, const LogCursor& cursor,
                     Encoding encoding, bool readAppend) {
    const FileHandle file(CreateFileW(path.c_str(), readAppend ? GENERIC_READ : FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (file.get() == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        return {error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ?
            DiskChange::missing : DiskChange::unavailable};
    }
    const auto now = SnapshotFile(file.get());
    if (now.status != FileStatus::present)
        return {DiskChange::unavailable};
    if (now.Matches(cursor.source))
        return {};

    const auto& old = cursor.source.version;
    const auto& next = now.version;
    const auto reload = [&] { return FileUpdate{DiskChange::reload, {now, {}}}; };
    if (!readAppend || !old.identity || old.identity != next.identity || next.size < old.size ||
        cursor.tail.size() > old.size || (old.size && cursor.tail.empty()))
        return reload();

    // Detect copy-truncate followed by rapid regrowth under the same file ID.
    LARGE_INTEGER offset{};
    offset.QuadPart = static_cast<LONGLONG>(old.size - cursor.tail.size());
    if (!SetFilePointerEx(file.get(), offset, nullptr, FILE_BEGIN))
        return {DiskChange::unavailable};
    const auto count = std::min<std::uint64_t>(next.size - old.size, 256 * 1024);
    std::string bytes(cursor.tail.size() + count, '\0');
    DWORD read = 0;
    if (!ReadFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr) || read != bytes.size())
        return {DiskChange::unavailable};
    if (!bytes.starts_with(cursor.tail) || old.size == next.size)
        return reload();

    FileUpdate result{DiskChange::appended};
    std::size_t consumed = 0;
    try {
        result.text = DecodeAppend(std::string_view(bytes).substr(cursor.tail.size()), encoding, consumed);
    } catch (...) {
        return {DiskChange::invalid};
    }
    if (!consumed)
        return {}; // Retry from the same offset when a partial character is complete.
    const auto after = SnapshotFile(path);
    if (after.version.identity != next.identity || after.version.size < next.size)
        return {DiskChange::unavailable};
    result.cursor.source = now;
    result.cursor.source.version.size = old.size + consumed;
    bytes.resize(cursor.tail.size() + consumed);
    result.cursor.tail = bytes.substr(bytes.size() - std::min<std::size_t>(128, bytes.size()));
    result.more = count < next.size - old.size;
    return result;
}
