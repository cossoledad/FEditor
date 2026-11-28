#include <iostream>
#include <regex>
#include <stdexcept>

#include "search_pattern.h"
#include "undo_grouping.h"

namespace {
void Check(bool success, const char* explanation) {
    if (!success)
        throw std::runtime_error(explanation);
}

bool MatchesWildcard(std::wstring_view pattern, std::wstring_view text) {
    const auto compiled = PrepareSearchPattern(SearchMode::wildcards, pattern);
    Check(compiled.has_value(), "The wildcard pattern was rejected.");
    const std::wregex regex(*compiled);
    return std::regex_match(text.begin(), text.end(), regex);
}

void TestSearchPatterns() {
    Check(PrepareSearchPattern(SearchMode::literal, LR"(a.*[?]\)") == LR"(a.*[?]\)",
          "Literal mode changed the query.");
    Check(MatchesWildcard(L"report-??.[tj]s", L"report-17.ts") &&
          !MatchesWildcard(L"report-??.[tj]s", L"report-1.ts"),
          "Wildcard question marks or character classes were not matched.");
    Check(MatchesWildcard(L"文字?X", L"文字🙂X"), "Question mark did not match one supplementary character.");
    Check(MatchesWildcard(L"file-*[!0-9].txt", L"file-report.txt") &&
          !MatchesWildcard(L"file-*[!0-9].txt", L"file-report2.txt"),
          "Wildcard negated range was not matched.");
    Check(MatchesWildcard(L"a***b", L"ab") && MatchesWildcard(L"a*b", L"axxxb") &&
          !MatchesWildcard(L"a*b", L"a\nb"), "Wildcard star did not remain within the line.");
    Check(MatchesWildcard(L"**", L"line") && !MatchesWildcard(L"**", L""),
          "A star-only query matched an empty position.");
    const auto literal = LR"(C:\logs\report[1]*?.txt)";
    Check(MatchesWildcard(QuoteSearchSelection(SearchMode::wildcards, literal), literal),
          "A selection containing wildcard syntax was not matched literally.");
    const auto quoted = QuoteSearchSelection(SearchMode::regex, literal);
    const std::wregex literalRegex(quoted);
    Check(std::regex_match(std::wstring(literal), literalRegex), "Regex selection quoting failed.");
    Check(!PrepareSearchPattern(SearchMode::wildcards, L"a[") &&
          !PrepareSearchPattern(SearchMode::wildcards, L"[!]") &&
          !PrepareSearchPattern(SearchMode::regex, L"("), "An invalid search pattern was accepted.");

    const auto capture = [](unsigned group, std::string& output) {
        if (group == 0) output += "match";
        if (group == 1) output += "one";
        if (group == 2) output += "two";
    };
    Check(ExpandRegexReplacement(R"(\1-$2-$&-\0-\3-$$-\\-\$\r\n\t-\x)", capture) ==
          "one-two-match-match--$-\\-$\r\n\t-\\x", "Replacement references or literal escapes were lost.");
}

void TestUndoGrouping() {
    using namespace std::chrono_literals;
    UndoGrouping groups;
    const auto start = UndoGrouping::Clock::time_point{};
    Check(groups.StartsNewRun(EditRun::typing, false, start), "The first typed character did not start a run.");
    Check(!groups.StartsNewRun(EditRun::typing, false, start + 20ms) &&
          !groups.StartsNewRun(EditRun::typing, true, start + 40ms), "Continuous typing split the first word.");
    Check(groups.StartsNewRun(EditRun::typing, false, start + 60ms), "The next word joined the previous word.");
    Check(groups.StartsNewRun(EditRun::typing, false, start + 900ms), "A pause did not split typing.");
    Check(groups.StartsNewRun(EditRun::backspace, false, start + 901ms) &&
          !groups.StartsNewRun(EditRun::backspace, false, start + 902ms), "Backspace grouping failed.");
    Check(groups.StartsNewRun(EditRun::forwardDelete, false, start + 903ms), "Delete directions were combined.");
    Check(groups.Reset() && !groups.Reset() &&
          groups.StartsNewRun(EditRun::forwardDelete, false, start + 904ms), "A navigation reset was ignored.");
}
}

int main() {
    try {
        TestSearchPatterns();
        TestUndoGrouping();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
