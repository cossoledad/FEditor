#include "markdown_render.h"
#include "localization.h"
#include "text_io.h"
#include "text_link.h"
#include "utf8_unit.h"
#include "markdown_image.h"
#include "syntax.h"
#include "editor_fonts.h"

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

}

Language MarkdownCodeLanguage(std::string_view language) {
    if (language.empty() || language.size() > 32)
        return Language::plain;
    std::string token(language);
    for (auto& ch : token) {
        if (ch >= 'A' && ch <= 'Z')
            ch += 'a' - 'A';
        if (!(ch >= 'a' && ch <= 'z') && !(ch >= '0' && ch <= '9') && ch != '+' && ch != '#')
            return Language::plain;
    }
    if (token == "c++") return Language::cpp;
    if (token == "python" || token == "python3") return Language::python;
    if (token == "typescript") return Language::typeScript;
    if (token == "rust") return Language::rust;
    if (token == "csharp" || token == "c#") return Language::cSharp;
    if (token == "javascript") return Language::javascript;
    if (token == "powershell" || token == "pwsh") return Language::powerShell;
    if (token == "shell" || token == "zsh") return Language::bash;
    return DetectLanguage("code." + token);
}

namespace {
class Renderer {
    std::string_view source_;
    const MarkdownStyle& style_;
    std::stop_token stop_;
    MarkdownPage page_;
    std::string& out_ = page_.rtf;
    struct List { bool ordered; unsigned number; };
    std::vector<List> lists_;
    unsigned quotes_ = 0, cells_ = 0, depth_ = 0, imageDepth_ = 0;
    unsigned columns_ = 0, rows_ = 0, row_ = 0, cellWidth_ = 0;
    std::vector<std::uint32_t> boundaries_;
    std::vector<unsigned> weights_;
    bool firstHeading_ = true;
    bool lastCjk_ = false, softBreak_ = false;
    std::size_t linkBytes_ = 0;
    unsigned linkDepth_ = 0;
    MarkdownImages images_;
    Language codeLanguage_ = Language::plain;
    diagrams::Kind kind_ = diagrams::Kind::none;
    bool syntheticFence_ = false;
    unsigned diagramCount_ = 0;
    struct Fragment { std::uint32_t start, offset; };
    std::string codeText_;
    std::vector<Fragment> fragments_;
    std::vector<COLORREF> palette_{
        RGB(0,102,204), RGB(36,41,47), RGB(87,96,106), RGB(240,243,247), RGB(29,35,42),
        RGB(207,216,225), RGB(71,84,98), RGB(148,166,184), RGB(225,231,237), RGB(65,133,192),
        RGB(226,237,248), RGB(246,248,250), RGB(24,58,91), RGB(152,49,64)};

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
        lastCjk_ = IsCjkEditorCharacter(c);
        if (columns_)
            cellWidth_ += IsCjkEditorCharacter(c) ? 2 : 1;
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
        if (style_.pageHeightTwips)
            return;
        if (page_.anchors.empty() || (byte > page_.anchors.back().byte && character >= page_.anchors.back().character))
            page_.anchors.push_back({static_cast<std::uint32_t>(byte), character});
    }

    void NewLine(bool paragraph) {
        softBreak_ = lastCjk_ = false;
        out_ += paragraph ? "\\par " : "\\line ";
        linePosition_ = ++position_;
    }

    void CodeText(std::string_view text, std::size_t offset) {
        // Lex the block as a unit so comments and strings can span lines.
        fragments_.push_back({static_cast<std::uint32_t>(codeText_.size()),
            offset < source_.size() ? static_cast<std::uint32_t>(offset) : UINT32_MAX});
        codeText_ += text;
    }

    bool InsertDiagram() {
        using namespace diagrams;
        if (kind_ == Kind::none || fragments_.empty() || codeText_.empty())
            return false;
        const auto offset = fragments_.front().offset;
        if (offset < source_.size())
            Anchor(offset, position_);
        const auto matches = [&](const diagrams::Diagram& item) {
            return item.kind == kind_ && item.source == codeText_;
        };
        Status state = Status::limited;
        // Never render a fragment cut off by the large-document window.
        const auto last = std::find_if(fragments_.rbegin(), fragments_.rend(),
            [](auto f) { return f.offset != UINT32_MAX; });
        const auto tail = last == fragments_.rend() ? source_.npos : source_.find_first_of("\r\n", last->offset);
        const bool clipped = style_.clippedEnd && (tail == source_.npos ||
            source_.find_first_of("~`", tail) == source_.npos);
        Image png;
        if (!clipped && ++diagramCount_ <= 12 && Allowed(kind_, codeText_)) {
            if (!Installed(kind_)) {
                state = Status::missing;
            } else {
                auto& batch = page_.diagrams;
                auto found = std::ranges::find_if(batch, matches);
                if (found == batch.end()) {
                    diagrams::Diagram request{kind_, codeText_};
                    if (style_.cache) {
                        const auto old = std::ranges::find_if(*style_.cache, matches);
                        if (old != style_.cache->end())
                            request = *old;
                    }
                    found = batch.insert(batch.end(), std::move(request));
                }
                const auto& item = *found;
                state = item.status;
                png = item.png;
            }
        }
        page_.widthDependent = true;
        if (state == Status::ready && png) {
            const auto begin = out_.size();
            out_ += "\\qc ";
            if (images_.AppendPng(out_, *png, style_.widthTwips - 300, style_.dpi, style_.halfPoints * 17)) {
                ++position_;
                return true;
            }
            out_.resize(begin);
            state = Status::limited;
        }
        page_.fallback = true;
        auto message = state == Status::missing ? Tr(L"Install in Help → Components") :
                       state == Status::pending ? Tr(L"Rendering diagram…") :
                       state == Status::unavailable ? Tr(L"WebView2 unavailable") :
                       state == Status::limited ? Tr(L"Diagram limit reached") : Tr(L"Diagram unavailable");
        out_ += "{\\cf3\\f0 ";
        const auto title = kind_ == Kind::mermaid ? L"Mermaid" : kind_ == Kind::dot ? L"Graphviz" : L"PlantUML";
        for (auto c : std::wstring(title) + L" · " + message)
            Scalar(c);
        out_ += '}';
        NewLine(false);
        return false;
    }

    void FinishCode() {
        const bool image = InsertDiagram();
        const auto styles = HighlightSnippet(codeLanguage_, codeText_);
        auto color = CLR_INVALID;
        for (std::size_t n = 0; !image && n < fragments_.size(); ++n) {
            if (stop_.stop_requested())
                return;
            const auto [start, offset] = fragments_[n];
            const auto end = n + 1 == fragments_.size() ? codeText_.size() : fragments_[n + 1].start;
            for (std::size_t i = start; i < end;) {
                auto next = end;
                if (!styles.bytes.empty()) {
                    const auto style = static_cast<unsigned char>(styles.bytes[i]);
                    next = i + 1;
                    while (next < end && styles.bytes[next] == styles.bytes[i])
                        ++next;
                    const auto value = styles.palette[style];
                    if (value != color) {
                        color = value;
                        out_ += "\\cf";
                        if (color == CLR_INVALID) {
                            Number(2);
                        } else {
                            const auto found = std::ranges::find(palette_, color);
                            Number(static_cast<int>(found - palette_.begin()) + 1);
                            if (found == palette_.end())
                                palette_.push_back(color);
                        }
                        out_ += ' ';
                    }
                }
                Emit(MD_TEXT_CODE, std::string_view(codeText_).substr(i, next - i), offset + i - start);
                i = next;
            }
        }
        fragments_.clear();
        codeText_.clear();
        code_ = codeBreak_ = false;
    }

    void TableRow() {
        if (paragraph_)
            NewLine(true);
        paragraph_ = false;
        cells_ = 0;
        ++row_;
        out_ += "\\trowd\\trgaph75\\trleft0";
        if (style_.pageHeightTwips)
            out_ += row_ == 1 ? "\\trkeep\\trhdr" : "\\trkeep";
        for (unsigned cell = 1; cell <= columns_; ++cell) {
            if (row_ == 1)
                out_ += "\\clbrdrt\\brdrs\\brdrw23\\brdrcf7";
            if (row_ == rows_)
                out_ += "\\clbrdrb\\brdrs\\brdrw23\\brdrcf7";
            else if (row_ == 1)
                out_ += "\\clbrdrb\\brdrs\\brdrw15\\brdrcf8";
            else
                out_ += "\\clbrdrb\\brdrs\\brdrw10\\brdrcf9";
            if (!style_.highContrast) {
                if (row_ == 1)
                    out_ += "\\clcbpat11";
                else if (row_ % 2)
                    out_ += "\\clcbpat12";
            }
            out_ += "\\cellx";
            boundaries_.push_back(static_cast<std::uint32_t>(out_.size()));
            out_ += "0000000";
        }
        // Rich Edit wraps each row in U+FFF9 CR ... U+FFFB CR.
        position_ += 2;
        linePosition_ = position_;
    }

    void FinishTable() {
        // A single pass over the cells determines their relative widths.
        // Patch fixed-size twip fields in place, without retaining row text.
        unsigned sum = 0;
        for (const auto weight : weights_)
            sum += weight;
        unsigned cumulative = 0;
        for (unsigned column = 0; column < columns_; ++column) {
            cumulative += weights_[column];
            const auto right = MulDiv(style_.widthTwips, cumulative, sum);
            const auto digits = std::to_string(right);
            for (auto i = column; i < boundaries_.size(); i += columns_)
                out_.replace(boundaries_[i] + 7 - digits.size(), digits.size(), digits);
        }
        boundaries_.clear();
        columns_ = 0;
        out_ += "\\pard\\plain ";
    }

    void Paragraph(int spacing = 120) {
        if (paragraph_)
            NewLine(true);
        paragraph_ = true;
        marker_ = false;
        out_ += "\\pard\\plain\\f0\\cf2\\sl330\\slmult1\\fs";
        Number(style_.halfPoints);
        out_ += "\\sa";
        Number(spacing);
        if (quotes_ || !lists_.empty()) {
            out_ += "\\li";
            Number(300 * static_cast<int>(std::min<std::size_t>(lists_.size() + quotes_, 10)));
        }
        if (quotes_)
            out_ += "\\brdrl\\brdrs\\brdrw45\\brdrcf10\\brsp125\\ri120\\cf7";
        out_ += ' ';
    }

    void Enter(MD_BLOCKTYPE type, void* detail) {
        switch (type) {
        case MD_BLOCK_QUOTE: ++quotes_; break;
        case MD_BLOCK_UL: lists_.push_back({false, 0}); break;
        case MD_BLOCK_OL: lists_.push_back({true, static_cast<MD_BLOCK_OL_DETAIL*>(detail)->start}); break;
        case MD_BLOCK_LI: {
            Paragraph(55);
            out_ += "\\fi-240 ";
            const auto item = static_cast<MD_BLOCK_LI_DETAIL*>(detail);
            if (item->is_task) {
                out_ += item->task_mark == ' ' ? "{\\cf3 " : "{\\cf1 ";
                Scalar(item->task_mark == ' ' ? 0x2610 : 0x2611);
                out_ += '}';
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
            constexpr int scale[]{160, 138, 119, 109, 100, 97};
            const auto level = static_cast<MD_BLOCK_H_DETAIL*>(detail)->level;
            const bool title = level == 1 && firstHeading_ && style_.firstPage && !quotes_ && lists_.empty();
            if (level == 1)
                firstHeading_ = false;
            out_ += title ? "\\qc\\sb100\\sa205" : "\\keepn\\sb210\\sa95";
            if (!title && level <= 2)
                out_ += "\\brdrb\\brdrs\\brdrw12\\brdrcf6\\brsp45";
            out_ += level == 6 ? "\\cf3" : level <= 2 ? "\\cf13" : "\\cf5";
            out_ += "\\sl290\\slmult1\\b\\fs";
            Number(style_.halfPoints * (title ? 185 : scale[level - 1]) / 100);
            out_ += ' ';
            break;
        }
        case MD_BLOCK_HR:
            // Rich Edit ignores paragraph borders on some Windows builds.
            // Underline em spaces so the rule survives there and stays centered.
            Paragraph(110);
            out_ += "\\qc\\cf8\\ul\\fs14 ";
            for (int i = 0; i < 16; ++i)
                Scalar(0x2003);
            break;
        case MD_BLOCK_CODE: {
            const auto& language = static_cast<MD_BLOCK_CODE_DETAIL*>(detail)->lang;
            kind_ = style_.enhanced && !style_.highContrast && !syntheticFence_ && language.size ?
                diagrams::Language({language.text, language.size}) : diagrams::Kind::none;
            syntheticFence_ = false;
            Paragraph(130);
            if (style_.pageHeightTwips)
                out_ += "\\keep";
            if (!style_.highContrast)
                out_ += "\\cbpat12";
            out_ += "\\box\\brdrs\\brdrw10\\brdrcf6\\brsp100\\ri140\\li";
            Number(140 + 300 * static_cast<int>(std::min<std::size_t>(lists_.size() + quotes_, 10)));
            out_ += "\\f1\\sl285\\slmult1\\fs";
            Number(style_.halfPoints * 90 / 100);
            out_ += ' ';
            codeLanguage_ = kind_ == diagrams::Kind::none ? MarkdownCodeLanguage({language.text, language.size}) : Language::plain;
            code_ = true;
            break;
        }
        case MD_BLOCK_TABLE: {
            const auto table = static_cast<MD_BLOCK_TABLE_DETAIL*>(detail);
            columns_ = table->col_count <= 63 ? table->col_count : 0;
            weights_.assign(columns_, 8);
            rows_ = table->head_row_count + table->body_row_count;
            row_ = 0;
            page_.widthDependent = true;
            break;
        }
        case MD_BLOCK_TR:
            if (columns_)
                TableRow();
            else {
                Paragraph();
                cells_ = 0;
            }
            break;
        case MD_BLOCK_TH: case MD_BLOCK_TD:
            if (columns_) {
                cellWidth_ = 0;
                out_ += "\\pard\\intbl\\plain\\cf2\\f0\\sb75\\sa75\\sl315\\slmult1\\fs";
                Number(style_.halfPoints * 91 / 100);
                const auto align = static_cast<MD_BLOCK_TD_DETAIL*>(detail)->align;
                out_ += align == MD_ALIGN_RIGHT ? "\\qr " : align == MD_ALIGN_CENTER ? "\\qc " : "\\ql ";
            } else if (cells_++) {
                Scalar('\t');
            }
            if (type == MD_BLOCK_TH)
                out_ += "\\b\\cf13 ";
            break;
        default: break;
        }
    }

    void Leave(MD_BLOCKTYPE type) {
        switch (type) {
        case MD_BLOCK_QUOTE: --quotes_; break;
        case MD_BLOCK_UL: case MD_BLOCK_OL: lists_.pop_back(); break;
        case MD_BLOCK_LI: marker_ = false; break;
        case MD_BLOCK_CODE: FinishCode(); break;
        case MD_BLOCK_TH: case MD_BLOCK_TD:
            if (columns_) {
                if (cells_ < columns_) {
                    weights_[cells_] = std::max(weights_[cells_], std::min(cellWidth_ + 2, 25u));
                    ++cells_;
                }
                out_ += "\\cell ";
                ++position_;
            }
            break;
        case MD_BLOCK_TR:
            if (columns_) {
                out_ += "\\row ";
                position_ += 2;
                linePosition_ = position_;
            }
            break;
        case MD_BLOCK_TABLE: FinishTable(); break;
        default: break;
        }
    }

    void Span(MD_SPANTYPE type, void* detail) {
        if (imageDepth_)
            return;
        if (softBreak_) {
            Scalar(' ');
            linePosition_ = position_;
            softBreak_ = false;
        }
        if (type == MD_SPAN_IMG) {
            const auto& url = static_cast<MD_SPAN_IMG_DETAIL*>(detail)->src;
            page_.widthDependent = true;
            const int minLineTwips = style_.halfPoints * 17; // 1.7 em, 10 twips per half point
            if (style_.pictures && url.size && images_.Append(out_, style_.directory, {url.text, url.size},
                    style_.widthTwips / static_cast<int>(std::max(1u, columns_)) - 180, style_.dpi, minLineTwips)) {
                if (columns_)
                    cellWidth_ = 25;
                imageDepth_ = depth_;
                ++position_;
                return;
            }
            page_.fallback = true;
        }
        out_ += '{';
        switch (type) {
        case MD_SPAN_EM: out_ += "\\i "; break;
        case MD_SPAN_STRONG: out_ += "\\b "; break;
        case MD_SPAN_DEL: out_ += "\\strike "; break;
        case MD_SPAN_CODE:
            out_ += "\\f1";
            if (!style_.highContrast)
                out_ += "\\highlight4";
            out_ += linkDepth_ ? "\\cf1 " : "\\cf14 ";
            break;
        case MD_SPAN_A: {
            const auto& url = static_cast<MD_SPAN_A_DETAIL*>(detail)->href;
            // Keep untrusted destinations out of RTF. Repeated references
            // to a long URL must not multiply memory without a bound.
            if (url.size && url.size <= 8192 && linkBytes_ + url.size <= 512 * 1024) {
                std::string target;
                for (unsigned n = 0; url.substr_offsets[n] < url.size; ++n) {
                    const auto start = url.substr_offsets[n];
                    const std::string_view part(url.text + start, url.substr_offsets[n+1] - start);
                    if (url.substr_types[n] == MD_TEXT_ENTITY && part == "&amp;")
                        target += '&';
                    else
                        target += part;
                }
                linkBytes_ += url.size;
                if (ResolveLink(ToWide(target), style_.directory)) {
                    linkDepth_ = depth_;
                    page_.links.push_back({position_, position_, std::move(target)});
                    out_ += "\\ul\\cf1 ";
                }
            }
            break;
        }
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

    void Emit(MD_TEXTTYPE type, std::string_view text, std::size_t offset) {
        if (type == MD_TEXT_SOFTBR || type == MD_TEXT_BR) {
            if (type == MD_TEXT_BR)
                NewLine(false);
            else {
                softBreak_ = true;
            }
            return;
        }
        if (softBreak_ && !text.empty()) {
            const auto n = Utf8Unit(text, 0);
            unsigned cp = static_cast<unsigned char>(text.front());
            if (n > 1) {
                cp &= 0x7f >> n;
                for (std::size_t j = 1; j < n; ++j)
                    cp = (cp << 6) | (text[j] & 0x3f);
            }
            if (!lastCjk_ || !IsCjkEditorCharacter(cp))
                Scalar(' ');
            linePosition_ = position_;
            softBreak_ = false;
        }
        if (codeBreak_) {
            NewLine(false);
            codeBreak_ = false;
        }
        const bool mapSource = !style_.pageHeightTwips && offset < source_.size() && text.size() <= source_.size() - offset;
        if (mapSource) {
            while (scanned_ < offset) {
                const auto c = source_[scanned_++];
                if (c == '\n' || c == '\r')
                    line_ = scanned_;
            }
            Anchor(line_, linePosition_);
        }
        if (type == MD_TEXT_ENTITY && Entity(text))
            return;
        bool song = false;
        for (std::size_t i = 0; i < text.size();) {
            if (mapSource && offset + i >= page_.anchors.back().byte + 256)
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
            if (song != IsCjkEditorCharacter(value)) {
                song = !song;
                out_ += song ? "{\\f2 " : "}";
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
        if (song)
            out_ += '}';
    }

    void Text(MD_TEXTTYPE type, std::string_view text) {
        if (imageDepth_)
            return;
        // Synthetic whitespace is not necessarily part of the input buffer.
        const auto offset = reinterpret_cast<std::uintptr_t>(text.data()) -
                            reinterpret_cast<std::uintptr_t>(source_.data());
        if (code_ && (kind_ != diagrams::Kind::none || codeLanguage_ != Language::plain) && !style_.highContrast)
            CodeText(text, offset);
        else
            Emit(type, text, offset);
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
        if (style_.pageHeightTwips)
            images_.maxHeight = MulDiv(style_.pageHeightTwips - 720, style_.dpi, 1440);
        syntheticFence_ = style_.prefix != 0;
        out_.reserve(source_.size() + 512);
        out_ = R"({\rtf1\ansi\ansicpg1252\deff0\uc1{\fonttbl{\f0\fnil )";
        Font(style_.bodyFont);
        out_ += R"(;}{\f1\fmodern )";
        Font(style_.codeFont);
        out_ += ";}{\\f2\\fswiss\\fcharset134 ";
        Font(style_.chineseFont);
        out_ += ";}}";
        const auto colorOffset = out_.size();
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
        parser.enter_span = [](auto type, void* detail, void* user) {
            return Callback(user, [&](Renderer& r) { ++r.depth_; r.Span(type, detail); });
        };
        parser.leave_span = [](auto type, void*, void* user) {
            return Callback(user, [&](Renderer& r) {
                if (r.imageDepth_) {
                    if (r.depth_ == r.imageDepth_)
                        r.imageDepth_ = 0;
                } else {
                    if (type == MD_SPAN_A && r.depth_ == r.linkDepth_) {
                        r.page_.links.back().end = r.position_;
                        r.linkDepth_ = 0;
                    }
                    if (type == MD_SPAN_IMG)
                        r.Scalar(']');
                    r.out_ += '}';
                }
                --r.depth_;
            });
        };
        parser.text = [](auto type, const char* text, MD_SIZE size, void* user) {
            return Callback(user, [&](Renderer& r) { r.Text(type, {text, size}); });
        };
        if (md_parse(source_.data(), static_cast<MD_SIZE>(source_.size()), &parser, this) != 0)
            return {};
        std::string colors = "{\\colortbl;";
        for (const auto color : palette_) {
            if (!style_.highContrast)
                colors += "\\red" + std::to_string(GetRValue(color)) + "\\green" +
                    std::to_string(GetGValue(color)) + "\\blue" + std::to_string(GetBValue(color));
            colors += ';';
        }
        colors += '}';
        // Commit final paragraph formatting even when a section ends in an OLE picture.
        if (style_.pageHeightTwips && paragraph_)
            NewLine(true);
        out_.insert(colorOffset, colors);
        Anchor(source_.size(), position_);
        out_ += '}';
        return std::move(page_);
    }
};
}

std::string_view MarkdownPage::Link(std::uint32_t character) const {
    const auto next = std::ranges::upper_bound(links, character, {}, &MarkdownLink::first);
    if (next != links.begin() && character < (next - 1)->end)
        return (next - 1)->target;
    return {};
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
