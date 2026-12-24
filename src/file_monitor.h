#pragma once

#include "text_io.h"

struct LogCursor {
    FileSnapshot source;
    std::string tail;
};

enum class DiskChange { unchanged, appended, reload, missing, unavailable, invalid };

struct FileUpdate {
    DiskChange change = DiskChange::unchanged;
    LogCursor cursor;
    std::string text;
    bool more = false;
};

// Worker input is independent of the editor. The cursor never replaces the
// document's conflict-detection baseline when only the suffix has been read.
FileUpdate CheckFile(const std::filesystem::path& path, const LogCursor& cursor,
                     Encoding encoding, bool readAppend);
