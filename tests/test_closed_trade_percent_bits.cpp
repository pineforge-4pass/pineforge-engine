// SPDX-License-Identifier: Apache-2.0
// The profit in percent of a closed trade, to the last bit. A script's follows the rule of an open
// trade: what the trade has won less the fee of its close, then less that of its entry. A program
// that reckons in plain numbers gets its finished profit over the same cost, as pineforge.h says.
// The prices here are made up.
//
// Red before: the script's return started from the finished profit too, where the fee of the entry
// goes first.
#include <pineforge/native_host.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdio>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr double tick = 0.01;
// The script pays 7 for an order. The first of three units that is sold has paid 2.333333333 of
// it and the other two 4.666666667, each in ten digits. Each of the two sales pays 7 again.
constexpr double fee = 7, fee_of_one = 2.333333333, fee_of_two = 4.666666667;
constexpr int rounds = 24, bars_of_round = 4, trades_of_run = 2 * rounds;
int reads = 0, failures = 0;

void same(const char* who, bool buy, int trade, double got, double expected) {
    ++reads;
    if (got == expected) return;
    ++failures;
    std::fprintf(stderr, "%s, %s, trade %d: expected %.17g percent, got %.17g\n", who, buy ? "long" : "short",
                 trade, expected, got);
}

// What a trade has won less the fee of its close and then that of its entry, over its cost.
double closing_fee_first(bool buy, double entry, double exit, double units, double paid, double closing) {
    const double opened = entry * units, closed = exit * units;
    return ((buy ? closed - opened : opened - closed) - closing - paid) / (opened + paid) * 100;
}

struct Script final : source::PineStrategyHost {
    const bool buy;
    double entry = none, first = none; // of this round: the opening price and that of the first sale

    explicit Script(bool buy) : buy(buy) {
        source::PineStrategyConfig config;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = fee;
        configure_pine_strategy(config);
        set_syminfo_mintick(tick);
    }

    // Each order trades at the next open.
    void on_source_bar(const Bar& bar) override {
        const int round = pine_bar_index() / bars_of_round;
        switch (pine_bar_index() % bars_of_round) {
        case 0: strategy_entry("A", buy, none, none, 3); break;
        case 1: entry = bar.open; strategy_close("A", "", 1); break;
        case 2: first = bar.open; strategy_close("A"); break;
        default:
            compare(2 * round, first, 1, fee_of_one);
            compare(2 * round + 1, bar.open, 2, fee_of_two);
        }
    }

    void compare(int trade, double exit, double units, double paid) const {
        same("script", buy, trade, closed_trade_profit_percent(trade),
             closing_fee_first(buy, entry, exit, units, paid, fee));
    }
};

struct Program final : NativeStrategyHost {
    const double side;

    explicit Program(bool buy) : side(buy ? 1 : -1) {}

    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        switch (context.coordinate.interval_index % bars_of_round) {
        case 0: (void)submit({native_order::Transact{3 * side}, "A", ""}); break;
        case 1: (void)submit({native_order::Transact{-side}, "A", ""}); break;
        case 2: (void)submit({native_order::Transact{-2 * side}, "A", ""}); break;
        }
    }
};

std::vector<Bar> made_up_bars() {
    std::vector<Bar> bars;
    for (int i = 0, last = 10'000; i < rounds * bars_of_round; ++i) {
        const int close = 9'250 + i * 377 % 1'501;
        const int high = std::max(last, close) + i * 53 % 97, low = std::min(last, close) - i * 71 % 89;
        bars.push_back({last * tick, high * tick, low * tick, close * tick, 1,
                        1'704'067'200'000LL + i * 60'000LL});
        last = close;
    }
    return bars;
}

bool finished(const char* who, const BacktestEngine& host) {
    if (host.last_error().empty() && host.closed_trade_count() == trades_of_run) return true;
    std::fprintf(stderr, "NOT COMPARED: expected %d closed trades of the %s, got %zu (%s)\n", trades_of_run, who,
                 host.closed_trade_count(), host.last_error().c_str());
    return false;
}

bool run_program(bool buy, const std::vector<Bar>& bars) {
    Program program(buy);
    NativeRunSpec spec;
    spec.identity = {"closed-trade-percent", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "TEST:RETURN";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 1'000'000;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = tick;
    // A tenth of a percent has more digits than a fee per order, so the order of the two shows.
    spec.fee_kind = NativeFeeKind::Percent;
    spec.fee_value = 0.1;
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    if (program.configure_native(spec).status != NativeSetupStatus::Applied) {
        std::fputs("NOT COMPARED: expected the program's settings to be taken\n", stderr);
        return false;
    }
    program.run(bars.data(), static_cast<int>(bars.size()));
    if (!finished("program", program)) return false;
    int apart = 0; // rows where the script's order of the fees gives another number
    for (int i = 0; i < trades_of_run; ++i) {
        const auto row = program.get_report_trade(i);
        const double expected = row.pnl / (row.entry_price * row.qty + row.entry_commission) * 100;
        apart += expected != closing_fee_first(buy, row.entry_price, row.exit_price, row.qty,
                                               row.entry_commission, row.exit_commission);
        same("program", buy, i, row.pnl_pct, expected);
    }
    if (apart) return true;
    std::fputs("NOT COMPARED: expected a row on which the two orders of the fees part\n", stderr);
    return false;
}
} // namespace

int main() {
    const auto bars = made_up_bars();
    for (const bool buy : {true, false}) {
        Script script(buy);
        script.run(bars.data(), static_cast<int>(bars.size()));
        if (!finished("script", script) || !run_program(buy, bars)) return 1;
    }
    if (reads != 4 * trades_of_run) {
        std::fprintf(stderr, "NOT COMPARED: expected %d reads, got %d\n", 4 * trades_of_run, reads);
        return 1;
    }
    std::printf("%d of %d percentages are right\n", reads - failures, reads);
    return failures ? 1 : 0;
}
