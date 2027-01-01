#pragma once

#include <windows.h>
#include <string>
#include <string_view>
#include <vector>

// State may be checkpointed anywhere, including halfway through a fence.
class MarkdownFence {
public:
    void Scan(std::string_view bytes);
    std::string Prefix() const;
    std::string_view Language() const { return language_; }
    bool Active() const { return active_ != 0; }
private:
    enum class Phase { indent, marker, space, language, rest, skip } phase_ = Phase::indent;
    char active_ = 0, marker_ = 0;
    std::size_t width_ = 0, count_ = 0;
    std::string language_, token_;
    unsigned indent_ = 0, openingIndent_ = 0;
};

class MarkdownFences {
public:
    void Invalidate(std::size_t changedByte);
    // Return false to yield to the UI before continuing a long seek.
    bool PrefixAt(HWND source, std::size_t byte, std::string& prefix);
private:
    static constexpr std::size_t stride = 256 * 1024;
    std::vector<MarkdownFence> checkpoints_;
};
