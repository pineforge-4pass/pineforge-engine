// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <iostream>
#include <limits>

namespace {
using namespace pineforge;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

enum class Finish { SameTick, NextTick, Cleanup };
struct Row {
    const char* name;
    int w, v;
    Finish finish;
};

// After a partial exit, check when and at what price the loss limit
// or the script closes the remaining position. Each row applies to both
// sides and both timings; the prices and fees below give its crossings
// exactly.
// expectation corrected: 6 units, 15.5 cap, R cuts 4+1 -> 7 units, 17.5 cap, R cuts 5+1,
// because R must reach the limit at V's look, before V posts.
constexpr int entry_units = 7;
// Derived from rule 22 with rule 21a's look.
constexpr Row rows[] = {
    {"P", 5, 0, Finish::NextTick},
    {"Q", 1, 1, Finish::Cleanup},
    {"R", 5, 1, Finish::SameTick},
    {"T", 3, 1, Finish::NextTick},
};

struct Strategy final : source::PineStrategyHost {
    Strategy(Row plan, int side, bool on_close)
        : row(plan), direction(side), send_bar(on_close ? 2 : 1) {
        source::PineStrategyConfig config;
        config.initial_capital = 10'000;
        config.process_orders_on_close = on_close;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.25);
        set_syminfo_metadata("qty_step", 1);
        set_syminfo_pointvalue(1);
        set_pine_risk_max_intraday_loss(17.5, false);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("A", direction > 0, none, none, entry_units);
        if (pine_bar_index() == send_bar) {
            const auto cut = [&](const char* id, int units) {
                strategy_exit(id, "A", none, 100 - direction, none, none, none, 100, id, units, id);
            };
            cut("W", row.w);
            if (row.v) cut("V", row.v);
        }
        if (pine_bar_index() == 3) strategy_close("A", "cleanup");
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.request().comment == source::kIntradayLossComment)
            loss_phase = fill.cursor.point.path_phase;
    }

    Row row;
    int direction, send_bar;
    NativePathPhase loss_phase = NativePathPhase::None;
};

bool check(Row row, int direction, bool on_close) {
    // Seven entry fees and a one-point move lose 14. The look after V
    // counts what is still held and what W posted, not V's result and fee.
    const double cut = 100 - direction;
    const double next = cut - direction * 0.25;
    const double cleanup = cut + direction * 0.25;
    const Bar bars[] = {
        {100, 100, 100, 100, 1, 60'000},
        {100, 100, 100, 100, 1, 120'000},
        {100, direction > 0 ? 100 : cut, direction > 0 ? cut : 100, cut, 1, 180'000},
        {cut, direction > 0 ? cut + 0.5 : next, direction > 0 ? next : cut - 0.5,
         cleanup, 1, 240'000},
        {cleanup, cleanup, cleanup, cleanup, 1, 300'000},
    };
    Strategy s(row, direction, on_close);
    s.run(bars, 5, "1", "1");
    const auto label = [&]() -> std::ostream& {
        return std::cerr << row.name << (direction > 0 ? " long" : " short")
                         << (on_close ? " close" : " intrabar");
    };
    const std::size_t count = row.v ? 3 : 2;
    if (s.last_run_status() || !s.last_error().empty() || s.closed_trade_count() != count) {
        label() << " NOT COMPARED: expected status 0, no error and " << count << " closes, got "
                << s.last_run_status() << " '" << s.last_error() << "' and "
                << s.closed_trade_count() << '\n';
        return false;
    }
    const auto expect = [&](std::size_t i, int qty, const char* comment, int bar, double price) {
        const auto t = s.closed_trade(i);
        const bool forced = t.close_cause == execution::CloseCause::RiskLimit;
        if (t.entry_id == "A" && t.is_long == (direction > 0) && t.entry_price == 100
            && t.qty == qty && t.exit_comment == comment && t.exit_bar_index == bar
            && t.exit_price == price && forced == (t.exit_comment == source::kIntradayLossComment))
            return true;
        label() << " FAIL trade " << i << ": expected " << comment << ' ' << qty << " on bar "
                << bar << '@' << price << ", got " << t.exit_comment << ' ' << t.qty << " on bar "
                << t.exit_bar_index << '@' << t.exit_price << ", risk " << forced << '\n';
        return false;
    };
    bool ok = expect(0, row.w, "W", 2, cut);
    if (row.v) ok &= expect(1, row.v, "V", 2, cut);
    const int left = entry_units - row.w - row.v;
    if (row.finish == Finish::Cleanup) {
        ok &= expect(count - 1, left, "cleanup", on_close ? 3 : 4, cleanup);
        return ok;
    }
    const bool same = row.finish == Finish::SameTick;
    ok &= expect(count - 1, left, source::kIntradayLossComment,
                 same && !on_close ? 2 : 3, same ? cut : next);
    const auto extreme = direction > 0 ? NativePathPhase::Low : NativePathPhase::High;
    const auto phase = same && on_close ? NativePathPhase::Open : extreme;
    if (s.loss_phase != phase) {
        label() << " FAIL: expected loss phase " << static_cast<int>(phase)
                << ", got " << static_cast<int>(s.loss_phase) << '\n';
        return false;
    }
    return ok;
}
} // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows)
        for (int side : {1, -1})
            for (bool on_close : {false, true}) ok &= check(row, side, on_close);
    return ok ? 0 : 1;
}
