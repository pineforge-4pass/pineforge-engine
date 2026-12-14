// Recorded (V mixed.tsv:8519): A named stop covers both shorts even when the second entry comes later.
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
namespace ps = pineforge::source;

int checks = 0;
int failures = 0;
#define CHECK(condition) do {                                                  \
    ++checks;                                                                  \
    if (!(condition)) {                                                        \
        ++failures;                                                            \
        std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
    }                                                                          \
} while (false)

constexpr double kNa = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kStart = 1736121600000LL;

struct Outcome {
    std::vector<std::uint64_t> observations;
    std::vector<double> positions;
    std::vector<Trade> trades;
    std::string error;
    double open = 0.0;
    double equity = 0.0;
};

class Host final : public ps::PineStrategyHost {
public:
    explicit Host(bool recording) {
        ps::PineStrategyConfig config;
        config.initial_capital = 10000.0;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.pyramiding = 2;
        config.commission_value = 0.0;
        config.margin_long = config.margin_short = 100.0;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_margin_call_enabled(true);
        set_broker_state_hash_recording(recording);
    }

    void on_source_bar(const Bar&) override {
        observe();
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("S", false, kNa, kNa, 40.0);
        if (i == 1) {
            // The stop stands before the second entry is even requested.
            strategy_exit("X", "S", kNa, 105.0, kNa, kNa, kNa, 100.0, {}, 40.0);
            strategy_entry("S", false, kNa, kNa, 40.0);
        }
        if (i == 5) {
            // The gap puts the all-in buy beyond its budget.
            strategy_entry("L", true);
            strategy_close("S", "Reverse to Long");
        }
    }

    void observe() {
        BrokerStateHashSink f;
        f.i(pine_bar_index());
        f.d(live_position_size());
        f.d(position_avg_price());
        f.d(current_equity());
        f.i(trade_count());
        const int pending = pending_order_count();
        f.i(pending);
        for (int i = 0; i < pending; ++i) {
            double stop = kNa, limit = kNa, trail = kNa;
            f.i(pending_order_effective_levels(i, &stop, &limit, &trail));
            f.d(stop); f.d(limit); f.d(trail);
        }
        out_.observations.push_back(f.h);
        out_.positions.push_back(live_position_size());
        if (pine_bar_index() == 2) {
            CHECK(pending == 2);
            for (int i = 0; i < pending; ++i) {
                pf_pending_order_v1_t order{};
                CHECK(pending_intent_view().copy_v1(i, &order) == 0);
                CHECK(std::string(order.id) == "X" && std::string(order.from_entry) == "S");
                CHECK(order.is_long && order.qty == 40.0 && order.stop_price == 105.0);
            }
        }
        if (pine_bar_index() >= 3) CHECK(pending == 0);
    }

    Outcome finish() {
        out_.error = last_error();
        out_.open = live_position_size();
        out_.equity = current_equity();
        for (int i = 0; i < trade_count(); ++i) out_.trades.push_back(get_trade(i));
        return out_;
    }

private:
    Outcome out_;
};

std::vector<Bar> tape() {
    std::vector<Bar> bars;
    const auto add = [&](double o, double h, double l, double c) {
        bars.push_back({o, h, l, c, 1.0,
            kStart + static_cast<std::int64_t>(bars.size()) * 86400000LL});
    };
    add(100.0, 100.2, 99.8, 100.0);
    add(100.0, 100.2, 99.8, 100.0);
    add(100.0, 100.2, 99.8, 100.0); // both same-id lots are now open
    add(100.0, 105.2, 99.8, 105.0); // both stops fill
    add(105.0, 105.2, 104.8, 105.0);
    add(105.0, 105.2, 104.8, 105.0); // ask for a long
    add(160.0, 160.2, 159.8, 160.0); // too expensive at the open
    add(160.0, 160.2, 159.8, 160.0);
    add(160.0, 175.0, 159.8, 175.0);
    add(175.0, 175.0, 175.0, 175.0);
    add(175.0, 175.0, 175.0, 175.0);
    return bars;
}

Outcome run(bool magnifier, bool recording) {
    Host host(recording);
    const auto bars = tape();
    host.run(bars.data(), static_cast<int>(bars.size()), "1D", "",
             magnifier, 4, MagnifierDistribution::ENDPOINTS);
    return host.finish();
}

std::uint64_t trade_digest(const std::vector<Trade>& trades) {
    BrokerStateHashSink f;
    f.u(trades.size());
    for (const auto& t : trades) {
        f.i(t.entry_time); f.i(t.exit_time); f.d(t.entry_price); f.d(t.exit_price);
        f.d(t.qty); f.d(t.pnl); f.d(t.pnl_pct); f.b(t.is_long);
        f.i(t.entry_bar_index); f.i(t.exit_bar_index); f.s(t.entry_id); f.s(t.exit_id);
        f.s(t.entry_comment); f.s(t.exit_comment); f.b(t.exit_from_bracket);
        f.d(t.max_runup); f.d(t.max_drawdown); f.d(t.commission);
        f.u(t.entry_incarnation); f.b(t.open_at_end);
        f.u(static_cast<std::uint64_t>(t.close_cause));
    }
    return f.h;
}

void check_path(const Outcome& out) {
    CHECK(out.error.empty());
    // Derived, not measured (rule 23, What the calculation sees; probe K1R-1, read by 16:15): both stops fill on bar 3 and the rejected buy leaves the position flat.
    const std::vector<double> positions{0, -40, -80, 0, 0, 0, 0, 0, 0, 0, 0};
    CHECK(out.positions == positions);
    CHECK(out.open == 0.0);
    // Derived, not measured (rule 17, Equity; probe K1R-2, read by 16:15): equity falls by the losses on the two shorts.
    CHECK(out.equity == 10000.0 - 2 * 40.0 * (105.0 - 100.0));
    // Derived, not measured (rule 15, What a fill closes; probe K1R-3, read by 16:15): the two stops leave no short for a margin call and the buy fails.
    CHECK(out.trades.size() == 2);
    if (out.trades.size() != 2) return;
    CHECK(out.trades[0].entry_incarnation != out.trades[1].entry_incarnation);
    for (std::size_t i = 0; i < out.trades.size(); ++i) {
        const auto& trade = out.trades[i];
        CHECK(!trade.is_long && !trade.open_at_end && trade.exit_from_bracket);
        CHECK(trade.entry_id == "S" && trade.exit_id == "X");
        CHECK(trade.entry_bar_index == static_cast<int>(i) + 1);
        CHECK(trade.entry_incarnation != 0 && trade.entry_price == 100.0);
        CHECK(trade.exit_bar_index == 3 && trade.exit_price == 105.0);
        // Derived, not measured (rule 10 Units of an exit, and the look at a lot's exits, + the closed trade's profit computed from its fill rows; probe K1R-4, read by 16:15): each stop closes its full lot at a loss.
        CHECK(trade.qty == 40.0 && trade.pnl == -200.0);
    }
}

void named_stop_covers_both_lots() {
    for (bool magnifier : {false, true}) {
        const auto plain = run(magnifier, false);
        const auto recorded = run(magnifier, true);
        check_path(plain);
        check_path(recorded);
        CHECK(plain.observations == recorded.observations);
        CHECK(trade_digest(plain.trades) == trade_digest(recorded.trades));
        CHECK(plain.open == recorded.open);
        CHECK(plain.equity == recorded.equity);
    }
}
} // namespace

int main() {
    named_stop_covers_both_lots();
    std::printf("test_k1_closed_origin_margin_revival: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
