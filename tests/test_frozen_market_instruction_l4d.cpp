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
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("A", true, missing, missing, 2.0);
        strategy_entry("B", false, missing, missing, 3.0);
        strategy_cancel("B");
        strategy_entry("B", false, missing, missing, 4.0);
        recreated = source_pending_view();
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
    CHECK(fresh && fresh->frozen_market_transaction_units == 6.0);
    CHECK(cancel.cancelled.empty());
    CHECK(cancel.closed.empty());
    const IntentRow* lone = row_named(cancel.lone, "B");
    CHECK(lone && lone->frozen_market_transaction_units == 1.0);
    const IntentRow* priced = row_named(cancel.priced, "priced");
    CHECK(priced != nullptr);
    CHECK(priced && std::isnan(priced->frozen_market_own_units));
    CHECK(priced && std::isnan(priced->frozen_market_transaction_units));
    return failures == 0 ? 0 : 1;
}
