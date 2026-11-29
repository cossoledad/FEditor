#pragma once

#include <windows.h>

// Captioned popups inherit the tool-window title bar when owned by the workspace.
class OwnedWindowChrome {
public:
    explicit OwnedWindowChrome(HWND workspace);
    ~OwnedWindowChrome();
    OwnedWindowChrome(const OwnedWindowChrome&) = delete;
    OwnedWindowChrome& operator=(const OwnedWindowChrome&) = delete;

private:
    static void CALLBACK OnWindowShown(HWINEVENTHOOK, DWORD, HWND window, LONG object, LONG child, DWORD, DWORD);

    HWINEVENTHOOK hook_;
};
