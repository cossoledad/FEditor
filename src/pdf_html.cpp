#include "pdf_html.h"
#include "syntax.h"
#include "markdown_image.h"
#include <md4c.h>
#include <algorithm>
#include <fstream>
#include <format>
#include <stdexcept>

namespace {
// Only generated tags, escaped text and local, checked image bytes reach the
// isolated host. Never pass through raw HTML, CSS, URLs or filesystem paths.
std::string Quoted(std::wstring_view text) {
    std::string value = "\"";
    for (const auto c : ToUtf8(text)) {
        if (c == '<' || c == '"' || c == '\\' || static_cast<unsigned char>(c) < 32)
            value += std::format("\\{:x} ", static_cast<unsigned char>(c));
        else
            value += c;
    }
    return value + '"';
}

void Template(std::ostream& out, std::wstring_view text) {
    while (true) {
        const auto token = text.find(L"{page}");
        out << Quoted(text.substr(0, token));
        if (token == text.npos)
            return;
        out << " counter(page) ";
        text.remove_prefix(token + 6);
    }
}

void Start(std::ostream& out, const MarkdownStyle& style, const PdfLayout& layout) {
    const auto body = Quoted(style.bodyFont) + "," + Quoted(style.chineseFont) + ",serif";
    const auto height = layout.height / 10.0 - layout.top - layout.bottom;
    out << "<!doctype html><meta charset=utf-8><style>@page{size:" << layout.width / 10.0 << "mm "
        << layout.height / 10.0 << "mm;margin:" << layout.top << "mm " << layout.right << "mm "
        << layout.bottom << "mm " << layout.left << "mm;";
    const auto margin = [&](const char* box, std::wstring_view text) {
        if (text.empty())
            return;
        out << '@' << box << "{font:9pt " << body << ";color:#57606a;white-space:nowrap;overflow:hidden;content:";
        Template(out, text);
        out << '}';
    };
    margin("top-left", layout.header);
    margin(layout.number == 1 ? "bottom-right" : "bottom-left", layout.footer);
    if (layout.number)
        margin(layout.number == 1 ? "bottom-left" : layout.number == 2 ? "bottom-center" : "bottom-right", L"{page}");
    out << "}body{margin:0;color:#24292f;font:" << style.halfPoints / 2.0 << "pt/1.55 " << body
        << ";overflow-wrap:anywhere;-webkit-print-color-adjust:exact}"
        << "code,pre{font-family:" << Quoted(style.codeFont) << ',' << Quoted(style.chineseFont) << ",monospace}"
        << "img{max-height:" << height - 5 << "mm}"
        << "@media screen{body{width:" << layout.width / 10.0 - layout.left - layout.right << "mm}}"
        << ":root{--print-height:" << height * 96 / 25.4 << "px}"
        << R"CSS(
h1,h2,h3,h4,h5,h6{color:#183a5b;line-height:1.28;break-after:avoid;margin:.8em 0 .4em}
h1{font-size:1.6em}h2{font-size:1.38em}h3{font-size:1.19em}h4{font-size:1.09em}
h1,h2{border-bottom:.6pt solid #cfd8e1;padding-bottom:.18em}
h1:first-of-type{text-align:center;border:0;margin:.25em 0 .75em}
p,ol,ul,blockquote,pre,table{margin:0 0 .65em}ol,ul{padding-left:1.45em}
li>p{margin-bottom:.2em}p,li{orphans:2;widows:2}
blockquote{border-left:2pt solid #4185c0;padding-left:.7em;color:#475462}
a{color:#0066cc;text-decoration:underline}code{color:#983140;background:#f0f3f7}
pre{white-space:pre-wrap;overflow-wrap:anywhere;tab-size:4;font-size:90%;line-height:1.35;
background:#f6f8fa;border:.6pt solid #cfd8e1;padding:.6em;box-decoration-break:clone;
break-inside:avoid;orphans:3;widows:3}
table{border-collapse:collapse;border-top:1.2pt solid #475462;border-bottom:1pt solid #475462;
font-size:91%;width:100%;break-inside:avoid}
thead{display:table-header-group;break-inside:avoid}tr{break-inside:avoid}
th,td{text-align:left;padding:.35em .5em;border-bottom:.5pt solid #e1e7ed}
th{background:#e2edf8;color:#183a5b;border-bottom:.8pt solid #94a6b8}
tbody tr:nth-child(even){background:#f6f8fa}
img{max-width:100%;height:auto;width:auto;object-fit:contain;break-inside:avoid;vertical-align:middle}
.diagram{display:block;margin:0 auto .7em;max-width:98%}
p:has(>img:only-child){break-inside:avoid}
.split{break-inside:auto}
</style><script src="/bridge.js"></script><body data-print>
)CSS";
}

struct Document {
    std::ostream& out;
    const MarkdownStyle& style;
    std::stop_token stop;
    bool fallback = false, code = false;
    std::string language, source;
    unsigned pixels = 32 * 1024 * 1024, images = 0, diagrams = 0, depth = 0, skip = 0;
    std::size_t bytes = 16 * 1024 * 1024;
    unsigned nodes = 0;

    void Text(std::string_view value) {
        while (!value.empty()) {
            const auto n = value.find_first_of("<>&");
            out << value.substr(0, n);
            if (n == value.npos) break;
            out << (value[n] == '<' ? "&lt;" : value[n] == '>' ? "&gt;" : "&amp;");
            value.remove_prefix(n + 1);
        }
    }

    void Code() {
        auto kind = style.enhanced ? diagrams::Language(language) : diagrams::Kind::none;
        if (kind != diagrams::Kind::none && diagrams < 128 && diagrams::Allowed(kind, source) && diagrams::Installed(kind)) {
            ++diagrams;
            out << "<pre data-diagram=" << (kind == diagrams::Kind::mermaid ? 'm' : kind == diagrams::Kind::dot ? 'd' : 'p') << '>';
            Text(source);
        } else {
            fallback |= kind != diagrams::Kind::none;
            out << "<pre>";
            const auto colors = HighlightSnippet(MarkdownCodeLanguage(language), source);
            if (colors.bytes.empty()) {
                Text(source);
            } else {
                for (std::size_t pos = 0; pos < source.size();) {
                    if (++nodes > 240000)
                        throw std::length_error("Too many code spans");
                    auto end = pos + 1;
                    while (end < source.size() && colors.bytes[end] == colors.bytes[pos])
                        ++end;
                    auto c = colors.palette[static_cast<unsigned char>(colors.bytes[pos])];
                    if (c == CLR_INVALID) c = RGB(36,41,47);
                    out << std::format("<span style=\"color:#{:02x}{:02x}{:02x}\">", GetRValue(c), GetGValue(c), GetBValue(c));
                    Text(std::string_view(source).substr(pos, end - pos));
                    out << "</span>";
                    pos = end;
                }
            }
        }
        out << "</pre>";
        code = false;
        source.clear();
    }

    void Block(MD_BLOCKTYPE type, void* detail, bool open) {
        const char* name = "";
        switch (type) {
        case MD_BLOCK_H:
            out << (open ? "<h" : "</h") << static_cast<MD_BLOCK_H_DETAIL*>(detail)->level << '>';
            return;
        case MD_BLOCK_P: name = "p"; break;
        case MD_BLOCK_QUOTE: name = "blockquote"; break;
        case MD_BLOCK_UL: name = "ul"; break;
        case MD_BLOCK_OL:
            if (open) {
                out << "<ol start=" << static_cast<MD_BLOCK_OL_DETAIL*>(detail)->start << '>';
                return;
            }
            name = "ol"; break;
        case MD_BLOCK_LI:
            if (open) {
                const auto item = static_cast<MD_BLOCK_LI_DETAIL*>(detail);
                if (item->is_task) {
                    out << "<li style=\"list-style:none\">" << (item->task_mark == ' ' ? "☐ " : "☑ ");
                    return;
                }
            }
            name = "li"; break;
        case MD_BLOCK_HR: if (open) out << "<hr>"; return;
        case MD_BLOCK_CODE:
            if (open) {
                const auto& lang = static_cast<MD_BLOCK_CODE_DETAIL*>(detail)->lang;
                language.assign(lang.size ? lang.text : "", lang.size);
                code = true;
            } else Code();
            return;
        case MD_BLOCK_TABLE: name = "table"; break;
        case MD_BLOCK_THEAD: name = "thead"; break;
        case MD_BLOCK_TBODY: name = "tbody"; break;
        case MD_BLOCK_TR: name = "tr"; break;
        case MD_BLOCK_TH: case MD_BLOCK_TD:
            name = type == MD_BLOCK_TH ? "th" : "td";
            if (open) {
                const auto align = static_cast<MD_BLOCK_TD_DETAIL*>(detail)->align;
                out << '<' << name << " style=\"text-align:" << (align == MD_ALIGN_RIGHT ? "right" :
                    align == MD_ALIGN_CENTER ? "center" : "left") << "\">";
                return;
            }
            break;
        default: return;
        }
        out << (open ? "<" : "</") << name << '>';
    }

    void Span(MD_SPANTYPE type, void* detail, bool open) {
        if (skip) {
            if (!open && skip == depth) skip = 0;
            return;
        }
        switch (type) {
        case MD_SPAN_EM: out << (open ? "<em>" : "</em>"); break;
        case MD_SPAN_STRONG: out << (open ? "<strong>" : "</strong>"); break;
        case MD_SPAN_CODE: out << (open ? "<code>" : "</code>"); break;
        case MD_SPAN_DEL: out << (open ? "<s>" : "</s>"); break;
        case MD_SPAN_A: out << (open ? "<a>" : "</a>"); break;
        case MD_SPAN_IMG:
            if (open) {
                const auto& url = static_cast<MD_SPAN_IMG_DETAIL*>(detail)->src;
                if (url.size && ++images <= 256) {
                    const auto uri = PdfImage(style.directory, {url.text, url.size}, pixels, bytes);
                    if (!uri.empty()) {
                        out << "<img src=\"" << uri << "\">";
                        skip = depth;
                        return;
                    }
                }
                fallback = true;
                out << "<i>[";
            } else out << "]</i>";
            break;
        default: break;
        }
    }

    static int Call(void* user, auto action) noexcept {
        auto& doc = *static_cast<Document*>(user);
        try {
            if (doc.stop.stop_requested() || ++doc.nodes > 240000)
                return 1;
            action(doc);
            return !doc.out || doc.depth > 128;
        } catch (...) { return 1; }
    }

    bool Append(std::string_view text) {
        MD_PARSER parser{};
        parser.flags = MD_FLAG_NOHTML | MD_FLAG_TABLES | MD_FLAG_STRIKETHROUGH |
                       MD_FLAG_TASKLISTS | MD_FLAG_PERMISSIVEAUTOLINKS;
        parser.enter_block = [](auto t, void* v, void* u) {
            return Call(u, [&](Document& d) { ++d.depth; d.Block(t, v, true); });
        };
        parser.leave_block = [](auto t, void* v, void* u) {
            return Call(u, [&](Document& d) { d.Block(t, v, false); --d.depth; });
        };
        parser.enter_span = [](auto t, void* v, void* u) {
            return Call(u, [&](Document& d) { ++d.depth; d.Span(t, v, true); });
        };
        parser.leave_span = [](auto t, void* v, void* u) {
            return Call(u, [&](Document& d) { d.Span(t, v, false); --d.depth; });
        };
        parser.text = [](auto type, const char* data, MD_SIZE size, void* user) {
            return Call(user, [&](Document& d) {
                if (d.skip) return;
                if (d.code) d.source.append(data, size);
                else if (type == MD_TEXT_BR) d.out << "<br>";
                else if (type == MD_TEXT_SOFTBR) d.out << '\n';
                else if (type == MD_TEXT_ENTITY) d.out.write(data, size);
                else d.Text({data, size});
            });
        };
        return md_parse(text.data(), static_cast<MD_SIZE>(text.size()), &parser, this) == 0;
    }
};
}

PdfResult WritePagedPdf(const std::filesystem::path& destination, const TextSource& source,
                        const MarkdownStyle& style, const PdfLayout& layout, std::stop_token stop) {
    formatter::Scratch scratch;
    std::ofstream out(scratch.path / L"print.html", std::ios::binary);
    if (!out) return PdfResult::failed;
    Start(out, style, layout);
    Document doc{out, style, stop};
    const auto result = StreamMarkdownSections(source, stop, [&](std::string_view section) {
        if (!doc.Append(section) || out.tellp() > 32 * 1024 * 1024)
            return PdfResult::tooLarge;
        return PdfResult::written;
    });
    out << "</body>";
    out.close();
    if (stop.stop_requested()) return PdfResult::cancelled;
    if (!out) return PdfResult::failed;
    if (result != PdfResult::written) return result;
    diagrams::ReleaseIdle();
    const auto status = diagrams::PrintHtml(scratch, layout.width, layout.height, stop);
    if (stop.stop_requested()) return PdfResult::cancelled;
    if (status == diagrams::PrintStatus::unavailable) return PdfResult::runtime;
    if (status == diagrams::PrintStatus::failed ||
        !CopyFileW((scratch.path / L"output.pdf").c_str(), destination.c_str(), FALSE))
        return PdfResult::failed;
    return doc.fallback || status == diagrams::PrintStatus::fallback ? PdfResult::withFallback : PdfResult::written;
}
