#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace {
using namespace r4_test;

constexpr std::int64_t minute = 60000;
constexpr std::int64_t old_open = T + minute;
constexpr std::int64_t next_open = old_open + 4 * minute;
constexpr Bar warmup{100, 100, 100, 100, 1, T};
constexpr TradeTick old_prints[] = {{old_open + 1000, 1, 100, 1},
                                    {old_open + 2000, 2, 90, 1}};
constexpr TradeTick next_prints[] = {{next_open + 1000, 3, 105, 1},
                                     {next_open + 2000, 4, 110, 1}};

struct GapHost final : Host {
    std::vector<std::int64_t> labels;
    int calculations_at_next = -1;
    std::size_t trades_at_next = 0;

    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Host::on_native_bar(bar, context);
        labels.push_back(bar.timestamp);
        if (bar.timestamp == old_open) {
            // One lot at the closing calculation: 30 * 90 * .25 = 675 fits,
            // but 30 * 90 * .5 = 1350 exceeds 900, leaving a call at the close.
            (void)apply(*this, put(*this, tx(30)));
        }
    }

    void on_native_tick(const Bar& bar, const NativeTickContext&) override {
        if (bar.timestamp != next_prints[0].timestamp) return;
        calculations_at_next = calculations;
        trades_at_next = closed_trade_count();
    }

    NativeExecutionConsumer& consumer() { return as_native_consumer(execution_consumer()); }
};

void gap(bool replay) {
    GapHost host;
    auto run = spec("quiet-slots");
    run.close_execution = NativeCloseExecution::NextEligiblePoint;
    run.quiet_interval_bars = false;
    run.initial_capital = 900;
    NativeMarginModel margin;
    margin.initial_long = margin.initial_short = .25;
    margin.maintenance_long = margin.maintenance_short = .5;
    run.margin = margin;
    REQUIRE(host.configure_native(run).status == NativeSetupStatus::Applied);
    REQUIRE(host.stream_begin(&warmup, 1, "1", "1"));

    if (replay) {
        using namespace native_calc;
        const Event trace[] = {{EventKind::WarmupBar, T},
                               {EventKind::Tick, old_prints[0].timestamp},
                               {EventKind::Tick, old_prints[1].timestamp},
                               {EventKind::Tick, next_prints[0].timestamp},
                               {EventKind::Tick, next_prints[1].timestamp},
                               {EventKind::AdvanceTime, next_open + minute}};
        host.consumer().calc_group_enable();
        const auto plan = host.consumer().calc_schedule_apply(kCadenceBarClose, trace, 6);
        REQUIRE(plan.status == native_calc::Status::Ok);
        // Source: derived: rules :224, warmup + O + N = three closes and no gap calculations.
        CHECK(plan.count == 3);
        // Source: derived: rules :224, keys 0, 1, 2 for the three real bars.
        CHECK(plan.after.last_bar_key == 2);
        // Source: derived: rules :224, O (key 1) is confirmed by N's first delivery (event index 3).
        CHECK(plan.points.size() == 3 && plan.points[1].event_index == 3
              && plan.points[1].bar_key == 1 && plan.points[1].phase == native_calc::Phase::Pre
              && plan.points[1].finality == Finality::Confirmed);
        REQUIRE(host.stream_push_ticks(old_prints, 2));
    } else {
        for (const auto& tick : old_prints) REQUIRE(host.stream_push_tick(tick));
    }
    // Source: derived: rules :224, before N only the warmup has closed.
    CHECK(host.script_bars_processed() == 1);
    // Source: derived: rules :224, no trade before the delivery that closes O.
    CHECK(host.closed_trade_count() == 0);
    if (replay) {
        REQUIRE(host.stream_push_ticks(next_prints, 2));
    } else {
        for (const auto& tick : next_prints) REQUIRE(host.stream_push_tick(tick));
    }
    // Source: derived: rules :224, warmup + O; N's first delivery closes O before N trades.
    CHECK(host.calculations_at_next == 2);
    // Source: derived: rules :224, one call against one lot trades at O's close.
    CHECK(host.trades_at_next == 1);
    // Source: derived: rules :224, warmup + O, no intervening bar; N is still open.
    CHECK(host.labels == std::vector<std::int64_t>({T, old_open}));
    const auto journal = host.native_events(0);
    // Source: derived: rules :224, the three empty minutes contribute zero price points.
    CHECK(std::none_of(journal.begin(), journal.end(), [](const auto& row) {
        if (!row.driver) return false;
        const auto label = row.driver->coordinate.open_ms;
        return label > old_open && label < next_open;
    }));
    const auto calls = events<no::MarginCallEvent>(host);
    // Source: derived: rules :224, one call, no quiet print to trigger another.
    REQUIRE(calls.size() == 1);
    // Source: derived: rules :224, O's last print is 90, N opens at 105.
    CHECK(calls.front().fill_price == 90);
    // Source: derived: rules :224, the closing print belongs to O.
    CHECK(calls.front().cursor.point.open_ms == old_open
          && calls.front().cursor.point.path_phase == NativePathPhase::Close);
    REQUIRE(host.stream_advance_time(next_open + minute));
    REQUIRE(host.stream_end(false));
    // Source: derived: rules :224, warmup + O + N = three bars.
    CHECK(host.script_bars_processed() == 3);
    // Source: derived: rules :224, one calculation per actual close, 1 + 1 + 1.
    CHECK(host.calculations == 3);
    // Source: derived: rules :224, the single call closes against one lot, no quiet trades.
    REQUIRE(host.closed_trade_count() == 1);
    const auto trade = host.closed_trade(0);
    // Source: derived: rules :224, that trade exits on O (index 1) at O's last close.
    CHECK(trade.exit_bar_index == 1 && trade.exit_price == 90);
}

// A supplied flat bar is data. Preserve the base behavior here: the
// no-print rule makes no claim about a supplied bar's volume.
void served_zero_volume() {
    struct ServedHost final : Host {
        Bar last{};

        void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
            Host::on_native_bar(bar, context);
            last = bar;
            if (bar.timestamp == T) (void)put(*this, tx(2, "entry"));
            if (bar.timestamp == old_open) (void)put(*this, flat("exit"));
        }
    } host;
    auto run = spec("served-zero-volume");
    run.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(host.configure_native(run).status == NativeSetupStatus::Applied);
    REQUIRE(host.stream_begin(&warmup, 1, "1", "1"));
    const Bar served{97, 97, 97, 97, 0, old_open};
    REQUIRE(host.stream_push_bar(served));
    // Source: derived: rules :224, served zero volume is outside the gap rule; base takes 1 + 1 bars.
    CHECK(host.script_bars_processed() == 2);
    // Source: derived: rules :74, one close per supplied bar gives two calculations.
    CHECK(host.calculations == 2);
    // Source: derived: rules :224, base passes through the supplied minute, four prices and zero volume.
    CHECK(host.last.timestamp == served.timestamp && host.last.open == served.open
          && host.last.high == served.high && host.last.low == served.low
          && host.last.close == served.close && host.last.volume == served.volume);
    // Source: derived: rules :80, the warmup buy fills at the served open: 0 + 2 units.
    CHECK(host.physical_position().signed_units == 2);

    const Bar following{103, 103, 103, 103, 1, old_open + minute};
    REQUIRE(host.stream_push_bar(following));
    REQUIRE(host.stream_end(false));
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // Source: derived: rules :80, one entry and one exit give two fills.
    REQUIRE(fills.size() == 2);
    // Source: derived: rules :80, the first next open is the supplied zero-volume bar at 97.
    CHECK(fills[0].interval_index() == 1 && fills[0].resolved_price == served.open);
    // Source: derived: rules :80, the served bar's closing order waits for the following open at 103.
    CHECK(fills[1].interval_index() == 2 && fills[1].resolved_price == following.open);
    // Source: derived: rules :80, the two fills close one lot.
    REQUIRE(host.closed_trade_count() == 1);
    // Source: derived: rules :80, two units with no costs: 2 * (103 - 97) = 12.
    CHECK(host.closed_trade(0).pnl == 12);
}

// Source: docs/pages/native-engine.md, "Lifecycle and run identity": two specs
// with equal digests drive identical continuation identities. Only a run fed
// by prints can have a minute without one, so only there the setting counts.
void setting_in_the_digest() {
    const auto yes = spec("quiet-slots-digest");
    auto no = yes;
    no.quiet_interval_bars = false;
    CHECK(native_run_spec_digest(yes) != native_run_spec_digest(no));
    for (const bool prints : {true, false}) {
        Host with, without;
        REQUIRE(with.configure_native(yes).status == NativeSetupStatus::Applied);
        REQUIRE(without.configure_native(no).status == NativeSetupStatus::Applied);
        for (Host* host : {&with, &without}) REQUIRE(host->stream_begin(&warmup, 1, "1", "1"));
        CHECK(with.native_continuation_hash() == without.native_continuation_hash());
        const Bar bar{100, 100, 100, 100, 1, old_open};
        for (Host* host : {&with, &without})
            REQUIRE(prints ? host->stream_push_tick(old_prints[0]) : host->stream_push_bar(bar));
        CHECK((with.native_continuation_hash() != without.native_continuation_hash()) == prints);
    }
}
}  // namespace

int main() {
    r4_test::test("live prints across quiet slots", [] { gap(false); });
    r4_test::test("replayed prints across quiet slots", [] { gap(true); });
    r4_test::test("served zero-volume bar", served_zero_volume);
    r4_test::test("the setting in the digest", setting_in_the_digest);
    return r4_test::failures == 0 ? 0 : 1;
}
