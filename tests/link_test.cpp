#include "text_link.h"
#include "markdown_render.h"
#include <iostream>

#define CHECK(test) do { if (!(test)) { std::cerr << "Line " << __LINE__ << ": " #test "\n"; return 1; } } while (0)
int main() {
    CHECK(LinkAt(L"点击：https://example.org/a_(b)。", 10) == L"https://example.org/a_(b)");
    CHECK(LinkAt(L"(https://example.org/a_(b)).", 6) == L"https://example.org/a_(b)");
    CHECK(LinkAt(L"<a href=\"https://site.org/\">", 13) == L"https://site.org/");
    CHECK(LinkAt(L"[示例](https://site.org/test(x) \"title\")", 1) == L"https://site.org/test(x)");
    CHECK(LinkAt(L"[说明](<docs/中文 a.md>)", 9) == L"docs/中文 a.md");
    CHECK(LinkAt(L"abc www.site.org", 1).empty() && LinkAt(L"www.site.org,", 12).empty());
    CHECK(LinkAt(L"mail: contact@example.org.", 9) == L"contact@example.org");
    constexpr std::wstring_view sample = L"[示例](https://a.co) <https://b.co>，c@d.org。";
    const auto ranges = LinkRanges(sample);
    CHECK(ranges.size() == 4 && ranges[0].first == 1 && ranges[0].end == 3);
    for (const auto& range : ranges) {
        CHECK(LinkAt(sample, range.end).empty());
        CHECK(LinkAt(sample, range.first) == range.target);
        CHECK(LinkAt(sample, range.end - 1) == range.target);
    }
    CHECK(LinkRanges(L"孤立](  普通文字").empty());
    const auto site = ResolveLink(L"WWW.Example.org", {});
    CHECK(site && site->destination == L"https://WWW.Example.org");
    const auto email = ResolveLink(L"contact@example.org", {});
    CHECK(email && email->kind == LinkKind::external && email->destination == L"mailto:contact@example.org");
    const auto file = ResolveLink(L"../doc/a%20b.md", L"C:\\code\\src");
    CHECK(file && file->kind == LinkKind::file && file->destination == L"C:\\code\\doc\\a b.md");
    const auto absolute = ResolveLink(L"file:///C:/editor/demo.exe", {});
    CHECK(absolute && absolute->kind == LinkKind::file && absolute->destination == L"C:\\editor\\demo.exe");
    for (auto unsafe : {L"javascript:alert(1)", L"data:text/html,abc", L"file://server/f",
                        L"//server/a", L"\\\\server\\a", L"file:///C:/path%00.exe",
                        L"cmd:bad", L"HTTPS://", L"mailto:a@b.com%0d%0aBcc:other", L"https://ok\narg"})
        CHECK(!ResolveLink(unsafe, L"C:\\code"));
    const auto ref = RenderMarkdown("**[Test][1]**\n\n[1]: https://a.com/?x=1&amp;y=2", {L"Arial", L"Consolas"});
    CHECK(ref.Link(2) == "https://a.com/?x=1&y=2" && ref.Link(4).empty());
    CHECK(ref.rtf.find("https://") == ref.rtf.npos);
    const auto unsafe = RenderMarkdown("[text](javascript:alert%281%29)", {L"Arial", L"Consolas"});
    CHECK(unsafe.links.empty() && unsafe.rtf.find("\\ul\\cf1") == unsafe.rtf.npos);
    CHECK(ref.rtf.find("\\ul\\cf1") != ref.rtf.npos);
    return 0;
}
