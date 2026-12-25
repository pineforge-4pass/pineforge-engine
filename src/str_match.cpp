// SPDX-License-Identifier: Apache-2.0
// The pattern search has a file of its own. A module links it only when the
// module calls it, which is how the memory plan knows that a run can reach it.
#include <pineforge/detail/script_store.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/str_utils.hpp>
#include "memory_plan.hpp"
#include "str_utils_internal.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <locale>
#include <memory>
#include <optional>
#include <regex>
#include <string>
#include <utility>

namespace pineforge {

namespace {

// The library's search calls itself for every character that it tries, so a
// long text needs much stack. A run has 8 MiB of it, and its number counts them.
constexpr std::uintptr_t kSearchStackBytes = 7 * 1024 * 1024;

[[noreturn]] void throw_regex_resource_limit();

std::uintptr_t stack_position() noexcept {
    return reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0));
}

// The search reaches the text only through this iterator. Every read and every
// comparison looks how far the stack has grown, and ends the search while there
// is room left.
class TextStep {
public:
    using iterator_category = std::bidirectional_iterator_tag;
    using value_type = char;
    using difference_type = std::ptrdiff_t;
    using pointer = const char*;
    using reference = const char&;

    TextStep() = default;
    TextStep(const char* at, std::uintptr_t start) noexcept : at_(at), start_(start) {}
    reference operator*() const {
        look();
        return *at_;
    }
    TextStep& operator++() noexcept { ++at_; return *this; }
    TextStep& operator--() noexcept { --at_; return *this; }
    TextStep operator++(int) noexcept { const auto old = *this; ++at_; return old; }
    TextStep operator--(int) noexcept { const auto old = *this; --at_; return old; }
    friend bool operator==(const TextStep& a, const TextStep& b) {
        a.look();
        return a.at_ == b.at_;
    }
    friend bool operator!=(const TextStep& a, const TextStep& b) { return !(a == b); }

private:
    void look() const {
        const auto now = stack_position();
        if (start_ && (start_ > now ? start_ - now : now - start_) > kSearchStackBytes)
            throw_regex_resource_limit();
    }

    const char* at_ = nullptr;
    std::uintptr_t start_ = 0; // where the stack stood when the search began; 0: in no text
};

// So many of its patterns a run keeps compiled, each of up to so many characters.
constexpr std::size_t kKeptPatterns = 16, kKeptLength = 128;

// What a search holds on the heap for a pattern of up to `length` characters;
// 0 for a library that states no end of its own.
std::uint64_t search_bytes([[maybe_unused]] std::uint64_t length) {
#if defined(__GLIBCXX__)
    // A repeat count copies its part of the pattern, so the length does not
    // bound the table of states. The library adds them one by one to a table
    // that doubles, and ends at this number.
    constexpr std::uint64_t states = _GLIBCXX_REGEX_STATE_LIMIT;
    // The kept patterns lie within the same number. While the table doubles, the
    // list of repeats isn't there yet, and while the list is there, the half that
    // the table grew from is gone, which is no smaller. A character of a kept
    // pattern makes at most three states, in a table that is half full or more,
    // and every second one a set. What each pattern has beside that is less than
    // eight characters more.
    static_assert(kKeptPatterns * (kKeptLength + 8)
                      * (6 * sizeof(std::__detail::_State<char>)
                         + sizeof(std::__detail::_BracketMatcher<std::regex_traits<char>, false, false>))
                  <= states * sizeof(std::pair<TextStep, int>));
    std::uint64_t full = 1;
    while (2 * full < states) full *= 2;
    // A character opens at most one set and every second one a group. The
    // groups stand in the result and in two copies of it.
    return detail::plus(
        3 * full * sizeof(std::__detail::_State<char>),
        states * sizeof(std::pair<TextStep, int>), // how often each state has repeated
        detail::times(length, sizeof(std::__detail::_BracketMatcher<std::regex_traits<char>, false, false>)),
        detail::times(3 * sizeof(std::sub_match<TextStep>), detail::plus(length / 2, 4)));
#else
    return 0;
#endif
}

[[maybe_unused]] const bool linked = (detail::text_search_bytes = search_bytes, true);

[[noreturn]] void throw_invalid_regex_pattern() {
    pine_string_stop("invalid_regex_pattern",
                     (run_error_bar_prefix()
                      + "Invalid regex pattern in the 'str.match' function.").c_str());
}

[[noreturn]] void throw_regex_resource_limit() {
    pine_string_stop("regex_resource_limit",
                     (run_error_bar_prefix()
                      + "A regular expression exceeds the limits of the engine's regular-expression library.")
                         .c_str());
}

struct KeptPattern {
    std::string text;
    std::optional<std::regex> compiled; // for the locale that was in force then
    std::uint64_t asked = 0;            // by which call last; 0: a free place
};

// The library takes many times longer to compile a pattern than to search with it, and a script
// asks for the same ones on every bar. So the thread keeps the last ones of the run that it works
// for. Null for a pattern that is compiled at each call: a long one, one with a repeat count,
// whose size the length does not bound, and any outside a run, where nobody counts the memory.
const std::regex* kept_pattern(const std::string& text) {
    struct Kept {
        std::weak_ptr<detail::MapStoreHolder> run;
        std::array<KeptPattern, kKeptPatterns> patterns;
        std::uint64_t calls = 0;
    };
    // Each run has a store of its own, and a stream comes back to it with every call.
    const auto& run = detail::map_store_slot();
    if (!run || text.size() > kKeptLength || text.find('{') != std::string::npos) return nullptr;
    thread_local Kept kept;
    if (kept.run.owner_before(run) || run.owner_before(kept.run)) { // another run than before
        kept = Kept{};
        kept.run = run;
    }
    auto* place = &kept.patterns[0]; // a free one, or the one that nobody asked for the longest
    for (auto& one : kept.patterns) {
        if (one.asked && one.text == text && one.compiled->getloc() == std::locale()) {
            one.asked = ++kept.calls;
            return &*one.compiled;
        }
        if (one.asked < place->asked) place = &one;
    }
    KeptPattern made{text, std::regex(text), kept.calls + 1}; // a refused one leaves all as it was
    *place = std::move(made);
    ++kept.calls;
    return &*place->compiled;
}

} // namespace

std::string str_match(const std::string& source,
                           const std::string& regex_pattern) {
    try {
        std::optional<std::regex> own;
        const auto* kept = kept_pattern(regex_pattern);
        const std::regex& re = kept ? *kept : own.emplace(regex_pattern);
        std::match_results<TextStep> match;
        const auto start = stack_position();
        if (std::regex_search(TextStep(source.data(), start),
                              TextStep(source.data() + source.size(), start), match, re)) {
            return match[0].str();
        }
    } catch (const std::regex_error& error) {
        if (detail::classify_regex_error(error.code()) == detail::RegexOutcome::resource_limit) {
            throw_regex_resource_limit();
        }
        throw_invalid_regex_pattern();
    }
    return "";
}

} // namespace pineforge
