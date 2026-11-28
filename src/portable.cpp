#include "portable.h"

#include <string>

std::filesystem::path ExecutablePath() {
    std::wstring path(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size())
        return {};
    path.resize(length);
    return path;
}

std::filesystem::path PortableDataDirectory() {
    const auto executable = ExecutablePath();
    return executable.empty() ? std::filesystem::path{} : executable.parent_path() / L"FEditorData";
}

HFONT CreateInterfaceFont(HWND window) {
    NONCLIENTMETRICSW metrics{sizeof(metrics)};
    if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, GetDpiForWindow(window)))
        return CreateFontIndirectW(&metrics.lfMessageFont);
    return CreateFontW(-MulDiv(9, GetDpiForWindow(window), 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, 0, 0, 0, 0, L"Segoe UI");
}
