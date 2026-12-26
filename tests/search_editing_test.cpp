#include <iostream>
#include <regex>
#include <stdexcept>
#include <vector>

#include "multiline_regex.h"
#include "scroll_range.h"
#include "search_matches.h"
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
          !PrepareSearchPattern(SearchMode::wildcards, L"[!]"), "An invalid wildcard pattern was accepted.");

    const auto capture = [](unsigned group, std::string& output) {
        if (group == 0) output += "match";
        if (group == 1) output += "one";
        if (group == 2) output += "two";
    };
    Check(ExpandRegexReplacement(R"(\1-$2-$&-\0-\3-$$-\\-\$\r\n\t-\x)", capture) ==
          "one-two-match-match--$-\\-$\r\n\t-\\x", "Replacement references or literal escapes were lost.");
}

void TestMultilineSearch() {
    const std::wstring selected = L"A\r\nB\nC\rD\\n";
    Check(DecodeSearchEscapes(EscapeSearchText(selected)) == selected, "Escaped literals lost mixed line endings.");
    Check(NormalizeSearchFieldBreaks(selected, L"\n") == L"A\nB\nC\nD\\n",
          "Search field line breaks did not adopt the document's editing EOL.");
    Check(EscapeSearchFieldBreaks(L"a\\d\r\nb\nc", L"\r\n") == LR"(a\d\r\nb\r\nc)",
          "A multiline regex paste changed the pattern or introduced physical line breaks.");
    Check(DecodeSearchEscapes(EscapeSearchFieldBreaks(L"a\r\nb", L"\n")) == L"a\nb",
          "A single-line field did not recover the original multiline query with the document's EOL.");
    Check(QuoteSearchSelection(SearchMode::regex, L"a.*\r\nb") == LR"(a\.\*\r\nb)",
          "Regex quoting lost punctuation or line endings from a selection.");

    const std::string text = "START🙂\r\nx\nend\rSTART🙂\nend";
    MultilineRegex regex;
    Check(regex.Compile(R"((^start🙂)\R(?s:.*?)^(end)$)", false).empty(), "Could not compile multiline regex.");
    const auto first = regex.Find(text, 0, 1, text.size(), false);
    Check(first && first->entire.begin == 0 && first->entire.end == text.find("\rSTART"),
          "A match extending past a scan slice was lost.");
    const auto view = [&](RegexSpan range) { return std::string_view(text).substr(range.begin, range.end - range.begin); };
    Check(first->groups[0] && first->groups[1] && view(*first->groups[0]) == "START🙂" &&
          view(*first->groups[1]) == "end", "UTF-8 multiline capture offsets were incorrect.");
    const auto last = regex.Find(text, 0, text.size(), text.size(), true);
    Check(last && last->entire.begin == text.find("\rSTART") + 1 && last->entire.end == text.size(),
          "Backward search did not find the last multiline match.");
    const auto scoped = regex.Find(text, 0, 0, first->entire.end - 1, false);
    Check(!scoped, "Search crossed the end of a selected range.");

    const std::string longText = "BEGIN\n" + std::string(70 * 1024, 'x') + "\nEND";
    Check(regex.Compile(R"((?s)BEGIN.*END)", true).empty(), "Could not compile a long multiline expression.");
    const auto longMatch = regex.Find(longText, 0, 32 * 1024, longText.size(), false);
    Check(longMatch && longMatch->entire.end == longText.size(), "A match over 64 KiB did not cross a slice.");
    Check(regex.Compile(R"(BEGIN.END)", true).empty() && !regex.Find(longText, 0, 4, longText.size(), false),
          "Dot consumed a line break without dot-all mode.");
    Check(regex.Compile("^", true).empty(), "Could not compile a zero-width line anchor.");
    const auto nextLine = regex.Find("a\r\nb\nc\rd", 2, 8, 8, false);
    Check(nextLine && nextLine->entire.begin == 3 && nextLine->entire.end == 3,
          "A zero-width anchor matched inside CRLF.");
    Check(!regex.Compile("(", true).empty(), "An invalid regex was accepted.");
}

void TestLargePatternResults() {
    std::string log;
    std::vector<std::size_t> firstLines;
    for (std::size_t row = 0; row < 125'000; ++row) {
        if (row % 79 == 0) {
            firstLines.push_back(log.size());
            log += "ERROR job-42\r\nTrace 🙂\n";
        }
        log += "INFO connection established and response delivered to the caller without errors\r\n";
    }
    log += "END";
    Check(log.size() > 8 * 1024 * 1024, "The search fixture is not a large document.");

    const auto ascii = [](std::wstring_view pattern) {
        std::string bytes;
        for (const auto ch : pattern) {
            Check(ch <= 127, "The test wildcard must be ASCII.");
            bytes += static_cast<char>(ch);
        }
        return bytes;
    };
    const auto wildcard = PrepareSearchPattern(SearchMode::wildcards, L"ERROR job-[0-9]?", true);
    Check(wildcard.has_value(), "The UTF-8 wildcard expression could not be prepared.");
    SearchMatches wildcardHits;
    Check(ScanPattern(log, ascii(*wildcard), true, wildcardHits) ==
              PatternScanState::complete && wildcardHits.Size() == firstLines.size(),
          "The background wildcard search lost matches.");

    SearchMatches unicodeHits;
    const auto scalar = PrepareSearchPattern(SearchMode::wildcards, L"Trace ?", true);
    Check(scalar.has_value(), "The Unicode wildcard could not be prepared.");
    ScanPattern(log, ascii(*scalar), true, unicodeHits);
    const auto unicode = unicodeHits.At(1001);
    Check(unicodeHits.Size() == firstLines.size() && unicode &&
          std::string_view(log).substr(unicode->begin, unicode->end - unicode->begin) == "Trace 🙂",
          "A wildcard question mark split a supplementary character.");

    SearchMatches matches;
    Check(ScanPattern(log, R"(^error job-\d+\RTrace 🙂$)", false, matches) == PatternScanState::complete &&
          matches.Size() == firstLines.size() && matches.Size() > 1000,
          "Cross-line search truncated the result list.");
    for (const auto ordinal : {0u, 63u, 64u, 1000u, static_cast<unsigned>(firstLines.size() - 1)}) {
        const auto hit = matches.At(ordinal);
        Check(hit && hit->begin == firstLines[ordinal] &&
              matches.LowerBound(hit->begin) == ordinal &&
              matches.LowerBound(hit->begin + 1) == ordinal + 1,
              "Seeking or ranking a match returned the wrong line.");
    }
    Check(!matches.At(matches.Size()), "Seeking past the last result succeeded.");

    SearchMatches longMatch;
    const std::string longText = "BEGIN\r\n" + std::string(256 * 1024, 'x') + "\nEND";
    ScanPattern(longText, R"((?s)BEGIN.*END)", true, longMatch);
    const auto whole = longMatch.At(0);
    Check(whole && whole->begin == 0 && whole->end == longText.size(),
          "The worker truncated a long multiline match.");

    SearchMatches anchors;
    ScanPattern(log, "$", true, anchors);
    const auto lastAnchor = anchors.At(anchors.Size() - 1);
    Check(anchors.Size() == 125'001 + firstLines.size() * 2 && lastAnchor && lastAnchor->begin == log.size(),
          "Zero-width matches missed CRLF or the end of the document.");

    std::stop_source stop;
    stop.request_stop();
    SearchMatches compressed;
    std::vector<RegexSpan> reference;
    for (std::size_t i = 0; i < 16457; ++i) {
        const auto begin = 17 + i * 11;
        reference.push_back({begin, begin + (i / 128 % 2 ? i % 7 : 3)});
    }
    for (std::size_t offset = 0; offset < reference.size(); offset += 33)
        compressed.Append(std::span(reference).subspan(offset, std::min<std::size_t>(33, reference.size() - offset)));
    for (std::size_t i = 0; i < reference.size(); ++i) {
        const auto hit = compressed.At(i);
        Check(hit && hit->begin == reference[i].begin && hit->end == reference[i].end &&
              compressed.LowerBound(hit->begin) == i && compressed.LowerBound(hit->begin + 1) == i + 1,
              "Compressed match block or its unsealed tail lost an offset.");
    }
    // One bitmap, paired bitmaps, varints, stride runs, and cross-chunk words.
    SearchMatches dense;
    reference.clear();
    std::size_t byte = 4;
    for (std::size_t i = 0; i < 172319; ++i) {
        const auto kind = (i / 256) % 5;
        const auto width = kind == 0 ? 1 : kind == 1 ? i % 4 : kind == 2 ? 0 : kind == 3 ? 3 : i % 8;
        reference.push_back({byte, byte + width});
        byte += kind == 3 ? 6 : kind == 4 ? 500 + i % 8 : width + 1 + i % 3;
    }
    dense.Append(reference);
    for (std::size_t i = 0; i < reference.size(); ++i) {
        const auto actual = dense.At(i);
        const auto want = reference[i];
        Check(actual && actual->begin == want.begin && actual->end == want.end &&
              dense.LowerBound(want.begin) == i && dense.LowerBound(want.begin + 1) == i + 1,
              "Dense rank or select crossed a block or chunk boundary.");
    }
    Check(!dense.At(reference.size()) && dense.LowerBound(byte + 1) == reference.size(), "Invalid dense tail");
    SearchMatches frequent;
    const auto repeated = std::string("Ab\nab\nab\nab\naB\nab\n") + std::string(1024 * 1024, 'x') + "ab\n";
    Check(ScanPattern(repeated, R"(ab\R)", false, frequent, {}, 76) == PatternScanState::complete &&
          frequent.Size() == 7 && frequent.At(6)->end == repeated.size() + 76,
          "Caseless scan changed scope after switching to dense mode.");

    SearchMatches canceled;
    ScanPattern(log, "[[:ascii:]]", false, canceled, stop.get_token());
    Check(canceled.Size() == 0, "A canceled search published results.");
    const auto limit = 9'000'000'000ull;
    Check(ScaleScroll(0, maxScrollRange, limit) == 0 &&
          ScaleScroll(maxScrollRange, maxScrollRange, limit) == limit &&
          ScaleScroll(maxScrollRange / 2, maxScrollRange, limit) == limit / 2,
          "The virtual scrollbar lost rows beyond the native range.");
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
        TestMultilineSearch();
        TestLargePatternResults();
        TestUndoGrouping();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
