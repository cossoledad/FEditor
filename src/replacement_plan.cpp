#include "replacement_plan.h"

#include <windows.h>
#include <objbase.h>
#include <fcntl.h>
#include <io.h>
#include <share.h>
#include <sys/stat.h>
#include <cstring>
#include <stdexcept>

void ReplacementPlan::Add(Offset begin, Offset end, std::string_view gap, std::string_view replacement) {
    if (start_ >= 0 && (begin - end_ > maxGap || gap.find_first_of("\r\n") != gap.npos ||
                        pending_.size() >= 65536 || end_ - start_ >= 65536))
        Flush();
    if (start_ < 0)
        start_ = begin;
    else
        pending_.append(gap);
    end_ = end;
    pending_.append(replacement);
}

void ReplacementPlan::Flush() {
    if (start_ < 0)
        return;
    const Record record{start_, end_, pending_.size()};
    Write(&record, sizeof(record));
    Write(pending_.data(), pending_.size());
    ++count_;
    start_ = -1;
    pending_.clear();
}

void ReplacementPlan::Write(const void* data, std::size_t size) {
    constexpr std::size_t memoryLimit = 1024 * 1024;
    if (!file_ && size <= memoryLimit - memory_.size()) {
        memory_.append(static_cast<const char*>(data), size);
        return;
    }
    if (!file_) {
        std::wstring dir(32768, L'\0');
        const auto length = GetTempPathW(static_cast<DWORD>(dir.size()), dir.data());
        GUID id{};
        wchar_t name[40]{};
        if (!length || length >= dir.size() || FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, 40))
            throw std::runtime_error("Cannot create replacement file");
        dir.resize(length);
        const auto path = dir + L"feditor-" + name + L".tmp";
        int fd = -1;
        constexpr int flags = _O_CREAT | _O_EXCL | _O_RDWR | _O_BINARY | _O_TEMPORARY | _O_NOINHERIT;
        if (_wsopen_s(&fd, path.c_str(), flags, _SH_DENYRW, _S_IREAD | _S_IWRITE))
            throw std::runtime_error("Cannot open replacement file");
        file_.reset(_fdopen(fd, "w+b"));
        if (!file_) {
            _close(fd);
            throw std::runtime_error("Cannot open replacement stream");
        }
        Write(memory_.data(), memory_.size());
        std::string{}.swap(memory_);
    }
    if (std::fwrite(data, 1, size, file_.get()) != size)
        throw std::runtime_error("Cannot write replacement file");
}

void ReplacementPlan::Prepare() {
    Flush();
    std::string{}.swap(pending_);
    if (file_ && (std::fflush(file_.get()) || _fseeki64(file_.get(), 0, SEEK_SET)))
        throw std::runtime_error("Cannot rewind replacement file");
}

void ReplacementPlan::Read(void* data, std::size_t size) {
    if (file_) {
        if (std::fread(data, 1, size, file_.get()) != size)
            throw std::runtime_error("Cannot read replacement file");
    } else {
        std::memcpy(data, memory_.data() + cursor_, size);
        cursor_ += size;
    }
}

bool ReplacementPlan::Next(Offset& begin, Offset& end, std::string& replacement) {
    if (!count_)
        return false;
    Record record{};
    Read(&record, sizeof(record));
    replacement.resize(record.size);
    Read(replacement.data(), record.size);
    begin = record.begin;
    end = record.end;
    --count_;
    return true;
}
