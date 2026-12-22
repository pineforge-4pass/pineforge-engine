// SPDX-License-Identifier: Apache-2.0
// A pattern search in the longest text of a script gives its result or the
// named error, on the stack that a run has. Its results are those of the
// library's plain search, and its heap stays within the memory plan's number.
#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include "../src/memory_plan.hpp"

#include <pineforge/run_failure.hpp>
#include <pineforge/str_utils.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <exception>
#include <iostream>
#include <pthread.h>
#include <regex>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <utility>

namespace {
namespace heap = global_allocation;

constexpr std::size_t kLongest = 40960;            // characters of one text
constexpr std::size_t kStack = 8 * 1024 * 1024;    // what the system gives a run
constexpr std::size_t kSearch = kStack - 512 * 1024; // the end of a search, and its last steps
constexpr unsigned char kPaint = 0xA5;

struct Search {
    std::string text, pattern, result, reason;
    std::uint64_t used = 0, stack = 0;
};

void* search_on_this_stack(void* argument) {
    auto& search = *static_cast<Search*>(argument);
    heap::live_bytes = heap::peak_bytes = 0;
    heap::recording = true;
    try {
        search.result = pineforge::str_match(search.text, search.pattern);
    } catch (const std::exception& error) {
        const auto* typed = dynamic_cast<const pineforge::RunFailureInfo*>(&error);
        search.reason = typed && typed->run_failure().args ? *typed->run_failure().args : error.what();
    }
    heap::recording = false;
    search.used = heap::peak_bytes;
    return nullptr;
}

// Runs the search on a painted stack of its own, with a page below it that
// nothing may touch.
bool run(Search& search) {
    const auto page = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
    void* block = ::mmap(nullptr, page + kStack, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (block == MAP_FAILED || ::mprotect(block, page, PROT_NONE)) return false;
    auto* stack = static_cast<unsigned char*>(block) + page;
    std::memset(stack, kPaint, kStack);
    pthread_attr_t attributes;
    pthread_t thread;
    const bool ran = !pthread_attr_init(&attributes) && !pthread_attr_setstack(&attributes, stack, kStack)
        && !pthread_create(&thread, &attributes, search_on_this_stack, &search)
        && !pthread_join(thread, nullptr);
    const auto* deepest = std::find_if(stack, stack + kStack, [](unsigned char c) { return c != kPaint; });
    search.stack = static_cast<std::uint64_t>(stack + kStack - deepest);
    ::munmap(block, page + kStack);
    return ran;
}

bool long_text(std::string text, const char* pattern, const std::string& result) {
    Search search{std::move(text), pattern, {}, {}};
    if (!run(search)) {
        std::cerr << "NOT COMPARED no thread for " << pattern << '\n';
        return false;
    }
    const auto counted = pineforge::detail::text_search_bytes(search.pattern.size());
    std::cout << pattern << " counted=" << counted << " used=" << search.used << " counted/used="
              << static_cast<double>(counted) / static_cast<double>(search.used)
              << " stack=" << search.stack << ' '
              << (search.reason.empty() ? "result" : search.reason) << '\n';
    const bool ended = search.reason.empty() ? search.result == result
                                             : search.reason == R"({"reason":"regex_resource_limit"})";
    // A library without an end of its own has no number to compare.
    if (ended && search.stack <= kSearch && (!counted || search.used <= counted)) return true;
    std::cerr << "FAIL " << pattern << ": expected a result or regex_resource_limit, a stack of at most "
              << kSearch << " and at most " << counted << " bytes\n";
    return false;
}

std::string plain(const std::string& text, const std::string& pattern) {
    std::smatch match;
    const std::regex re(pattern);
    if (!std::regex_search(text, match, re)) return "";
    // expectation corrected: first capture -> whole match, because TradingView
    // returns the full text found by the search.
    return match.str();
}

bool usual_patterns() {
    const struct { const char *text, *pattern; } rows[] = {
        {"abc123def456", "[0-9]+"},
        {"price: 42.5", "price: ([0-9.]+)"},
        {"abc123", "^([a-z]+)([0-9]+)$"},
        {"lowerCASE", "[A-Z]+"},
        {"VENUE01:ABCQUOT", "(\\w+):(\\w+)"},
        {"MARKET:ABCD", "^[^:]+"},
        {"ABC XYZ PERP", "\\bXYZ\\b"},
        {"on 2024-01-31 at", "\\d{4}-\\d{2}-\\d{2}"},
        {"go short now", "(long|short)"},
        {"payload=abc; other=xyz;", "(?:payload|other)=([a-z0-9]+);"},
        {"aaab", "a*?b"},
        {"aaaa", "(a+)+$"},
        {"risk 25% of 100", "(\\d+)(?=%)"},
        {"DEFXYZ", "^(?!ABC).*"},
        {"hello", "([a-z])\\1"},
        {"tail  ", "\\s+$"},
        {"", "x?"},
        {"123abc", "[[:alpha:]]+"},
        {"1,234,567", "(\\d{1,3})(,\\d{3})*"},
        {"value -0.75", "[-+]?\\d*\\.\\d+"},
        {"letters only", "[0-9]+"},
    };
    bool ok = true;
    for (const auto& row : rows) {
        const auto expected = plain(row.text, row.pattern), result = pineforge::str_match(row.text, row.pattern);
        if (result == expected) continue;
        std::cerr << "FAIL " << row.pattern << " in '" << row.text << "': '" << result << "' expected '"
                  << expected << "'\n";
        ok = false;
    }
    return ok;
}
} // namespace

int main() {
    const std::string body(kLongest - 1, 'a');
    bool ok = usual_patterns();
    ok &= long_text(body + "x", ".*x", body + "x");
    // expectation corrected: "a" -> body + "c", because the whole match
    // on TradingView includes every repetition and the final "c".
    ok &= long_text(body + "c", "(a|b)*c", body + "c");
    ok &= long_text(body + "c", "((a)|(b))*c", body + "c");
    // Every start is a new search. The stack that it used is free again.
    ok &= long_text(body + "7", "[0-9]", "7");
    // Many optional parts go deep at the end of a text, without one more character.
    ok &= long_text("", "(x?){16000}", "");
    return ok ? 0 : 1;
}
