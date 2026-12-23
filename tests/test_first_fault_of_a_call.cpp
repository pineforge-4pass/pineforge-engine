// SPDX-License-Identifier: Apache-2.0
// Two things are wrong in one call. Recorded on TradingView: a call looks at its id first, then at
// its size or its percent, and an entry or a plain order looks at its side last. The first fault
// stops the script and gives the reason.
#include <pineforge/bar.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <limits>
#include <string>

namespace {
using namespace pineforge;
using Host = source::PineStrategyHost;

constexpr double omitted = std::numeric_limits<double>::quiet_NaN();
constexpr double price = 100;
constexpr double too_large = 2'000'000'000'000; // a call takes 1,000,000,000,000 units at most

struct Row {
    const char* name;
    bool held; // "A" is open at the call; otherwise it still waits
    void (*send)(Host&, bool buy); // buy is the side of "A"
    const char* function;
    const char* code;
    const char* rule;
};

constexpr Row rows[] = {
    {"entry without an id, too large", false,
     [](Host& host, bool buy) { host.strategy_entry("", buy, omitted, omitted, too_large); },
     "strategy.entry", "RE10131", "unsupported_combination"},
    {"order without an id, too large", false,
     [](Host& host, bool buy) { host.strategy_order("", buy, too_large); },
     "strategy.order", "RE10129", "unsupported_combination"},
    {"exit without an id, too large", true,
     [](Host& host, bool buy) {
         host.strategy_exit("", "A", price + (buy ? 10 : -10), omitted, omitted, omitted, omitted,
                            omitted, "", too_large);
     },
     "strategy.exit", "RE10130", "unsupported_combination"},
    {"exit without an id, 150 percent", true,
     [](Host& host, bool buy) {
         host.strategy_exit("", "A", price + (buy ? 10 : -10), omitted, omitted, omitted, omitted, 150);
     },
     "strategy.exit", "RE10130", "unsupported_combination"},
    // Derived: an exit left without a price is the same call.
    {"exit without a price and an id, 150 percent", true,
     [](Host& host, bool) { host.strategy_exit_cancel_bracket("", "A", "", 150); },
     "strategy.exit", "RE10130", "unsupported_combination"},
    {"entry on the other side, too large", false,
     [](Host& host, bool buy) { host.strategy_entry("A", !buy, omitted, omitted, too_large); },
     "strategy.entry", "RE10024", "must_be_positive"},
    {"order on the other side, too large", false,
     [](Host& host, bool buy) { host.strategy_order("A", !buy, too_large); },
     "strategy.order", "RE10024", "must_be_positive"},
};

struct Book final : Host {
    Book(const Row& row, bool buy) : row(row), buy(buy) {
        source::PineStrategyConfig config;
        config.initial_capital = 10'000;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0)
            strategy_order("A", buy, 1, row.held ? omitted : price + (buy ? -10 : 10));
        if (pine_bar_index() != 1) return;
        ready = live_position_size() == (row.held ? (buy ? 1 : -1) : 0)
            && pending_order_count() == (row.held ? 0 : 1);
        row.send(*this, buy);
        returned = true;
    }

    const Row& row;
    const bool buy;
    bool ready = false, returned = false;
};

bool check(const Row& row, bool buy) {
    Book book(row, buy);
    Bar bars[3];
    for (std::size_t i = 0; i < std::size(bars); ++i)
        bars[i] = {price, price, price, price, 1, 60'000LL * static_cast<std::int64_t>(i + 1)};
    book.run(bars, static_cast<int>(std::size(bars)), "1", "1");
    const std::string name = std::string(row.name) + (buy ? ", long" : ", short");
    if (!book.ready) {
        std::cerr << "NOT COMPARED " << name << ": \"A\" is not " << (row.held ? "open" : "waiting")
                  << " at the call, error '" << book.last_error() << "'\n";
        return false;
    }
    const std::string expected = std::string(R"({"argument":")") + row.code + R"(","function":")"
        + row.function + R"(","rule":")" + row.rule + R"("})";
    const std::string code = run_failure_code_of(book), args = run_failure_args_of(book);
    if (!book.returned && book.last_run_status() == 1 && code == "pine_invalid_argument" && args == expected)
        return true;
    std::cerr << "FAIL " << name << ": expected pine_invalid_argument " << expected << ", got '" << code
              << "' " << args << ", call returned " << book.returned << ", status "
              << book.last_run_status() << ", error '" << book.last_error() << "'\n";
    return false;
}
} // namespace

int main() {
    bool ok = true;
    for (const Row& row : rows)
        for (const bool buy : {true, false}) ok = check(row, buy) && ok;
    return ok ? 0 : 1;
}
