// A29 native-route twin: frozen transaction facts come from real source commands.
#include "order_link_replay.hpp"
#include "l8d_twin_support.hpp"

#include <cstdio>

using namespace pineforge;
using namespace pineforge::l8d_test;

namespace {
int failures = 0;
#define CHECK(value) do { if (!(value)) { ++failures; std::fprintf(stderr, "FAIL %d %s\n", __LINE__, #value); } } while (0)

class PlacementHost : public source::L4dPineHost {
protected:
    double place(const char* id, bool buy, double units) {
        return source::OrderLinkTest::entry_units(link_, id, [&] {
            strategy_entry(id, buy, missing, missing, units);
        });
    }
};

class Probe final : public PlacementHost {
public:
    static constexpr double sell_units = 3.0, buy_units = 2.0;
    Probe() {
        auto config = fixed_config(10'000.0, 1.0, 1);
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
    }
    std::vector<FixtureIntentRow> placed;
    double sell = missing, buy = missing;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        sell = place("S", false, sell_units);
        buy = place("B", true, buy_units);
        placed = source_pending_view();
    }
};

// Ported cancellation_recreation_and_noop. TradingView, recorded 2026-12-13
// with a script that makes the same calls with the same sizes, on both sides:
// Recorded on TradingView (cancellation and recreation reading).
class CancelProbe final : public PlacementHost {
public:
    CancelProbe() {
        auto config = fixed_config(10'000.0, 1.0, 1);
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
    }

    std::vector<FixtureIntentRow> recreated, cancelled, closed, lone, priced;
    std::vector<pf_pending_order_v1_t> recreated_rows;
    double recreated_units = missing;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("A", true, missing, missing, 2.0);
        strategy_entry("B", false, missing, missing, 3.0);
        strategy_cancel("B");
        recreated_units = place("B", false, 4.0);
        recreated = source_pending_view();
        recreated_rows = pending_rows(this);
        strategy_cancel("A");
        strategy_cancel("B");
        cancelled = source_pending_view();
        strategy_close("seed");
        closed = source_pending_view();
        strategy_entry("B", false, missing, missing, 1.0);
        lone = source_pending_view();
        strategy_cancel("B");
        strategy_entry("priced", true, 90.0, missing, 1.0);
        priced = source_pending_view();
    }
};

using IntentRow = source::PineStrategyHost::FixtureIntentRow;

const IntentRow* row_named(const std::vector<IntentRow>& rows, const char* id) {
    for (const auto& row : rows)
        if (row.id == id) return &row;
    return nullptr;
}

class HeldCaptureProbe final : public PlacementHost {
public:
    static constexpr double seed = 3.0, turn = 2.0, back = 4.0, reissue = 5.0;
    explicit HeldCaptureProbe(bool seed_buy) : seed_buy_(seed_buy) {
        auto config = fixed_config(10'000.0, 1.0, 1);
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
    }
    std::vector<pf_pending_order_v1_t> opposite, same, reissued;
    double opposite_units = missing, same_units = missing, reissued_units = missing;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("seed", seed_buy_, missing, missing, seed);
        if (pine_bar_index() != 1) return;
        opposite_units = place("opposite", !seed_buy_, turn);
        opposite = pending_rows(this);
        same_units = place("same", seed_buy_, back);
        same = pending_rows(this);
        reissued_units = place("opposite", !seed_buy_, reissue);
        reissued = pending_rows(this);
    }
private:
    bool seed_buy_;
};

// Ported from the retired test_frozen_market_instruction.cpp
// (hash_and_mirror_live_facts, the target-id part): the close of a held entry
// whose id is 90 characters long names it in 63 characters, flags the
// truncation and hashes the whole id with 64-bit FNV-1a.
class LongTargetProbe final : public source::L4dPineHost {
public:
    LongTargetProbe() {
        auto config = fixed_config(10'000.0, 1.0, 1);
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
    }
    const std::string target = std::string(90, 'x');
    std::vector<pf_pending_order_v1_t> rows;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry(target, true, missing, missing, 3.0);
        if (pine_bar_index() != 1) return;
        strategy_close(target);
        rows = pending_rows(this);
    }
};

class ShortClose final : public source::L4dPineHost {
public:
    ShortClose() { configure_pine_strategy(fixed_config()); }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("S", false, missing, missing, 3);
        if (pine_bar_index() == 1) {
            strategy_close("S");
            const auto rows = pending_rows(this);
            CHECK(rows.size() == 1);
            if (rows.empty()) return;
            const auto& row = rows.front();
            CHECK(row.pine_frozen_market_instruction_kind == 2);
            CHECK(std::strcmp(row.pine_frozen_market_instruction_target_id, "S") == 0);
            CHECK(row.sbmt_close_buy && row.is_long && row.sbmt_close_qty == 3 && row.qty == 3);
            // Rule 7: buying back the short is one market order for the three held units.
            CHECK(row.sbmt_tx_qty == 3 && row.pine_frozen_market_instruction_transaction_units == 3);
        }
        if (pine_bar_index() != 2) return;
        CHECK(live_position_size() == 0 && pending_order_count() == 0);
        // A fresh transaction has no close target, even beside a priced order.
        strategy_entry("next", true, missing, missing, 2);
        strategy_entry("priced", true, 90, missing, 1);
        const auto rows = pending_rows(this);
        const auto* next = find(rows, "next");
        const auto* priced = find(rows, "priced");
        CHECK(next && next->pine_frozen_market_instruction_kind == 1);
        CHECK(next && next->sbmt_tx_qty == 2 && std::isnan(next->sbmt_close_qty));
        CHECK(next && !next->pine_frozen_market_instruction_target_id[0]);
        CHECK(priced && priced->pine_frozen_market_instruction_kind == 0);
        CHECK(priced && std::isnan(priced->sbmt_tx_qty) && std::isnan(priced->sbmt_close_qty));
    }
};
} // namespace

int main() {
    const Bar bars[] = {point(100, 60'000), point(100, 120'000), point(100, 180'000)};
    Probe probe;
    probe.run(bars, 3, "1", "1");
    const auto* sell = row_named(probe.placed, "S");
    const auto* buy = row_named(probe.placed, "B");
    CHECK(probe.last_error().empty());
    CHECK(probe.placed.size() == 2);
    CHECK(sell && !sell->is_long && probe.sell == probe.sell_units); // Derived from rule 4 (machine play); no TradingView reading
    CHECK(sell && sell->frozen_market_transaction_units == probe.sell_units); // Derived from rule 4 (machine play); no TradingView reading
    CHECK(buy && buy->is_long && probe.buy == probe.buy_units); // Derived from rule 4 (machine play); no TradingView reading
    CHECK(buy && buy->frozen_market_transaction_units == probe.buy_units + probe.sell_units); // Derived from rule 4 (machine play); no TradingView reading
    CHECK(probe.live_position_size() == 2.0);
    CHECK(probe.trade_count() == 1);

    // cancelled_entry_stops_counting (ported, see CancelProbe).
    CancelProbe cancel; cancel.run(bars, 3, "1", "1");
    CHECK(cancel.last_error().empty());
    const IntentRow* fresh = row_named(cancel.recreated, "B");
    CHECK(fresh != nullptr);
    CHECK(fresh && !fresh->is_long && cancel.recreated_units == 4.0); // Recorded on TradingView (cancellation and recreation reading).
    CHECK(fresh && fresh->frozen_market_transaction_units == 4.0);
    const auto* fresh_row = find(cancel.recreated_rows, "B");
    CHECK(fresh_row && fresh_row->recreated_after_named_cancelled_entry_incarnation == 0);
    CHECK(cancel.cancelled.empty());
    CHECK(cancel.closed.empty());
    const IntentRow* lone = row_named(cancel.lone, "B");
    CHECK(lone && lone->frozen_market_transaction_units == 1.0);
    const IntentRow* priced = row_named(cancel.priced, "priced");
    CHECK(priced != nullptr);
    CHECK(priced && std::isnan(priced->frozen_market_own_units));
    CHECK(priced && std::isnan(priced->frozen_market_transaction_units));

    for (bool seed_buy : {false, true}) {
        HeldCaptureProbe held(seed_buy);
        held.run(bars, 3, "1", "1");
        CHECK(held.last_error().empty());
        const auto* first = find(held.opposite, "opposite");
        CHECK(first && held.opposite_units == held.turn && first->sbmt_tx_qty == held.turn + held.seed); // Derived from rule 4 (machine play); no TradingView reading
        CHECK(first && first->sbmt_kept_over_cap == 0);
        const auto* kept = find(held.same, "same");
        CHECK(kept && held.same_units == held.back && kept->sbmt_tx_qty == held.back + held.turn); // Derived from rule 4 (machine play); no TradingView reading
        CHECK(kept && kept->sbmt_kept_over_cap == 0); // derived from the cap rule, not measured
        const auto* again = find(held.reissued, "opposite");
        CHECK(again && held.reissued_units == held.reissue && again->sbmt_tx_qty == held.reissue + held.back); // Derived from rule 4 (machine play); no TradingView reading
        // Rules 4 and 6: the second turn put four units back on the seed side before the reissue.
        CHECK(again && again->created_position_side == static_cast<int>(
              seed_buy ? PositionSide::LONG : PositionSide::SHORT));
        // Rule 5: correcting one id leaves the other order working for its original 4 + 2 units.
        const auto* peer = find(held.reissued, "same");
        CHECK(peer && peer->sbmt_tx_qty == 6);
    }

    // hash_and_mirror_live_facts, the target id (ported, see LongTargetProbe).
    LongTargetProbe longer; longer.run(bars, 3, "1", "1");
    CHECK(longer.last_error().empty());
    const pf_pending_order_v1_t* targeted = nullptr;
    for (const auto& row : longer.rows)
        if (std::string(row.id) == "Close entry(s) order strategy.close_0") targeted = &row;
    CHECK(targeted != nullptr);
    CHECK(targeted && !targeted->sbmt_close_buy && !targeted->is_long);
    CHECK(targeted && targeted->sbmt_close_qty == 3 && targeted->qty == 3);
    CHECK(longer.live_position_size() == 0 && longer.trade_count() == 1);
    std::uint64_t expected = 1469598103934665603ULL;
    for (unsigned char ch : longer.target) { expected ^= ch; expected *= 1099511628211ULL; }
    CHECK(targeted && targeted->pine_frozen_market_instruction_target_id_truncated == 1);
    CHECK(targeted && std::string(targeted->pine_frozen_market_instruction_target_id)
                          == longer.target.substr(0, 63));
    CHECK(targeted && targeted->pine_frozen_market_instruction_target_id_hash64 == expected);
    ShortClose short_close;
    short_close.run(bars, 3, "1", "1");
    CHECK(short_close.last_error().empty() && short_close.trade_count() == 1);
    CHECK(short_close.pending_order_count() == 2);
    return failures == 0 ? 0 : 1;
}
