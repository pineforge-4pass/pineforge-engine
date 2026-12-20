// R5 lane MAG-INTRABAR: a retained lower bar is walked through its four
// turning points, a degenerate leg's repeated one included.
//
// deliver_intrabar_script walks each retained lower-timeframe bar as its
// open (a discrete point) and three continuous segments, one per turning
// point. A bar whose leg has zero length -- an open at its own low -- is
// walked through its repeated point too. TradingView's magnified broker walks
// an intrabar as its four ticks whatever their values
// (tests/fixtures/intrabar_margin/pm2-i3-pooc-mag-0402-2000: its first call
// is booked at an intrabar that opens at its low).
//
// One long, 20 units at 100, maintenance 0.25: equity 20p - 1000 falls
// under the requirement 5p below 66.67. Bar 2's second sub-bar opens at its
// own low, 60, and rises to 90. The machine can book the liquidation in
// the second round of that smaller open, before the price recovers.
//
// Source-free: runs in the kernel-only profile too.
#include <pineforge/native_host.hpp>

#include <cstdint>
#include <cstdio>
#include <vector>

using namespace pineforge;
namespace no = pineforge::native_order;

namespace {

int checks = 0;
int failures = 0;
#define CHECK(expr) do {                                                       \
    ++checks;                                                                  \
    if (!(expr)) { ++failures; std::printf("FAIL %d %s\n", __LINE__, #expr); } \
} while (0)

struct Probe final : NativeStrategyHost {
    int bars = 0;
    std::vector<no::MarginCallEvent> calls;
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (bars++ == 0) submit({no::Transact{20.0}, "long", ""});
    }
    void on_margin_call(const no::MarginCallEvent& e) override { calls.push_back(e); }
};

const int64_t T0 = 1791190800000LL;   // Mon 5 Oct 2026 09:00 UTC
const int64_t M15 = 15 * 60000LL;
const int64_t M5 = 5 * 60000LL;

std::vector<Bar> input() {
    return {{100.0, 100.5, 99.5, 100.0, 10, T0},
            {100.0, 101.0, 99.0, 100.0, 10, T0 + M15},      // the long fills at 100
            {100.0, 100.0, 60.0, 90.0, 10, T0 + 2 * M15},   // gaps to 60 inside, recovers
            {90.0, 91.0, 89.0, 90.0, 10, T0 + 3 * M15}};
}

std::vector<Bar> finer() {
    std::vector<Bar> out;
    for (const Bar& b : input()) {
        if (b.low == 60.0) {
            out.push_back({100.0, 100.0, 95.0, 96.0, 3, b.timestamp});
            out.push_back({60.0, 90.0, 60.0, 85.0, 4, b.timestamp + M5});   // opens at its low
            out.push_back({85.0, 92.0, 84.0, 90.0, 3, b.timestamp + 2 * M5});
        } else if (b.open == 90.0) {
            out.push_back({90.0, 90.0, 90.0, 90.0, 0, b.timestamp});
            out.push_back({90.0, 91.0, 89.0, 90.0, 3, b.timestamp + M5});
            out.push_back({90.0, 90.0, 90.0, 90.0, 4, b.timestamp + 2 * M5});   // one price, traded
        } else {
            out.push_back({b.open, b.high, b.low, b.close, 3, b.timestamp});
            out.push_back({b.close, b.high, b.low, b.close, 4, b.timestamp + M5});
            out.push_back({b.close, b.high, b.low, b.close, 3, b.timestamp + 2 * M5});
        }
    }
    return out;
}

NativeRunSpec spec() {
    NativeRunSpec s;
    s.identity = {"intrabar-turning-points", 1};
    s.input_tf = "15";
    s.script_tf = "15";
    s.ticker = "P";
    s.tickerid = "PROBE:P";
    s.type = "cfd";
    s.currency = "USD";
    s.timezone = "UTC";
    s.session = "24x7";
    s.initial_capital = 1000.0;
    s.point_value = 1.0;
    s.account_fx = 1.0;
    s.price_tick = 0.01;
    NativeMarginModel m;
    m.initial_long = 0.0;
    m.maintenance_long = 0.25;
    m.initial_short = 0.0;
    m.maintenance_short = 0.25;
    // Rule 21b (rules :220-223): multiply after cutting to whole steps.
    // A single cut leaves 13.33333334 units, too many to carry at 60.
    m.shortfall_multiple = 4.0;
    s.margin = m;
    IntrabarPath::lower_tf lower;
    lower.bars = finer();
    lower.tf = "5";
    s.intrabar.value = lower;
    return s;
}

void run(Probe& h) {
    const auto setup = h.configure_native(spec());
    CHECK(setup.status == NativeSetupStatus::Applied);
    if (setup.status != NativeSetupStatus::Applied) return;
    const auto bars = input();
    h.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(h.last_error().empty());
}

// The call is booked at the open that is also the low: on bar 2 (its open
// time, the notice's bar_time_ms), at 60.
void call_at_the_low_open() {
    Probe h;
    run(h);
    std::printf("calls %zu", h.calls.size());
    for (const auto& c : h.calls)
        std::printf("  [bar_time_ms %lld units %.6g at %.4f]",
                    static_cast<long long>(c.bar_time_ms), c.units, c.fill_price);
    std::printf("  position %.6g\n", h.physical_position().signed_units);
    CHECK(h.calls.size() == 1);
    if (!h.calls.empty()) {
        CHECK(h.calls[0].bar_time_ms == T0 + 2 * M15);
        CHECK(h.calls[0].fill_price == 60.0);
        CHECK(h.calls[0].units > 0.0);
    }
    CHECK(h.physical_position().signed_units < 20.0);
}

}  // namespace

int main() {
    call_at_the_low_open();
    std::printf("test_native_intrabar_turning_points: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
