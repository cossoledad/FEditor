#include "markdown_fences.h"
#include "Scintilla.h"

#include <algorithm>
#include <chrono>
#include <stdexcept>

void MarkdownFence::Scan(std::string_view bytes) {
    // Marker-free ranges cannot change the active fence. Only the last
    // line's partial indentation matters for the next checkpoint.
    if ((phase_ == Phase::indent || phase_ == Phase::skip) &&
        bytes.find('`') == bytes.npos && bytes.find('~') == bytes.npos) {
        const auto end = bytes.find_last_of("\r\n");
        if (end != bytes.npos) {
            phase_ = Phase::indent;
            indent_ = 0;
            count_ = 0;
            token_.clear();
            bytes.remove_prefix(end + 1);
        }
        if (phase_ == Phase::skip)
            return;
        if (indent_ + bytes.size() > 3 || bytes.find_first_not_of(' ') != bytes.npos)
            phase_ = Phase::skip;
        else
            indent_ += static_cast<unsigned>(bytes.size());
        return;
    }
    for (const char c : bytes) {
        if (c == '\r' || c == '\n') {
            if (phase_ != Phase::skip && count_ >= 3) {
                if (!active_) {
                    active_ = marker_;
                    width_ = count_;
                    language_ = token_;
                    openingIndent_ = indent_;
                } else if (marker_ == active_ && count_ >= width_) {
                    active_ = 0;
                }
            }
            indent_ = 0;
            count_ = 0;
            token_.clear();
            phase_ = Phase::indent;
            continue;
        }
        if (phase_ == Phase::skip)
            continue;
        if (phase_ == Phase::indent) {
            if (c == ' ' && ++indent_ <= 3)
                continue;
            if (c != '~' && c != '`') {
                phase_ = Phase::skip;
                continue;
            }
            marker_ = c;
            phase_ = Phase::marker;
        }
        if (phase_ == Phase::marker) {
            if (marker_ == c) {
                ++count_;
                continue;
            }
            phase_ = Phase::space;
        }
        if (c == ' ' || c == '\t') {
            if (phase_ == Phase::language)
                phase_ = Phase::rest;
        } else if (active_ || (marker_ == '`' && c == '`')) {
            // A closing fence accepts only whitespace after its marker.
            phase_ = Phase::skip;
        } else if (phase_ != Phase::rest) {
            phase_ = Phase::language;
            if (token_.size() < 48 && static_cast<unsigned char>(c) < 128)
                token_.push_back(c);
        }
    }
}

std::string MarkdownFence::Prefix() const {
    if (!active_)
        return {};
    // Recreate the opening line for MD4C. Never let a cut through a long
    // source line turn inline backticks into a closing marker.
    auto prefix = std::string(openingIndent_, ' ') + std::string(std::min<std::size_t>(width_, 8192), active_) +
                  " " + language_ + "\n";
    if (phase_ != Phase::indent || indent_)
        prefix += "    ";
    return prefix;
}

void MarkdownFences::Invalidate(std::size_t changedByte) {
    if (changedByte / stride < checkpoints_.size())
        checkpoints_.resize(changedByte / stride);
}

bool MarkdownFences::PrefixAt(HWND source, std::size_t byte, std::string& prefix) {
    if (!byte)
        return true;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(3);
    const auto count = std::min(byte / stride, checkpoints_.size());
    auto state = count ? checkpoints_[count - 1] : MarkdownFence{};
    std::string buffer(std::min(stride, byte - count * stride) + 1, '\0');
    for (auto pos = count * stride; pos < byte;) {
        const auto size = std::min(stride, byte - pos);
        Sci_TextRangeFull range{{static_cast<Sci_Position>(pos), static_cast<Sci_Position>(pos + size)}, buffer.data()};
        if (SendMessageW(source, SCI_GETTEXTRANGEFULL, 0, reinterpret_cast<LPARAM>(&range)) !=
                static_cast<LRESULT>(size))
            throw std::runtime_error("Missing Markdown range");
        state.Scan({buffer.data(), size});
        pos += size;
        if (size == stride)
            checkpoints_.push_back(state);
        if (pos < byte && std::chrono::steady_clock::now() >= deadline)
            return false;
    }
    prefix = state.Prefix();
    return true;
}
