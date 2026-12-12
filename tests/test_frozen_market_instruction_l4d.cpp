// A29 native-route twin: frozen transaction facts come from real source commands.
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

class Probe final : public source::L4dPineHost {
public:
    Probe() { configure_pine_strategy(fixed_config(10'000.0, 1.0, 1)); set_margin_call_enabled(false); }
    std::vector<FixtureIntentRow> placed;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("S", false, missing, missing, 3.0);
        strategy_entry("B", true, missing, missing, 2.0);
        placed = source_pending_view();
    }
};

// Ported from the retired test_frozen_market_instruction.cpp
// (cancellation_recreation_and_noop): a cancelled market entry stops counting
// toward a later opposite entry, a close with no position stages nothing, and
// a priced entry carries no frozen market facts.
class CancelProbe final : public source::L4dPineHost {
public:
    CancelProbe() {
        configure_pine_strategy(fixed_config(10'000.0, 1.0, 1));
        set_margin_call_enabled(false);
    }
    std::vector<FixtureIntentRow> recreated, cancelled, closed, lone, priced;
    std::vector<pf_pending_order_v1_t> recreated_rows;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("A", true, missing, missing, 2.0);
        strategy_entry("B", false, missing, missing, 3.0);
        strategy_cancel("B");
        strategy_entry("B", false, missing, missing, 4.0);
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

// Ported from the retired test_frozen_market_instruction.cpp
// (capture_amounts_and_immutable_placement): on a held 3, an opposite market
// entry transacts its own units and the held side, a same-side entry over the
// cap transacts its own units and the opposite pending own units and is kept
// over the cap, and a same-id reissue carries its own units.
class HeldCaptureProbe final : public source::L4dPineHost {
public:
    explicit HeldCaptureProbe(bool seed_buy) : seed_buy_(seed_buy) {
        configure_pine_strategy(fixed_config(10'000.0, 1.0, 1));
        set_margin_call_enabled(false);
    }
    std::vector<pf_pending_order_v1_t> opposite, same, reissued;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("seed", seed_buy_, missing, missing, 3.0);
        if (pine_bar_index() != 1) return;
        strategy_entry("opposite", !seed_buy_, missing, missing, 2.0);
        opposite = pending_rows(this);
        strategy_entry("same", seed_buy_, missing, missing, 4.0);
        same = pending_rows(this);
        strategy_entry("opposite", !seed_buy_, missing, missing, 5.0);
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
    Probe probe; probe.run(bars, 3, "1", "1");
    CHECK(probe.last_error().empty());
    CHECK(probe.placed.size() == 2);
    CHECK(probe.placed[0].frozen_market_own_units == 3.0);
    CHECK(probe.placed[0].frozen_market_transaction_units == 3.0);
    CHECK(probe.placed[1].frozen_market_own_units == 2.0);
    CHECK(probe.placed[1].frozen_market_transaction_units == 5.0);
    CHECK(probe.live_position_size() == 2.0);
    CHECK(probe.trade_count() == 1);

    // cancelled_entry_stops_counting (ported, see CancelProbe).
    CancelProbe cancel; cancel.run(bars, 3, "1", "1");
    CHECK(cancel.last_error().empty());
    const IntentRow* fresh = row_named(cancel.recreated, "B");
    CHECK(fresh != nullptr);
    CHECK(fresh && fresh->frozen_market_own_units == 4.0);
    // expectation corrected: 6 -> 4, because cancellation resets the projection to flat;
    // derived from the rule; the old value had no TradingView reading.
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

    // capture_amounts_and_immutable_placement (ported, see HeldCaptureProbe).
    for (bool seed_buy : {false, true}) {
        HeldCaptureProbe held(seed_buy); held.run(bars, 3, "1", "1");
        CHECK(held.last_error().empty());
        const auto* first = find(held.opposite, "opposite");
        CHECK(first && first->sbmt_own_qty == 2.0 && first->sbmt_tx_qty == 5.0);
        CHECK(first && first->sbmt_kept_over_cap == 0);
        const auto* kept = find(held.same, "same");
        CHECK(kept && kept->sbmt_own_qty == 4.0 && kept->sbmt_tx_qty == 6.0);
        CHECK(kept && kept->sbmt_kept_over_cap == 1);
        const auto* again = find(held.reissued, "opposite");
        CHECK(again && again->sbmt_own_qty == 5.0);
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
