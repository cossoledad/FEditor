#pragma once

#include <windows.h>

#include <filesystem>
#include <optional>
#include <string>

class PortableUpdate {
public:
    PortableUpdate() = default;
    ~PortableUpdate();
    PortableUpdate(const PortableUpdate&) = delete;
    PortableUpdate& operator=(const PortableUpdate&) = delete;
    bool Check();
    bool Download();
    bool Install(const wchar_t* failureMessage);
    std::optional<DWORD> Poll();
    std::wstring Tag() const;
    void Reset();

private:
    std::filesystem::path stage_;
    HANDLE worker_ = nullptr;

    HANDLE Start(const wchar_t* phase, const wchar_t* failureMessage = L"") const;
};
