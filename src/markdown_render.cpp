#include "markdown_render.h"
#include "utf8_unit.h"

#include <algorithm>
#include <charconv>
#include <stdexcept>
#include <md4c.h>
extern "C" {
#include <entity.h>
}

namespace {
template<auto from, auto to>
std::uint32_t Map(const std::vector<MarkdownAnchor>& anchors, std::uint32_t pos) {
    if (anchors.empty() || !pos)
        return 0;
    auto next = std::upper_bound(anchors.begin(), anchors.end(), pos,
        [](auto value, const auto& anchor) { return value < anchor.*from; });
    if (next == anchors.begin())
        return 0;
    const auto& before = *std::prev(next);
    if (next == anchors.end())
        return before.*to;
    const auto distance = static_cast<std::uint64_t>(pos - before.*from) * ((*next).*to - before.*to);
    return before.*to + static_cast<std::uint32_t>(distance / ((*next).*from - before.*from));
}

class Renderer {
    std::string_view source_;
    const MarkdownStyle& style_;
    std::stop_token stop_;
    MarkdownPage page_;
    std::string& out_ = page_.rtf;
    struct List { bool ordered; unsigned number; };
    std::vector<List> lists_;
    unsigned quotes_ = 0, cells_ = 0, depth_ = 0;
    bool paragraph_ = false, marker_ = false, code_ = false, codeBreak_ = false;
    std::uint32_t position_ = 0, linePosition_ = 0;
    std::size_t scanned_ = 0, line_ = 0;

    void Number(int value) {
        char buffer[16];
        out_.append(buffer, std::to_chars(buffer, buffer + sizeof(buffer), value).ptr);
    }

    // Only fixed control words enter the stream. User text and font names
    // cannot introduce RTF groups, fields, objects or external references.
    void Unit(unsigned c) {
        if (c == '\t') {
            out_ += "\\tab ";
        } else if (c >= 32 && c < 127) {
            if (c == '{' || c == '}' || c == '\\')
                out_ += '\\';
            out_ += static_cast<char>(c);
        } else {
            out_ += "\\u";
            Number(static_cast<std::int16_t>(c));
            out_ += '?';
        }
    }

    void Font(std::wstring_view name) {
        for (auto ch : name.substr(0, 31))
            if (ch >= 32 && ch != ';')
                Unit(ch);
    }

    void Scalar(unsigned c) {
        if (c < 32 && c != '\t')
            c = 0xfffd;
        if (c > 0x10ffff || (0xd800 <= c && c <= 0xdfff))
            c = 0xfffd;
        if (c > 0xffff) {
            c -= 0x10000;
            Unit(0xd800 + (c >> 10));
            c = 0xdc00 + (c & 1023);
            ++position_;
        }
        Unit(c);
        ++position_;
    }

    void Anchor(std::size_t byte, std::uint32_t character) {
        if (page_.anchors.empty() || (byte > page_.anchors.back().byte && character >= page_.anchors.back().character))
            page_.anchors.push_back({static_cast<std::uint32_t>(byte), character});
    }

    void NewLine(bool paragraph) {
        out_ += paragraph ? "\\par " : "\\line ";
        linePosition_ = ++position_;
    }

    void Paragraph(int spacing = 90) {
        if (paragraph_)
            NewLine(true);
        paragraph_ = true;
        marker_ = false;
        out_ += "\\pard\\plain\\f0\\fs";
        Number(style_.halfPoints);
        out_ += "\\sa";
        Number(spacing);
        if (quotes_ || !lists_.empty()) {
            out_ += "\\li";
            Number(240 * static_cast<int>(std::min<std::size_t>(lists_.size() + quotes_, 12)));
        }
        if (quotes_)
            out_ += "\\brdrl\\brdrs\\brdrw24\\brdrcf1\\brsp80\\cf3";
        out_ += ' ';
    }

    void Enter(MD_BLOCKTYPE type, void* detail) {
        switch (type) {
        case MD_BLOCK_QUOTE: ++quotes_; break;
        case MD_BLOCK_UL: lists_.push_back({false, 0}); break;
        case MD_BLOCK_OL: lists_.push_back({true, static_cast<MD_BLOCK_OL_DETAIL*>(detail)->start}); break;
        case MD_BLOCK_LI: {
            Paragraph(40);
            out_ += "\\fi-200 ";
            const auto item = static_cast<MD_BLOCK_LI_DETAIL*>(detail);
            if (item->is_task) {
                Scalar(item->task_mark == ' ' ? 0x2610 : 0x2611);
            } else if (lists_.back().ordered) {
                for (char c : std::to_string(lists_.back().number++))
                    Scalar(c);
                Scalar('.');
            } else {
                Scalar(0x2022);
            }
            Scalar(' ');
            marker_ = true;
            break;
        }
        case MD_BLOCK_P:
            if (!marker_)
                Paragraph();
            marker_ = false;
            break;
        case MD_BLOCK_H: {
            Paragraph(120);
            constexpr int scale[]{180, 150, 130, 115, 105, 100};
            const auto level = static_cast<MD_BLOCK_H_DETAIL*>(detail)->level;
            out_ += "\\sb120\\b\\cf1\\fs";
            Number(style_.halfPoints * scale[level - 1] / 100);
            out_ += ' ';
            break;
        }
        case MD_BLOCK_HR:
            Paragraph();
            out_ += "\\cf3 ";
            for (int i = 0; i < 24; ++i)
                Scalar(0x2500);
            break;
        case MD_BLOCK_CODE:
            Paragraph(120);
            out_ += "\\f1\\highlight4 ";
            code_ = true;
            break;
        case MD_BLOCK_TR:
            Paragraph(45);
            out_ += "\\tx2000\\tx4000\\tx6000\\tx8000 ";
            cells_ = 0;
            break;
        case MD_BLOCK_TH: case MD_BLOCK_TD:
            if (cells_++)
                Scalar('\t');
            if (type == MD_BLOCK_TH)
                out_ += "\\b\\cf1 ";
            break;
        default: break;
        }
    }

    void Leave(MD_BLOCKTYPE type) {
        switch (type) {
        case MD_BLOCK_QUOTE: --quotes_; break;
        case MD_BLOCK_UL: case MD_BLOCK_OL: lists_.pop_back(); break;
        case MD_BLOCK_LI: marker_ = false; break;
        case MD_BLOCK_CODE: code_ = codeBreak_ = false; break;
        default: break;
        }
    }

    void Span(MD_SPANTYPE type) {
        out_ += '{';
        switch (type) {
        case MD_SPAN_EM: out_ += "\\i "; break;
        case MD_SPAN_STRONG: out_ += "\\b "; break;
        case MD_SPAN_DEL: out_ += "\\strike "; break;
        case MD_SPAN_CODE: out_ += "\\f1\\highlight4\\cf2 "; break;
        case MD_SPAN_A: out_ += "\\ul\\cf1 "; break;
        case MD_SPAN_IMG: out_ += "\\i\\cf3 "; Scalar('['); break;
        default: break;
        }
    }

    bool Entity(std::string_view text) {
        if (text.starts_with("&#")) {
            text.remove_prefix(2);
            text.remove_suffix(1);
            const bool hex = text.starts_with('x') || text.starts_with('X');
            if (hex)
                text.remove_prefix(1);
            unsigned value = 0;
            const auto result = std::from_chars(text.data(), text.data() + text.size(), value, hex ? 16 : 10);
            Scalar(result.ec == std::errc{} ? value : 0xfffd);
            return true;
        }
        if (const auto entry = entity_lookup(text.data(), text.size())) {
            Scalar(entry->codepoints[0]);
            if (entry->codepoints[1])
                Scalar(entry->codepoints[1]);
            return true;
        }
        return false;
    }

    void Text(MD_TEXTTYPE type, std::string_view text) {
        if (type == MD_TEXT_SOFTBR || type == MD_TEXT_BR) {
            if (type == MD_TEXT_BR)
                NewLine(false);
            else {
                Scalar(' ');
                linePosition_ = position_;
            }
            return;
        }
        if (codeBreak_) {
            NewLine(false);
            codeBreak_ = false;
        }
        // MD4C borrows most text from the input, but supplies synthetic
        // whitespace separately. Never subtract pointers to unrelated arrays.
        const auto offset = reinterpret_cast<std::uintptr_t>(text.data()) -
                            reinterpret_cast<std::uintptr_t>(source_.data());
        const bool original = offset < source_.size() && text.size() <= source_.size() - offset;
        if (original) {
            while (scanned_ < offset) {
                const auto c = source_[scanned_++];
                if (c == '\n' || c == '\r')
                    line_ = scanned_;
            }
            Anchor(line_, linePosition_);
        }
        if (type == MD_TEXT_ENTITY && Entity(text))
            return;
        for (std::size_t i = 0; i < text.size();) {
            if (original && offset + i >= page_.anchors.back().byte + 256)
                Anchor(offset + i, position_);
            const auto size = Utf8Unit(text, i);
            unsigned value = static_cast<unsigned char>(text[i]);
            if (size > 1) {
                value &= 0x7f >> size;
                for (std::size_t j = 1; j < size; ++j)
                    value = (value << 6) | (text[i + j] & 0x3f);
            } else if (value >= 128) {
                value = 0xfffd;
            }
            if (value == '\n' && code_) {
                if (i + 1 == text.size())
                    codeBreak_ = true;
                else
                    NewLine(false);
            } else {
                Scalar(value);
            }
            i += size;
        }
    }

    template<typename Action>
    static int Callback(void* user, Action action) noexcept {
        auto& r = *static_cast<Renderer*>(user);
        if (r.stop_.stop_requested())
            return 1;
        try {
            action(r);
            return r.depth_ > 128 || r.out_.size() > 4 * 1024 * 1024;
        } catch (...) {
            return 1;
        }
    }

public:
    Renderer(std::string_view source, const MarkdownStyle& style, std::stop_token stop)
        : source_(source), style_(style), stop_(stop) {}

    MarkdownPage Render() {
        out_.reserve(source_.size() + 512);
        out_ = R"({\rtf1\ansi\ansicpg1252\deff0\uc1{\fonttbl{\f0\fnil )";
        Font(style_.bodyFont);
        out_ += R"(;}{\f1\fmodern )";
        Font(style_.codeFont);
        out_ += style_.highContrast ? ";}}{\\colortbl;;;;;}" :
            R"(;}}{\colortbl;\red28\green77\blue143;\red149\green44\blue68;\red84\green99\blue116;\red236\green241\blue246;})";
        Anchor(0, 0);
        MD_PARSER parser{};
        parser.flags = MD_FLAG_NOHTML | MD_FLAG_TABLES | MD_FLAG_STRIKETHROUGH |
                       MD_FLAG_TASKLISTS | MD_FLAG_PERMISSIVEAUTOLINKS;
        parser.enter_block = [](auto type, void* detail, void* user) {
            return Callback(user, [&](Renderer& r) { ++r.depth_; r.Enter(type, detail); });
        };
        parser.leave_block = [](auto type, void*, void* user) {
            return Callback(user, [&](Renderer& r) { r.Leave(type); --r.depth_; });
        };
        parser.enter_span = [](auto type, void*, void* user) {
            return Callback(user, [&](Renderer& r) { ++r.depth_; r.Span(type); });
        };
        parser.leave_span = [](auto type, void*, void* user) {
            return Callback(user, [&](Renderer& r) {
                if (type == MD_SPAN_IMG)
                    r.Scalar(']');
                r.out_ += '}';
                --r.depth_;
            });
        };
        parser.text = [](auto type, const char* text, MD_SIZE size, void* user) {
            return Callback(user, [&](Renderer& r) { r.Text(type, {text, size}); });
        };
        if (md_parse(source_.data(), static_cast<MD_SIZE>(source_.size()), &parser, this) != 0)
            return {};
        Anchor(source_.size(), position_);
        out_ += '}';
        return std::move(page_);
    }
};
}

std::uint32_t MarkdownPage::Character(std::uint32_t byte) const {
    return Map<&MarkdownAnchor::byte, &MarkdownAnchor::character>(anchors, byte);
}

std::uint32_t MarkdownPage::Byte(std::uint32_t character) const {
    return Map<&MarkdownAnchor::character, &MarkdownAnchor::byte>(anchors, character);
}

MarkdownPage RenderMarkdown(std::string_view source, const MarkdownStyle& style, std::stop_token stop) {
    return Renderer(source, style, stop).Render();
}
