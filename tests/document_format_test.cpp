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

int main(int argc, char**) {
    try {
        const auto input = R"({"z":1E+999,"z":-0.0,"unicode":"中\u6587","items":[true,false,null,{},[]]})";
        const auto expected = "{\r\n"
                              "  \"z\": 1E+999,\r\n"
                              "  \"z\": -0.0,\r\n"
                              "  \"unicode\": \"中\\u6587\",\r\n"
                              "  \"items\": [\r\n"
                              "    true,\r\n"
                              "    false,\r\n"
                              "    null,\r\n"
                              "    {},\r\n"
                              "    []\r\n"
                              "  ]\r\n"
                              "}\r\n";
        const auto formatted = FormatDocument(Language::json, {}, input, "\r\n", {});
        Check(formatted.error.empty() && formatted.text == expected, "JSON changed a token or line ending.");
        const auto again = FormatDocument(Language::json, {}, formatted.text, "\r\n", {});
        Check(again.error.empty() && again.text == formatted.text, "Formatting the same JSON is not idempotent.");

        for (const auto invalid : {"[1,]", "{\"x\":}", "01", "null extra", "1e+",
                                   R"("\u000G")", R"("\x")", "\"bad\nstring\""}) {
            const auto result = FormatDocument(Language::json, {}, invalid, "\n", {});
            Check(!result.error.empty() && result.text.empty(), "Invalid JSON produced editable output.");
        }
        const auto scalar = FormatDocument(Language::json, {}, " false ", "\r", {});
        Check(scalar.error.empty() && scalar.text == "false\r", "A top-level JSON value failed.");
        std::stop_source stop;
        stop.request_stop();
        const auto cancelled = FormatDocument(Language::json, {}, input, "\n", stop.get_token());
        Check(cancelled.text.empty(), "Cancelled formatting returned output.");

        if (argc > 1) {
            CheckExternal(Language::c, L"file.c", "int f( ){return 1;}\n", "int f() { return 1; }\r\n");
            CheckExternal(Language::cpp, L"file.cpp", "int f( ){return 1;}\n", "int f() { return 1; }\r\n");
            CheckExternal(Language::javascript, L"file.js", "const n=1;\n", "const n = 1;\r\n");
            CheckExternal(Language::python, L"file.py", "x=1\n", "x = 1\r\n");
            CheckExternal(Language::bash, L"file.sh", "echo    'ok'\n", "echo 'ok'\r\n");
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
