// The price rule of a run's feeds. A finer feed, declared in the spec or at
// begin or appended live, takes a price of zero or below, or a bar without a
// volume, only where the run sets BatchStructuralBars, as the chart does. A
// series' own bars take both in every run, because nothing trades on them. A
// bar of the chart or of the smaller bars that is refused for its price is named
// by its row and price.

#include "native_auxiliary_feed_fixture.hpp"

#include <limits>

namespace {

// A bar among others at 100. `price` is the one a refusal names, if a price is wrong.
struct Hole {
    const char* name;
    Bar bar;
    const char* price;
};
const Hole holes[] = {
    {"low at zero", {100, 101, 0, 100, 1, 0}, "low"},
    {"all at zero", {0, 0, 0, 0, 1, 0}, "open"},
    {"low below zero", {100, 101, -5, 100, 1, 0}, "low"},
    {"all below zero", {-5, -5, -5, -5, 1, 0}, "open"},
    {"no volume", {100, 101, 99, 100, std::numeric_limits<double>::quiet_NaN(), 0}, nullptr},
};

struct Switch {
    NativeFeedTolerance tolerance;
    bool taken;
};
const Switch switches[] = {
    {NativeFeedTolerance::None, false},
    {NativeFeedTolerance::WarmupNonNegativeOHLC, false},
    {NativeFeedTolerance::BatchStructuralBars, true},
    {static_cast<NativeFeedTolerance>(3u), true},  // both
};

// `n` bars, `step` apart, all at 100 but the one at `row`.
std::vector<Bar> bars_with(const Bar& hole, int row, int n, std::int64_t step) {
    std::vector<Bar> bars(static_cast<std::size_t>(n), Bar{100, 101, 99, 100, 1, 0});
    bars[static_cast<std::size_t>(row)] = hole;
    for (int i = 0; i < n; ++i)
        bars[static_cast<std::size_t>(i)].timestamp = origin_ms() + i * step;
    return bars;
}

// The chart itself has no hole: only the bars under it do.
std::vector<Bar> chart_bars(int n) { return bars_with({100, 101, 99, 100, 1, 0}, 0, n, kQuarter); }

// Thirty minutes under two chart bars, the hole in the fourth bucket of five.
std::vector<Bar> minutes_with(const Hole& hole) { return bars_with(hole.bar, 18, 30, kMinute); }

void check_hole_bucket(const FeedHost& host, std::size_t at, const std::vector<Bar>& minutes) {
    CHECK(host.deliveries.size() > at);
    if (host.deliveries.size() > at)
        check_bucket(host.deliveries[at].bar,
                     hand_aggregate(minutes, 15, 5, minutes[15].timestamp), "bucket with the hole");
}

void test_declared_feed(const Hole& hole, const Switch& run) {
    const auto minutes = minutes_with(hole);
    NativeRunSpec spec = base_spec("native-feed-price-declared");
    spec.legacy_tolerance = run.tolerance;
    spec.auxiliary_feed = minute_feed(minutes);
    spec.subscriptions.push_back(series("5", NativeSeriesSource::AuxiliaryFeed));
    const auto judged = validate_native_run_spec(spec);
    CHECK(judged.error == (run.taken ? NativeRunSpecError::None
                                     : NativeRunSpecError::InvalidAuxiliaryFeedBar));
    CHECK(judged.field == (run.taken ? NativeRunSpecField::None
                                     : NativeRunSpecField::AuxiliaryFeedBars));
    FeedHost host;
    if (run.taken && run_batch(host, spec, chart_bars(2))) check_hole_bucket(host, 3, minutes);
}

class BeginHost final : public FeedHost {
public:
    std::vector<Bar> minutes;
    NativeRunSpecValidation feed, list;

    void on_native_run_begin() override {
        feed = declare_auxiliary_feed_result(minute_feed(minutes)).validation;
        list = declare_timeframe_subscriptions_result(
            {series("5", NativeSeriesSource::AuxiliaryFeed)}).validation;
    }
};

// The list is judged together with the feed that the run holds by then.
void test_feed_declared_at_begin(const Hole& hole, const Switch& run) {
    BeginHost host;
    host.minutes = minutes_with(hole);
    NativeRunSpec spec = base_spec("native-feed-price-begin");
    spec.legacy_tolerance = run.tolerance;
    if (!run_batch(host, spec, chart_bars(2))) return;
    CHECK(host.feed.error == (run.taken ? NativeRunSpecError::None
                                        : NativeRunSpecError::InvalidAuxiliaryFeedBar));
    CHECK(host.list.ok() == run.taken);
    if (run.taken) check_hole_bucket(host, 3, host.minutes);
}

// The declared feed is empty, so only the append can refuse the hole.
void test_appended_bars(const Hole& hole, const Switch& run) {
    const auto minutes = minutes_with(hole);
    const auto chart = chart_bars(2);
    NativeRunSpec spec = base_spec("native-feed-price-appended");
    spec.legacy_tolerance = run.tolerance;
    spec.auxiliary_feed = minute_feed({});
    spec.subscriptions.push_back(series("5", NativeSeriesSource::AuxiliaryFeed));
    FeedHost host;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    CHECK(host.stream_begin(chart.data(), 1, "15", "15"));
    const auto appended = host.append_auxiliary_bars_result(minutes.data() + 15, 15);
    CHECK(appended.error == (run.taken ? NativeAuxiliaryAppendError::None
                                       : NativeAuxiliaryAppendError::InvalidBar));
    CHECK(appended.index == (run.taken ? 0u : 3u));
    CHECK(host.stream_push_bar(chart[1]));
    if (run.taken) check_hole_bucket(host, 0, minutes);
    CHECK(host.stream_end(false));
}

// Fifteen minutes divide thirty, but not twenty.
void test_own_bars(const Hole& hole, const char* tf, int minutes) {
    const auto own = bars_with(hole.bar, 0, 2, minutes * kMinute);
    NativeRunSpec spec = base_spec("native-feed-price-own");
    spec.subscriptions.push_back(series(tf, NativeSeriesSource::Input));
    spec.subscriptions.front().authoritative_bars = own;
    FeedHost host;
    if (!run_batch(host, spec, chart_bars(4))) return;
    CHECK(!host.deliveries.empty());
    if (!host.deliveries.empty()) check_bucket(host.deliveries.front().bar, own.front(), "own bar");
}

NativeRunSpecValidation judge_own_bar(const char* tf, const Bar& bar) {
    auto own = series(tf, NativeSeriesSource::Input);
    own.authoritative_bars = {bar};
    return validate_native_timeframe_subscriptions({own}, "15", false);
}

// Only the sign is free, and a missing volume: a finer feed under
// BatchStructuralBars and own bars of twenty minutes still refuse what is no bar.
// Own bars of any other period need finite prices only.
void test_malformed_bars() {
    const double none = std::numeric_limits<double>::quiet_NaN();
    const struct { const char* name; Bar bar; bool finite; } rows[] = {
        {"close is no number", {1, 2, 0, none, 1, origin_ms()}, false},
        {"high below the close", {1, 2, 0, 3, 1, origin_ms()}, true},
        {"low above the open", {1, 3, 2, 2, 1, origin_ms()}, true},
        {"volume below zero", {1, 2, 0, 1, -1, origin_ms()}, true},
    };
    for (const auto& row : rows) {
        scenario = row.name;
        NativeRunSpec spec = base_spec("native-feed-price-malformed");
        spec.legacy_tolerance = NativeFeedTolerance::BatchStructuralBars;
        spec.auxiliary_feed = minute_feed({row.bar});
        CHECK(validate_native_run_spec(spec).error == NativeRunSpecError::InvalidAuxiliaryFeedBar);
        const auto uneven = judge_own_bar("20", row.bar);
        CHECK(uneven.error == NativeRunSpecError::NotFinitePositive);
        CHECK(uneven.field == NativeRunSpecField::SubscriptionBars);
        for (const char* tf : {"30", "D"}) {
            const auto even = judge_own_bar(tf, row.bar);
            CHECK(even.error == (row.finite ? NativeRunSpecError::None
                                            : NativeRunSpecError::NotFinitePositive));
        }
    }
}

std::string refusal(const NativeRunSpec& spec, const std::vector<Bar>& chart) {
    FeedHost host;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    host.run(chart.data(), static_cast<int>(chart.size()));
    CHECK(host.bars_seen == 0);
    return host.last_error();
}

void test_refusal_text(const Hole& hole) {
    const std::string text = std::string("bar[3].") + hole.price + " must be positive";
    NativeRunSpec spec = base_spec("native-feed-price-text");
    CHECK(refusal(spec, bars_with(hole.bar, 3, 6, kQuarter)) == text);
    IntrabarPath::lower_tf lower;
    lower.tf = "5";
    lower.bars = bars_with(hole.bar, 3, 6, 5 * kMinute);
    spec.intrabar.value = lower;
    CHECK(refusal(spec, chart_bars(2)) == "native intrabar path " + text);
}

}  // namespace

int main() {
    for (const auto& hole : holes) {
        scenario = hole.name;
        for (const auto& run : switches) {
            test_declared_feed(hole, run);
            test_feed_declared_at_begin(hole, run);
            test_appended_bars(hole, run);
        }
        test_own_bars(hole, "20", 20);
        test_own_bars(hole, "30", 30);
        if (hole.price) test_refusal_text(hole);
    }
    test_malformed_bars();
    std::printf("test_native_feed_price_rule: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
