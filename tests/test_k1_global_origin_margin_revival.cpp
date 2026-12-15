// A global stop must cover later openings and disappear when both fill.
#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/source/pine_placement_retention.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <utility>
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
    using Targets = std::vector<std::pair<double, double>>;
    Targets targets;
    std::uint64_t origin = 0;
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
        // Arm X before the unnamed entry. Later lots must inherit the stop
        // without another exit call.
        if (i == 0) strategy_entry("R", false, kNa, kNa, 32.0);
        if (i == 1)
            strategy_exit("X", "", kNa, 128.0, kNa, kNa, kNa, 100.0, {}, 32.0);
        if (i == 2) strategy_entry("", false, kNa, kNa, 32.0);
        if (i == 3) {
            // Closing the oldest lot at the next open makes room for S.
            strategy_close("R", "Release anchor", 32.0);
        }
        if (i == 4) strategy_entry("S", false, kNa, kNa, 32.0);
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
                CHECK(row.stop == 128.0 && row.units == 32.0 && row.buy);
                leg.targets.emplace_back(row.stop, row.units);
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
    add(120.0, 120.5, 119.5, 120.0); // 0: submit R
    add(120.0, 120.5, 119.5, 120.0); // 1: R fills; arm global X
    add(120.0, 120.5, 119.5, 120.0); // 2: submit the unnamed entry
    add(120.0, 120.5, 119.5, 120.0); // 3: it fills; close R only
    add(120.0, 120.5, 119.5, 120.0); // 4: R closes; submit S
    add(120.0, 120.5, 119.5, 120.0); // 5: S fills; observe both stops
    add(120.0, 129.0, 119.0, 128.0); // 6: both lots reach the stop
    add(128.0, 128.5, 127.5, 128.0); // 7: flat
    add(128.0, 128.5, 127.5, 128.0); // 8: ask for a long
    add(192.0, 192.5, 191.5, 192.0); // 9: the gap puts it beyond the budget
    add(192.0, 192.5, 191.5, 192.0);
    add(192.0, 224.0, 191.5, 224.0);
    add(224.0, 224.0, 224.0, 224.0);
    add(224.0, 224.0, 224.0, 224.0);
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

    // X covers R first, then also covers the unnamed entry.
    CHECK(out.positions[0] == 0.0 && out.positions[1] == -32.0);
    CHECK(out.positions[2] == -32.0 && out.exposure[2] == 0.0);
    CHECK(out.legs[2].targets.size() == 1 && out.legs[2].origin == 0);
    CHECK(out.positions[3] == -64.0 && out.exposure[3] == 32.0);
    CHECK(out.legs[3].targets.size() == 2 && out.legs[3].origin != 0);
    CHECK(out.positions[4] == -32.0 && out.exposure[4] == 32.0);
    // After R closes, the unnamed entry and S each have their own stop.
    CHECK(out.positions[5] == -64.0 && out.exposure[5] == 32.0);
    CHECK(out.legs[5].origin == out.legs[3].origin);
    CHECK((out.legs[5].targets == Leg::Targets{{128.0, 32.0}, {128.0, 32.0}}));
    CHECK(out.positions[7] == 0.0 && out.exposure[7] == 0.0);
    CHECK(out.cycles[2] != 0 && out.cycles[2] == out.cycles[5]);
    CHECK(out.cycles[5] == out.cycles[7]);
    CHECK(out.legs[7].targets.empty());
    // The gap makes the long sized at the previous close unaffordable.
    CHECK(out.positions[10] == 0.0);
    CHECK(out.cycles[7] == out.cycles[10]);
    CHECK(out.legs[10].targets.empty() && out.legs[13].targets.empty());

    int through_x = 0;
    int margins = 0;
    int anchor_closes = 0;
    for (const auto& trade : out.trades) {
        if (trade.close_cause == execution::CloseCause::Liquidation) {
            ++margins;
            // If S survived to 224, equity would be 9744 - 32 * 104 = 6416.
            // Maintenance of 7168 would leave a shortfall of 752.
            CHECK(trade.entry_id == "S" && trade.entry_bar_index == 5);
            CHECK(trade.qty == 4.0 * 752.0 / 224.0);
        } else if (trade.exit_id == "X") {
            ++through_x;
            CHECK(trade.entry_price == 120.0);
            if (through_x == 1) {
                CHECK(trade.entry_id.empty() && trade.entry_bar_index == 3);
                CHECK(trade.entry_incarnation == out.legs[3].origin);
                CHECK(trade.exit_bar_index == 6 && trade.exit_price == 128.0);
                CHECK(trade.qty == 32.0);
            } else {
                CHECK(trade.entry_id == "S" && trade.entry_bar_index == 5);
                CHECK(trade.entry_incarnation != out.legs[3].origin);
                CHECK(trade.exit_bar_index == 6 && trade.exit_price == 128.0);
                CHECK(trade.qty == 32.0);
            }
        } else {
            ++anchor_closes;
            CHECK(trade.entry_id == "R" && trade.entry_bar_index == 1);
            CHECK(trade.exit_bar_index == 4 && trade.qty == 32.0);
            CHECK(trade.entry_price == 120.0 && trade.exit_price == 120.0);
            CHECK(trade.pnl == 0.0);
        }
    }
    // Both stops fill before the later rise can trigger a margin call.
    CHECK(out.positions[7] == 0.0 && out.positions[10] == 0.0);
    CHECK(margins == 0);
    CHECK(through_x == 2 && margins == 0 && anchor_closes == 1);
    CHECK(out.trades.size() == 3);
    CHECK(out.open == 0.0);
    CHECK(out.equity == 10000.0 - 2.0 * 32.0 * (128.0 - 120.0));
}

void global_stop_closes_both_lots_before_margin_call() {
    for (bool magnifier : {false, true}) for (bool recording : {false, true}) {
        const auto retained = run(true, magnifier, recording);
        const auto erased = run(false, magnifier, recording);
        check_path(retained);
        check_path(erased);
        CHECK(erased.observations == retained.observations);
        CHECK(trade_digest(erased.trades) == trade_digest(retained.trades));
        CHECK(erased.open == retained.open);
        CHECK(erased.equity == retained.equity);
        std::printf("magnifier=%d recording=%d: trades=%zu/%zu, "
                    "open=%.17g/%.17g equity=%.17g/%.17g\n",
                    magnifier ? 1 : 0, recording ? 1 : 0,
                    retained.trades.size(), erased.trades.size(), retained.open, erased.open,
                    retained.equity, erased.equity);
    }
}
} // namespace

int main() {
    global_stop_closes_both_lots_before_margin_call();
    std::printf("test_k1_global_origin_margin_revival: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
