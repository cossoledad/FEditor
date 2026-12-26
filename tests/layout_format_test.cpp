#include "document_format.h"
#include "scratch_text.h"
#include <iostream>
#include <stdexcept>

namespace {
using enum Language;

void Require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void Check(Language lang, std::string_view source, std::string_view expected, int indent = 2,
           std::string_view eol = "\n") {
    const auto result = FormatDocument(lang, {}, std::string(source), eol, {}, indent);
    if (!result.error.empty() || result.text != expected) {
        std::cerr << "Source:\n" << source << "\nExpected:\n" << expected << "\nActual:\n" << result.text << '\n';
        throw std::runtime_error("Unexpected format");
    }
    const auto again = FormatLayout(lang, expected, eol, {}, indent, true);
    if (!again.snapshot || !again.unchanged || again.snapshot->Text() != expected) {
        std::cerr << "Input:\n" << expected << "\nRepeated:\n" << (again.snapshot ? again.snapshot->Text() : "") << '\n';
        throw std::runtime_error("Formatting twice changed output");
    }
}

void Reject(Language lang, std::string_view text) {
    const auto bad = FormatDocument(lang, {}, std::string(text), "\n", {});
    Require(!bad.error.empty() && bad.text.empty() && !bad.snapshot, "Unsafe partial result");
}

void Markup() {
    Check(html, "<!DOCTYPE html><html><body><div><p>你好 <b>F</b>!</p><hr></div></body></html>",
          "<!DOCTYPE html>\n<html>\n  <body>\n    <div>\n      <p>你好 <b>F</b>!</p>\n      <hr>\n    </div>\n  </body>\n</html>");
    Check(html, "<ul>   <li>A</li> <li>B</li> </ul>\r\n",
          "<ul>\r\n    <li>A</li>\r\n    <li>B</li>\r\n</ul>\r\n", 4, "\r\n");
    Check(html, "<main><pre>  x\n <i>y</i>  </pre><script>if (a<b) f('>');</script></main>",
          "<main>\n  <pre>  x\n <i>y</i>  </pre>\n  <script>if (a<b) f('>');</script>\n</main>");
    const auto inlineHtml = "<p data-value='>'><a>A</a><a>B</a> <span> C </span><!-- x --> text</p>";
    Check(html, inlineHtml, inlineHtml);
    Check(html, "<div><textarea>  \n \n</textarea></div>", "<div><textarea>  \n \n</textarea></div>");
    Reject(html, "<main><section></main>");
    Reject(html, "<div><!-- broken</div>");
    Reject(html, "<script>x < b;");
}

void Styles() {
    Check(css, "a:hover{color:red;background:url(data:image/png;base64,ABC==)}",
          "a:hover {\n  color: red;\n  background: url(data:image/png;base64,ABC==)\n}");
    Check(css, "@media (width > 1px){.box[data-x=':']{content:\"a;}\";padding:calc(1em + 2px);}}",
          "@media (width > 1px) {\n  .box[data-x=':'] {\n    content: \"a;}\";\n    padding: calc(1em + 2px);\n  }\n}");
    Check(css, "/* :{}; */.样式{--tag:   x ;color:var(--tag);}\n",
          "/* :{}; */\n.样式 {\n  --tag:   x ;\n  color: var(--tag);\n}\n");
    Check(css, ".a,.b:hover{--x:  value}", ".a, .b:hover {\n  --x:  value;\n}");
    Check(css, ":is(.a,.b),[title='x,y']{--map:{x:y;z:w};}", ":is(.a,.b), [title='x,y'] {\n  --map:{x:y;z:w};\n}");
    Reject(css, "a{b:url(bad;}");
    Reject(css, "a{b:'bad}");
}

void Queries() {
    Check(sql, "select a,b from t where id=2 and d between 1 and 9 order by d;",
          "select a, b\nfrom t\nwhere id = 2\n  and d between 1 and 9\norder by d;");
    Check(sql, "SELECT* FROM a LEFT JOIN b ON a.x=b.x WHERE a.id IN(SELECT id FROM z);",
          "SELECT *\nFROM a\nLEFT JOIN b\n  ON a.x = b.x\nWHERE a.id IN (\n  SELECT id\n  FROM z\n);");
    Check(sql, "SELECT 'it''s; FROM a',\"id\",[from],$tag$where; a=b$tag$ FROM t -- why?\nWHERE x<=>y;",
          "SELECT 'it''s; FROM a', \"id\", [from], $tag$where; a=b$tag$\nFROM t -- why?\nWHERE x <=> y;");
    Check(sql, "SELECT 1;SELECT a::int,fn(x,y) FROM t WHERE name='a  b';\r\n",
          "SELECT 1;\r\nSELECT a::int, fn(x, y)\r\nFROM t\r\nWHERE name = 'a  b';\r\n", 4, "\r\n");
    Check(sql, "CREATE TABLE t(a int,b varchar(10));", "CREATE TABLE t(\n  a int,\n  b varchar(10)\n);");
    Check(sql, "SELECT a #note FROM hidden\nFROM t", "SELECT a #note FROM hidden\nFROM t");
    Reject(sql, "select a from (");
    Reject(sql, "select 'bad");
    Reject(sql, "SELECT $$bad");
}

void Settings() {
    Check(yaml, "server:\n    host:     localhost\n    port:  88\nflags:  [a,b,c]\n",
          "server:\n  host: localhost\n  port: 88\nflags: [a, b, c]\n");
    Check(yaml, "items:\n    - name:    a\n      meta: {x:  1,y: 'a,b'}\n    - name: b",
          "items:\n  - name: a\n    meta: {x: 1, y: 'a,b'}\n  - name: b");
    Check(yaml, "v:  |-\n    #  x\n    a:   b  \n\nurl:  https://host/a:b#f",
          "v: |-\n    #  x\n    a:   b  \n\nurl: https://host/a:b#f");
    Check(yaml, "- |\n  a:    b\n- >\n  x:   y\n", "- |\n  a:    b\n- >\n  x:   y\n");
    Check(yaml, "foo:bar\n", "foo:bar\n");
    Check(yaml, "note: \"a,  b: c # x\" # test\nversion:  1:02",
          "note: \"a,  b: c # x\" # test\nversion: 1:02");
    Check(toml, "[app]\r\nname='A=B # x'\r\nlist=[1,2,3]\r\nobj={x=1,y=\"z\"} # ok",
          "[app]\r\nname = 'A=B # x'\r\nlist = [1, 2, 3]\r\nobj = {x = 1, y = \"z\"} # ok");
    Check(toml, "[[items]]\ns=\"\"\"a=b\nx=2,3\n\"\"\"\na=[\n1,\n2,\n]\n",
          "[[items]]\ns = \"\"\"a=b\nx=2,3\n\"\"\"\na = [\n  1,\n  2,\n]\n");
    Check(ini, "; note=a\r\n[main]\r\nx=hello=world ;a=b\r\nurl : http://a/?x=y\r\nempty=  \r\n",
          "; note=a\r\n[main]\r\nx = hello=world ;a=b\r\nurl: http://a/?x=y\r\nempty =\r\n");
    Check(ini, "args=one\\\ntwo=three\n", "args = one\\\ntwo=three\n");
    Check(ini, "key=first\n   part=two\nx=y", "key = first\n   part=two\nx = y");
    Check(yaml, "val:  !!str >-\n  a:   b\n", "val: !!str >-\n  a:   b\n");
    Check(toml, "value = [\n    1,  # pinned\n    2\n]", "value = [\n  1, # pinned\n  2\n]");
    Reject(toml, "key = [1,2");
    Reject(yaml, "key: \"unterminated");
}
}

int main() try {
    Require(GuessLanguage("<main><div></div></main>") == Language::html &&
            GuessLanguage("h1{color:red}") == Language::css && GuessLanguage("SELECT 1") == Language::sql &&
            GuessLanguage("key = \"a\"\nlist=[1,2]") == Language::toml &&
            GuessLanguage("port=42\nurl=https://example.org") == Language::ini &&
            GuessLanguage("name: test\nlist: [1,2]") == Language::yaml, "Detect pasted documents");
    Markup();
    Styles();
    Queries();
    Settings();
    std::stop_source stopped;
    stopped.request_stop();
    for (auto lang : {Language::html, Language::css, Language::sql, Language::yaml, Language::toml, Language::ini}) {
        Require(CanFormat(lang), "Missing menu support");
        Check(lang, "  \n", "  \n");
        const auto canceled = FormatDocument(lang, {}, "abc", "\n", stopped.get_token());
        Require(canceled.text.empty() && !canceled.snapshot, "Cancellation");
    }
    std::string input;
    for (int i = 0; i < 400000; ++i) input += "key=1\n";
    const auto large = FormatLayout(Language::ini, input, "\n", {}, 4, true);
    Require(large.snapshot && !large.unchanged && large.text.empty(), "Expected a formatted copy");
    const auto view = large.snapshot->Text();
    Require(view.size() == 3200000 && view.starts_with("key = 1\n") && view.ends_with("key = 1\n"), "Mapped output");
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
