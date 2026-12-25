#pragma once

#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>

namespace equity_runup {
using namespace pineforge;

enum class Example {
    Recovery, High, StopFirst, HighFirst, Together, Limit,
    OpenGain, IntrabarDip, LowGuard, PeakGuard, ChargedHalt, ChargedCrossing, ClosedLoss,
    WaitingSale, LowerLow, HigherPeak, SellWinner, SellLoser, Slipped, SharedFee,
    AddedToLoss, ChargedAddedToLoss
};
constexpr std::int64_t start = 1704067200000LL;
constexpr std::int64_t minute = 60000;

inline void require(bool ok) {
    if (!ok) throw std::runtime_error("unexpected equity excursion");
}

// Mirror around 100 so both sides have the same cash path.
struct Tape {
    bool buy;
    std::vector<Bar> rows;

    double price(double p) const { return buy ? p : 200 - p; }
    void bar(double o, double h, double l, double c) {
        rows.push_back({price(o), price(buy ? h : l), price(buy ? l : h), price(c),
                        1, start + static_cast<std::int64_t>(rows.size()) * minute});
    }
    void flat(double p) { bar(p, p, p, p); }
};

struct Strategy final : source::PineStrategyHost {
    Example example;
    Tape tape;
    int step = 0;
    double seen = 0;
    double percent = 0;
    double seen_drop = 0;
    double drop_percent = 0;

    Strategy(Example which, bool buy) : example(which), tape{buy, {}} {
        source::PineStrategyConfig config;
        config.initial_capital = 1000;
        config.pyramiding = 2;
        if (which == Example::ChargedHalt || which == Example::ChargedCrossing
            || which == Example::WaitingSale || which == Example::SharedFee
            || which == Example::ChargedAddedToLoss) {
            config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
            config.commission_value = which == Example::SharedFee ? 2 : 1;
        }
        config.close_entries_rule_any = which == Example::SellWinner || which == Example::SellLoser;
        if (which == Example::Slipped) {
            config.slippage = 1;
            set_syminfo_mintick(1);
        }
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        seen = max_runup_;
        percent = max_runup_percent();
        seen_drop = max_drawdown_;
        drop_percent = max_drawdown_percent();
        const int i = step++;
        const double missing = std::numeric_limits<double>::quiet_NaN();
        if (i == 0) strategy_entry("a", tape.buy);
        switch (example) {
        case Example::Recovery:
        case Example::High:
        case Example::IntrabarDip:
        case Example::ChargedHalt:
        case Example::Slipped:
        case Example::ClosedLoss:
            if (i == 2) strategy_close("a");
            break;
        case Example::WaitingSale:
            if (i == 1) strategy_close("a");
            break;
        case Example::OpenGain:
            if (i == 4) strategy_close("a");
            break;
        case Example::LowGuard:
        case Example::PeakGuard:
        case Example::LowerLow:
        case Example::HigherPeak:
            if (i == 1) strategy_entry("b", tape.buy);
            if (i == 2) strategy_close("a");
            if (i == (example == Example::LowerLow || example == Example::HigherPeak ? 4 : 3))
                strategy_close("b");
            break;
        case Example::SellWinner:
        case Example::SellLoser:
            if (i == 1) strategy_entry("b", tape.buy);
            if (i == 2) strategy_close("b");
            if (i == 3) strategy_close("a");
            break;
        case Example::StopFirst:
        case Example::HighFirst:
            if (i == 1) strategy_entry("b", tape.buy);
            if (i == 2) strategy_exit("stop", "a", missing, tape.price(95));
            break;
        case Example::Together:
            if (i == 1) strategy_entry("b", tape.buy);
            if (i == 2) strategy_close_all();
            if (i == 3) strategy_entry("c", tape.buy);
            break;
        case Example::SharedFee:
            if (i == 1) strategy_entry("b", tape.buy, missing, missing, 3);
            if (i == 2) strategy_close_all();
            break;
        case Example::AddedToLoss:
        case Example::ChargedAddedToLoss:
            if (i == 1) strategy_entry("b", tape.buy);
            if (i == 2) strategy_close("a");
            if (i == 3) strategy_entry("c", tape.buy);
            if (i == 4) strategy_close_all();
            break;
        case Example::Limit:
        case Example::ChargedCrossing:
            if (i == 1) strategy_exit("limit", "a", tape.price(105), missing);
            break;
        }
    }

    void play() {
        tape.flat(100);
        tape.flat(100);
        switch (example) {
        case Example::Recovery:
            tape.bar(100, 100, 90, 90);
            tape.flat(98);
            break;
        case Example::High:
            tape.bar(100, 101, 97, 97);
            tape.flat(97);
            break;
        case Example::StopFirst:
        case Example::HighFirst:
            tape.flat(100);
            tape.bar(100, example == Example::StopFirst ? 110 : 104, 95, 100);
            break;
        case Example::Together:
            tape.flat(90);
            tape.flat(96);
            tape.bar(96, 104, 96, 96);
            break;
        case Example::SharedFee:
            tape.flat(100);
            tape.flat(110);
            break;
        case Example::Limit:
            tape.bar(100, 108, 100, 100);
            break;
        case Example::OpenGain:
            tape.flat(105);
            tape.flat(103);
            tape.flat(120);
            tape.flat(120);
            break;
        case Example::IntrabarDip:
            tape.bar(100, 102, 95, 102);
            tape.flat(102);
            break;
        case Example::LowGuard:
        case Example::LowerLow:
        case Example::SellWinner:
            tape.flat(90);
            tape.flat(96);
            if (example == Example::LowerLow) tape.flat(92);
            tape.flat(example == Example::SellWinner ? 90 : 100);
            break;
        case Example::PeakGuard:
        case Example::HigherPeak:
        case Example::SellLoser:
            tape.flat(110);
            tape.flat(104);
            if (example == Example::HigherPeak) tape.flat(108);
            tape.flat(example == Example::SellLoser ? 110 : 100);
            break;
        case Example::WaitingSale:
            tape.flat(105);
            break;
        case Example::Slipped:
            tape.flat(103);
            tape.flat(103);
            break;
        case Example::ChargedHalt:
            tape.flat(105);
            tape.flat(105);
            break;
        case Example::ChargedCrossing:
            tape.bar(100, 108, 99, 107);
            break;
        case Example::ClosedLoss:
            tape.flat(93);
            tape.flat(93);
            break;
        case Example::AddedToLoss:
        case Example::ChargedAddedToLoss:
            tape.flat(90);
            tape.flat(95);
            tape.flat(85);
            tape.flat(97);
            break;
        }
        run(tape.rows.data(), static_cast<int>(tape.rows.size()));
        require(last_error().empty());
        const bool second_first = example == Example::SellWinner || example == Example::SellLoser;
        const bool two = second_first || example == Example::Together || example == Example::LowGuard
            || example == Example::PeakGuard || example == Example::LowerLow || example == Example::HigherPeak
            || example == Example::SharedFee;
        const bool three = example == Example::AddedToLoss || example == Example::ChargedAddedToLoss;
        require(closed_trade_count() == (three ? 3u : two ? 2u : 1u));
        if (second_first) require(get_trade(0).entry_id == "b" && get_trade(1).entry_id == "a");
        if (example == Example::Slipped)
            require(get_trade(0).entry_price == tape.price(101) && get_trade(0).exit_price == tape.price(102));
        const bool held = example == Example::Together || example == Example::StopFirst
            || example == Example::HighFirst;
        require(live_position_size() == (held ? (tape.buy ? 1 : -1) : 0));
    }

    pf_equity_stats_t report(bool kept = true) const {
        ReportC result{};
        fill_report(&result);
        const bool has_curve = result.equity_curve_len > 0 && result.equity_curve;
        const auto stats = result.metrics.equity;
        BacktestEngine::free_report(&result);
        require(has_curve == kept);
        return stats;
    }

    void check(double rise, double low = 1000) const {
        const auto stats = report();
        require(seen == rise && max_runup_ == rise);
        // expectation corrected: rise / 1000 -> rise / (low + rise),
        // because these paths reach their best percentage at that high.
        require(percent == rise / (low + rise) * 100);
        require(stats.max_equity_runup == rise);
        // These percentage winners can occur between points on the fill curve.
        require(stats.max_equity_runup_pct == rise / (low + rise) * 100);
    }

    double drawdown() const { return max_drawdown_; }
    void check_drop(double drop, double peak = 1000) const {
        const auto stats = report();
        require(seen_drop == drop && drawdown() == drop);
        // expectation corrected: drop / 1000 -> drop / peak, because
        // HigherPeak books 4 less an open loss of 2 before the drop of 8.
        require(drop_percent == drop / peak * 100);
        require(stats.max_equity_drawdown == drop);
        require(stats.max_equity_drawdown_pct == drop / peak * 100);
    }
    double replace_tail(double equity) {
        auto* tail = last_equity_point();
        require(tail != nullptr);
        const double old = tail->equity;
        tail->equity = equity;
        refold_equity_tail();
        return old;
    }
};

inline void both_sides(Example which, double rise, double low = 1000) {
    for (bool buy : {true, false}) {
        Strategy strategy(which, buy);
        strategy.play();
        strategy.check(rise, low);
    }
}

inline void both_extremes(Example which, double rise, double drop, double low = 1000,
                          double peak = 1000) {
    for (bool buy : {true, false}) {
        Strategy strategy(which, buy);
        strategy.play();
        strategy.check(rise, low);
        strategy.check_drop(drop, peak);
    }
}
} // namespace equity_runup
