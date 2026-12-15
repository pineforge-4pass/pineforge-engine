// A global stop must cover later openings and disappear when both fill.
#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/source/pine_placement_retention.hpp"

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

struct Leg {
    int targets = 0;
    std::uint64_t origin = 0;
    double qty = 0.0;
};

struct Outcome {
    std::vector<std::uint64_t> observations;
    std::vector<double> positions;
    std::vector<double> exposure;
    std::vector<std::int64_t> cycles;
    std::vector<Leg> legs;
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
        // Arm global X in R's open cycle, before declaring the empty-ID
        // parent on a DIFFERENT signal bar. Its Applied callback binds X
        // without the same-bar re-arm that could replace the original target.
        if (i == 0) strategy_entry("R", false, kNa, kNa, 40.0);
        if (i == 1)
            strategy_exit("X", "", kNa, 105.0, kNa, kNa, kNa, 100.0, {}, 40.0);
        if (i == 2) strategy_entry("", false, kNa, kNa, 40.0);
        if (i == 3) {
            // R is FIFO's older lot. The ordinary close fills at bar 4's
            // 100 open; consume_closed_trade_rows removes R's opened slot.
            strategy_close("R", "Release anchor", 40.0);
        }
        // The measured immediate-close version consumed R's units but kept
        // its opened slot, so S hit the cap of two. Continuous quantities do
        // not enable the ledger-count override. With the ordinary close's
        // normal trade drain, only the parent is counted here; S fills on 5.
        if (i == 4) strategy_entry("S", false, kNa, kNa, 40.0);
        if (i == 8) {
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
        out_.exposure.push_back(adapter_.source_unclosed_qty_for(""));
        out_.cycles.push_back(position_cycle_seq());
        Leg leg;
        for (const auto& lot : native_open_lots(kNa))
            if (lot.entry_label.empty()) leg.origin = lot.entry_incarnation;
        link_.standing_orders([&](const auto& row) {
            if (row.id == "X") {
                CHECK(row.stop == 105 && row.units == 40 && row.buy);
                ++leg.targets;
                leg.qty += row.units;
            }
            return true;
        });
        out_.legs.push_back(leg);
    }

    Outcome finish() {
        out_.error = last_error();
        out_.open = live_position_size();
        out_.equity = current_equity();
        for (int i = 0; i < trade_count(); ++i) out_.trades.push_back(get_trade(i));
        return out_;
    }

private:
    // Observation identity and outputs only; no script decision reads them.
    Outcome out_;
};

struct RetentionSwitch {
    explicit RetentionSwitch(bool retain) : previous(ps::detail::retain_retired_rows()) {
        ps::detail::set_retain_retired_rows(retain);
    }
    ~RetentionSwitch() { ps::detail::set_retain_retired_rows(previous); }
    bool previous;
};

std::vector<Bar> tape() {
    std::vector<Bar> bars;
    const auto add = [&](double o, double h, double l, double c) {
        bars.push_back({o, h, l, c, 1.0,
            kStart + static_cast<std::int64_t>(bars.size()) * 86400000LL});
    };
    add(100.0, 100.2, 99.8, 100.0); // 0: submit R
    add(100.0, 100.2, 99.8, 100.0); // 1: R fills; arm origin-free global X
    add(100.0, 100.2, 99.8, 100.0); // 2: submit the later empty-ID parent
    add(100.0, 100.2, 99.8, 100.0); // 3: parent fills, binds X; close R only
    add(100.0, 100.2, 99.8, 100.0); // 4: R closes; its slot drains; submit S
    add(100.0, 100.2, 99.8, 100.0); // 5: S fills; observe both lots before X
    add(100.0, 105.2, 99.8, 105.0); // 6: both remaining lots reach the global stop
    add(105.0, 105.2, 104.8, 105.0); // 7: flat
    add(105.0, 105.2, 104.8, 105.0); // 8: ask for a long
    add(160.0, 160.2, 159.8, 160.0); // 9: the gap puts it beyond the budget
    add(160.0, 160.2, 159.8, 160.0);
    add(160.0, 175.0, 159.8, 175.0);
    add(175.0, 175.0, 175.0, 175.0);
    add(175.0, 175.0, 175.0, 175.0);
    return bars;
}

Outcome run(bool retain, bool magnifier, bool recording) {
    RetentionSwitch switch_for_run(retain);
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
    CHECK(out.observations.size() == 14);
    CHECK(out.positions.size() == 14);
    CHECK(out.exposure.size() == 14);
    CHECK(out.cycles.size() == 14);
    CHECK(out.legs.size() == 14);
    if (out.positions.size() != 14 || out.exposure.size() != 14
        || out.cycles.size() != 14 || out.legs.size() != 14) return;

    // Measured base binding: R opens on 1; X is origin-free on 2; the empty
    // parent fills on 3. The ordinary close now removes R at bar 4's open.
    CHECK(out.positions[0] == 0.0 && out.positions[1] == -40.0);
    CHECK(out.positions[2] == -40.0 && out.exposure[2] == 0.0);
    CHECK(out.legs[2].targets == 1 && out.legs[2].origin == 0);
    CHECK(out.positions[3] == -80.0 && out.exposure[3] == 40.0);
    CHECK(out.legs[3].targets == 2 && out.legs[3].origin != 0);
    CHECK(out.positions[4] == -40.0 && out.exposure[4] == 40.0);
    // After the normal trade drain, S is admitted on 4 and fills at 100 on 5.
    // This quiet bar MUST show two lots before X closes its FIFO parent on 6.
    CHECK(out.positions[5] == -80.0 && out.exposure[5] == 40.0);
    CHECK(out.legs[5].targets == 2 && out.legs[5].origin == out.legs[3].origin);
    CHECK(out.legs[5].qty == 80);
    // Recorded (V mixed.tsv:15192): rule 9 gives both lots the global stop, closing all 80 at 105.
    CHECK(out.positions[7] == 0.0 && out.exposure[7] == 0.0);
    CHECK(out.cycles[2] != 0 && out.cycles[2] == out.cycles[5]);
    CHECK(out.cycles[5] == out.cycles[7]);
    CHECK(out.legs[7].targets == 0);
    // Derived, not measured: the funds rule rejects the long sized at 105 when the open is 160.
    CHECK(out.positions[10] == 0.0);
    CHECK(out.cycles[7] == out.cycles[10]);
    CHECK(out.legs[10].targets == 0 && out.legs[13].targets == 0);

    int through_x = 0;
    int margins = 0;
    int anchor_closes = 0;
    for (const auto& trade : out.trades) {
        if (trade.close_cause == execution::CloseCause::Liquidation) {
            ++margins;
            // At 175: equity 9800 - 40*75 = 6800; maintenance 7000.
            // The retained engine's 4x shortfall slice is 4*200/175 = 32/7.
            CHECK(trade.entry_id == "S" && trade.entry_bar_index == 5);
            // Back to main's value: no TradingView reading says otherwise; without a declared quantity step a call is not rounded.
            CHECK(trade.qty == 32.0 / 7.0);
        } else if (trade.exit_id == "X") {
            ++through_x;
            CHECK(trade.entry_price == 100.0);
            if (through_x == 1) {
                // Bound parent opens on bar 3 and X closes it at 105 on bar 6.
                CHECK(trade.entry_id.empty() && trade.entry_bar_index == 3);
                CHECK(trade.entry_incarnation == out.legs[3].origin);
                CHECK(trade.exit_bar_index == 6 && trade.exit_price == 105.0);
                CHECK(trade.qty == 40.0);
            } else {
                // Recorded (V mixed.tsv:15192): The second stop belongs to the later short.
                CHECK(trade.entry_id == "S" && trade.entry_bar_index == 5);
                CHECK(trade.entry_incarnation != out.legs[3].origin);
                // Recorded (V mixed.tsv:15192): rule 9 puts the same 105 stop on S before bar 6 reaches it.
                CHECK(trade.exit_bar_index == 6 && trade.exit_price == 105.0);
                // Derived, not measured: rule 10 gives the stop all 40 units before any margin cut.
                CHECK(trade.qty == 40.0);
            }
        } else {
            ++anchor_closes;
            // R opened on bar 1; the ordinary close uses bar 4's 100 open.
            CHECK(trade.entry_id == "R" && trade.entry_bar_index == 1);
            CHECK(trade.exit_bar_index == 4 && trade.qty == 40.0);
            CHECK(trade.entry_price == 100.0 && trade.exit_price == 100.0);
            CHECK(trade.pnl == 0.0);
        }
    }
    // Derived, not measured (rule 21 The margin call: no units held, nothing to cut; probe K1R-5, read by 16:15): The position stays flat after both stops and no margin call trades.
    CHECK(out.positions[7] == 0.0 && out.positions[10] == 0.0);
    CHECK(margins == 0);
    // Derived, not measured: rule 9 closes both lots before the rise to 175 can cause a margin call.
    CHECK(through_x == 2 && margins == 0 && anchor_closes == 1);
    // Derived, not measured: the anchor close and both rule 9 stops give three trades.
    CHECK(out.trades.size() == 3);
    CHECK(out.open == 0.0);
    // Derived, not measured: R breaks even and the two rule 9 stops each lose 40 × (105 - 100).
    CHECK(out.equity == 10000.0 - 2.0 * 40.0 * 5.0);
}

void global_original_revives_on_the_base_and_lane() {
    for (bool magnifier : {false, true}) for (bool recording : {false, true}) {
        const auto retained = run(true, magnifier, recording);
        const auto erased = run(false, magnifier, recording);
        check_path(retained);
        check_path(erased);
        CHECK(erased.observations == retained.observations);
        CHECK(trade_digest(erased.trades) == trade_digest(retained.trades));
        CHECK(erased.open == retained.open);
        CHECK(erased.equity == retained.equity);
        std::printf("G2 magnifier=%d recording=%d: trades=%zu/%zu, "
                    "open=%.17g/%.17g equity=%.17g/%.17g\n",
                    magnifier ? 1 : 0, recording ? 1 : 0,
                    retained.trades.size(), erased.trades.size(), retained.open, erased.open,
                    retained.equity, erased.equity);
    }
}
} // namespace

int main() {
    global_original_revives_on_the_base_and_lane();
    std::printf("test_k1_global_origin_margin_revival: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
