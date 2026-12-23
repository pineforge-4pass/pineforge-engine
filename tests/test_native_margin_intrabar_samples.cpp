// R5 lane PAR-MARGIN, item 3: the margin model on an intrabar path.
//
// A run with an IntrabarPath has no whole-bar waypoint model, and the kernel
// documented that it "re-evaluates at each delivered sample" -- but it checked
// only the script bar's first sample (BarOpen) and the re-arm after fills, so
// a breach inside a magnified bar that recovered by the next open was never
// booked (lane H-MEASURE's acid finding A). Every delivered sample after the
// bar's first is now checked after matching the incoming leg.
//
// One short on a maintenance-only side, the run fed as 15m bars and, for the
// intrabar runs, the same bars as three 5m sub-bars each. Bar 2 first crosses
// the liquidation level at its first sub-bar's high (106) and reaches 110 in
// its second: the per-sample check books the call AT the crossing sample
// (106), sized there, where the whole-bar model books it at the bar's
// extreme (110).
// 2.0.0 removed the host's check points (which points were offered, a host
// refusing them, their C spelling, the position seen at a sample's look),
// and with them the tests of those points.
//
// Source-free: runs in the kernel-only profile too.
#include <pineforge/native_host.hpp>

#include <cstdint>
#include <cstdio>
#include <optional>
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
        if (bars++ == 0) submit({no::Transact{-174.0}, "short", ""});
    }
    void on_native_margin_call(const no::MarginCallEvent& e) override { calls.push_back(e); }
};

const int64_t T0 = 1791190800000LL;   // Mon 5 Oct 2026 09:00 UTC
const int64_t M15 = 15 * 60000LL;
const int64_t M5 = 5 * 60000LL;

std::vector<Bar> input() {
    return {{100.0, 100.2, 99.8, 100.0, 10, T0},
            {100.0, 100.2, 99.8, 100.0, 10, T0 + M15},        // the short fills at 100
            {100.0, 110.0, 99.9, 100.0, 10, T0 + 2 * M15},    // crosses at 106, then 110
            {100.0, 100.2, 99.8, 100.0, 10, T0 + 3 * M15},    // opens under the level again
            {100.0, 100.2, 99.8, 100.0, 10, T0 + 4 * M15}};
}

// Three 5m sub-bars per 15m bar, each O H L C with a high-first leg order.
std::vector<Bar> finer() {
    std::vector<Bar> out;
    for (const Bar& b : input()) {
        if (b.high == 110.0) {
            out.push_back({100.0, 106.0, 99.9, 105.0, 3, b.timestamp});
            out.push_back({105.0, 110.0, 104.0, 109.0, 4, b.timestamp + M5});
            out.push_back({109.0, 109.5, 100.0, 100.0, 3, b.timestamp + 2 * M5});
        } else {
            out.push_back({b.open, b.high, b.low, 100.1, 3, b.timestamp});
            out.push_back({100.1, 100.1, 100.0, 100.0, 4, b.timestamp + M5});
            out.push_back({100.0, 100.0, 100.0, b.close, 3, b.timestamp + 2 * M5});
        }
    }
    return out;
}

enum class Path { Chart, LowerTf, Synthesized };

NativeRunSpec spec(Path path) {
    NativeRunSpec s;
    s.identity = {"margin-intrabar-samples", 1};
    s.input_tf = "15";
    s.script_tf = "15";
    s.ticker = "P";
    s.tickerid = "PROBE:P";
    s.type = "cfd";
    s.currency = "USD";
    s.timezone = "UTC";
    s.session = "24x7";
    s.initial_capital = 10000.0;
    s.point_value = 1.0;
    s.account_fx = 1.0;
    s.price_tick = 0.01;
    s.event_retention = NativeEventRetention::Full;
    NativeMarginModel m;
    m.initial_long = 0.5;
    m.initial_short = 0.0;            // maintenance-only short side
    m.maintenance_short = 0.5;
    s.margin = m;
    if (path == Path::LowerTf) {
        IntrabarPath::lower_tf lower;
        lower.bars = finer();
        lower.tf = "5";
        s.intrabar.value = lower;
    } else if (path == Path::Synthesized) {
        IntrabarPath::synthesized sampled;
        sampled.samples = 8;
        sampled.distribution = MagnifierDistribution::ENDPOINTS;
        s.intrabar.value = sampled;
    }
    return s;
}

void run(Probe& h, Path path) {
    const auto setup = h.configure_native(spec(path));
    CHECK(setup.status == NativeSetupStatus::Applied);
    if (setup.status != NativeSetupStatus::Applied) return;
    const auto bars = input();
    h.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(h.last_error().empty());
}

void print(const char* label, const Probe& h) {
    std::printf("%-30s calls %zu", label, h.calls.size());
    for (const auto& c : h.calls)
        std::printf("  [bar_time_ms %lld units %.6g at %.4f]",
                    static_cast<long long>(c.bar_time_ms), c.units, c.fill_price);
    std::printf("  position %.6g\n", h.physical_position().signed_units);
}

// Where the call lands: on bar 2 (its open time, the notice's bar_time_ms),
// at the price it is booked at.
void call_at_the_crossing_sample() {
    Probe chart;
    run(chart, Path::Chart);
    print("chart", chart);
    Probe lower;
    run(lower, Path::LowerTf);
    print("lower_tf", lower);
    // The whole-bar model: one call at bar 2's extreme.
    CHECK(!chart.calls.empty());
    if (!chart.calls.empty()) {
        CHECK(chart.calls[0].bar_time_ms == T0 + 2 * M15);
        CHECK(chart.calls[0].fill_price == 110.0);
    }
    // Per sample: the first call at the sample that crossed, 106, sized there
    // -- a smaller slice than the whole-bar one, then whatever the deeper
    // samples still find on the reduced book.
    CHECK(!lower.calls.empty());
    if (!lower.calls.empty() && !chart.calls.empty()) {
        CHECK(lower.calls[0].bar_time_ms == T0 + 2 * M15);
        CHECK(lower.calls[0].fill_price == 106.0);
        CHECK(lower.calls[0].units < chart.calls[0].units);
        for (const auto& c : lower.calls) CHECK(c.bar_time_ms == T0 + 2 * M15);
    }
}

}  // namespace

int main() {
    call_at_the_crossing_sample();
    std::printf("test_native_margin_intrabar_samples: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
