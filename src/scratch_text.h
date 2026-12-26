#pragma once

#include "file_version.h"
#include <objbase.h>
#include <stdexcept>
#include <string>
#include <string_view>

// Scratch files have no durable name after the last handle closes.
inline FileHandle OpenScratchFile() {
    GUID id{};
    wchar_t name[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, 40))
        throw std::runtime_error("Temporary name");
    const auto path = std::filesystem::temp_directory_path() / (std::wstring(L"feditor-") + name + L".tmp");
    FileHandle file(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
    if (file.get() == INVALID_HANDLE_VALUE)
        throw std::runtime_error("Temporary file");
    return file;
}

inline void WriteScratch(HANDLE file, const void* data, DWORD size) {
    DWORD written;
    if (!WriteFile(file, data, size, &written, nullptr) || written != size)
        throw std::runtime_error("Temporary write");
}

// Single producer. Append first, then call Text() once to seal the
// snapshot. The view remains valid for the lifetime of this object.
class ScratchText {
    std::string bytes_;
    FileHandle file_, mapping_;
    const char* view_ = nullptr;
    std::size_t length_ = 0;
public:
    ~ScratchText() {
        if (view_)
            UnmapViewOfFile(view_);
    }
    void Append(std::string_view bytes) {
        if (view_)
            throw std::logic_error("Sealed snapshot");
        if (!file_ && length_ + bytes.size() > 2 * 1024 * 1024) {
            file_ = OpenScratchFile();
            WriteScratch(file_.get(), bytes_.data(), static_cast<DWORD>(bytes_.size()));
            std::string{}.swap(bytes_);
        }
        if (file_) {
            if (bytes.size() > MAXDWORD)
                throw std::length_error("Oversized block");
            WriteScratch(file_.get(), bytes.data(), static_cast<DWORD>(bytes.size()));
        } else {
            bytes_ += bytes;
        }
        length_ += bytes.size();
    }

    std::string_view Text() {
        if (!file_)
            return bytes_;
        if (!view_) {
            mapping_.reset(CreateFileMappingW(file_.get(), nullptr, PAGE_READONLY, 0, 0, nullptr));
            if (!mapping_ || !(view_ = static_cast<const char*>(MapViewOfFile(mapping_.get(), FILE_MAP_READ, 0, 0, 0))))
                throw std::runtime_error("Temporary mapping");
        }
        return {view_, length_};
    }
};
