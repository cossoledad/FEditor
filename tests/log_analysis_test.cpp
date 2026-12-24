#include "log_analysis.h"

#include <iostream>
#include <stdexcept>

void Check(bool ok, const char* why) {
    if (!ok)
        throw std::runtime_error(why);
}

int main() try {
    const std::string log = "2026-01-02T03:04:05.678 [tid:42] FATAL ERROR Warning DEBUG INFO SUCCESS IOException errorCode";
    std::vector<char> colors(log.size());
    StyleLog(log, colors);
    auto check = [&](std::string_view word, LogStyle style) {
        const auto from = log.find(word);
        for (auto i = from; i < from + word.size(); ++i)
            Check(colors.at(i) == static_cast<char>(style), "incorrect color");
    };
    check("2026-01-02", LogStyle::timestamp);
    check("03:04:05.678", LogStyle::timestamp);
    check("tid:42", LogStyle::thread);
    check("FATAL", LogStyle::critical);
    check("ERROR", LogStyle::error);
    check("IOException", LogStyle::error);
    check("Warning", LogStyle::warning);
    check("DEBUG", LogStyle::debug);
    check("INFO", LogStyle::info);
    check("SUCCESS", LogStyle::success);
    Check(!colors[log.find("errorCode")] && LooksLikeLog(log) && !LooksLikeLog("Some information"), "boundaries");

    LogFilter filter;
    Check(filter.Compile("ERROR|WARN", "Heartbeat|Retry", true, false).empty(), "regex");
    Check(filter.Accept("error: timeout") && !filter.Accept("error: retry") && filter.Accept("WARN") &&
          !filter.Accept("INFO") && !filter.Accept("WARN Heartbeat"), "include/exclude");
    Check(filter.Compile("[日志].", "", false, true).empty() && filter.Accept("a[日志].") &&
          !filter.Accept("a日A"), "literal regex metacharacters");
    Check(filter.Compile("", "x", false, true).empty() && !filter.Accept("x") && filter.Accept("X"), "exclude");
    Check(!filter.Compile("[", "", true, false).empty(), "bad regex");

    LogRows lines;
    lines.Add(2, 5);
    lines.Add(2, 5);
    lines.Add(4, 8);
    lines.Add(12, 13);
    Check(lines.Size() == 9 && lines.Line(6) == 8 && lines.Line(7) == 12 && !lines.Contains(10) &&
          lines.Contains(12), "context overlap");
    ResultBytes bytes;
    bytes.Append(1, 4);
    bytes.Append(2, 5);
    bytes.Append(8, 10);
    const std::string data = "0123456789";
    const auto read = [&](std::size_t at, std::span<char> part) {
        return data.copy(part.data(), part.size(), at) == part.size();
    };
    std::string value(bytes.Size(), ' ');
    Check(bytes.Read(0, value, read) && value == "123489", "merged export");
    value.resize(3);
    Check(bytes.Read(3, value, read) && value == "489" && !bytes.Read(4, value, read), "export slicing");
    return 0;
} catch (const std::exception& ex) {
    std::cerr << ex.what() << '\n';
    return 1;
}
