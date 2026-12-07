#include "owned_window_chrome.h"

#include <oleacc.h>

#include <algorithm>

namespace {
constexpr wchar_t centeredDialog[] = L"FEditor.CenteredDialog";

bool CenterModal(HWND popup, HWND owner, HWND workspaceWindow, POINT& position) {
    wchar_t windowClass[16]{};
    if (IsWindowEnabled(owner) || !GetClassNameW(popup, windowClass, std::size(windowClass)) ||
        lstrcmpW(windowClass, L"#32770") != 0 || GetPropW(popup, centeredDialog))
        return false;

    RECT workspace{}, dialog{};
    MONITORINFO monitor{sizeof(monitor)};
    if (!GetWindowRect(workspaceWindow, &workspace) || !GetWindowRect(popup, &dialog) ||
        !GetMonitorInfoW(MonitorFromWindow(workspaceWindow, MONITOR_DEFAULTTONEAREST), &monitor))
        return false;
    const auto& bounds = monitor.rcWork;
    const auto width = dialog.right - dialog.left, height = dialog.bottom - dialog.top;
    position.x = std::clamp(workspace.left + (workspace.right - workspace.left - width) / 2,
                            bounds.left, std::max(bounds.left, bounds.right - width));
    position.y = std::clamp(workspace.top + (workspace.bottom - workspace.top - height) / 2,
                            bounds.top, std::max(bounds.top, bounds.bottom - height));
    SetPropW(popup, centeredDialog, reinterpret_cast<HANDLE>(1));
    return true;
}
}

OwnedWindowChrome::OwnedWindowChrome() {
    hook_ = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, nullptr, OnWindowShown,
                            GetCurrentProcessId(), 0, WINEVENT_OUTOFCONTEXT);
}

OwnedWindowChrome::~OwnedWindowChrome() {
    if (hook_)
        UnhookWinEvent(hook_);
}

void CALLBACK OwnedWindowChrome::OnWindowShown(HWINEVENTHOOK, DWORD, HWND window, LONG object, LONG child,
                                               DWORD, DWORD) {
    if (!window || object != OBJID_WINDOW || child != CHILDID_SELF)
        return;
    const auto style = GetWindowLongPtrW(window, GWL_STYLE);
    const auto owner = GetWindow(window, GW_OWNER);
    if ((style & (WS_CAPTION | WS_CHILD)) != WS_CAPTION || !owner)
        return;
    const auto workspace = GetAncestor(window, GA_ROOTOWNER);
    wchar_t windowClass[32]{};
    if (!GetClassNameW(workspace, windowClass, std::size(windowClass)) ||
        lstrcmpW(windowClass, L"FEditor.Workspace") != 0)
        return;

    POINT position{};
    const bool move = CenterModal(window, owner, workspace, position);
    const auto extended = GetWindowLongPtrW(window, GWL_EXSTYLE);
    const bool frame = !(extended & WS_EX_TOOLWINDOW);
    if (frame)
        SetWindowLongPtrW(window, GWL_EXSTYLE, extended | WS_EX_TOOLWINDOW);
    if (frame || move)
        SetWindowPos(window, nullptr, position.x, position.y, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
                     (move ? 0 : SWP_NOMOVE) | (frame ? SWP_FRAMECHANGED : 0));
}
