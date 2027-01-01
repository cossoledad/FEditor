#pragma once

#include <windows.h>
#include <future>
#include <optional>
#include "editor_settings.h"
#include "markdown_render.h"
#include "markdown_fences.h"

inline constexpr UINT markdownResize = WM_APP + 90;
inline constexpr UINT markdownLink = WM_APP + 92;
inline constexpr UINT markdownScroll = WM_APP + 91;
inline constexpr UINT_PTR markdownTimer = 14;

MarkdownStyle MarkdownPreviewStyle(const EditorSettings& settings, const std::filesystem::path& directory,
                                   int width, int dpi, bool pictures);
bool ConfigureMarkdownPane(HWND pane, bool ole);
bool LoadMarkdownRtf(HWND pane, std::string_view stream);

struct MarkdownLocation {
    std::size_t byte;
    bool bottom;
};

class MarkdownPreview {
public:
    explicit MarkdownPreview(HWND owner);
    ~MarkdownPreview();
    MarkdownPreview(const MarkdownPreview&) = delete;
    MarkdownPreview& operator=(const MarkdownPreview&) = delete;

    auto DiagramCache() const { return cache_; }
    HWND Pane() const { return pane_; }
    int SplitAt(int x, int width) const;
    int Place(HWND editor, int width, int top, int height, int split, int verticalBar, int horizontalBar);
    void Changed(UINT delay = 170);
    void ReloadComponents();
    void Edited(std::size_t byte, UINT delay = 170) {
        fences_.Invalidate(byte);
        Changed(delay);
    }
    void Tick(HWND source, MarkdownLocation top, const EditorSettings& settings, const std::filesystem::path& directory);
    void Follow(MarkdownLocation top);
    std::optional<MarkdownLocation> ReadScroll();
    std::wstring LinkAt(POINT pt) const;

private:
    HWND owner_, pane_ = nullptr, divider_ = nullptr;
    HMODULE module_ = nullptr;
    MarkdownPage page_;
    MarkdownFences fences_;
    int widthTwips_ = 0;
    std::stop_source stop_;
    std::future<MarkdownPage> parsing_;
    std::future<diagrams::Batch> rendering_;
    std::shared_ptr<const diagrams::Batch> cache_;
    std::size_t begin_ = 0, end_ = 0, length_ = 0;
    std::size_t refreshBefore_ = 0, refreshAfter_ = 0;
    bool ole_ = false, pictures_ = false;
    bool pending_ = false, applying_ = false;
    int lastLine_ = -1;
    void Start(HWND source, MarkdownLocation top, const EditorSettings& settings, const std::filesystem::path& directory);
    void Display(MarkdownPage page, MarkdownLocation top);
    bool NeedsWindow(std::size_t byte) const;
    LRESULT Rich(UINT message, WPARAM w = 0, LPARAM l = 0) const;
};
