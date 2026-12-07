#pragma once

#include <windows.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

class MatchListWindow {
public:
    MatchListWindow(std::function<std::wstring(std::uint64_t)> excerpt,
                    std::function<void(std::uint64_t)> jump);
    ~MatchListWindow();
    void Open(HINSTANCE instance, HWND owner);
    void Close();
    void SetTabVisible(bool visible);
    void SetOwner(HWND owner);
    void Update(std::uint64_t count, const std::wstring& status);
    bool Translate(MSG message) const;
    void Relocalize() const;

private:
    static INT_PTR CALLBACK DialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK ListProc(HWND list, UINT message, WPARAM wParam, LPARAM lParam,
                                    UINT_PTR id, DWORD_PTR data);
    INT_PTR Dispatch(UINT message, WPARAM wParam, LPARAM lParam);
    void Layout();
    void Render();
    void SetTop(std::uint64_t top);
    void Scroll(int command);
    bool Key(WPARAM key);
    void Jump();

    std::function<std::wstring(std::uint64_t)> excerpt_;
    std::function<void(std::uint64_t)> jump_;
    HWND dialog_ = nullptr, list_ = nullptr, scroll_ = nullptr;
    bool open_ = false;
    std::wstring status_;
    std::uint64_t count_ = 0, top_ = 0, renderedTop_ = 0, renderedCount_ = 0;
    std::optional<std::uint64_t> selection_;
    int rows_ = 1, wheel_ = 0;
};
