#include "owned_window_chrome.h"

#include <oleacc.h>

namespace {
thread_local HWND workspaceWindow = nullptr;
}

OwnedWindowChrome::OwnedWindowChrome(HWND workspace) {
    workspaceWindow = workspace;
    hook_ = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, nullptr, OnWindowShown,
                            GetCurrentProcessId(), 0, WINEVENT_OUTOFCONTEXT);
}

OwnedWindowChrome::~OwnedWindowChrome() {
    if (hook_)
        UnhookWinEvent(hook_);
    workspaceWindow = nullptr;
}

void CALLBACK OwnedWindowChrome::OnWindowShown(HWINEVENTHOOK, DWORD, HWND window, LONG object, LONG child,
                                               DWORD, DWORD) {
    if (!window || object != OBJID_WINDOW || child != CHILDID_SELF)
        return;
    const auto style = GetWindowLongPtrW(window, GWL_STYLE);
    if ((style & (WS_CAPTION | WS_CHILD)) != WS_CAPTION ||
        !GetWindow(window, GW_OWNER) || GetAncestor(window, GA_ROOTOWNER) != workspaceWindow)
        return;

    const auto extended = GetWindowLongPtrW(window, GWL_EXSTYLE);
    if (extended & WS_EX_TOOLWINDOW)
        return;

    SetWindowLongPtrW(window, GWL_EXSTYLE, extended | WS_EX_TOOLWINDOW);
    SetWindowPos(window, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}
