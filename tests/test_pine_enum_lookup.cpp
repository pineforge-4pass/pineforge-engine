#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_policy_support.hpp>

#include <cstdio>
#include <stdexcept>
#include <string>

int main() {
    using pineforge::source::pine_enum_str_at;
    const std::string labels[] = {"first", "last"};
    int failures = 0;
    const auto rejected = [](const std::string* table, std::size_t size, int index) {
        try {
            (void)pine_enum_str_at(table, size, index);
        } catch (const std::runtime_error& error) {
            const auto failure = pineforge::classify_run_failure(error);
            return failure.code == pineforge::RunFailureCode::pine_array_error
                && failure.args
                && *failure.args == R"({"method":"get","reason":"index_out_of_bounds"})";
        }
        return false;
    };
    // Derived from the rule; the old value had no TradingView reading.
    if (!rejected(labels, 2, -1) || !rejected(labels, 2, 2)) {
        std::fprintf(stderr, "FAIL: invalid ordinal did not fail a checked lookup\n");
        ++failures;
    }
    // Derived from the rule; the old value had no TradingView reading.
    if (!rejected(nullptr, 2, 0) || !rejected(labels, 0, 0)) {
        std::fprintf(stderr, "FAIL: absent table did not fail a checked lookup\n");
        ++failures;
    }
    if (&pine_enum_str_at(labels, 2, 0) != &labels[0]
        || &pine_enum_str_at(labels, 2, 1) != &labels[1]) {
        std::fprintf(stderr, "FAIL: enum lookup must name an existing member\n");
        ++failures;
    }
    return failures != 0;
}
