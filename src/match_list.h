#pragma once

#include <windows.h>

#include "background_writer.h"
#include "log_analysis.h"
#include "search_matches.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

class MatchListWindow {
public:
    MatchListWindow(std::function<std::wstring(std::uint64_t)> excerpt,
                    std::function<void(std::uint64_t)> jump,
                    std::function<void(std::size_t)> reveal);
    ~MatchListWindow();
    void Open(HINSTANCE instance, HWND owner, HWND document);
    void OpenFilter(HINSTANCE instance, HWND tab, HWND document);
    void PlaceFilter(int width, int height);
    bool Visible() const { return open_; }
    void Focus() const;
    void Close();
    void SetTabVisible(bool visible);
    void SetOwner(HWND owner);
    void Update(const std::shared_ptr<SearchMatches>& hits, bool ready, const std::wstring& status);
    bool Translate(MSG message);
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
    void Display(std::uint64_t count, const std::wstring& status);
    void ResetRows();
    void StartRows();
    void ScanRows();
    void AddRows(std::size_t first, std::size_t last);
    std::wstring LineText(std::size_t row) const;
    void Output(int command);
    bool ReadBytes(std::size_t offset, std::span<char> buffer) const;
    void Export();
    void UpdateButtons();
    void CopyMatches();
    std::size_t copying_ = 0;
    std::string copied_;

    HWND document_ = nullptr;
    bool filtering_ = false, ready_ = false, scanning_ = false, refine_ = false;
    std::shared_ptr<SearchMatches> hits_;
    std::wstring searchStatus_;
    std::size_t before_ = 0, after_ = 0, cursor_ = 0, generation_ = 0;
    bool LineMode() const { return filtering_ || before_ || after_; }
    LogRows lines_, marked_, scope_;
    LONG extent_ = 0;
    LogFilter filter_;
    ResultBytes output_;
    std::function<void(std::size_t)> reveal_;
    BackgroundWriter<SaveResult> writer_;

    std::function<std::wstring(std::uint64_t)> excerpt_;
    std::function<void(std::uint64_t)> jump_;
    HWND dialog_ = nullptr, list_ = nullptr, scroll_ = nullptr;
    bool open_ = false;
    std::wstring status_;
    std::uint64_t count_ = 0, top_ = 0, renderedTop_ = 0, renderedCount_ = 0;
    std::optional<std::uint64_t> selection_;
    int rows_ = 1, wheel_ = 0;
};
