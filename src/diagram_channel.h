#pragma once

#include <windows.h>
#include <cstdint>
#include <memory>

namespace diagrams {
inline constexpr wchar_t hostFlag[] = L"--feditor-diagrams=";

// One in-flight request, a single producer on each side. The request and
// reply events transfer ownership. Only the diagram body and PNG cross over.
struct Frame {
    std::uint32_t type;
    std::uint32_t length;
    unsigned char data[1024 * 1024];
};
struct Unmap {
    void operator()(Frame* frame) const { UnmapViewOfFile(frame); }
};
using Mapping = std::unique_ptr<Frame, Unmap>;
inline Mapping Map(HANDLE handle) {
    return Mapping(static_cast<Frame*>(MapViewOfFile(handle, FILE_MAP_WRITE, 0, 0, sizeof(Frame))));
}
int RunHost(const wchar_t* command);
}
