#include "document_format.h"

#include <iostream>
#include <stdexcept>

namespace {
void Check(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void CheckExternal(Language language, const wchar_t* filename, const char* input, const char* expected) {
    const auto path = std::filesystem::current_path() / L"demo with spaces and 中文" / filename;
    auto result = FormatDocument(language, path, input, "\r\n", {});
    if (!result.error.empty()) {
        std::wcerr << result.error << L'\n';
        throw std::runtime_error("External formatter failed.");
    }
    Check(result.text == expected, "Unexpected external formatter output.");
}
}

int main(int argc, char** argv) {
    try {
        const auto input = R"({"z":1E+999,"z":-0.0,"unicode":"中\u6587","items":[true,false,null,{},[]]})";
        Check(GuessLanguage(input) == Language::json && GuessLanguage("[\n 1, 2]") == Language::json,
              "JSON content was not detected.");
        Check(GuessLanguage("#include <iostream> // standard output\nint main(){return 0;}") == Language::cpp,
              "C++ content was not detected.");
        Check(GuessLanguage("int sum(int a, int b) { return a + b; }") == Language::cpp,
              "An untitled C++ function was not detected.");
        Check(GuessLanguage("#include <stdio.h>\nint main(){return 0;}") == Language::c,
              "C content was not detected.");
        Check(GuessLanguage("def greet(name):\n    return name\n") == Language::python &&
              GuessLanguage("const greet = name => name;\n") == Language::javascript &&
              GuessLanguage("#!/usr/bin/env bash\necho hi\n") == Language::bash &&
              GuessLanguage("<root><child/></root>") == Language::xml,
              "A supported script or markup language was not detected.");
        Check(GuessLanguage(" \t\xef\xbb\xbf<?xml\nversion=\"1.0\"?>") == Language::xml &&
              GuessLanguage("<!-- config -->\n<config/>") == Language::xml &&
              GuessLanguage("<div class=\"a\">text</div>") == Language::html &&
              GuessLanguage("<book id=\"101\">") == Language::xml,
              "Pasted markup was not detected.");
        Check(GuessLanguage("# Notes\n\n~~~cpp\nint f() { return 1; }\n~~~") == Language::markdown &&
              GuessLanguage("a | b\n:---|---:\nx | y") == Language::markdown &&
              GuessLanguage("[123](link)") == Language::markdown &&
              GuessLanguage("- [x] done") == Language::markdown &&
              GuessLanguage("## 中文标题") == Language::markdown &&
              GuessLanguage("# comment\ndef hello():\n    return 1") == Language::python,
              "Markdown was missed or confused with source code.");
        Check(GuessLanguage("[2026-12-25 10:30:00] ERROR missing") == Language::plain &&
              GuessLanguage("[123] INFO connected") == Language::plain &&
              GuessLanguage("[1, 2, 3]") == Language::json && GuessLanguage("[-1.25]") == Language::json &&
              GuessLanguage("SELECT id,\n name\nFROM users") == Language::sql &&
              GuessLanguage("print('hello')") == Language::python &&
              GuessLanguage("Get-ChildItem .") == Language::powerShell &&
              GuessLanguage("public class Example { }") == Language::java,
              "A log or pasted source sample was misclassified.");
        Check(GuessLanguage("A note with { braces and [brackets].\n") == Language::plain &&
              GuessLanguage(" \r\n") == Language::plain, "Plain text was misclassified.");
        Check(DetectLanguage(L"FILE.CPP") == Language::cpp && DetectLanguage(L"Untitled.txt") == Language::plain,
              "File extension detection changed.");
        Check(DetectLanguage(L"README.MD") == Language::markdown &&
              DetectLanguage(L"notes.markdown") == Language::markdown && !CanFormat(Language::markdown),
              "Markdown files should not use the language of embedded snippets.");
        Check(DetectLanguage(L"index.HTML") == Language::html &&
              DetectLanguage(L"query.sql") == Language::sql && DetectLanguage(L"Example.java") == Language::java &&
              DetectLanguage(L"Module.vb") == Language::visualBasic && DetectLanguage(L"Module.psm1") == Language::powerShell,
              "A new language extension was not detected.");
        Check(GuessLanguage("<!DOCTYPE html><html></html>") == Language::html &&
              GuessLanguage("SELECT * FROM orders;") == Language::sql &&
              GuessLanguage("import java.util.List;\nclass Main {}") == Language::java &&
              GuessLanguage("Option Explicit\nSub Main()\nEnd Sub") == Language::visualBasic &&
              GuessLanguage("#!/usr/bin/env pwsh\nGet-ChildItem") == Language::powerShell,
              "A distinctive sample of an untitled file was not detected.");
        Check(!CanFormat(Language::html) && !CanFormat(Language::sql) && CanFormat(Language::java) &&
              !CanFormat(Language::visualBasic) && !CanFormat(Language::powerShell),
              "Adding highlighting made the formatter appear available for an unsupported language.");
        const auto expected = "{\r\n"
                              "    \"z\": 1E+999,\r\n"
                              "    \"z\": -0.0,\r\n"
                              "    \"unicode\": \"中\\u6587\",\r\n"
                              "    \"items\": [\r\n"
                              "        true,\r\n"
                              "        false,\r\n"
                              "        null,\r\n"
                              "        {},\r\n"
                              "        []\r\n"
                              "    ]\r\n"
                              "}";
        Check(DetectLanguage("x.tsx") == Language::typeScript && DetectLanguage("x.CS") == Language::cSharp &&
              DetectLanguage("x.rs") == Language::rust && DetectLanguage("x.go") == Language::go &&
              DetectLanguage("x.css") == Language::css && DetectLanguage("x.YML") == Language::yaml &&
              DetectLanguage("x.toml") == Language::toml && DetectLanguage("x.ini") == Language::ini,
              "New extensions");
        Check(GuessLanguage("fn main() {}") == Language::rust && GuessLanguage("using System;") == Language::cSharp &&
              GuessLanguage("package main\nfunc main() {}") == Language::go &&
              GuessLanguage("export interface Test {}") == Language::typeScript &&
              GuessLanguage("name: test\nitems: []") == Language::yaml, "Pasted code");
        const auto xml = FormatDocument(Language::xml, {}, "<r><a x='>'/><b>中<c/> 文&amp;</b><!-- > --></r>", "\r\n", {});
        Check(xml.error.empty() && xml.text == "<r>\r\n    <a x='>'/>\r\n    <b>中<c/> 文&amp;</b>\r\n    <!-- > -->\r\n</r>" &&
              FormatXml(xml.text, "\r\n", {}).text == xml.text, "XML indentation");
        for (const auto inputXml : {"<a xml:space='preserve'><b/>  <c/></a>", "<a><![CDATA[x<y]]><b/></a>", "<a>   </a>"})
            Check(FormatXml(inputXml, "\n", {}).text == inputXml, "Significant XML whitespace");
        Check(!FormatXml("<a></b>", "\n", {}).error.empty() &&
              !FormatXml("<!DOCTYPE a><a/>", "\n", {}).error.empty(), "Invalid XML or DTD accepted");
        Check(FormatDocument(Language::json, {}, "[1]", "\n", {}, 2).text == "[\n  1\n]" &&
              FormatXml("<a><b/></a>", "\n", {}, 2).text == "<a>\n  <b/>\n</a>", "Custom indentation");
        const auto formatted = FormatDocument(Language::json, {}, input, "\r\n", {});
        Check(formatted.error.empty() && formatted.text == expected, "JSON changed a token or line ending.");
        const auto again = FormatDocument(Language::json, {}, formatted.text, "\r\n", {});
        Check(again.error.empty() && again.text == formatted.text, "Formatting the same JSON is not idempotent.");

        const auto irregular = FormatDocument(Language::json, {},
            "\n  {\n\t\"x\" :   [  1, {\"y\": true} ],\n    \"empty\": [\n ]}\n\n", "\n", {});
        Check(irregular.error.empty() && irregular.text ==
              "{\n    \"x\": [\n        1,\n        {\n            \"y\": true\n        }\n"
              "    ],\n    \"empty\": []\n}", "Inconsistent indentation was not normalized.");
        const auto blank = FormatDocument(Language::json, {}, "  \t\n", "\n", {});
        Check(blank.error.empty() && blank.text == "  \t\n", "Formatting changed a blank document.");
        for (const auto invalid : {"[1,]", "{\"x\":}", "01", "null extra", "1e+",
                                   R"("\u000G")", R"("\x")", "\"bad\nstring\""}) {
            const auto result = FormatDocument(Language::json, {}, invalid, "\n", {});
            Check(!result.error.empty() && result.text.empty(), "Invalid JSON produced editable output.");
        }
        const auto scalar = FormatDocument(Language::json, {}, " false ", "\r", {});
        Check(scalar.error.empty() && scalar.text == "false", "A top-level JSON value failed.");
        std::stop_source stop;
        stop.request_stop();
        const auto cancelled = FormatDocument(Language::json, {}, input, "\n", stop.get_token());
        Check(cancelled.text.empty(), "Cancelled formatting returned output.");

        if (argc > 1 && std::string_view(argv[1]) == "--bundled-clang") {
            for (const auto lang : {Language::java, Language::cSharp, Language::typeScript}) {
                const auto inputCode = lang == Language::typeScript ? "const n:number=1;" : "class A{int n=1;}";
                const auto formattedCode = FormatDocument(lang, {}, inputCode, "\n", {});
                Check(formattedCode.error.empty() && formattedCode.text.find(" = 1;") != std::string::npos,
                      "Bundled formatter language failed");
            }
            const auto cpp = "int f( ){return 1;}\n";
            const auto language = GuessLanguage(cpp);
            CheckExternal(language, L"file.txt", cpp, "int f()\r\n{\r\n    return 1;\r\n}\r\n");
            const auto untitled = FormatDocument(language, {}, cpp, "\n", {});
            Check(untitled.error.empty() && untitled.text == "int f()\n{\n    return 1;\n}\n",
                  "Bundled clang-format did not format an untitled C++ document.");
        } else if (argc > 1 && std::string_view(argv[1]) == "--go") {
            CheckExternal(Language::go, L"demo.go", "package main\nvar x=1\n", "package main\r\n\r\nvar x = 1\r\n");
        } else if (argc > 1 && std::string_view(argv[1]) == "--rust") {
            CheckExternal(Language::rust, L"demo.rs", "fn main(){let x=1;}\n", "fn main() {\r\n    let x = 1;\r\n}\r\n");
        } else if (argc > 1) {
            CheckExternal(Language::c, L"file.c", "int f( ){return 1;}\n", "int f()\r\n{\r\n    return 1;\r\n}\r\n");
            CheckExternal(Language::cpp, L"file.cpp", "int f( ){return 1;}\n", "int f()\r\n{\r\n    return 1;\r\n}\r\n");
            CheckExternal(Language::javascript, L"file.js", "function f(){\nconst n=1;\nreturn n;\n}\n",
                          "function f() {\r\n    const n = 1;\r\n    return n;\r\n}\r\n");
            CheckExternal(Language::python, L"file.py", "x=1\n", "x = 1\r\n");
            CheckExternal(Language::bash, L"file.sh", "echo    'ok'\n", "echo 'ok'\r\n");
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
