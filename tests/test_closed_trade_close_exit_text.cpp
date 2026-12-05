#include <array>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>

#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

namespace {

using pineforge::BacktestEngine;
using pineforge::Bar;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

Bar make_bar(double high, std::int64_t timestamp) {
    Bar bar{};
    bar.open = 100.0;
    bar.high = high;
    bar.low = 99.0;
    bar.close = 100.0;
    bar.volume = 1000.0;
    bar.timestamp = timestamp;
    return bar;
}

class ExitIdStrategy final : public pineforge::source::PineStrategyHost {
public:
    explicit ExitIdStrategy(bool use_bracket) : use_bracket_(use_bracket) {
        configure_pine_strategy(pineforge::source::PineStrategyConfig{});
    }

    using PineStrategyHost::closed_trade_exit_id;
    using PineStrategyHost::closed_trade_exit_id_equals;

    std::string raw_exit_id(int idx) const { return BacktestEngine::closed_trade_exit_id(idx); }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("A", true, kNaN, kNaN, 1.0);
        } else if (bar_index_ == 1) {
            if (use_bracket_)
                strategy_exit("X1", "A", 110.0, kNaN);
            else
                strategy_close("A");
        }
    }

private:
    bool use_bracket_;
};

int failures = 0;

void check(bool ok, const char* expression, int line) {
    if (ok) return;
    std::fprintf(stderr, "FAIL line %d: %s\n", line, expression);
    ++failures;
}

#define CHECK(expr) check((expr), #expr, __LINE__)

}  // namespace

int main() {
    const std::array<Bar, 3> bars{
        make_bar(101.0, 1000), make_bar(101.0, 2000), make_bar(111.0, 3000)
    };

    ExitIdStrategy close(false);
    close.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(close.trade_count() == 1);
    CHECK(close.closed_trade_exit_id(0) == "Close entry(s) order A");
    CHECK(close.closed_trade_exit_id_equals(0, "Close entry(s) order A"));
    CHECK(!close.closed_trade_exit_id_equals(0, "__close__A"));
    CHECK(close.raw_exit_id(0) == "__close__A");

    ExitIdStrategy bracket(true);
    bracket.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(bracket.trade_count() == 1);
    CHECK(bracket.closed_trade_exit_id(0) == "X1");
    CHECK(bracket.closed_trade_exit_id_equals(0, "X1"));

    return failures == 0 ? 0 : 1;
}
