// Hold one lot across changing marks. Exercise the same account looks on
// the release host and on the order machine, with only two orders per run.
#include <pineforge/source/pine_strategy_host.hpp>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <vector>

namespace {
constexpr int bars = 131072;

struct Host final : pineforge::source::PineStrategyHost {
    Host() {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 10000;
        config.margin_long = 100;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
    }

    void on_source_bar(const pineforge::Bar&) override {
        const int i = seen++;
        const double expected = i > 0 && i < bars - 1 ? 1.0 : 0.0;
        if (live_position_size() != expected && first_bad < 0) first_bad = i;
        if (i == 0) strategy_order("buy", true, 1);
        if (i == bars - 2) strategy_order("sell", false, 1);
    }

    int seen = 0;
    int first_bad = -1;
};
} // namespace

int main(int argc, char** argv) {
    char* end = nullptr;
    const double reference = argc == 2 ? std::strtod(argv[1], &end) : 0;
    if (argc > 2 || (argc == 2 && (*end || !std::isfinite(reference) || reference <= 0))) {
        std::cerr << "usage: bench_book_step [v1.16.0-ns-per-bar]\n";
        return 2;
    }
    std::vector<pineforge::Bar> input(bars);
    for (int i = 0; i < bars; ++i) {
        const double open = 100 + (i % 32) * 0.25;
        input[i] = {open, open + 2, open - 1, open + 0.5, 1, 1'704'067'200'000LL + i * 60'000LL};
    }

    Host host;
    const auto start = std::chrono::steady_clock::now();
    host.run(input.data(), bars, "1", "1");
    const auto elapsed = std::chrono::steady_clock::now() - start;
    if (!host.last_error().empty() || host.seen != bars || host.first_bad >= 0 || host.trade_count() != 1) {
        std::cerr << "NOT COMPARED bars=" << host.seen << '/' << bars << " first_bad=" << host.first_bad
                  << " trades=" << host.trade_count() << "/1 error=" << host.last_error() << '\n';
        return 1;
    }
    const auto trade = host.get_trade(0);
    if (!trade.is_long || trade.qty != 1 || trade.entry_price != input[1].open ||
        trade.exit_price != input.back().open) {
        std::cerr << "NOT COMPARED long=" << trade.is_long << " qty=" << trade.qty
                  << " entry=" << trade.entry_price << " exit=" << trade.exit_price << '\n';
        return 1;
    }
    const double ns = std::chrono::duration<double, std::nano>(elapsed).count() / bars;
    std::cout << std::setprecision(12) << "BOOK_STEP bars=" << bars << " ns_per_bar=" << ns;
    if (reference) std::cout << " ratio=" << ns / reference;
    std::cout << '\n';
    return reference && ns > 1.05 * reference ? 1 : 0;
}
