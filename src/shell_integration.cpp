#include "shell_integration.h"

#include <shlobj.h>
#include <string>

namespace {
constexpr wchar_t verb[] = L"Software\\Classes\\*\\shell\\FEditor.Open";
LSTATUS SetString(HKEY key, const wchar_t* name, const std::wstring& value) {
    return RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                          static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
}
}

bool ExplorerMenuInstalled(HKEY user) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(user, verb, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        return false;
    RegCloseKey(key);
    return true;
}

LSTATUS SetExplorerMenu(bool enabled, const std::filesystem::path& executable, const wchar_t* caption, HKEY user) {
    if (!enabled) {
        const auto status = RegDeleteTreeW(user, verb);
        if (status != ERROR_SUCCESS && status != ERROR_FILE_NOT_FOUND && status != ERROR_PATH_NOT_FOUND)
            return status;
    } else {
        if (!executable.is_absolute())
            return ERROR_BAD_PATHNAME;
        const bool installed = ExplorerMenuInstalled(user);
        HKEY key = nullptr;
        auto status = RegCreateKeyExW(user, verb, 0, nullptr, 0, KEY_SET_VALUE | KEY_CREATE_SUB_KEY, nullptr,
                                      &key, nullptr);
        if (status != ERROR_SUCCESS) {
            if (!installed)
                RegDeleteTreeW(user, verb);
            return status;
        }
        HKEY command = nullptr;
        status = RegCreateKeyExW(key, L"command", 0, nullptr, 0, KEY_SET_VALUE, nullptr, &command, nullptr);
        const auto quoted = L"\"" + executable.wstring() + L"\"";
        if (status == ERROR_SUCCESS) {
            status = SetString(command, nullptr, quoted + L" \"%1\"");
            if (status == ERROR_SUCCESS)
                status = SetString(key, L"MUIVerb", caption);
            if (status == ERROR_SUCCESS)
                status = SetString(key, L"Icon", quoted);
            RegCloseKey(command);
        }
        RegCloseKey(key);
        if (status != ERROR_SUCCESS) {
            if (!installed)
                RegDeleteTreeW(user, verb);
            return status;
        }
    }
    if (user == HKEY_CURRENT_USER)
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return ERROR_SUCCESS;
}
