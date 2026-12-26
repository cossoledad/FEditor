#pragma once

#include "background_writer.h"
#include "file_search.h"

class FileSearchWindow {
public:
    ~FileSearchWindow() { if (dialog_) DestroyWindow(dialog_); }
    using Collect = std::function<std::vector<SearchBuffer>(bool folder)>;
    using Open = std::function<HWND(const SearchTarget&)>;
    void Show(HWND owner, std::wstring selection, const std::filesystem::path& directory, Collect collect, Open open);
    bool Translate(MSG& message);
    void Step(bool previous);
    void Localize();

private:
    HWND dialog_ = nullptr;
    HWND list_ = nullptr;
    Collect collect_;
    Open open_;
    std::stop_source stop_;
    BackgroundWriter<SearchOutcome> job_;
    std::unique_ptr<FileSearch> search_;
    std::optional<FileHit> pending_, cachedHit_;
    int cachedRow_ = -1;
    HWND destination_ = nullptr;
    int selected_ = -1;
    std::size_t index_ = 0;
    int visibleRows_ = 0;
    bool closing_ = false;
    std::wstring summary_, cell_;
    SIZE minimum_{};
    HWND Control(int id) const { return GetDlgItem(dialog_, id); }
    static INT_PTR CALLBACK Proc(HWND, UINT, WPARAM, LPARAM);
    INT_PTR Handle(UINT message, WPARAM w, LPARAM l);
    void Layout();
    void Controls();
    void Start();
    void Poll();
    void Update();
    void Jump(int row, std::size_t index);
    void Reveal();
    void Status(const std::wstring& text);
};
