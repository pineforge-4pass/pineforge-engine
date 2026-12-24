// SPDX-License-Identifier: Apache-2.0
// A run compiles a pattern of str.match once and keeps it for its next calls. These checks hold that
// the result is that of a pattern compiled anew: with one pattern or with more than a run keeps, beside
// patterns that the library refuses, on two threads, and in another locale. And that all of it stays
// within the number that the memory plan has for one search.
#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include "../src/memory_plan.hpp"

#include <pineforge/detail/script_store.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/str_utils.hpp>

#include <cstddef>
#include <cstdio>
#include <exception>
#include <locale>
#include <memory>
#include <regex>
#include <string>
#include <thread>
#include <vector>

namespace {
namespace heap = global_allocation;

int checks = 0, failures = 0;
void check(bool ok, const char* what, const std::string& about = {}) {
    ++checks;
    if (ok) return;
    ++failures;
    std::printf("FAIL %s: %s\n", what, about.c_str());
}

// What the engine opens around the calls of one run.
struct Run {
    pineforge::detail::MapStoreScope store{
        std::make_shared<pineforge::detail::MapStoreHolder>(pineforge::CacheCapacity{64 * 1024})};
};

// What the library finds with a pattern that is compiled for this one search.
std::string plain(const std::string& text, const std::string& pattern) {
    std::smatch match;
    const std::regex re(pattern);
    return std::regex_search(text, match, re) ? match.str() : std::string();
}

// The pieces of memory that one call asks for.
std::size_t call(const std::string& text, const std::string& pattern) {
    const auto expected = plain(text, pattern);
    const auto before = heap::allocations;
    const auto result = pineforge::str_match(text, pattern);
    const auto made = heap::allocations - before;
    check(result == expected, "the library's own result", pattern + " gave " + result);
    return made;
}

std::size_t compiling(const std::string& pattern) {
    const auto before = heap::allocations;
    const std::regex re(pattern);
    return heap::allocations - before;
}

const std::string kText = "id 42 of 7", kPattern = "[0-9]+";

void one_pattern_is_compiled_once() {
    call(kText, kPattern); // what the library makes once for the process
    const auto alone = call(kText, kPattern), compile = compiling(kPattern);
    check(compile > 0 && compile < alone, "compiling is a part of a call", kPattern);
    check(call(kText, kPattern) == alone, "outside a run each call compiles", kPattern);
    for (int runs = 0; runs < 2; ++runs) {
        const Run run;
        std::size_t all = 0;
        for (int i = 0; i < 1000; ++i) all += call(kText, kPattern);
        check(all == compile + 1000 * (alone - compile), "a thousand calls of a run compile once", kPattern);
    }
    // The length does not bound the size of these two, so each call compiles them.
    const Run run;
    for (const auto& pattern : {std::string("[0-9]{1,3}"), std::string(140, 'x')}) {
        const auto first = call(kText, pattern);
        check(first > compiling(pattern) && call(kText, pattern) == first, "it is compiled at each call", pattern);
    }
}

void many_patterns_in_turn() {
    const struct { const char *text, *pattern; } rows[] = {
        {"abc123def456", "[0-9]+"},
        {"price: 42.5", "price: ([0-9.]+)"},
        {"abc123", "^([a-z]+)([0-9]+)$"},
        {"lowerCASE", "[A-Z]+"},
        {"VENUE01:ABCQUOT", "(\\w+):(\\w+)"},
        {"MARKET:ABCD", "^[^:]+"},
        {"ABC XYZ PERP", "\\bXYZ\\b"},
        {"go short now", "(long|short)"},
        {"hello", "([a-z])\\1"},
        {"tail  ", "\\s+$"},
        {"", "x?"}, // the eleventh
        {"payload=abc; other=xyz;", "(?:payload|other)=([a-z0-9]+);"},
        {"aaab", "a*?b"},
        {"aaaa", "(a+)+$"},
        {"risk 25% of 100", "(\\d+)(?=%)"},
        {"DEFXYZ", "^(?!ABC).*"},
        {"123abc", "[[:alpha:]]+"},
        {"on 2024-01-31 at", "\\d{4}-\\d{2}-\\d{2}"},
        {"value -0.75", "[-+]?\\d*\\.\\d+"},
        {"letters only", "[0-9]+x"},
        {"abc", ""},
    };
    for (const std::size_t count : {std::size_t{11}, sizeof rows / sizeof *rows}) {
        const Run run;
        std::size_t rounds[3] = {};
        for (auto& made : rounds)
            for (std::size_t i = 0; i < count; ++i) made += call(rows[i].text, rows[i].pattern);
        if (count == 11) check(rounds[1] < rounds[0] && rounds[2] == rounds[1], "eleven patterns are kept", "");
    }
}

std::string stop(const std::string& pattern) {
    try {
        return "result " + pineforge::str_match("abc", pattern);
    } catch (const std::exception& error) {
        const auto* typed = dynamic_cast<const pineforge::RunFailureInfo*>(&error);
        return std::string(error.what()) + (typed && typed->run_failure().args ? *typed->run_failure().args : "");
    }
}

void a_refused_pattern_is_not_kept() {
    const std::string first_bar = "Error before the first bar: ";
    const struct { std::string pattern, text; } refused[] = {
        {"(", first_bar + "Invalid regex pattern in the 'str.match' function."
                          "{\"reason\":\"invalid_regex_pattern\"}"},
#if defined(__GLIBCXX__)
        // More states than the library allows.
        {"((a{100}){100}){100}",
         first_bar + "A regular expression exceeds the limits of the engine's regular-expression library."
                     "{\"reason\":\"regex_resource_limit\"}"},
#endif
    };
    const Run run;
    call(kText, kPattern);
    const auto next = call(kText, kPattern);
    for (int i = 0; i < 2; ++i) {
        for (const auto& one : refused)
            check(stop(one.pattern) == one.text, "the same error text at each call", one.pattern);
        check(call(kText, kPattern) == next, "the kept pattern is still there", kPattern);
        call("letters", "[a-z]+");
    }
}

void each_thread_has_its_own() {
    const Run run;
    const auto first = call(kText, kPattern), next = call(kText, kPattern);
    std::size_t theirs[2] = {};
    std::thread([&] {
        const Run other;
        for (auto& made : theirs) made = call(kText, kPattern);
    }).join();
    check(theirs[0] == first && theirs[1] == next, "another thread compiles for itself", kPattern);
    check(call(kText, kPattern) == next, "what this thread keeps is still there", kPattern);
}

// In this locale the letter x is a digit.
struct XIsADigit : std::ctype<char> {
    static const mask* kinds() {
        static const std::vector<mask> all = [] {
            std::vector<mask> made(classic_table(), classic_table() + 256);
            made['x'] = static_cast<mask>(made['x'] | digit);
            return made;
        }();
        return all.data();
    }
    XIsADigit() : std::ctype<char>(kinds()) {}
};

void a_call_takes_the_locale_of_its_moment() {
    const Run run;
    const std::locale usual, other(std::locale::classic(), new XIsADigit);
    for (int i = 0; i < 2; ++i) {
        std::locale::global(usual);
        check(pineforge::str_match("ab12xx3", "\\d+") == "12", "the usual locale", "\\d+");
        std::locale::global(other);
        check(pineforge::str_match("ab12xx3", "\\d+") == "12xx3", "the other locale", "\\d+");
    }
    std::locale::global(usual);
}

void all_of_it_is_counted() {
    const Run run;
    heap::live_bytes = heap::peak_bytes = 0;
    heap::recording = true;
    // More patterns than a run keeps, all of the longest and dearest kind that it keeps ...
    for (int i = 0; i < 26; ++i)
        check(pineforge::str_match("", std::string(127, '|') + static_cast<char>('a' + i)).empty(), "empty", "|");
    // ... and beside them one with nearly as many states as the library allows.
    const std::string longest = "(abcdefgh){8000}";
    check(pineforge::str_match("x", longest).empty(), "no result", longest);
    heap::recording = false;
    const auto counted = pineforge::detail::text_search_bytes(128);
    std::printf("counted=%llu used=%zu\n", static_cast<unsigned long long>(counted), heap::peak_bytes);
    // A library without an end of its own has no number to compare.
    check(!counted || heap::peak_bytes <= counted, "the memory plan's number for one search", longest);
}
} // namespace

int main() {
    one_pattern_is_compiled_once();
    many_patterns_in_turn();
    a_refused_pattern_is_not_kept();
    each_thread_has_its_own();
    a_call_takes_the_locale_of_its_moment();
    all_of_it_is_counted();
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
