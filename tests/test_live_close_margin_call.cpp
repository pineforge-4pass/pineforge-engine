// Under the next-eligible close, a margin call found behind a live bar's
// closing calculation trades at that close's price, at the close, not at the
// next bar's first print. A resting order doesn't: where a bar ends no price
// comes in, so it waits for the next print. This holds for a bar sealed whole
// and for a forming bar finalized early.
//
// Rows (source-free kernel rows):
//   L1. sealed whole: the call found at bar 1's close trades at 90, at the
//       close T+2m;
//   L2. finalized early: the call found at the early close trades at 90, at
//       that close T+1m+2s.
//   L3. sealed whole, a resting order: a sell limit of 5 at 89, placed after
//       the last print (90), fills at the next print: 5 @ 95, at T+2m+1s;
//   L4. finalized early, the same order: no print follows, so no fill.
//   L3 and L4 send no buy of 20 at bar 1: no call.
//   expectation corrected: L3 5 @ 90 at T+2m -> 5 @ 95 at T+2m+1s, and L4
//   5 @ 90 at T+1m+2s -> no fill, because a request "waits for a later
//   eligible matching point (next modeled opening, observed print, or carried
//   open)" (docs/pages/native-engine.md, "Close execution"), as in 1.16.0.
//
// Hand setup, all rows: 24x7 UTC, input = script = "1", capital 1000,
// initial margin 0.25, maintenance 0.5, point value 1, fx 1, no fee.
//   Warmup bar 0 (T, flat 100): the calculation sends a buy of 10.
//   Print t1 = T+1m+1s at 100: the buy fills, 10 @ 100.
//   Print t2 = T+1m+2s at 90: E = 1000 + 10 * (90 - 100) = 900,
//     R = 10 * 90 * 0.5 = 450: no call.
//   Bar 1's closing calculation (price 90) executes a buy of 20 at once:
//     20 @ 90. The look after it: E = 900, R = 30 * 90 * 0.5 = 1350 > 900,
//     so the call trades there.
#include "native_current_fixture.hpp"

#include <cstdint>
#include <cstdio>
#include <functional>
#include <vector>

using namespace r4_test;

namespace {

constexpr std::int64_t kMinute = 60000LL;

NativeRunSpec live_spec(const char* key) {
    NativeRunSpec s;
    s.event_retention = NativeEventRetention::Full;
    s.identity = {key, 1};
    s.input_tf = "1";
    s.script_tf = "1";
    s.ticker = "TLIVECLOSE";
    s.tickerid = "TEST:TLIVECLOSE";
    s.type = "crypto";
    s.currency = "USD";
    s.basecurrency = "USD";
    s.description = "live close margin call";
    s.volumetype = "base";
    s.timezone = "UTC";
    s.session = "24x7";
    s.initial_capital = 1000.0;
    s.point_value = 1.0;
    s.account_fx = 1.0;
    s.price_tick = 0.01;
    s.fee_kind = NativeFeeKind::CashPerExecution;
    s.fee_value = 0.0;
    s.close_execution = NativeCloseExecution::NextEligiblePoint;
    NativeMarginModel m;
    m.initial_long = 0.25;
    m.initial_short = 0.25;
    m.maintenance_long = 0.5;
    m.maintenance_short = 0.5;
    s.margin = m;
    return s;
}

struct CallHost final : Host {
    int bars = 0;
    std::vector<no::MarginCallEvent> margin_calls;

    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Host::on_native_bar(bar, context);
        const int index = bars++;
        if (index == 0) (void)put(*this, tx(10.0, "entry"));
        if (index == 1) (void)apply(*this, put(*this, tx(20.0, "add")));
    }
    void on_native_margin_call(const no::MarginCallEvent& event) override {
        margin_calls.push_back(event);
    }
};

const Bar kWarmup{100.0, 100.0, 100.0, 100.0, 1.0, T};
const std::int64_t t1 = T + kMinute + 1000;
const std::int64_t t2 = T + kMinute + 2000;

void begin_bar_one(CallHost& h, const char* key) {
    REQUIRE(h.configure_native(live_spec(key)).status == NativeSetupStatus::Applied);
    REQUIRE(h.stream_begin(&kWarmup, 1, "1", "1"));
    REQUIRE(h.stream_push_tick(TradeTick{t1, 1, 100.0, 1.0}));
    near(h.physical_position().signed_units, 10.0);
    REQUIRE(h.stream_push_tick(TradeTick{t2, 2, 90.0, 1.0}));
    CHECK(h.margin_calls.empty());
}

// L1: sealed whole. This head trades the call at the next bar's first print
// (t3, 95); the rule trades it at bar 1's close: 90, at T+2m.
void row_l1_sealed_whole_close_trades_waiting_call() {
    CallHost h;
    begin_bar_one(h, "live-close-call-sealed");
    REQUIRE(h.stream_advance_time(T + 2 * kMinute));
    CHECK(h.bars == 2);
    REQUIRE(h.margin_calls.size() == 1);
    near(h.margin_calls[0].fill_price, 90.0);
    const auto m = events<no::MarginCallEvent>(h);
    REQUIRE(m.size() == 1);
    CHECK(m[0].cursor.point.interval_index == 1);
    CHECK(m[0].cursor.point.effective_time_ms == T + 2 * kMinute);
    near(m[0].fill_price, 90.0);
    REQUIRE(h.stream_push_tick(TradeTick{T + 2 * kMinute + 1000, 3, 95.0, 1.0}));
    REQUIRE(h.stream_advance_time(T + 3 * kMinute));
    REQUIRE(h.stream_end(false));
    completed(h);
}

// L2: finalized early. This head never trades the call (no print follows the
// early close); the rule trades it at that close: 90, at T+1m+2s.
void row_l2_finalized_early_close_trades_waiting_call() {
    CallHost h;
    begin_bar_one(h, "live-close-call-early");
    REQUIRE(h.stream_end(true));
    completed(h);
    CHECK(h.bars == 2);
    REQUIRE(h.margin_calls.size() == 1);
    near(h.margin_calls[0].fill_price, 90.0);
    const auto m = events<no::MarginCallEvent>(h);
    REQUIRE(m.size() == 1);
    CHECK(m[0].cursor.point.interval_index == 1);
    CHECK(m[0].cursor.point.effective_time_ms == t2);
    near(m[0].fill_price, 90.0);
}

// L3 and L4: no buy of 20 at bar 1, so no call; one resting sell limit.
struct RestHost final : Host {
    int bars = 0;

    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Host::on_native_bar(bar, context);
        if (bars++ == 0) (void)put(*this, tx(10.0, "entry"));
    }
};

std::vector<no::ExecutionAppliedEvent> fills_of(const Host& h, const no::RequestHandle& handle) {
    std::vector<no::ExecutionAppliedEvent> out;
    for (const auto& e : events<no::ExecutionAppliedEvent>(h)) {
        REQUIRE(e.definition);
        if (e.definition->handle == handle) out.push_back(e);
    }
    return out;
}

// Long 10 @ 100, last print 90 at t2 (E = 900, R = 450: no call); then the
// host places a sell limit of 5 at 89. Nothing fills it before the close.
no::RequestHandle rest_after_last_print(RestHost& h, const char* key) {
    REQUIRE(h.configure_native(live_spec(key)).status == NativeSetupStatus::Applied);
    REQUIRE(h.stream_begin(&kWarmup, 1, "1", "1"));
    REQUIRE(h.stream_push_tick(TradeTick{t1, 1, 100.0, 1.0}));
    near(h.physical_position().signed_units, 10.0);
    REQUIRE(h.stream_push_tick(TradeTick{t2, 2, 90.0, 1.0}));
    auto limit = reduce(5.0, "rest-limit");
    limit.trigger = no::Limit{89.0};
    const auto handle = put(h, limit);
    CHECK(fills_of(h, handle).empty());
    return handle;
}

// L3: sealed whole. Bar 1's close, T+2m, leaves the limit in the book. The next
// bar's first print fills it: 5 @ 95, at T+2m+1s.
void row_l3_sealed_whole_close_leaves_resting_limit() {
    RestHost h;
    const auto handle = rest_after_last_print(h, "live-close-rest-sealed");
    REQUIRE(h.stream_advance_time(T + 2 * kMinute));
    CHECK(h.bars == 2);
    CHECK(fills_of(h, handle).empty());
    near(h.physical_position().signed_units, 10.0);
    REQUIRE(h.stream_push_tick(TradeTick{T + 2 * kMinute + 1000, 3, 95.0, 1.0}));
    const auto f = fills_of(h, handle);
    REQUIRE(f.size() == 1);
    near(f[0].raw_price, 95.0);
    CHECK(f[0].cursor.point.effective_time_ms == T + 2 * kMinute + 1000);
    near(h.physical_position().signed_units, 5.0);
    REQUIRE(h.stream_advance_time(T + 3 * kMinute));
    REQUIRE(h.stream_end(false));
    completed(h);
    CHECK(fills_of(h, handle).size() == 1);
    near(h.physical_position().signed_units, 5.0);
}

// L4: finalized early. No print follows the early close, so the limit never fills.
void row_l4_finalized_early_close_leaves_resting_limit() {
    RestHost h;
    const auto handle = rest_after_last_print(h, "live-close-rest-early");
    REQUIRE(h.stream_end(true));
    completed(h);
    CHECK(h.bars == 2);
    CHECK(fills_of(h, handle).empty());
    near(h.physical_position().signed_units, 10.0);
}

}  // namespace

int main() {
    test("L1-sealed-whole-close-trades-waiting-call",
         row_l1_sealed_whole_close_trades_waiting_call);
    test("L2-finalized-early-close-trades-waiting-call",
         row_l2_finalized_early_close_trades_waiting_call);
    test("L3-sealed-whole-close-leaves-resting-limit",
         row_l3_sealed_whole_close_leaves_resting_limit);
    test("L4-finalized-early-close-leaves-resting-limit",
         row_l4_finalized_early_close_leaves_resting_limit);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
