#include "multiline_regex.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <stdexcept>
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

namespace {
using Clock = std::chrono::steady_clock;
constexpr auto matchTimeout = std::chrono::milliseconds(180);
constexpr auto scanSlice = std::chrono::milliseconds(8);
using Context = std::unique_ptr<pcre2_compile_context, decltype(&pcre2_compile_context_free)>;
using MatchContext = std::unique_ptr<pcre2_match_context, decltype(&pcre2_match_context_free)>;
using Code = std::unique_ptr<pcre2_code, decltype(&pcre2_code_free)>;
using MatchData = std::unique_ptr<pcre2_match_data, decltype(&pcre2_match_data_free)>;

std::string ErrorMessage(int error) {
    std::array<PCRE2_UCHAR, 256> text{};
    const auto length = pcre2_get_error_message(error, text.data(), text.size());
    return length > 0 ? std::string(reinterpret_cast<const char*>(text.data()), length) :
                        "Regular expression error " + std::to_string(error);
}

struct SearchBudget {
    std::stop_token stop;
    Clock::time_point deadline;
    std::size_t lower;
    std::size_t* resume;
    unsigned calls = 0;
};

int CheckBudget(pcre2_callout_block* block, void* context) {
    auto& budget = *static_cast<SearchBudget*>(context);
    const bool check = (++budget.calls & 1023) == 0;
    if (!check)
        return 0;
    if (budget.stop.stop_requested())
        return PCRE2_ERROR_CALLOUT;
    const auto now = Clock::now();
    // Yield only between candidate starts. A single expensive candidate keeps
    // the normal timeout, so a retry can never spin at the same offset.
    if (budget.resume && block->start_match > budget.lower && block->start_match < *budget.resume &&
        now >= budget.deadline - matchTimeout + scanSlice) {
        *budget.resume = block->start_match;
        return PCRE2_ERROR_CALLOUT;
    }
    return now >= budget.deadline ? PCRE2_ERROR_CALLOUT : 0;
}

bool Continuation(char c) {
    return (static_cast<unsigned char>(c) & 0xc0) == 0x80;
}
}

struct MultilineRegex::Engine {
    Code code{nullptr, pcre2_code_free};
    MatchData data{nullptr, pcre2_match_data_free};
    MatchContext context{pcre2_match_context_create(nullptr), pcre2_match_context_free};
};

MultilineRegex::MultilineRegex() = default;
MultilineRegex::~MultilineRegex() = default;

std::string MultilineRegex::Compile(std::string_view pattern, bool matchCase, bool dense) {
    engine_.reset();
    const Context config(pcre2_compile_context_create(nullptr), pcre2_compile_context_free);
    if (!config)
        throw std::bad_alloc();
    pcre2_set_newline(config.get(), PCRE2_NEWLINE_ANYCRLF);
    pcre2_set_bsr(config.get(), PCRE2_BSR_ANYCRLF);
    if (dense)
        pcre2_set_optimize(config.get(), PCRE2_START_OPTIMIZE_OFF);
    const auto options = PCRE2_UTF | PCRE2_UCP | PCRE2_MULTILINE | PCRE2_ALT_CIRCUMFLEX | PCRE2_USE_OFFSET_LIMIT |
                         PCRE2_AUTO_CALLOUT | PCRE2_NEVER_BACKSLASH_C | (matchCase ? 0u : PCRE2_CASELESS);
    int error = 0;
    PCRE2_SIZE offset = 0;
    Code code(pcre2_compile(reinterpret_cast<PCRE2_SPTR>(pattern.data()), pattern.size(), options,
                            &error, &offset, config.get()), pcre2_code_free);
    if (!code)
        return ErrorMessage(error) + " (byte " + std::to_string(offset + 1) + ")";
    auto engine = std::make_unique<Engine>();
    engine->data.reset(pcre2_match_data_create_from_pattern(code.get(), nullptr));
    if (!engine->data || !engine->context)
        throw std::bad_alloc();
    engine->code = std::move(code);
    pcre2_set_heap_limit(engine->context.get(), 32 * 1024);
    engine_ = std::move(engine);
    return {};
}

std::optional<RegexMatch> MultilineRegex::Find(std::string_view text, std::size_t lower, std::size_t lastStart,
                                               std::size_t upper, bool backwards, std::stop_token stop,
                                               std::size_t* resume) {
    if (!engine_ || lower > lastStart || upper > text.size() || lastStart > upper)
        return {};
    while (lower < upper && Continuation(text[lower]))
        ++lower;
    const bool actualLineEnd = upper == text.size() || text[upper] == '\r' ||
        (text[upper] == '\n' && (upper == 0 || text[upper - 1] != '\r'));
    // The editor supplies valid UTF-8 and positions at character boundaries.
    const auto flags = PCRE2_NO_UTF_CHECK | (actualLineEnd ? 0u : PCRE2_NOTEOL);
    pcre2_set_offset_limit(engine_->context.get(), lastStart);
    SearchBudget budget{stop, stop.stop_possible() ? Clock::time_point::max() :
                        Clock::now() + matchTimeout, lower, resume};
    if (resume)
        *resume = upper;
    pcre2_set_callout(engine_->context.get(), CheckBudget, &budget);
    struct RestoreCallout {
        pcre2_match_context* context;
        ~RestoreCallout() { pcre2_set_callout(context, nullptr, nullptr); }
    } restore{engine_->context.get()};
    std::optional<RegexMatch> latest;
    while (lower <= lastStart && !stop.stop_requested()) {
        if (backwards && Clock::now() >= budget.deadline)
            throw std::runtime_error("Regular expression took too long to evaluate.");
        const auto count = pcre2_match(engine_->code.get(), reinterpret_cast<PCRE2_SPTR>(text.data()), upper,
                                       lower, flags, engine_->data.get(), engine_->context.get());
        if (count == PCRE2_ERROR_NOMATCH || stop.stop_requested())
            break;
        if (count == PCRE2_ERROR_CALLOUT && resume && *resume < upper)
            return {};
        if (count < 0)
            throw std::runtime_error(count == PCRE2_ERROR_CALLOUT ? "Regular expression took too long to evaluate." :
                                                                  ErrorMessage(count));
        const auto* offsets = pcre2_get_ovector_pointer(engine_->data.get());
        if (offsets[0] > offsets[1] || offsets[1] > upper)
            throw std::runtime_error("Regular expression returned an invalid match range.");
        if (offsets[0] == offsets[1] && offsets[0] > 0 && offsets[0] < text.size() &&
            text[offsets[0] - 1] == '\r' && text[offsets[0]] == '\n') {
            lower = offsets[0] + 1;
            continue;
        }
        RegexMatch match{{offsets[0], offsets[1]}, {}};
        for (int group = 1; group < std::min(count, 10); ++group) {
            if (offsets[2 * group] != PCRE2_UNSET)
                match.groups[group - 1] = RegexSpan{offsets[2 * group], offsets[2 * group + 1]};
        }
        if (!backwards)
            return match;
        latest = match;
        lower = match.entire.end;
        if (match.entire.begin == match.entire.end) {
            if (lower == upper)
                break;
            do { ++lower; } while (lower < upper && Continuation(text[lower]));
        }
    }
    return latest;
}
