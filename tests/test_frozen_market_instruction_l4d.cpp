// A29 native-route twin: frozen transaction facts come from real source commands.
#include "order_link_replay.hpp"
#include "l8d_twin_support.hpp"

#include <cstdio>
#include <functional>
#include <stdexcept>

using namespace pineforge;
using namespace pineforge::l8d_test;

namespace {
int failures = 0;
#define CHECK(value) do { if (!(value)) { ++failures; std::fprintf(stderr, "FAIL %d %s\n", __LINE__, #value); } } while (0)

void expect_throw(const std::function<void()>& make) {
    try { make(); CHECK(false); }
    catch (const std::runtime_error&) {}
}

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
    Probe() { configure_pine_strategy(fixed_config(10'000.0, 1.0, 1)); set_margin_call_enabled(false); }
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
        configure_pine_strategy(fixed_config(10'000.0, 1.0, 1));
        set_margin_call_enabled(false);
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
        configure_pine_strategy(fixed_config(10'000.0, 1.0, 1));
        set_margin_call_enabled(false);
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
        configure_pine_strategy(fixed_config(10'000.0, 1.0, 1));
        set_margin_call_enabled(false);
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
} // namespace

int main() {
    expect_throw([] { throw std::runtime_error("frozen validation"); });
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
    }

    // hash_and_mirror_live_facts, the target id (ported, see LongTargetProbe).
    LongTargetProbe longer; longer.run(bars, 3, "1", "1");
    CHECK(longer.last_error().empty());
    const pf_pending_order_v1_t* targeted = nullptr;
    for (const auto& row : longer.rows)
        if (std::string(row.id).rfind("__close__", 0) == 0) targeted = &row;
    CHECK(targeted != nullptr);
    std::uint64_t expected = 1469598103934665603ULL;
    for (unsigned char ch : longer.target) { expected ^= ch; expected *= 1099511628211ULL; }
    CHECK(targeted && targeted->pine_frozen_market_instruction_target_id_truncated == 1);
    CHECK(targeted && std::string(targeted->pine_frozen_market_instruction_target_id)
                          == longer.target.substr(0, 63));
    CHECK(targeted && targeted->pine_frozen_market_instruction_target_id_hash64 == expected);
    return failures == 0 ? 0 : 1;
}
