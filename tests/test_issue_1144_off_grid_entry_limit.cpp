#include <array>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>
#include <unistd.h>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

namespace {
using namespace pineforge;

using Bars = std::array<Bar, 7>;

Bar bar(int index, double low, double high) {
    Bar b{};
    b.timestamp = 1'800'000'000'000LL + index * 900'000LL;
    b.open = b.close = 64.00;
    b.low = low;
    b.high = high;
    b.volume = 200.0;
    return b;
}

class HalfTickEntry final : public source::PineStrategyHost {
public:
    HalfTickEntry(bool is_long, int ticks) : is_long_(is_long) {
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 40'000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.pyramiding = 1;
        cfg.commission_value = 0.0;
        cfg.slippage = 0;
        configure_pine_strategy(cfg);
        syminfo_mintick_ = 0.01;
        set_syminfo_metadata("backtest_fill_limits_assumption", static_cast<double>(ticks));
    }

    void on_source_bar(const Bar& b) override {
        if (bar_index_ == 0) {
            // 0.125 is exactly representable and lies halfway between two cents.
            const double limit = b.close + (is_long_ ? -0.125 : 0.125);
            strategy_entry("E", is_long_, limit, std::numeric_limits<double>::quiet_NaN(), 1.0);
        } else if (bar_index_ == 5 && position_side_ != PositionSide::FLAT) {
            strategy_close("E");
        }
    }

private:
    bool is_long_;
};

int check_io(int result, const char* operation) {
    if (result < 0) {
        std::perror(operation);
        std::exit(EXIT_FAILURE);
    }
    return result;
}

std::string run_with_stderr(HalfTickEntry& strategy, const Bars& bars) {
    int fds[2];
    check_io(::pipe(fds), "pipe");
    check_io(std::fflush(stderr), "flush stderr");
    const int saved = check_io(::dup(STDERR_FILENO), "save stderr");
    check_io(::dup2(fds[1], STDERR_FILENO), "redirect stderr");
    ::close(fds[1]);
    const auto restore = [&] {
        check_io(std::fflush(stderr), "flush stderr");
        check_io(::dup2(saved, STDERR_FILENO), "restore stderr");
        ::close(saved);
    };
    try {
        strategy.run(bars.data(), static_cast<int>(bars.size()));
    } catch (...) {
        restore();
        ::close(fds[0]);
        throw;
    }
    restore();
    std::string output;
    char buf[512];
    for (;;) {
        const int n = static_cast<int>(::read(fds[0], buf, sizeof(buf)));
        if (n < 0 && errno == EINTR) continue;
        check_io(n, "read stderr");
        if (n == 0) break;
        output.append(buf, static_cast<std::size_t>(n));
    }
    ::close(fds[0]);
    return output;
}

bool check_row(const char* name, bool is_long, int ticks, const Bars& bars,
               int expected_bar, double expected_price) {
    HalfTickEntry strategy(is_long, ticks);
    const auto err = run_with_stderr(strategy, bars);
    const bool quiet = err.find("off-grid strategy.entry limit") == std::string::npos;
    if (!quiet) std::fprintf(stderr, "%s (N=%d): %s", name, ticks, err.c_str());
    if (strategy.last_run_status() != 0 || strategy.trade_count() != 1) {
        std::fprintf(stderr, "%s (N=%d): expected one trade, got %d; run status %d\n",
                     name, ticks, static_cast<int>(strategy.trade_count()), strategy.last_run_status());
        return false;
    }
    const Trade& trade = strategy.get_trade(0);
    if (trade.entry_bar_index != expected_bar || !(std::abs(trade.entry_price - expected_price) < 1e-9)) {
        std::fprintf(stderr, "%s (N=%d): expected bar %d at %.2f, got bar %d at %.12f\n",
                     name, ticks, expected_bar, expected_price,
                     static_cast<int>(trade.entry_bar_index), trade.entry_price);
        return false;
    }
    if (quiet) std::fprintf(stderr, "%s (N=%d): PASS\n", name, ticks);
    return quiet;
}
} // namespace

int main() {
    const Bars bars{
        bar(0, 63.99, 64.01), bar(1, 63.88, 64.12), bar(2, 63.87, 64.13),
        bar(3, 63.38, 64.62), bar(4, 63.37, 64.63),
        bar(5, 63.99, 64.01), bar(6, 63.99, 64.01),
    };
    int failures = 0;
    // A long can fill on the first touch of the lower tick; measured on TradingView with owned scripts (2026-12-03)
    failures += !check_row("long_0", true, 0, bars, 2, 63.87);
    // A long waits for the full distance below the lower tick; measured on TradingView with owned scripts (2026-12-03)
    failures += !check_row("long_50", true, 50, bars, 4, 63.87);
    // A short can fill on the first touch of the upper tick; measured on TradingView with owned scripts (2026-12-03)
    failures += !check_row("short_0", false, 0, bars, 2, 64.13);
    // A short waits for the full distance above the upper tick; measured on TradingView with owned scripts (2026-12-03)
    failures += !check_row("short_50", false, 50, bars, 4, 64.13);

    auto deep = bars;
    deep[1] = bar(1, 63.30, 64.01);
    // A deep first crossing fills on the same bar at both settings; measured on TradingView with owned scripts (2026-12-03)
    for (int ticks : {0, 50}) {
        failures += !check_row("same_bar", true, ticks, deep, 1, 63.87);
    }
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
