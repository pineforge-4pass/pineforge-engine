// Equal runs must hash equally, and each retained field must affect the hash.
#include "closed_counts_fixture.hpp"
#include "l4d_native_route_guard.hpp"
#include "oracle_fixture_config_shim.hpp"
#define PineStrategyHost L4dPineHost

#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <limits>

using namespace pineforge;

namespace {

int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

class Probe final : public pineforge::source::PineStrategyHost {
public:
    explicit Probe(bool extra) : extra_(extra) {
        initial_capital_ = 10'000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        pyramiding_ = 2;
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("L", true);
        if (extra_ && bar_index_ == 1) {
            const double missing = std::numeric_limits<double>::quiet_NaN();
            strategy_entry("A", true, missing, missing, 1.0);
        }
    }

    void check_cap() {
        const auto capped = [&](int limit) {
            adapter_.set_risk_max_intraday_filled_orders(limit);
            return broker_state_hash();
        };
        const auto base = capped(9);
        CHECK(capped(8) != base);
        CHECK(capped(0) != base);
        CHECK(capped(9) == base);
    }

    void check_fields() {
        const auto baseline = broker_state_hash();
        const auto vary = [&](auto& field, auto replacement, const char* name) {
            const auto saved = field;
            field = replacement;
            if (broker_state_hash() == baseline) {
                std::fprintf(stderr, "FAIL: broker hash ignores %s\n", name);
                ++failures;
            }
            field = saved;
        };
        CHECK(position_side_ == PositionSide::LONG);
        vary(position_side_, PositionSide::SHORT, "position side");
#define VARY(field) vary(field, field + 1, #field)
        VARY(position_entry_price_);
        VARY(position_entry_time_);
        VARY(position_qty_);
        VARY(position_entry_count_);
        VARY(position_open_bar_);
        VARY(position_cycle_seq_);
        VARY(next_position_cycle_seq_);
        VARY(net_profit_sum_);
        VARY(gross_profit_sum_);
        VARY(gross_loss_sum_);
        VARY(open_entry_fee_total_);
        VARY(next_order_incarnation_);
        VARY(broker_fill_event_seq_);
        VARY(account_currency_fx_broker_rate_);
        VARY(max_contracts_held_all_);
        VARY(max_contracts_held_long_);
        VARY(max_contracts_held_short_);
#undef VARY
        // The extremes and the counts can only be read. Change what they are read from.
        const auto best = equity_extremes();
        const double low = min_equity_, peak = max_equity_;
        const auto extremes = [&](double up, double down, double more_low, double more_peak) {
            auto next = best;
            next.runup += up;
            next.drawdown += down;
            keep_extremes(next, low + more_low, peak + more_peak);
            return broker_state_hash() != baseline;
        };
        CHECK(extremes(0, 0, 0, 1));  // max_equity_
        CHECK(extremes(0, 1, 0, 0));  // max_drawdown_
        CHECK(extremes(0, 0, 1, 0));  // min_equity_
        CHECK(extremes(1, 0, 0, 0));  // max_runup_
        CHECK(!extremes(0, 0, 0, 0));
        const int wins = win_trades_count_, losses = loss_trades_count_, evens = eventrades_count_;
        const auto counts = [&](int won, int lost, int even) {
            set_closed_counts(trade_percent_totals(), wins + won, losses + lost, evens + even);
            return broker_state_hash() != baseline;
        };
        CHECK(counts(1, 0, 0) && counts(0, 1, 0) && counts(0, 0, 1) && !counts(0, 0, 0));
        CHECK(broker_state_hash() == baseline);
    }

private:
    bool extra_;
};

}  // namespace

int main() {
    const Bar bars[] = {
        {100, 101, 99, 100, 1, 0},
        {101, 102, 100, 101, 1, 60'000},
        {102, 103, 101, 102, 1, 120'000},
    };
    Probe first(false), second(false), changed(true);
    first.run(bars, 3);
    second.run(bars, 3);
    changed.run(bars, 3);
    CHECK(first.last_error().empty() && second.last_error().empty() && changed.last_error().empty());
    CHECK(first.broker_state_hash() != 0);
    CHECK(first.broker_state_hash() == second.broker_state_hash());
    CHECK(first.broker_state_hash() != changed.broker_state_hash());
    first.check_fields();
    first.check_cap();
    return failures == 0 ? 0 : 1;
}

#undef CHECK
#undef PineStrategyHost
