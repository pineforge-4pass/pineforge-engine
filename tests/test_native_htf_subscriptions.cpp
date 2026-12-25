// Declared higher-timeframe series for a bare NativeStrategyHost
// (NativeRunSpec::subscriptions, on_native_timeframe_bar, native_series_bar).
//
// Witnesses, all independent of the feature under test:
//   1. a "60" series over a 15-minute input delivers exactly N/4 buckets whose
//      OHLCV equal a hand aggregation of each 4-bar group, each delivered on
//      the group's 4th input bar and BEFORE that bar's on_native_bar;
//   1b. a series counts from the opening of the trading hours, as the bars of
//      a run do, and tells each bucket's own interval;
//   2. lookahead = true delivers the same buckets on each group's FIRST bar;
//   2b. two "60" series over one 15-minute input are two INSTANCES: the same
//      buckets are delivered twice, each under its own index, and
//      native_series_bar answers each independently (also "60"/"60"/"240");
//   2c. barmerge.gaps_on empties the pull accessor AND reaches the push side
//      (clear_security) on every input a gapped series delivers nothing on;
//   2d. a host that declares its series inside on_native_run_begin gets them
//      registered although the spec named none, and its own evaluator
//      registration -- which clears the state vector as generated code does --
//      no longer erases the kernel's;
//   2e. the kernel tears its previous run's registration down BEFORE the
//      host's run-begin callback, so a host that re-registers the identical
//      evaluator state itself keeps it;
//   3. authoritative_bars replace the aggregated OHLCV of completed buckets;
//   4. a series finer than the input is refused at configure with its own
//      named reason, while two series of one period are accepted unless they
//      declare different authoritative bars;
//   5. a "W" series over a daily input reproduces, bucket for bucket, what the
//      Pine request.security path produces for the same bars (the twin drives
//      source::PineStrategyHost exactly as tests/test_native_wm_buckets.cpp
//      does: register_security_eval + evaluate_security);
//   6. a spec that declares no series folds nothing new into the continuation
//      identity: its native_run_spec_digest (the consumer's spec fold, without
//      the machine-specific timezone resources a raw continuation hash carries)
//      is pinned, is unchanged when the empty series list is stated outright,
//      and moves as soon as one series is declared;
//   7. the pump is ordered against the SCRIPT interval: a script bar the input
//      after a feed hole seals lazily is calculated BEFORE that input's
//      buckets are delivered, reading the series exactly as its own inputs
//      left them (seal(k) -> deliver(i+1) -> calc(i+1)), against a series
//      whose bucket completes on that very input, a gapped series it clears,
//      a boundary it closes and a lookahead bucket it opens.
//
// Witness 5 binds pineforge/source and is tests/test_native_htf_subscriptions_twin.cpp;
// this TU is source-free and runs in the kernel-only profile.

#include "native_htf_subscriptions_fixture.hpp"
#include "native_fixed_period_fixture.hpp"

#include <pineforge/pineforge.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using namespace l6_fixture;

// A host in the adapter's shape: its series are known only to its own
// run-begin registration, which opens by clearing the engine's evaluator
// states exactly as a generated configure_security_evaluators() does.
class DeclaringHost final : public NativeStrategyHost {
public:
    std::vector<NativeTimeframeSubscription> declare;
    bool register_own_evaluator = false;
    // What the hook answered inside on_native_run_begin, and outside it.
    bool declared_at_begin = false;
    bool declared_outside_begin = true;
    // The same two calls in their typed spelling, and -- when one is staged --
    // a list this run's input timeframe refuses, declared at begin beside the
    // good one so the two refusals can be told apart by name.
    NativeSetupResult begin_result;
    NativeSetupResult outside_result;
    std::vector<NativeTimeframeSubscription> declare_refused;
    NativeSetupResult refused_result;
    std::vector<Delivery> deliveries;
    int own_evaluations = 0;
    int bars_seen = 0;

    void on_native_run_begin() override {
        if (register_own_evaluator) {
            security_eval_states_.clear();
            register_security_eval(0, "240", "15");
        }
        if (!declare_refused.empty()) {
            refused_result = declare_timeframe_subscriptions_result(declare_refused);
        }
        begin_result = declare_timeframe_subscriptions_result(declare);
        declared_at_begin = declare_timeframe_subscriptions(declare);
    }

    void on_native_timeframe_bar(const Bar& bar,
                                 const NativeTimeframeBarContext& context) override {
        Delivery delivery;
        delivery.subscription = context.subscription;
        delivery.bar = bar;
        delivery.context = context;
        delivery.bars_before = bars_seen;
        const auto pulled = native_series_bar(context.subscription);
        delivery.accessor_matches = pulled.has_value()
            && pulled->timestamp == bar.timestamp && same(pulled->close, bar.close);
        deliveries.push_back(delivery);
    }

    // The host's OWN evaluator. The kernel feeds only the states it
    // registered itself, so this stays at zero.
    void evaluate_security(int sec_id, const Bar&, bool is_complete) override {
        if (sec_id == 0 && is_complete) ++own_evaluations;
    }

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        ++bars_seen;
        outside_result = declare_timeframe_subscriptions_result(declare);
        declared_outside_begin = declare_timeframe_subscriptions(declare);
    }

    std::size_t evaluator_states() const { return security_eval_states_.size(); }
};

// ---- 1. lookahead_off: N/4 buckets on each group's last bar ---------------

void test_hourly_over_quarter_hour() {
    scenario = "hourly over quarter-hour";
    const std::vector<Bar> bars = quarter_hour_bars(16);
    NativeRunSpec spec = base_spec("15", "15", "native-htf-off");
    NativeTimeframeSubscription hourly;
    hourly.tf = "60";
    spec.subscriptions.push_back(hourly);

    SeriesHost host;
    const auto setup = host.configure_native(spec);
    CHECK(setup.status == NativeSetupStatus::Applied);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false, 4,
             MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    if (!host.last_error().empty()) std::printf("  error: %s\n", host.last_error().c_str());

    CHECK(host.deliveries.size() == 4);
    if (host.deliveries.size() != 4) return;
    const std::int64_t origin = bars.front().timestamp;
    for (std::size_t k = 0; k < host.deliveries.size(); ++k) {
        const Delivery& delivery = host.deliveries[k];
        const Bar want = hand_aggregate(bars, static_cast<int>(k) * 4, 4,
                                        origin + static_cast<std::int64_t>(k) * kHour);
        check_bucket(delivery.bar, want, "bucket");
        CHECK(delivery.subscription == 0);
        CHECK(delivery.accessor_matches);
        // Delivered on the group's 4th input bar, before that bar's
        // calculation: exactly k script bars had been calculated.
        CHECK(delivery.bars_before == static_cast<int>(k) * 4 + 3);
        CHECK(delivery.context.delivered_at_ms
              == bars[k * 4 + 3].timestamp);
        CHECK(delivery.context.completion == NativeCompletionKind::Confirmed);
        // The bucket's own calendar span, from its first contributing bar.
        CHECK(delivery.context.interval.open_ms
              == origin + static_cast<std::int64_t>(k) * kHour);
        CHECK(delivery.context.interval.next_period_open_ms
              == origin + static_cast<std::int64_t>(k + 1) * kHour);
    }

    // The sequence itself: input, then the bucket, then the calculation.
    std::vector<std::string> want_log;
    for (int i = 0; i < 16; ++i) {
        want_log.push_back("input:" + std::to_string(i) + "@"
                           + std::to_string(bars[static_cast<std::size_t>(i)].timestamp));
        if (i % 4 == 3) {
            want_log.push_back("htf:0@" + std::to_string(
                origin + static_cast<std::int64_t>(i / 4) * kHour));
        }
        want_log.push_back("bar@"
            + std::to_string(bars[static_cast<std::size_t>(i)].timestamp));
    }
    CHECK(host.log == want_log);
    if (host.log != want_log) {
        for (std::size_t i = 0; i < std::max(host.log.size(), want_log.size()); ++i) {
            const std::string got = i < host.log.size() ? host.log[i] : std::string("-");
            const std::string exp = i < want_log.size() ? want_log[i] : std::string("-");
            if (got != exp) std::printf("  log[%zu]: got %s want %s\n", i, got.c_str(),
                                        exp.c_str());
        }
    }
}

void test_split_session_late_open_interval() {
    scenario = "split session hourly intervals follow the daily open";
    const auto regular = utc_ms(2024, 1, 2, 9, 30);
    const auto late = utc_ms(2024, 1, 3, 10, 15);
    auto bars = quarter_hour_bars(9);
    for (int i = 0; i < 2; ++i) bars[i].timestamp = regular + i * kQuarter;
    for (int i = 0; i < 7; ++i) bars[i + 2].timestamp = late + i * kQuarter;
    const Bar daily[] = {hand_aggregate(bars, 0, 2, regular), hand_aggregate(bars, 2, 7, late)};

    NativeRunSpec spec = base_spec("15", "15", "split-session-interval");
    spec.session = "0930-1200,1300-1600";
    NativeTimeframeSubscription hourly;
    hourly.tf = "60";
    spec.subscriptions.push_back(hourly);
    SeriesHost host;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    CHECK(host.set_native_security_feed("D", daily, 2));
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false, 4,
             MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    CHECK(host.deliveries.size() == 3);
    if (host.deliveries.size() != 3) return;

    // The regular first hour starts at the open. The late day starts
    // a full hour at its own stamp. The break cuts its second hour, which
    // is delivered with the last input before the break.
    const auto& first = host.deliveries[0];
    CHECK(first.bar.timestamp == regular);
    CHECK(first.context.interval.open_ms == regular);
    CHECK(first.context.interval.next_period_open_ms == utc_ms(2024, 1, 2, 10, 30));

    const auto& shifted = host.deliveries[1];
    check_bucket(shifted.bar, hand_aggregate(bars, 2, 4, late), "late first hour");
    CHECK(shifted.context.interval.open_ms == shifted.bar.timestamp);
    CHECK(shifted.context.interval.eligible_open_ms == late);
    CHECK(shifted.context.interval.last_traded_close_ms == late + kHour);
    CHECK(shifted.context.interval.next_period_open_ms == late + kHour);
    CHECK(shifted.context.interval.next_input_open_ms == late + kHour);

    const auto& before_break = host.deliveries[2];
    CHECK(before_break.bar.timestamp == late + kHour);
    CHECK(before_break.context.interval.open_ms == before_break.bar.timestamp);
    CHECK(before_break.context.interval.last_traded_close_ms == utc_ms(2024, 1, 3, 12));
    // expectation corrected: 12:00 -> 12:15, because one count runs over the
    // whole day (native-engine.md: "The first declared window start is the
    // civil-cycle origin"): 11:15 + 60 minutes.
    CHECK(before_break.context.interval.next_period_open_ms == utc_ms(2024, 1, 3, 12, 15));
    CHECK(before_break.context.interval.next_input_open_ms == utc_ms(2024, 1, 3, 13));
}

// ---- 1b. a series has the bars that a run of its width has ----------------

// A bar as a program is told it. The times are minutes from the first input.
struct Told {
    std::int64_t name, opening, next;  // Bar::timestamp, then its interval's
    int first, inputs;                 // the first input it holds, and how many
    bool operator==(const Told& other) const {
        return name == other.name && opening == other.opening && next == other.next
            && first == other.first && inputs == other.inputs;
    }
};

// Its bars count from the opening of the trading hours (native-engine.md: "The
// first declared window start is the civil-cycle origin"), and each is told
// with its own place ("`interval` is the bucket's own calendar interval"). They
// count the time that has passed since, also over a clock that is set back or
// forward, and every input is in one of them.
void test_series_has_the_bars_of_its_width() {
    struct Row {
        const char *name, *hours, *zone, *input, *tf;
        std::int64_t start;
        int until;  // minutes of data; a bar that they leave open is not told
        std::vector<Told> bars;
        bool supplied = false;  // the program brings the first bar itself
    };
    const auto monday = utc_ms(2025, 1, 6, 18), sunday = utc_ms(2025, 1, 5, 18);
    constexpr int day = 1440;
    // New York sets its clock back at 06:00 UTC on 2 November 2025, and forward
    // at 07:00 UTC on 9 March 2025.
    const char* const zone = "America/New_York";
    const Row rows[] = {
        {"four hours from the opening", "1800-1700", "UTC", "15", "240", monday, 735,
         {{0, 0, 240, 0, 16}, {240, 240, 480, 16, 16}, {480, 480, 720, 32, 16}}},
        {"three quarters from the opening", "1800-1700", "UTC", "15", "45", monday, 150,
         {{0, 0, 45, 0, 3}, {45, 45, 90, 3, 3}, {90, 90, 135, 6, 3}}},
        {"a day from its opening", "1800-1700", "UTC", "15", "D", monday, day + 15,
         {{0, 0, day, 0, 92}}},
        {"a day from its opening, the hours by date", "1700-1600#20240108/1800-1700", "UTC", "15", "D",
         monday, day + 15, {{0, 0, day, 0, 92}}},
        {"two days that end with a slot of one minute", "1500-0500,0845-1346", "UTC", "15", "D",
         utc_ms(2025, 1, 6, 15), 2 * day + 15, {{0, 0, day, 0, 77}, {day, day, 2 * day, 77, 77}}},
        {"a week from its opening", "1800-1700:23456", "UTC", "60", "W", sunday, 7 * day + 60,
         {{0, 0, 7 * day, 0, 115}}},
        {"the night the clock goes back", "24x7", zone, "60", "240", utc_ms(2025, 11, 1, 20), 1020,
         {{0, 0, 240, 0, 4}, {240, 240, 480, 4, 4}, {480, 480, 720, 8, 4}, {720, 720, 960, 12, 4}}},
        {"the night the clock goes forward", "24x7", zone, "60", "240", utc_ms(2025, 3, 8, 21), 1020,
         {{0, 0, 240, 0, 4}, {240, 240, 480, 4, 4}, {480, 480, 720, 8, 4}, {720, 720, 960, 12, 4}}},
        {"an opening in the hour that comes twice", "0130-1000:1234567", zone, "30", "60",
         utc_ms(2025, 11, 2, 5, 30), 150, {{0, 0, 60, 0, 2}, {60, 60, 120, 2, 2}}},
        {"a width the input does not divide", "24x7", zone, "60", "75", utc_ms(2025, 11, 2), 240,
         {{0, 0, 75, 0, 2}, {75, 75, 150, 2, 1}, {150, 150, 225, 3, 1}}, true},
        // Five days count from 1 January: the 6th, a Monday, the 11th, 16th, 21st, 26th and 31st.
        // Each belongs to the week in which it opens, and the week is dated by its first one.
        {"weeks from bars of five days", "24x7", "UTC", "5D", "W", utc_ms(2025, 1, 6), 26 * day,
         {{0, 0, 7 * day, 0, 2}, {10 * day, 7 * day, 14 * day, 2, 1},
          {15 * day, 14 * day, 21 * day, 3, 2}, {25 * day, 21 * day, 28 * day, 5, 1}}},
    };
    for (const Row& row : rows) {
        scenario = row.name;
        const auto hours = native_calendar::parse_session(row.hours, row.zone);
        CHECK(hours.has_value());
        if (!hours) continue;
        std::vector<Bar> bars;
        const std::string input = row.input;
        const auto step = std::stoi(input) * (input.back() == 'D' ? kDay : kMinute);
        for (auto at = row.start; at < row.start + row.until * kMinute; at += step) {
            if (!native_calendar::in_session(*hours, at)) continue;
            const double price = 100.0 + static_cast<double>(bars.size());
            bars.push_back({price, price, price, price, 1.0, at});
        }
        for (const bool live : {false, true}) {
            NativeRunSpec spec = base_spec(row.input, row.input, "native-series-of-its-width");
            spec.timezone = row.zone;
            spec.session = row.hours;
            NativeTimeframeSubscription series;
            series.tf = row.tf;
            if (row.supplied) {
                series.authoritative_bars = {bars.front()};
                series.authoritative_bars.front().volume = row.bars.front().inputs;
            }
            spec.subscriptions.push_back(series);
            SeriesHost host;
            CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
            if (live) {
                bool taken = host.stream_begin(bars.data(), 1, row.input, row.input);
                for (std::size_t i = 1; i < bars.size(); ++i) taken = taken && host.stream_push_bar(bars[i]);
                CHECK(taken && host.stream_end(false));
            } else {
                host.run(bars.data(), static_cast<int>(bars.size()), row.input, row.input, false, 4,
                         MagnifierDistribution::ENDPOINTS);
            }
            CHECK(host.last_error().empty());
            const auto minutes = [&](std::int64_t at) { return (at - row.start) / kMinute; };
            std::vector<Told> told;
            for (const Delivery& got : host.deliveries)
                told.push_back({minutes(got.bar.timestamp), minutes(got.context.interval.open_ms),
                                minutes(got.context.interval.next_period_open_ms),
                                static_cast<int>(got.bar.open - 100.0),
                                static_cast<int>(got.bar.volume)});
            CHECK(told == row.bars);
            if (told == row.bars) continue;
            std::printf("  in a %s:\n", live ? "stream" : "batch");
            for (const Told& bar : told)
                std::printf("    named %lld, from %lld to %lld, input %d, %d inputs\n",
                            static_cast<long long>(bar.name), static_cast<long long>(bar.opening),
                            static_cast<long long>(bar.next), bar.first, bar.inputs);
        }
    }
}

// ---- 2. lookahead_on: the same buckets on each group's first bar ----------

void test_hourly_lookahead() {
    scenario = "hourly lookahead_on";
    const std::vector<Bar> bars = quarter_hour_bars(16);
    NativeRunSpec spec = base_spec("15", "15", "native-htf-on");
    NativeTimeframeSubscription hourly;
    hourly.tf = "60";
    hourly.lookahead = true;
    spec.subscriptions.push_back(hourly);

    SeriesHost host;
    const auto setup = host.configure_native(spec);
    CHECK(setup.status == NativeSetupStatus::Applied);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false, 4,
             MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    if (!host.last_error().empty()) std::printf("  error: %s\n", host.last_error().c_str());

    CHECK(host.deliveries.size() == 4);
    if (host.deliveries.size() != 4) return;
    const std::int64_t origin = bars.front().timestamp;
    for (std::size_t k = 0; k < host.deliveries.size(); ++k) {
        const Delivery& delivery = host.deliveries[k];
        const Bar want = hand_aggregate(bars, static_cast<int>(k) * 4, 4,
                                        origin + static_cast<std::int64_t>(k) * kHour);
        check_bucket(delivery.bar, want, "lookahead bucket");
        CHECK(delivery.accessor_matches);
        CHECK(delivery.bars_before == static_cast<int>(k) * 4);
        CHECK(delivery.context.delivered_at_ms == bars[k * 4].timestamp);
    }
    std::vector<std::string> want_log;
    for (int i = 0; i < 16; ++i) {
        want_log.push_back("input:" + std::to_string(i) + "@"
                           + std::to_string(bars[static_cast<std::size_t>(i)].timestamp));
        if (i % 4 == 0) {
            want_log.push_back("htf:0@" + std::to_string(
                origin + static_cast<std::int64_t>(i / 4) * kHour));
        }
        want_log.push_back("bar@"
            + std::to_string(bars[static_cast<std::size_t>(i)].timestamp));
    }
    CHECK(host.log == want_log);
}

// ---- 2b. several instances of one timeframe -------------------------------
//
// A subscription is a series INSTANCE: two "60" series over the same 15m
// input are two evaluators with their own bucket state, delivered under their
// own index, and the accessor answers each independently.

void test_same_timeframe_instances() {
    scenario = "two instances of one timeframe";
    const std::vector<Bar> bars = quarter_hour_bars(16);
    NativeRunSpec spec = base_spec("15", "15", "native-htf-instances");
    NativeTimeframeSubscription hourly;
    hourly.tf = "60";
    spec.subscriptions.push_back(hourly);
    spec.subscriptions.push_back(hourly);

    SeriesHost host;
    host.probes = 2;
    const auto setup = host.configure_native(spec);
    CHECK(setup.status == NativeSetupStatus::Applied);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false, 4,
             MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    if (!host.last_error().empty()) std::printf("  error: %s\n", host.last_error().c_str());

    CHECK(host.deliveries.size() == 8);
    if (host.deliveries.size() != 8) return;
    const std::int64_t origin = bars.front().timestamp;
    for (std::size_t k = 0; k < 4; ++k) {
        const Bar want = hand_aggregate(bars, static_cast<int>(k) * 4, 4,
                                        origin + static_cast<std::int64_t>(k) * kHour);
        for (std::size_t instance = 0; instance < 2; ++instance) {
            const Delivery& delivery = host.deliveries[k * 2 + instance];
            check_bucket(delivery.bar, want, "instance bucket");
            CHECK(delivery.subscription == instance);
            CHECK(delivery.accessor_matches);
            CHECK(delivery.bars_before == static_cast<int>(k) * 4 + 3);
            CHECK(delivery.context.delivered_at_ms == bars[k * 4 + 3].timestamp);
            CHECK(delivery.context.completion == NativeCompletionKind::Confirmed);
            CHECK(delivery.context.interval.open_ms
                  == origin + static_cast<std::int64_t>(k) * kHour);
        }
    }
    // Both accessors answer, bar for bar, with the same series: nothing about
    // one instance's delivery reaches the other's slot.
    CHECK(host.series_at_bar.size() == 16);
    for (std::size_t i = 0; i < host.series_at_bar.size(); ++i) {
        const auto& row = host.series_at_bar[i];
        CHECK(row.size() == 2);
        if (row.size() != 2) continue;
        CHECK(row[0].has_value() == row[1].has_value());
        CHECK(row[0].has_value() == (i >= 3));
        if (!row[0] || !row[1]) continue;
        check_bucket(*row[1], *row[0], "instance accessor");
    }

    // Three instances, two of them sharing a period, the third coarser.
    NativeRunSpec mixed = base_spec("15", "15", "native-htf-instances-3");
    mixed.subscriptions.push_back(hourly);
    mixed.subscriptions.push_back(hourly);
    NativeTimeframeSubscription four_hourly;
    four_hourly.tf = "240";
    mixed.subscriptions.push_back(four_hourly);

    SeriesHost third;
    const auto mixed_setup = third.configure_native(mixed);
    CHECK(mixed_setup.status == NativeSetupStatus::Applied);
    third.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false, 4,
              MagnifierDistribution::ENDPOINTS);
    CHECK(third.last_error().empty());
    if (!third.last_error().empty()) std::printf("  error: %s\n", third.last_error().c_str());

    // 4 hourly buckets twice, and one four-hourly bucket over the same 16 bars.
    CHECK(third.deliveries.size() == 9);
    if (third.deliveries.size() != 9) return;
    std::vector<std::size_t> want_indexes{0, 1, 0, 1, 0, 1, 0, 1, 2};
    std::vector<std::size_t> got_indexes;
    for (const Delivery& delivery : third.deliveries) {
        got_indexes.push_back(delivery.subscription);
    }
    CHECK(got_indexes == want_indexes);
    const Delivery& coarse = third.deliveries.back();
    check_bucket(coarse.bar, hand_aggregate(bars, 0, 16, origin), "four-hourly bucket");
    CHECK(coarse.context.delivered_at_ms == bars[15].timestamp);
    CHECK(coarse.accessor_matches);
}

// ---- 2c. barmerge.gaps_on clears the series between deliveries ------------
//
// The FNV-1a digest of one plain hourly series — `tf` "60", lookahead off, no
// authoritative bars — as the fold produced it before `gaps` existed:
// u(1) size, u(2) + "60", u(0) lookahead, u(0) bars. A gaps_off series must
// still hash to exactly this, which is what keeps every established
// subscription digest (and the continuation identity folding it) unchanged.
constexpr std::uint64_t kHourlySeriesDigest = 13834961980321333110ull;

void test_gaps_clears_between_deliveries() {
    scenario = "gaps_on";
    const std::vector<Bar> bars = quarter_hour_bars(16);
    NativeRunSpec spec = base_spec("15", "15", "native-htf-gaps");
    NativeTimeframeSubscription gapped;
    gapped.tf = "60";
    gapped.gaps = true;
    NativeTimeframeSubscription standing;  // the same series, gaps_off
    standing.tf = "60";
    NativeTimeframeSubscription gapped_lookahead;
    gapped_lookahead.tf = "60";
    gapped_lookahead.gaps = true;
    gapped_lookahead.lookahead = true;
    spec.subscriptions.push_back(gapped);
    spec.subscriptions.push_back(standing);
    spec.subscriptions.push_back(gapped_lookahead);

    SeriesHost host;
    host.probes = 3;
    const auto setup = host.configure_native(spec);
    CHECK(setup.status == NativeSetupStatus::Applied);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false, 4,
             MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    if (!host.last_error().empty()) std::printf("  error: %s\n", host.last_error().c_str());

    // Gaps changes no completion and no delivery: 4 buckets per series.
    CHECK(host.deliveries.size() == 12);
    std::size_t per_index[3] = {0, 0, 0};
    for (const Delivery& delivery : host.deliveries) {
        CHECK(delivery.subscription < 3);
        if (delivery.subscription < 3) ++per_index[delivery.subscription];
        CHECK(delivery.accessor_matches);
    }
    CHECK(per_index[0] == 4);
    CHECK(per_index[1] == 4);
    CHECK(per_index[2] == 4);

    // The push side of gaps: the generated clear_security() a source host
    // implements is called on every input the gapped series delivers nothing
    // on -- 12 of the 16 for the lookahead_off series, the same 12 for the
    // lookahead_on one (delivered on the four opening bars) -- and never for
    // the gaps_off twin. A bare host's clear_security is the base no-op.
    CHECK(host.clears[0] == 12);
    CHECK(host.clears.count(1) == 0);
    CHECK(host.clears[2] == 12);

    const std::int64_t origin = bars.front().timestamp;
    CHECK(host.series_at_bar.size() == 16);
    for (std::size_t i = 0; i < host.series_at_bar.size(); ++i) {
        const auto& row = host.series_at_bar[i];
        CHECK(row.size() == 3);
        if (row.size() != 3) continue;
        // gaps_on, lookahead_off: the value exists only on the bar that
        // completes a bucket.
        CHECK(row[0].has_value() == (i % 4 == 3));
        // gaps_off: the same bucket stands until the next one replaces it.
        CHECK(row[1].has_value() == (i >= 3));
        // gaps_on, lookahead_on: only on the bar that OPENS a bucket.
        CHECK(row[2].has_value() == (i % 4 == 0));
        if (row[0]) {
            const Bar want = hand_aggregate(bars, static_cast<int>(i / 4) * 4, 4,
                                            origin + static_cast<std::int64_t>(i / 4) * kHour);
            check_bucket(*row[0], want, "gapped bucket");
            CHECK(row[1].has_value());
            if (row[1]) check_bucket(*row[1], want, "standing bucket");
        }
        if (row[2]) {
            const Bar want = hand_aggregate(bars, static_cast<int>(i / 4) * 4, 4,
                                            origin + static_cast<std::int64_t>(i / 4) * kHour);
            check_bucket(*row[2], want, "gapped lookahead bucket");
        }
    }

    // Digest neutrality: a gaps_off series hashes as it did before the field
    // existed, and setting gaps moves the digest.
    std::vector<NativeTimeframeSubscription> plain{standing};
    const std::uint64_t plain_digest = native_timeframe_subscriptions_digest(plain);
    if (plain_digest != kHourlySeriesDigest) {
        std::printf("  hourly series digest %llu, pinned %llu\n",
                    static_cast<unsigned long long>(plain_digest),
                    static_cast<unsigned long long>(kHourlySeriesDigest));
    }
    CHECK(plain_digest == kHourlySeriesDigest);
    std::vector<NativeTimeframeSubscription> gapped_only{gapped};
    CHECK(native_timeframe_subscriptions_digest(gapped_only) != kHourlySeriesDigest);
}

// ---- 2d. the begin-time declaration hook ---------------------------------

void test_begin_time_declaration() {
    scenario = "begin-time declaration";
    const std::vector<Bar> bars = quarter_hour_bars(16);
    const std::int64_t origin = bars.front().timestamp;
    NativeTimeframeSubscription hourly;
    hourly.tf = "60";

    // Outside a run there is nothing to declare against.
    DeclaringHost unconfigured;
    CHECK(!unconfigured.declare_timeframe_subscriptions({hourly}));
    // ... and the typed spelling says WHICH refusal that is: the call was not
    // made from on_native_run_begin, so no list was ever judged (R5 gap lane
    // E18, E12 finding 3). The bare bool above cannot tell this apart from a
    // list the input timeframe refuses.
    const auto unconfigured_result =
        unconfigured.declare_timeframe_subscriptions_result({hourly});
    CHECK(unconfigured_result.status == NativeSetupStatus::Failed);
    CHECK(unconfigured_result.validation.error == NativeRunSpecError::WrongPhase);
    CHECK(unconfigured_result.validation.field == NativeRunSpecField::None);

    // The spec names NO series; the host names one at begin, after clearing
    // and rebuilding the engine's evaluator states as generated code does.
    NativeRunSpec spec = base_spec("15", "15", "native-htf-declare");
    DeclaringHost host;
    host.declare.push_back(hourly);
    host.register_own_evaluator = true;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false, 4,
             MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    if (!host.last_error().empty()) std::printf("  error: %s\n", host.last_error().c_str());

    CHECK(host.declared_at_begin);
    // Legal only inside on_native_run_begin.
    CHECK(!host.declared_outside_begin);
    // The typed answer is exactly that bool, plus the reason it hides.
    CHECK(host.begin_result.status == NativeSetupStatus::Applied);
    CHECK(host.begin_result.validation.ok());
    CHECK(host.outside_result.status == NativeSetupStatus::Failed);
    CHECK(host.outside_result.validation.error == NativeRunSpecError::WrongPhase);
    CHECK(host.outside_result.validation.field == NativeRunSpecField::None);
    CHECK(host.deliveries.size() == 4);
    if (host.deliveries.size() == 4) {
        for (std::size_t k = 0; k < 4; ++k) {
            const Bar want = hand_aggregate(bars, static_cast<int>(k) * 4, 4,
                                            origin + static_cast<std::int64_t>(k) * kHour);
            check_bucket(host.deliveries[k].bar, want, "declared bucket");
            CHECK(host.deliveries[k].accessor_matches);
            CHECK(host.deliveries[k].bars_before == static_cast<int>(k) * 4 + 3);
        }
    }
    // The host's own registration survives, and the kernel's is appended
    // after it rather than in place of it.
    CHECK(host.evaluator_states() == 2);
    // The kernel feeds only the states it registered itself.
    CHECK(host.own_evaluations == 0);
    // The staged spec names what actually ran, so the run's continuation
    // identity folds the declared series.
    const auto view = host.native_state();
    CHECK(view.spec != nullptr);
    if (view.spec != nullptr) {
        CHECK(view.spec->subscriptions.size() == 1);
        if (view.spec->subscriptions.size() == 1) {
            CHECK(view.spec->subscriptions[0].tf == "60");
        }
    }

    // A list this run's input timeframe would refuse is refused by the hook,
    // and the staged list is left exactly as it was.
    NativeRunSpec staged = base_spec("15", "15", "native-htf-declare-refused");
    staged.subscriptions.push_back(hourly);
    DeclaringHost refused;
    NativeTimeframeSubscription finer;
    finer.tf = "5";
    refused.declare.push_back(finer);
    CHECK(refused.configure_native(staged).status == NativeSetupStatus::Applied);
    refused.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false, 4,
                MagnifierDistribution::ENDPOINTS);
    CHECK(refused.last_error().empty());
    CHECK(!refused.declared_at_begin);
    CHECK(refused.deliveries.size() == 4);
    if (refused.deliveries.size() == 4) {
        check_bucket(refused.deliveries[0].bar, hand_aggregate(bars, 0, 4, origin),
                     "staged bucket after a refused declaration");
    }
}

// ---- 2d-bis. the begin-time refusals are told apart by name ---------------

// The hook's two refusals are distinct, and the second is the one
// configure_native would have given for the same list.
void test_begin_time_declaration_refusals() {
    scenario = "begin-time declaration refusals";
    const std::vector<Bar> bars = quarter_hour_bars(16);
    NativeTimeframeSubscription hourly;
    hourly.tf = "60";
    NativeTimeframeSubscription finer;
    finer.tf = "5";

    DeclaringHost host;
    host.declare.push_back(hourly);
    host.declare_refused.push_back(finer);
    CHECK(host.configure_native(base_spec("15", "15", "native-htf-declare-refused")).status
          == NativeSetupStatus::Applied);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false, 4,
             MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());

    // A list the run's input timeframe refuses: the validation's own words,
    // not the phase's.
    CHECK(host.refused_result.status == NativeSetupStatus::Failed);
    CHECK(host.refused_result.validation.error
          == NativeRunSpecError::SubscriptionFinerThanInput);
    CHECK(host.refused_result.validation.field == NativeRunSpecField::SubscriptionTimeframe);

    // Which is the same answer configure_native gives for the same list, as
    // the hook's contract says: the same validation, the same words.
    NativeRunSpec staged = base_spec("15", "15", "native-htf-declare-refused-staged");
    staged.subscriptions.push_back(finer);
    SeriesHost setup_host;
    const auto setup = setup_host.configure_native(staged);
    CHECK(setup.status == host.refused_result.status);
    CHECK(setup.validation.error == host.refused_result.validation.error);
    CHECK(setup.validation.field == host.refused_result.validation.field);

    // The refusal staged nothing: the good list that followed it still ran.
    CHECK(host.begin_result.status == NativeSetupStatus::Applied);
    CHECK(host.deliveries.size() == 4);
}

// ---- 2e. the previous run's series are torn down before on_native_run_begin
//
// A host that declared a series in one run and registers the SAME evaluator
// state itself in the next -- the adapter switching a site from the kernel's
// drive to its own -- must keep that state. The kernel tears its previous
// registration down before the host's run-begin callback, so what the
// callback registers can never be mistaken for the kernel's own tail.
class SwitchingHost final : public NativeStrategyHost {
public:
    bool register_own = false;
    int evaluations = 0;

    void on_native_run_begin() override {
        if (!register_own) return;
        security_eval_states_.clear();
        register_security_eval(0, "60", "15");
    }
    void evaluate_security(int sec_id, const Bar&, bool is_complete) override {
        if (sec_id == 0 && is_complete) ++evaluations;
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    std::size_t evaluator_states() const { return security_eval_states_.size(); }
};

void test_teardown_precedes_run_begin() {
    scenario = "teardown precedes run begin";
    const std::vector<Bar> bars = quarter_hour_bars(16);
    NativeTimeframeSubscription hourly;
    hourly.tf = "60";

    // Run 1: the spec declares "60"; the kernel registers it as sec_id 0 and
    // its four completions reach evaluate_security.
    NativeRunSpec declared = base_spec("15", "15", "native-htf-teardown");
    declared.subscriptions.push_back(hourly);
    SwitchingHost host;
    CHECK(host.configure_native(declared).status == NativeSetupStatus::Applied);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false, 4,
             MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    if (!host.last_error().empty()) std::printf("  error: %s\n", host.last_error().c_str());
    CHECK(host.evaluator_states() == 1);
    CHECK(host.evaluations == 4);

    // Run 2, same host: the spec declares nothing and the host registers the
    // identical state itself at begin. It is the host's, and it stays:
    // nothing pumps it (this host has no pump of its own), nothing erases it.
    NativeRunSpec own = base_spec("15", "15", "native-htf-teardown");
    own.identity.run_number = 2;
    host.register_own = true;
    host.evaluations = 0;
    CHECK(host.configure_native(own).status == NativeSetupStatus::Applied);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false, 4,
             MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    if (!host.last_error().empty()) std::printf("  error: %s\n", host.last_error().c_str());
    CHECK(host.evaluator_states() == 1);
    CHECK(host.evaluations == 0);
    CHECK(!host.native_series_bar(0).has_value());
}

// ---- 3. authoritative bars replace the aggregate --------------------------

void test_authoritative_bars_override() {
    scenario = "authoritative bars";
    const std::vector<Bar> bars = quarter_hour_bars(16);
    const std::int64_t origin = bars.front().timestamp;

    std::vector<Bar> exchange;
    for (int k = 0; k < 4; ++k) {
        Bar bar{};
        bar.open = 1000.0 + k;
        bar.high = 1010.0 + k;
        bar.low = 990.0 + k;
        bar.close = 1005.0 + k;
        bar.volume = 7777.0 + k;
        bar.timestamp = origin + static_cast<std::int64_t>(k) * kHour;
        exchange.push_back(bar);
    }

    NativeRunSpec spec = base_spec("15", "15", "native-htf-feed");
    NativeTimeframeSubscription hourly;
    hourly.tf = "60";
    hourly.authoritative_bars = exchange;
    spec.subscriptions.push_back(hourly);

    SeriesHost host;
    const auto setup = host.configure_native(spec);
    CHECK(setup.status == NativeSetupStatus::Applied);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false, 4,
             MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    if (!host.last_error().empty()) std::printf("  error: %s\n", host.last_error().c_str());

    CHECK(host.deliveries.size() == 4);
    if (host.deliveries.size() != 4) return;
    for (std::size_t k = 0; k < host.deliveries.size(); ++k) {
        check_bucket(host.deliveries[k].bar, exchange[k], "exchange bucket");
        const Bar aggregate = hand_aggregate(bars, static_cast<int>(k) * 4, 4,
                                             exchange[k].timestamp);
        CHECK(!same(host.deliveries[k].bar.close, aggregate.close));
    }
    CHECK(host.native_security_substitutions() == 4);
    CHECK(host.native_security_misses() == 0);
}

// ---- 4. a series finer than the input is refused ---------------------------

void test_finer_than_input_is_refused() {
    scenario = "finer than input";
    NativeRunSpec spec = base_spec("15", "15", "native-htf-finer");
    NativeTimeframeSubscription finer;
    finer.tf = "5";
    spec.subscriptions.push_back(finer);

    SeriesHost host;
    const auto setup = host.configure_native(spec);
    CHECK(setup.status == NativeSetupStatus::Failed);
    CHECK(setup.validation.error == NativeRunSpecError::SubscriptionFinerThanInput);
    CHECK(setup.validation.field == NativeRunSpecField::SubscriptionTimeframe);
    CHECK(host.native_state().kind == NativeLifecycleKind::Failed);

    // The neighbouring refusals of the same block, so the named reason is a
    // reason and not a catch-all.
    NativeRunSpec unparsable = base_spec("15", "15", "native-htf-bad");
    NativeTimeframeSubscription broken;
    broken.tf = "not-a-timeframe";
    unparsable.subscriptions.push_back(broken);
    SeriesHost second;
    const auto broken_setup = second.configure_native(unparsable);
    CHECK(broken_setup.status == NativeSetupStatus::Failed);
    CHECK(broken_setup.validation.error
          == NativeRunSpecError::InvalidSubscriptionTimeframe);

    // Two series of one period are two instances and are accepted; only two
    // DIFFERENT authoritative feeds for that one period are refused, because
    // the feed store is keyed by the period's duration.
    NativeRunSpec duplicated = base_spec("15", "15", "native-htf-dup");
    NativeTimeframeSubscription daily;
    daily.tf = "D";
    NativeTimeframeSubscription same_period;
    same_period.tf = "1D";
    duplicated.subscriptions.push_back(daily);
    duplicated.subscriptions.push_back(same_period);
    SeriesHost third;
    const auto duplicate_setup = third.configure_native(duplicated);
    CHECK(duplicate_setup.status == NativeSetupStatus::Applied);

    NativeRunSpec shared_feed = duplicated;
    shared_feed.identity = {"native-htf-dup-shared", 1};
    shared_feed.subscriptions[0].authoritative_bars = {Bar{1, 1, 1, 1, 1, 1000}};
    shared_feed.subscriptions[1].authoritative_bars =
        shared_feed.subscriptions[0].authoritative_bars;
    SeriesHost shared;
    CHECK(shared.configure_native(shared_feed).status == NativeSetupStatus::Applied);

    NativeRunSpec conflicting = shared_feed;
    conflicting.identity = {"native-htf-dup-conflict", 1};
    conflicting.subscriptions[1].authoritative_bars = {Bar{2, 2, 2, 2, 2, 1000}};
    SeriesHost conflicted;
    const auto conflict_setup = conflicted.configure_native(conflicting);
    CHECK(conflict_setup.status == NativeSetupStatus::Failed);
    CHECK(conflict_setup.validation.error
          == NativeRunSpecError::DuplicateSubscriptionTimeframe);
    CHECK(conflict_setup.validation.field == NativeRunSpecField::SubscriptionBars);

    NativeRunSpec unordered = base_spec("15", "15", "native-htf-unordered");
    NativeTimeframeSubscription hourly;
    hourly.tf = "60";
    hourly.authoritative_bars = {Bar{1, 1, 1, 1, 1, 2000}, Bar{1, 1, 1, 1, 1, 1000}};
    unordered.subscriptions.push_back(hourly);
    SeriesHost fourth;
    const auto unordered_setup = fourth.configure_native(unordered);
    CHECK(unordered_setup.status == NativeSetupStatus::Failed);
    CHECK(unordered_setup.validation.error
          == NativeRunSpecError::UnorderedSubscriptionBars);
    CHECK(unordered_setup.validation.field == NativeRunSpecField::SubscriptionBars);
}

// ---- a week and a month are dated by their first day with a bar -----------
//
// include/pineforge/timeframe.hpp, bar_label_ms: "the D/W/M bar is dated by its
// first TRADED session-day". So is the one a run begins in, and one whose
// Monday has no bar, round the clock as with a night part. With
// NativeRunSpec::series_on_chart_grid "the first week or month of a run has the time at
// which it opens itself, though the data begin later: round the clock, and in hours
// with a break that name some days [...], if a part of them runs past midnight [...].
// All the others are dated by their first day with a bar either way"
// (docs/pages/native-engine.md, "Bars on the grid of a chart").
// expectation corrected: 13 -> 16, because a week whose Monday has no bar opens with
// the first session that trades, as recorded on TradingView, and no longer on Friday.
void test_a_period_is_dated_by_its_first_traded_day() {
    struct Row {
        const char* name;
        const char* hours;
        const char* type;
        const char* input;
        std::int64_t width;
        std::vector<std::pair<int, int>> parts;  // minutes from a date's midnight
        bool weekdays;                           // Monday's night opens on Friday
        bool grid;
        std::vector<int> weeks;  // the date in January that each has
        int month;
    };
    const Row rows[] = {
        {"first traded day, round the clock", "24x7", "crypto", "360", 6 * kHour, {{0, 1440}},
         false, false, {3, 8, 16, 22}, 3},
        {"first traded day, a night part and a day part", "1500-0500,0845-1345:1234567",
         "futures", "15", kQuarter, {{-540, 300}, {525, 825}}, false, false, {3, 8, 16, 22}, 3},
        {"first traded day, the same on weekdays", "1500-0500,0845-1345:23456",
         "futures", "15", kQuarter, {{-540, 300}, {525, 825}}, true, false, {3, 6, 16, 20, 27}, 3},
        {"on the grid, round the clock", "24x7", "crypto", "360", 6 * kHour, {{0, 1440}},
         false, true, {1, 8, 16, 22}, 1},
        {"on the grid, a night part and a day part", "1500-0500,0845-1345:1234567",
         "futures", "15", kQuarter, {{-540, 300}, {525, 825}}, false, true, {3, 8, 16, 22}, 3},
        {"on the grid, the same on weekdays", "1500-0500,0845-1345:23456",
         "futures", "15", kQuarter, {{-540, 300}, {525, 825}}, true, true, {-1, 6, 16, 20, 27}, -1},
    };
    for (const Row& row : rows) {
        scenario = row.name;
        const auto at = [](int date, int minute) {  // January 2024 begins on a Monday
            return utc_ms(2024, 1, 1) + (date - 1) * kDay + minute * kMinute;
        };
        std::vector<Bar> bars;
        for (int date = 3; date <= 33; ++date) {  // a Wednesday to Friday 2 February
            if (date == 15) continue;             // a Monday
            const bool weekend = date % 7 == 6 || date % 7 == 0;
            if (row.weekdays && weekend) continue;
            for (const auto& [from, until] : row.parts) {
                const int day = row.weekdays && from < 0 && date % 7 == 1 ? date - 2 : date;
                for (auto open = at(day, from); open < at(day, until); open += row.width)
                    bars.push_back({100.0, 101.0, 99.0, 100.0, 1.0, open});
            }
        }
        NativeRunSpec spec = base_spec(row.input, row.input, "native-first-traded-day");
        spec.type = row.type;
        spec.session = row.hours;
        spec.series_on_chart_grid = row.grid;
        for (const char* tf : {"W", "M"}) {
            NativeTimeframeSubscription series;
            series.tf = tf;
            spec.subscriptions.push_back(series);
        }
        SeriesHost host;
        CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
        host.run(bars.data(), static_cast<int>(bars.size()), row.input, row.input, false, 4,
                 MagnifierDistribution::ENDPOINTS);
        CHECK(host.last_error().empty());
        const int opens = row.parts.front().first;
        std::vector<std::int64_t> weeks, months;
        for (const auto& delivery : host.deliveries)
            (delivery.subscription == 0 ? weeks : months).push_back(delivery.bar.timestamp);
        std::vector<std::int64_t> dated;
        for (const int date : row.weeks) dated.push_back(at(date, opens));
        CHECK(weeks == dated);
        CHECK((months == std::vector<std::int64_t>{at(row.month, opens)}));
    }
}

// ---- 6. a spec without subscriptions keeps its continuation identity -------

// The portable pin of that identity. A raw native_continuation_hash() constant
// is still not pinnable — the consumer folds the resolved timezone identity,
// and since R5 lane E23 that identity is the zone's CONTENT rather than the
// host's paths: the same run now answers the same value on every host, but a
// tzdata release that rewrites the zone's rules still moves it, so a literal
// would pin one release.
// native_run_spec_digest() is exactly the consumer's run-spec fold and nothing
// else, so it is the same number everywhere. Observed on this tree for
// base_spec("15", "15", "native-htf-neutral"); it guards the fold's field list
// and order, while the neutrality itself is the equality below (a spec whose
// `subscriptions` vector is empty hashes as it did before the field existed,
// and declaring one series moves it).
constexpr std::uint64_t kNeutralSpecDigest = 4124988313390852746ull;

class SilentHost final : public NativeStrategyHost {
public:
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
};

std::uint64_t neutral_continuation_hash(const NativeRunSpec& spec) {
    const std::vector<Bar> bars = quarter_hour_bars(8);
    SilentHost host;
    host.configure_native(spec);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false, 4,
             MagnifierDistribution::ENDPOINTS);
    return host.native_continuation_hash();
}

void test_hash_neutrality() {
    scenario = "hash neutrality";
    NativeRunSpec plain = base_spec("15", "15", "native-htf-neutral");
    const std::uint64_t digest = native_run_spec_digest(plain);
    if (digest != kNeutralSpecDigest) {
        std::printf("  spec digest %llu, pinned %llu\n",
                    static_cast<unsigned long long>(digest),
                    static_cast<unsigned long long>(kNeutralSpecDigest));
    }
    CHECK(digest == kNeutralSpecDigest);

    // Stating the field at its default — an empty series list — folds nothing.
    NativeRunSpec stated = plain;
    stated.subscriptions.clear();
    CHECK(native_run_spec_digest(stated) == kNeutralSpecDigest);

    // The run itself keeps its identity too: continuation hashes are compared
    // between two runs in this process, never against a constant, because a
    // continuation hash also folds this machine's timezone resources. Stating
    // the empty series list explicitly drives the batch to the same identity.
    const std::uint64_t hash = neutral_continuation_hash(plain);
    CHECK(neutral_continuation_hash(stated) == hash);

    // The subscriptions digest is folded only when the series exist, so the two
    // specs cannot share a spec fold — nor a continuation — once one declares
    // any.
    NativeRunSpec declared = plain;
    NativeTimeframeSubscription hourly;
    hourly.tf = "60";
    declared.subscriptions.push_back(hourly);
    CHECK(native_run_spec_digest(declared) != kNeutralSpecDigest);
    const std::vector<Bar> bars = quarter_hour_bars(8);
    SeriesHost with_series;
    CHECK(with_series.configure_native(declared).status == NativeSetupStatus::Applied);
    with_series.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false, 4,
                    MagnifierDistribution::ENDPOINTS);
    CHECK(with_series.last_error().empty());
    CHECK(with_series.native_continuation_hash() != hash);
}

// ---- 7. the pump is ordered against the script interval --------------------
//
// Input "15", script "60": the kernel's own aggregated chart, one calculation
// per hour. The feed has a hole from 0:45 through 1:30 -- the four bars an
// exchange outage swallows; a batch admits it -- so hour 0's script bar never
// meets an input of its own that closes it. The first input after the hole,
// 1:45, is the first input of hour 1: it seals hour 0 LazyComplete (the LAZY
// SEAL) and, being hour 1's last bar as well, seals hour 1 Confirmed once it
// has contributed to it. Four series ride on that one input:
//   0. "120": its [0:00, 2:00) bucket is {0:00, 0:15, 0:30, 1:45} and reaches
//      its real end ON 1:45 -- a bucket holding the very input that seals
//      hour 0;
//   1. "45" gaps_on: [0:00, 0:45) completed on 0:30; 1:45 opens [1:30, 2:15)
//      and delivers nothing, so 1:45 CLEARS the series;
//   2. "60": hour 0's bucket closes only at the boundary 1:45 crosses, so it
//      is delivered LazyComplete on 1:45;
//   3. "60" lookahead_on: hour 1's bucket, {1:45}, is delivered on its first
//      input, 1:45.
// Hour 0's calculation reads the series exactly as its own inputs left them
// -- 0 empty, 1 the [0:00, 0:45) bucket, 2 empty, 3 hour 0's bucket -- then
// come 1:45's deliveries, then hour 1's calculation. Before this change the
// pump ran on 1:45 BEFORE the lazy seal, so hour 0 read 0 = the [0:00, 2:00)
// bucket holding 1:45, 1 = empty, 2 = its own hour's bucket and 3 = hour 1's
// bucket: the one-input leak this scenario pins shut (it fails on 87b3b06).

// The 12 quarter hours of 0:00-2:45 without 0:45, 1:00, 1:15 and 1:30.
std::vector<Bar> holed_quarter_hours() {
    const std::vector<Bar> all = quarter_hour_bars(12);
    std::vector<Bar> bars;
    for (std::size_t i = 0; i < all.size(); ++i) {
        if (i >= 3 && i <= 6) continue;
        bars.push_back(all[i]);
    }
    return bars;
}

void check_series(const std::optional<Bar>& got, const std::optional<Bar>& want,
                  const char* tag) {
    CHECK(got.has_value() == want.has_value());
    if (got.has_value() != want.has_value()) {
        if (got) {
            std::printf("  %s: got t %lld o %.6g h %.6g l %.6g c %.6g v %.6g; want empty\n",
                        tag, static_cast<long long>(got->timestamp), got->open, got->high,
                        got->low, got->close, got->volume);
        } else {
            std::printf("  %s: empty, want a bucket\n", tag);
        }
        return;
    }
    if (got && want) check_bucket(*got, *want, tag);
}

void test_lazy_seal_precedes_the_pump() {
    scenario = "lazy seal precedes the pump";
    const std::vector<Bar> bars = holed_quarter_hours();
    CHECK(bars.size() == 8);
    const std::int64_t origin = bars.front().timestamp;
    CHECK(bars[3].timestamp == origin + 105 * kMinute);

    NativeRunSpec spec = base_spec("15", "60", "native-htf-lazy-seal");
    NativeTimeframeSubscription two_hourly;
    two_hourly.tf = "120";
    NativeTimeframeSubscription gapped;
    gapped.tf = "45";
    gapped.gaps = true;
    NativeTimeframeSubscription hourly;
    hourly.tf = "60";
    NativeTimeframeSubscription hourly_lookahead;
    hourly_lookahead.tf = "60";
    hourly_lookahead.lookahead = true;
    spec.subscriptions.push_back(two_hourly);
    spec.subscriptions.push_back(gapped);
    spec.subscriptions.push_back(hourly);
    spec.subscriptions.push_back(hourly_lookahead);

    SeriesHost host;
    host.probes = 4;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "60", false, 4,
             MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    if (!host.last_error().empty()) std::printf("  error: %s\n", host.last_error().c_str());

    // The premise: three script bars, and hour 0's is the lazily sealed one.
    CHECK(host.bars_seen == 3);
    CHECK(host.completions.size() == 3);
    if (host.completions.size() == 3) {
        CHECK(host.completions[0] == NativeCompletionKind::LazyComplete);
        CHECK(host.completions[1] == NativeCompletionKind::Confirmed);
        CHECK(host.completions[2] == NativeCompletionKind::Confirmed);
    }

    // The buckets, by hand.
    const Bar hour0 = hand_aggregate(bars, 0, 3, origin);
    const Bar hour1 = hand_aggregate(bars, 3, 1, origin + kHour);
    const Bar hour2 = hand_aggregate(bars, 4, 4, origin + 2 * kHour);
    const Bar two_hours = hand_aggregate(bars, 0, 4, origin);
    const Bar first45 = hand_aggregate(bars, 0, 3, origin);
    const Bar second45 = hand_aggregate(bars, 3, 2, origin + 90 * kMinute);
    const Bar third45 = hand_aggregate(bars, 5, 3, origin + 135 * kMinute);

    // What each calculation read. Hour 0 reads the series as its own three
    // inputs left them: nothing of 1:45 -- not the bucket it completes, not
    // the clear it performs, not the boundary it closes, not the lookahead
    // bucket it opens.
    CHECK(host.series_at_bar.size() == 3);
    if (host.series_at_bar.size() == 3) {
        const auto& hour0_read = host.series_at_bar[0];
        CHECK(hour0_read.size() == 4);
        if (hour0_read.size() == 4) {
            check_series(hour0_read[0], std::nullopt, "hour 0 reads 120");
            check_series(hour0_read[1], first45, "hour 0 reads 45 gaps");
            check_series(hour0_read[2], std::nullopt, "hour 0 reads 60");
            check_series(hour0_read[3], hour0, "hour 0 reads 60 lookahead");
        }
        // Hour 1 -- {1:45}, sealed by its own input right after -- reads what
        // 1:45 delivered: the 120 bucket, the cleared gapped series, hour 0's
        // bucket, and its own bucket under lookahead.
        const auto& hour1_read = host.series_at_bar[1];
        CHECK(hour1_read.size() == 4);
        if (hour1_read.size() == 4) {
            check_series(hour1_read[0], two_hours, "hour 1 reads 120");
            check_series(hour1_read[1], std::nullopt, "hour 1 reads 45 gaps");
            check_series(hour1_read[2], hour0, "hour 1 reads 60");
            check_series(hour1_read[3], hour1, "hour 1 reads 60 lookahead");
        }
        const auto& hour2_read = host.series_at_bar[2];
        CHECK(hour2_read.size() == 4);
        if (hour2_read.size() == 4) {
            check_series(hour2_read[0], two_hours, "hour 2 reads 120");
            check_series(hour2_read[1], third45, "hour 2 reads 45 gaps");
            check_series(hour2_read[2], hour2, "hour 2 reads 60");
            check_series(hour2_read[3], hour2, "hour 2 reads 60 lookahead");
        }
    }

    // The deliveries, in order, each with the number of script bars already
    // calculated when it arrived: the three riding on 1:45 arrive AFTER hour
    // 0's calculation (1) and before hour 1's.
    struct Want {
        std::size_t subscription;
        Bar bar;
        std::int64_t delivered_at_ms;
        NativeCompletionKind completion;
        int bars_before;
    };
    const std::vector<Want> want_deliveries{
        {3, hour0, bars[0].timestamp, NativeCompletionKind::LazyComplete, 0},
        {1, first45, bars[2].timestamp, NativeCompletionKind::Confirmed, 0},
        {0, two_hours, bars[3].timestamp, NativeCompletionKind::Confirmed, 1},
        {2, hour0, bars[3].timestamp, NativeCompletionKind::LazyComplete, 1},
        {3, hour1, bars[3].timestamp, NativeCompletionKind::LazyComplete, 1},
        {1, second45, bars[4].timestamp, NativeCompletionKind::Confirmed, 2},
        {2, hour1, bars[4].timestamp, NativeCompletionKind::LazyComplete, 2},
        {3, hour2, bars[4].timestamp, NativeCompletionKind::Confirmed, 2},
        {1, third45, bars[7].timestamp, NativeCompletionKind::Confirmed, 2},
        {2, hour2, bars[7].timestamp, NativeCompletionKind::Confirmed, 2},
    };
    CHECK(host.deliveries.size() == want_deliveries.size());
    if (host.deliveries.size() == want_deliveries.size()) {
        for (std::size_t i = 0; i < want_deliveries.size(); ++i) {
            const Delivery& got = host.deliveries[i];
            const Want& want = want_deliveries[i];
            CHECK(got.subscription == want.subscription);
            check_bucket(got.bar, want.bar, "lazy-seal delivery");
            CHECK(got.context.delivered_at_ms == want.delivered_at_ms);
            CHECK(got.context.completion == want.completion);
            CHECK(got.bars_before == want.bars_before);
            CHECK(got.accessor_matches);
        }
    }

    // The whole sequence. On 1:45: hour 0's calculation, the input, 1:45's
    // three deliveries, hour 1's calculation. (A script bar is presented
    // under its first contributing input's stamp.)
    // expectation corrected: "input:3", then the bar of 0:00 -> the bar first, because
    // "What it calculates sees nothing of input i+1" (docs/pages/native-engine.md,
    // "Chronology against the script interval").
    const auto stamp = [&bars](std::size_t i) {
        return std::to_string(bars[i].timestamp);
    };
    const auto label = [origin](std::int64_t offset_ms) {
        return std::to_string(origin + offset_ms);
    };
    const std::vector<std::string> want_log{
        "input:0@" + stamp(0), "htf:3@" + label(0),
        "input:1@" + stamp(1),
        "input:2@" + stamp(2), "htf:1@" + label(0),
        "bar@" + stamp(0), "input:3@" + stamp(3),
            "htf:0@" + label(0), "htf:2@" + label(0), "htf:3@" + label(kHour),
            "bar@" + stamp(3),
        "input:4@" + stamp(4), "htf:1@" + label(90 * kMinute),
            "htf:2@" + label(kHour), "htf:3@" + label(2 * kHour),
        "input:5@" + stamp(5),
        "input:6@" + stamp(6),
        "input:7@" + stamp(7), "htf:1@" + label(135 * kMinute),
            "htf:2@" + label(2 * kHour), "bar@" + stamp(4),
    };
    CHECK(host.log == want_log);
    if (host.log != want_log) {
        for (std::size_t i = 0; i < std::max(host.log.size(), want_log.size()); ++i) {
            const std::string got = i < host.log.size() ? host.log[i] : std::string("-");
            const std::string exp = i < want_log.size() ? want_log[i] : std::string("-");
            if (got != exp) std::printf("  log[%zu]: got %s want %s\n", i, got.c_str(),
                                        exp.c_str());
        }
    }

    // The same feed with no series declared calculates the same three bars,
    // sealed the same way and in the same order.
    NativeRunSpec plain = base_spec("15", "60", "native-htf-lazy-seal-plain");
    SeriesHost bare;
    CHECK(bare.configure_native(plain).status == NativeSetupStatus::Applied);
    bare.run(bars.data(), static_cast<int>(bars.size()), "15", "60", false, 4,
             MagnifierDistribution::ENDPOINTS);
    CHECK(bare.last_error().empty());
    CHECK(bare.deliveries.empty());
    CHECK(bare.completions == host.completions);
    std::vector<std::string> bare_log;
    for (const std::string& entry : host.log) {
        if (entry.rfind("htf:", 0) != 0) bare_log.push_back(entry);
    }
    CHECK(bare.log == bare_log);
}

// Retained chart-clock facts are replayed through the actual subscription
// callback and pull accessor. All TV assertions below cite:
// Retained TradingView capture: decoded.json
// SHA256 9dd2b5b17e428532d1280c0151330d715949610304a74e849bbefd22f86ba12c
// A.bars[0..95] and B.bars[0..47]; the data header records the member mapping.
void test_fixed_period_native_subscription_replays() {
    namespace fact = tv_fixed_period_75_fact;
    for (int chart : {30, 60}) {
        for (bool changed : {false, true}) {
            // Auxiliary lookahead has the FIRST FEED contributor contract,
            // checked separately below; it is not the chart-clock B mapping.
            for (int aux : {0, 10, 5, 1}) {
                if (chart == 60 && changed && aux != 0) continue;
                scenario = "native fixed-period retained replay";
                auto bars = native_fixed_period_fixture::input(chart);
                NativeRunSpec spec = base_spec(
                    std::to_string(chart).c_str(), std::to_string(chart).c_str(),
                    "native-fixed-period-replay");
                NativeTimeframeSubscription series;
                series.tf = "75";
                series.authoritative_bars = native_fixed_period_fixture::native();
                series.lookahead = chart == 60 && changed;
                series.gaps = chart == 30 && changed;
                if (aux != 0) {
                    NativeAuxiliaryFeed feed;
                    feed.tf = std::to_string(aux);
                    feed.bars = native_fixed_period_fixture::input(aux);
                    spec.auxiliary_feed = feed;
                    series.source = NativeSeriesSource::AuxiliaryFeed;
                }
                spec.subscriptions.push_back(series);
                SeriesHost host;
                host.probes = 1;
                const auto setup = host.configure_native(spec);
                CHECK(setup.status == NativeSetupStatus::Applied);
                // A setup refusal is distinct from a behavior failure; keep
                // trying every other form instead of terminating this target.
                if (setup.status != NativeSetupStatus::Applied) continue;
                host.run(bars.data(), static_cast<int>(bars.size()), spec.input_tf,
                         spec.script_tf, false, 4, MagnifierDistribution::ENDPOINTS);
                CHECK(host.last_error().empty());
                const int count = chart == 30 ? fact::kChart30Bars : fact::kChart60Bars;
                CHECK(host.series_at_bar.size() == static_cast<std::size_t>(count));
                const int* tape = chart == 30
                    ? (changed ? fact::kChart30GapsOn : fact::kChart30GapsOff)
                    : (changed ? fact::kChart60LookaheadOn : fact::kChart60LookaheadOff);
                for (int i = 0; i < count &&
                     i < static_cast<int>(host.series_at_bar.size()); ++i) {
                    CHECK(host.series_at_bar[i].size() == 1);
                    if (host.series_at_bar[i].size() != 1) continue;
                    const auto& got = host.series_at_bar[i][0];
                    CHECK(got.has_value() == (tape[i] >= 0));
                    if (!got || tape[i] < 0) continue;
                    const auto& want = fact::kBars[tape[i]];
                    CHECK(got->close == want.value);
                    CHECK(got->timestamp == fact::kOriginMs +
                          want.open_minute * fact::kMinuteMs);
                    check_bucket(*got, series.authoritative_bars[tape[i]], "native payload");
                }
                CHECK(!host.deliveries.empty());
                for (const auto& delivery : host.deliveries) {
                    CHECK(delivery.accessor_matches);
                    // Callback interval is independently checked against the
                    // capture's requested close, not derived from the engine.
                    for (const auto& row : fact::kBars) {
                        if (delivery.bar.timestamp != fact::kOriginMs +
                            row.open_minute * fact::kMinuteMs) continue;
                        CHECK(delivery.context.interval.last_traded_close_ms ==
                              fact::kOriginMs + row.close_minute * fact::kMinuteMs);
                    }
                }
            }
        }
    }
}

void test_fixed_period_first_feed_contributor() {
    scenario = "fixed period first contributing feed input";
    namespace fact = tv_fixed_period_75_fact;
    for (int aux : {0, 10, 5, 1}) {
        NativeRunSpec spec = base_spec("60", "60", "native-fixed-first-contributor");
        NativeTimeframeSubscription series;
        series.tf = "75"; series.lookahead = true;
        series.authoritative_bars = native_fixed_period_fixture::native();
        if (aux != 0) {
            NativeAuxiliaryFeed feed;
            feed.tf = std::to_string(aux);
            feed.bars = native_fixed_period_fixture::input(aux, 360);
            spec.auxiliary_feed = feed;
            series.source = NativeSeriesSource::AuxiliaryFeed;
        }
        spec.subscriptions.push_back(series);
        SeriesHost host;
        const auto setup = host.configure_native(spec);
        CHECK(setup.status == NativeSetupStatus::Applied);
        if (setup.status != NativeSetupStatus::Applied) continue;
        const auto bars = native_fixed_period_fixture::input(60, 360);
        host.run(bars.data(), static_cast<int>(bars.size()), "60", "60",
                 false, 4, MagnifierDistribution::ENDPOINTS);
        CHECK(host.last_error().empty());
        bool saw_second = false;
        for (const auto& delivery : host.deliveries) {
            if (delivery.bar.timestamp != fact::kOriginMs + 75 * fact::kMinuteMs) continue;
            saw_second = true;
            // Native contract, not uncaptured TV prices: primary 60m first
            // contributes at 120; auxiliary first contributes at 75 (1/5m)
            // or 80 (10m), in the slice of primary [60,120).
            const int expected_input = aux == 0 ? 120 : 60;
            CHECK(delivery.context.delivered_at_ms ==
                  fact::kOriginMs + expected_input * fact::kMinuteMs);
            CHECK(delivery.bars_before == expected_input / 60);
            CHECK(delivery.accessor_matches);
        }
        CHECK(saw_second);
    }
    for (int fine : {10, 5, 1}) {
        NativeRunSpec spec = base_spec(
            std::to_string(fine).c_str(), "60", "native-fixed-first-fine-primary");
        NativeTimeframeSubscription series;
        series.tf = "75"; series.lookahead = true;
        series.authoritative_bars = native_fixed_period_fixture::native();
        spec.subscriptions.push_back(series);
        const auto bars = native_fixed_period_fixture::input(fine, 360);
        SeriesHost host;
        const auto setup = host.configure_native(spec);
        CHECK(setup.status == NativeSetupStatus::Applied);
        if (setup.status != NativeSetupStatus::Applied) continue;
        host.run(bars.data(), static_cast<int>(bars.size()), spec.input_tf, "60",
                 false, 4, MagnifierDistribution::ENDPOINTS);
        CHECK(host.last_error().empty());
        bool saw_second = false;
        for (const auto& delivery : host.deliveries) {
            if (delivery.bar.timestamp != fact::kOriginMs + 75 * fact::kMinuteMs) continue;
            saw_second = true;
            // Native first-contributor contract, rather than TV's chart-open
            // merge: this fine input belongs to the observable chart at 60.
            const int first = ((75 + fine - 1) / fine) * fine;
            CHECK(delivery.context.delivered_at_ms ==
                  fact::kOriginMs + first * fact::kMinuteMs);
            CHECK(delivery.bars_before == 1);
        }
        CHECK(saw_second);
    }
}

void test_fixed_period_fine_primary_retained_carry() {
    // All TV value/NA/timestamp assertions use A.control and B.control in:
    // Retained TradingView capture: decoded.json
    // SHA256 9dd2b5b17e428532d1280c0151330d715949610304a74e849bbefd22f86ba12c
    namespace fact = tv_fixed_period_75_fact;
    scenario = "fixed period fine primary retained carry";
    for (int chart : {30, 60}) {
        for (int fine : {10, 5, 1}) {
            NativeRunSpec spec = base_spec(
                std::to_string(fine).c_str(), std::to_string(chart).c_str(),
                "native-fixed-fine-retained");
            NativeTimeframeSubscription series;
            series.tf = "75";
            series.authoritative_bars = native_fixed_period_fixture::native();
            spec.subscriptions.push_back(series);
            const auto bars = native_fixed_period_fixture::input(fine);
            SeriesHost host; host.probes = 1;
            const auto setup = host.configure_native(spec);
            CHECK(setup.status == NativeSetupStatus::Applied);
            if (setup.status != NativeSetupStatus::Applied) continue;
            host.run(bars.data(), static_cast<int>(bars.size()), spec.input_tf, spec.script_tf,
                     false, 4, MagnifierDistribution::ENDPOINTS);
            CHECK(host.last_error().empty());
            const auto count = chart == 30 ? fact::kChart30Bars : fact::kChart60Bars;
            const auto* tape = chart == 30 ? fact::kChart30GapsOff : fact::kChart60LookaheadOff;
            CHECK(host.series_at_bar.size() == static_cast<std::size_t>(count));
            for (int i = 0; i < count && i < static_cast<int>(host.series_at_bar.size()); ++i) {
                CHECK(host.series_at_bar[i].size() == 1);
                if (host.series_at_bar[i].size() != 1) continue;
                const auto& got = host.series_at_bar[i][0];
                CHECK(got.has_value() == (tape[i] >= 0));
                if (got && tape[i] >= 0)
                    check_bucket(*got, series.authoritative_bars[tape[i]], "retained fine carry");
            }
        }
    }
}

void test_fixed_period_fine_primary_and_sparse_boundary() {
    scenario = "fixed period fine primary and sparse boundary";
    namespace fact = tv_fixed_period_75_fact;
    for (int fine : {10, 5, 1}) {
        auto bars = native_fixed_period_fixture::input(fine, 420);
        NativeRunSpec spec = base_spec(std::to_string(fine).c_str(), "30", "native-fixed-sparse");
        NativeTimeframeSubscription series;
        series.tf = "65";
        for (int m = 0; m < 420; m += 65) {
            const double v = 900.5 + m;
            series.authoritative_bars.push_back(
                {v - 1, v + 2, v - 2, v, 40, fact::kOriginMs + m * fact::kMinuteMs});
        }
        spec.subscriptions.push_back(series);
        // Held twin; gaps follows accepted INPUT, not source chart merging.
        auto gapped = series; gapped.gaps = true;
        spec.subscriptions.push_back(gapped);
        SeriesHost full, sparse;
        full.probes = sparse.probes = 2;
        CHECK(full.configure_native(spec).status == NativeSetupStatus::Applied);
        CHECK(sparse.configure_native(spec).status == NativeSetupStatus::Applied);
        full.run(bars.data(), static_cast<int>(bars.size()), spec.input_tf, "30",
                 false, 4, MagnifierDistribution::ENDPOINTS);
        // Drop the final child of [30,60). First input of [60,90) closes
        // request [0,65); the old observable chart must never consume it.
        auto holed = bars;
        const auto missing = fact::kOriginMs + (60 - fine) * fact::kMinuteMs;
        holed.erase(std::remove_if(holed.begin(), holed.end(),
                                  [missing](const Bar& b) { return b.timestamp == missing; }),
                    holed.end());
        sparse.run(holed.data(), static_cast<int>(holed.size()), spec.input_tf, "30",
                   false, 4, MagnifierDistribution::ENDPOINTS);
        CHECK(full.last_error().empty() && sparse.last_error().empty());
        CHECK(full.series_at_bar.size() == sparse.series_at_bar.size());
        for (std::size_t i = 0; i < sparse.series_at_bar.size(); ++i) {
            const auto& held = sparse.series_at_bar[i][0];
            const auto chart_close = fact::kOriginMs +
                static_cast<std::int64_t>(i + 1) * 30 * fact::kMinuteMs;
            if (held) CHECK(held->timestamp + 65 * fact::kMinuteMs <= chart_close);
            if (i < full.series_at_bar.size())
                check_series(held, full.series_at_bar[i][0], "same emitted chart context");
            // The native gaps contract clears per accepted primary input.
            // Pin its positive case too (65m closes at chart close 390m),
            // separately from Pine's once-per-observable-chart merge.
            std::optional<Bar> expected_gap;
            for (const auto& row : series.authoritative_bars) {
                const auto close = row.timestamp + 65 * fact::kMinuteMs;
                if (close > chart_close - fine * fact::kMinuteMs && close <= chart_close)
                    expected_gap = row;
            }
            check_series(sparse.series_at_bar[i][1], expected_gap, "accepted-input gaps");
            if (i < full.series_at_bar.size())
                check_series(full.series_at_bar[i][1], expected_gap, "dense accepted-input gaps");
        }
        CHECK(full.stream_is_realtime() == false);
    }
    NativeRunSpec unbacked = base_spec("60", "60", "native-fixed-unbacked");
    NativeTimeframeSubscription missing;
    missing.tf = "75";
    unbacked.subscriptions.push_back(missing);
    const auto unbacked_setup = SeriesHost{}.configure_native(unbacked);
    CHECK(unbacked_setup.status == NativeSetupStatus::Failed);
    CHECK(unbacked_setup.validation.field == NativeRunSpecField::SubscriptionTimeframe);
    CHECK(unbacked_setup.validation.error == NativeRunSpecError::InvalidSubscriptionTimeframe);

    auto valid = unbacked;
    valid.subscriptions[0].authoritative_bars = native_fixed_period_fixture::native();
    CHECK(SeriesHost{}.configure_native(valid).status == NativeSetupStatus::Applied);

    auto enormous = valid;
    enormous.subscriptions[0].tf = std::to_string(std::numeric_limits<int>::max() / 60 + 2);
    const auto enormous_setup = SeriesHost{}.configure_native(enormous);
    CHECK(enormous_setup.status == NativeSetupStatus::Failed);
    CHECK(enormous_setup.validation.field == NativeRunSpecField::SubscriptionTimeframe);
    CHECK(enormous_setup.validation.error == NativeRunSpecError::InvalidSubscriptionTimeframe);

    auto malformed = valid;
    malformed.subscriptions[0].authoritative_bars.at(0).close =
        std::numeric_limits<double>::quiet_NaN();
    const auto malformed_setup = SeriesHost{}.configure_native(malformed);
    CHECK(malformed_setup.status == NativeSetupStatus::Failed);
    CHECK(malformed_setup.validation.field == NativeRunSpecField::SubscriptionBars);
    CHECK(malformed_setup.validation.error == NativeRunSpecError::NotFinitePositive);
}

void test_fixed_period_confirmed_stream_and_tick_contract() {
    scenario = "native fixed period confirmed stream and tick contract";
    auto bars = native_fixed_period_fixture::input(60, 720);
    NativeRunSpec spec = base_spec("60", "60", "native-fixed-stream");
    NativeTimeframeSubscription series;
    series.tf = "75";
    series.authoritative_bars = native_fixed_period_fixture::native();
    spec.subscriptions.push_back(series);
    SeriesHost stream, batch;
    const auto configured = stream.configure_native(spec);
    CHECK(configured.status == NativeSetupStatus::Applied);
    if (configured.status != NativeSetupStatus::Applied) return;
    CHECK(batch.configure_native(spec).status == NativeSetupStatus::Applied);
    CHECK(stream.stream_begin(bars.data(), 4, "60", "60"));
    // This is the admitted kernel stream, not the source host's explicitly
    // refused native-feed begin. The tick reaches its subscription contract.
    const TradeTick tick{bars[4].timestamp + 1, 1, 234.5, 1};
    CHECK(!stream.stream_push_tick(tick));
    CHECK(stream.last_error() ==
          "native timeframe subscriptions require confirmed-bar stream input");
    CHECK(stream.native_state().kind == NativeLifecycleKind::Running);
    const auto pending = stream.native_continuation_hash();
    for (std::size_t i = 4; i < bars.size(); ++i) CHECK(stream.stream_push_bar(bars[i]));
    CHECK(stream.native_continuation_hash() != pending);
    CHECK(stream.stream_end(false));
    batch.run(bars.data(), static_cast<int>(bars.size()), "60", "60",
              false, 4, MagnifierDistribution::ENDPOINTS);
    CHECK(batch.last_error().empty());
    CHECK(batch.deliveries.size() == stream.deliveries.size());
    for (std::size_t i = 0; i < batch.deliveries.size() && i < stream.deliveries.size(); ++i) {
        check_bucket(stream.deliveries[i].bar, batch.deliveries[i].bar, "confirmed continuation");
        CHECK(stream.deliveries[i].context.delivered_at_ms ==
              batch.deliveries[i].context.delivered_at_ms);
    }
    const auto first_hash = batch.native_continuation_hash();
    // A completed run leaves the host Completed, not Ready: the replay is
    // configured as the same session's next run before it begins.
    NativeRunSpec replay = spec;
    replay.identity.run_number = spec.identity.run_number + 1;
    CHECK(batch.configure_native(replay).status == NativeSetupStatus::Applied);
    batch.run(bars.data(), static_cast<int>(bars.size()), "60", "60",
              false, 4, MagnifierDistribution::ENDPOINTS);
    CHECK(batch.last_error().empty());
    CHECK(batch.native_continuation_hash() == first_hash);
}

// ---- an exchange session-day that closes early ----------------------------
//
// Native engine controls over supplied bars (native_fixed_period_fixture::
// exchange): no TradingView price, na or time is asserted here. One "75"
// series with the exchange's own bars, read through the callback and the pull
// accessor.

struct ExchangeDayRoute {
    int script;        // script timeframe, minutes
    int input;         // primary input timeframe, minutes
    int aux;           // auxiliary feed the series is built from, minutes; 0: the input
    int early_close;   // minute of day the middle session-day stops at
    const char* type;  // instrument class of the run spec
    bool exchange;     // expected delivery at the last accepted input of a short day
    bool waits = false;  // NativeRunSpec::series_wait_for_close
};

// Replays `bars` (and `aux`, when the route names an auxiliary feed) and holds
// every script bar's read and every delivery to the fixture's arithmetic.
void check_exchange_day_series(const ExchangeDayRoute& route, const std::vector<Bar>& bars,
                               const std::vector<Bar>& aux) {
    namespace day = native_fixed_period_fixture::exchange;
    static std::string label;
    label = "exchange day: script " + std::to_string(route.script) + " input "
        + std::to_string(route.input) + " aux " + std::to_string(route.aux) + " close "
        + std::to_string(route.early_close) + " " + route.type + (route.waits ? ", told to wait" : "");
    scenario = label.c_str();
    NativeRunSpec spec = base_spec(std::to_string(route.input).c_str(),
                                   std::to_string(route.script).c_str(),
                                   "native-fixed-exchange-day");
    spec.type = route.type;
    spec.series_wait_for_close = route.waits;
    spec.timezone = day::kTimezone;
    spec.session = day::kSession;
    NativeTimeframeSubscription series;
    series.tf = "75";
    series.authoritative_bars = day::native(75, route.early_close);
    if (route.aux != 0) {
        NativeAuxiliaryFeed feed;
        feed.tf = std::to_string(route.aux);
        feed.bars = aux;
        spec.auxiliary_feed = feed;
        series.source = NativeSeriesSource::AuxiliaryFeed;
    }
    spec.subscriptions.push_back(series);
    SeriesHost host;
    host.probes = 1;
    const auto setup = host.configure_native(spec);
    CHECK(setup.status == NativeSetupStatus::Applied);
    // A setup refusal is not a behavior result: say so and leave this route.
    if (setup.status != NativeSetupStatus::Applied) return;
    host.run(bars.data(), static_cast<int>(bars.size()), spec.input_tf, spec.script_tf,
             false, 4, MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    if (!host.last_error().empty()) std::printf("  error: %s\n", host.last_error().c_str());

    const auto& rows = series.authoritative_bars;
    // The series is built from the auxiliary feed when the route names one.
    const auto& source = route.aux != 0 ? aux : bars;
    const int source_step = route.aux != 0 ? route.aux : route.input;
    const auto closes = day::row_closes(rows, 75, source, source_step, route.exchange);
    const auto charts = day::charts(bars, route.input, route.script);

    // What each script bar reads: the latest row complete by the close of the
    // script bar's own last accepted input, and nothing later.
    CHECK(host.series_at_bar.size() == charts.size());
    for (std::size_t i = 0; i < charts.size() && i < host.series_at_bar.size(); ++i) {
        CHECK(host.series_at_bar[i].size() == 1);
        if (host.series_at_bar[i].size() != 1) continue;
        const auto& got = host.series_at_bar[i][0];
        const int want = day::expected_row(closes, charts[i].close_ms, 0, false);
        CHECK(got.has_value() == (want >= 0));
        if (!got || want < 0) continue;
        check_bucket(*got, rows[static_cast<std::size_t>(want)], "exchange day read");
    }

    // One delivery per supplied row, in order, each on the accepted input
    // whose own close first reaches the row's: none repeated on the next
    // session's first input, none ahead of its close, each the supplied row.
    CHECK(host.deliveries.size() == rows.size());
    for (std::size_t i = 0; i < rows.size() && i < host.deliveries.size(); ++i) {
        const Delivery& delivery = host.deliveries[i];
        check_bucket(delivery.bar, rows[i], "exchange day payload");
        CHECK(delivery.accessor_matches);
        CHECK(delivery.context.delivered_at_ms
              == day::delivered_at(closes[i], bars, route.input));
        // A period its session-day's last input closes is a confirmed
        // completion, as every bucket its own last contributor closes is.
        if (closes[i] < day::nominal_end(rows[i], 75))
            CHECK(delivery.context.completion == NativeCompletionKind::Confirmed);
    }
}

void check_exchange_day_series(const ExchangeDayRoute& route) {
    namespace day = native_fixed_period_fixture::exchange;
    check_exchange_day_series(
        route, day::bars(route.input, route.early_close),
        route.aux != 0 ? day::bars(route.aux, route.early_close) : std::vector<Bar>{});
}

void test_fixed_period_session_end_sliver() {
    namespace day = native_fixed_period_fixture::exchange;
    scenario = "fixed-period session-end sliver closes with its covering input";
    const auto bars = day::bars(30, day::kCloseMinute);
    auto spec = base_spec("30", "30", "native-fixed-session-end-sliver");
    spec.type = "stock";
    spec.timezone = day::kTimezone;
    spec.session = day::kSession;
    NativeTimeframeSubscription series;
    series.tf = "75";
    series.authoritative_bars = day::native(75, day::kCloseMinute);
    spec.subscriptions.push_back(series);

    SeriesHost host;
    host.probes = 1;
    const auto setup = host.configure_native(spec);
    CHECK(setup.status == NativeSetupStatus::Applied);
    if (setup.status != NativeSetupStatus::Applied) return;
    host.run(bars.data(), static_cast<int>(bars.size()), "30", "30",
             false, 4, MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());

    const auto sliver_open = day::at(0, 15 * 60 + 45);
    const auto sliver = std::find_if(host.deliveries.begin(), host.deliveries.end(),
        [sliver_open](const Delivery& delivery) { return delivery.bar.timestamp == sliver_open; });
    CHECK(sliver != host.deliveries.end());
    if (sliver == host.deliveries.end()) return;
    CHECK(sliver->context.delivered_at_ms == day::at(0, 15 * 60 + 30));
    CHECK(sliver->context.completion == NativeCompletionKind::Confirmed);
}

// The session-day's last accepted input ends the requested period it leaves
// open: the 75-minute period that opened at 12:00 is delivered on the last
// input of a 13:00 (and of a 12:30) close, when the next accepted input opens
// a later session-day. The ratio path's law, merged and singleton form alike,
// for a series its script timeframe does not divide. A primary input at the
// script timeframe, a finer primary input and the auxiliary feed all reach it.
void test_fixed_period_exchange_early_close() {
    for (int early_close : {13 * 60, 12 * 60 + 30}) {
        for (int script : {30, 60}) {
            for (int fine : {5, 1}) {
                check_exchange_day_series({script, fine, 0, early_close, "stock", true});
                check_exchange_day_series({script, script, fine, early_close, "stock", true});
            }
        }
        // The script's own bars as input. A 30-minute bar never crosses a
        // 75-minute boundary of this session inside the early day.
        check_exchange_day_series({30, 30, 0, early_close, "stock", true});
    }
    // A 60-minute input bar that opens at 12:30 is accepted to 13:30, past the
    // period's nominal end: the period completes on it without the law.
    check_exchange_day_series({60, 60, 0, 13 * 60, "stock", true});
    check_exchange_day_series({30, 30, 0, 13 * 60, "futures", true});
}

// The same early day of an instrument whose type knows no short days: the
// period stays open, and the first input of the next day hands it out. With
// NativeRunSpec::series_wait_for_close a stock's does so, too.
void test_fixed_period_early_close_gate() {
    // expectation corrected: true -> false, because a program's own series goes
    // by the instrument's type again, as 1.16.0's page says (native-engine.md,
    // "One more rule holds with or without authoritative bars") and as this
    // test asked in 1.16.0. A script's request keeps the recorded readings.
    for (const char* type : {"crypto", "forex", "cfd", "stock"}) {
        const bool waits = std::string(type) == "stock";
        for (int early_close : {13 * 60, 12 * 60 + 30}) {
            check_exchange_day_series({30, 30, 0, early_close, type, false, waits});
            check_exchange_day_series({30, 5, 0, early_close, type, false, waits});
            check_exchange_day_series({60, 5, 0, early_close, type, false, waits});
            check_exchange_day_series({30, 30, 5, early_close, type, false, waits});
        }
    }
}

struct ShortPeriod {
    Bar bar{};
    int input = 0;      // the input the bar is handed out with
    bool late = false;  // that input is the first one of the next period
};

// `waits` is NativeRunSpec::series_wait_for_close, `grid` its series_on_chart_grid. With `known`
// bars the run is a stream that begins behind them. It hears before each pause that nothing traded.
void check_short_periods(const char* type, bool waits, const char* hours, const char* input,
                         const std::vector<NativeTimeframeSubscription>& series,
                         const std::vector<Bar>& bars, const std::vector<ShortPeriod>& wants,
                         bool grid = false, std::size_t known = 0) {
    static std::string label;
    label = std::string("a period that stops short, hours ") + hours + ", type '" + type + "'"
        + (waits ? ", told to wait" : "") + (grid ? ", on the grid of a chart" : "") + (known ? ", live" : "");
    scenario = label.c_str();
    auto spec = base_spec(input, input, "native-short-period");
    spec.type = type;
    spec.series_wait_for_close = waits;
    spec.series_on_chart_grid = grid;
    spec.session = hours;
    spec.subscriptions = series;
    SeriesHost host;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    if (known) {
        bool taken = host.stream_begin(bars.data(), static_cast<int>(known), input, input);
        for (auto i = known; taken && i < bars.size(); ++i) {
            const auto opens = bars[i].timestamp;
            if (opens - bars[i - 1].timestamp > bars[1].timestamp - bars[0].timestamp)
                taken = host.stream_advance_time(opens);
            taken = taken && host.stream_push_bar(bars[i]);
        }
        CHECK(taken && host.stream_end(false));
    } else {
        host.run(bars.data(), static_cast<int>(bars.size()), input, input, false, 4,
                 MagnifierDistribution::ENDPOINTS);
    }
    CHECK(host.last_error().empty());
    CHECK(host.deliveries.size() == wants.size());
    for (std::size_t i = 0; i < wants.size() && i < host.deliveries.size(); ++i) {
        const Delivery& delivery = host.deliveries[i];
        check_bucket(delivery.bar, wants[i].bar, "short period");
        CHECK(delivery.bars_before == wants[i].input);
        CHECK(delivery.context.completion == (wants[i].late ? NativeCompletionKind::LazyComplete
                                                            : NativeCompletionKind::Confirmed));
    }
}

// A period whose last slots stay empty ends by the instrument's type: with the
// last input it has for a listed type and for none, with the first input of the
// next period for forex, cfd and crypto. Source: 1.16.0's page
// (native-engine.md, "One more rule holds with or without authoritative bars").
// The same place says of the next session's first input: "A program's series do so
// for every class with `series_wait_for_close`." With `series_on_chart_grid` "a day, a
// week or a month that has bars of its own waits for its close" round the clock,
// "whatever `type` says" (the same page, "Bars on the grid of a chart").
// Bars of four hours inside trading hours, then days with bars of their own and
// a month round the clock, whose own days end in its middle.
void test_short_period_by_type() {
    const auto monday = utc_ms(2024, 1, 8);
    const auto at_hours = [&](const std::vector<int>& hours) {
        auto bars = quarter_hour_bars(static_cast<int>(hours.size()));
        for (std::size_t i = 0; i < bars.size(); ++i) bars[i].timestamp = monday + hours[i] * kHour;
        return bars;
    };
    // Tuesday has no input after 14:00.
    const auto listed = at_hours({9, 10, 11, 12, 13, 14, 15, 16, 33, 34, 35, 36, 37, 38, 57, 58, 59});
    // Tuesday has no input after 6:00.
    const auto nights = at_hours({0, 6, 12, 18, 24, 30, 48, 54, 60, 66, 72});
    NativeTimeframeSubscription four_hours;
    four_hours.tf = "240";
    NativeTimeframeSubscription daily;
    daily.tf = "D";
    for (int i = 0; i < 3; ++i) {
        const double open = 1000.0 + 10.0 * i;
        daily.authoritative_bars.push_back({open, open + 5.0, open - 5.0, open + 3.0, 100.0, monday + i * kDay});
    }
    NativeTimeframeSubscription monthly;
    monthly.tf = "M";
    const auto& days = daily.authoritative_bars;
    const auto round_the_clock = [&](const char* type, bool waits, bool late, bool grid) {
        check_short_periods(type, waits, "24x7", "360", {daily, monthly}, nights, {
            {days[0], 3, false},
            {days[1], late ? 6 : 5, late},
            {days[2], 9, false},
            {hand_aggregate(days, 0, 3, days[0].timestamp), late ? 10 : 9, late}}, grid);
    };
    const auto play = [&](const char* type, bool waits, bool late) {
        check_short_periods(type, waits, "0900-1700", "60", {four_hours}, listed, {
            {hand_aggregate(listed, 0, 4, listed[0].timestamp), 3, false},
            {hand_aggregate(listed, 4, 4, listed[4].timestamp), 7, false},
            {hand_aggregate(listed, 8, 4, listed[8].timestamp), 11, false},
            {hand_aggregate(listed, 12, 2, listed[12].timestamp), late ? 14 : 13, late}});
        round_the_clock(type, waits, late, false);
    };
    for (const char* type : {"", "stock", "futures", "index", "fund"}) {
        play(type, false, false);
        play(type, true, true);
        round_the_clock(type, false, true, true);
    }
    for (const char* type : {"forex", "cfd", "crypto", "Crypto"}) {
        play(type, false, true);
        play(type, true, true);
    }
}

// On hours that begin a day at night its last whole bar ends it, when none comes in the short
// rest before the close. That is TradingView's rule for a day (tests/
// test_issue_1285_last_slot_delivery.cpp), whatever the type, and what ends with the day comes
// with it: a week, and a bar within the day, be it joined or one of its own. So did 1.16.0 for
// the day and for bars of its own. A stream doesn't know that none comes. There all of them come
// with the next session's first bar (docs/pages/streaming.md).
void test_last_whole_slot_ends_a_day() {
    // Saturday's day, Sunday's, which ends the week, and Monday's first bar. A day has 56 bars
    // from 15:00 on the evening before and 20 from 8:45. None comes in its last minute, at 13:45.
    const auto evening = utc_ms(2024, 1, 12, 15);
    constexpr int a_day = 76, night = 56;
    auto bars = quarter_hour_bars(2 * a_day + 1);
    for (int i = 0; i <= 2 * a_day; ++i) {
        const int at = i % a_day;
        bars[static_cast<std::size_t>(i)].timestamp = evening + i / a_day * kDay
            + (at < night ? at : at + 15) * kQuarter;
    }
    std::vector<NativeTimeframeSubscription> series(4);
    series[0].tf = "420";
    series[1].tf = "430";  // no whole number of bars: it has its own, from 15:00, 22:10 and 8:45
    series[2].tf = "D";
    series[3].tf = "W";
    auto& own = series[1].authoritative_bars;
    for (int day = 0; day < 2; ++day)
        for (const int opens : {0, 430, 1065}) {
            const double open = 1000.0 + 10.0 * static_cast<double>(own.size());
            own.push_back({open, open + 5.0, open - 5.0, open + 3.0, 100.0,
                           evening + day * kDay + opens * kMinute});
        }
    const auto joined = [&](int from, int count) {
        return hand_aggregate(bars, from, count, bars[static_cast<std::size_t>(from)].timestamp);
    };
    std::vector<ShortPeriod> wants;
    for (int day = 0; day < 2; ++day) {
        const int first = day * a_day, last = first + a_day - 1;
        const auto at = static_cast<std::size_t>(3 * day);
        wants.push_back({joined(first, 28), first + 27, false});
        wants.push_back({own[at], first + 28, false});
        wants.push_back({joined(first + 28, 28), first + night - 1, false});
        wants.push_back({own[at + 1], first + night - 1, false});
        wants.push_back({joined(first + night, 20), last, false});
        wants.push_back({own[at + 2], last, false});
        wants.push_back({joined(first, a_day), last, false});
    }
    wants.push_back({joined(0, 2 * a_day), 2 * a_day - 1, false});
    auto live = wants;
    for (auto& want : live) {
        if (want.input % a_day != a_day - 1) continue;
        ++want.input;
        want.late = true;
    }
    for (const char* type : {"futures", "crypto", "forex", "cfd"})
        for (const bool waits : {false, true})
            for (const bool grid : {false, true}) {
                constexpr const char* hours = "1500-0500,0845-1346:1234567";
                check_short_periods(type, waits, hours, "15", series, bars, wants, grid);
                check_short_periods(type, waits, hours, "15", series, bars, live, grid, 60);
            }
}

// A week and a month end with the last day that the hours name, also one of the
// weekend. So data that stop on a Friday leave both open, for every type, and a
// week without its last slot goes by the type, or by series_wait_for_close, like
// every short period. Source: docs/pages/native-engine.md, "A week or a month ends
// with the last day that the hours name". 1.16.0 ended both on Friday, against its
// own page.
void test_named_weekend_days_end_a_week_and_a_month() {
    const auto monday = utc_ms(2024, 3, 18);  // this March ends on a Sunday
    std::vector<NativeTimeframeSubscription> series(2);
    series[0].tf = "W";
    series[1].tf = "M";
    for (const bool whole : {true, false}) {
        auto bars = quarter_hour_bars(72);  // six a day, up to Friday the 29th
        for (int i = 0; i < 72; ++i) bars[i].timestamp = monday + i / 6 * kDay + i % 6 * kHour;
        if (!whole) bars.erase(bars.begin() + 41);  // the last one of Sunday
        const int week = whole ? 42 : 41;
        for (const char* type : {"stock", "forex"}) {
            for (const bool waits : {false, true}) {
                const bool late = !whole && (waits || std::string(type) == "forex");
                check_short_periods(type, waits, "0000-0600:1234567", "60", series, bars, {
                    {hand_aggregate(bars, 0, week, monday), late ? week : week - 1, late}});
            }
        }
    }
}

// A hole inside one session-day is not a close: the input before it leaves its
// period open, and the first input after it delivers that period and the
// unobserved one behind it, in order.
void test_fixed_period_session_hole_is_not_a_close() {
    namespace day = native_fixed_period_fixture::exchange;
    // Three whole session-days, so no close is early; 13:00 to 14:30 of the
    // first one is missing from every supplied feed.
    const int whole = day::kCloseMinute;
    const auto holed = [whole](int step) {
        return day::without(day::bars(step, whole), 0, 13 * 60, 14 * 60 + 30);
    };
    for (int fine : {30, 5}) {
        check_exchange_day_series({30, fine, 0, whole, "stock", true}, holed(fine), {});
    }
    check_exchange_day_series({30, 30, 5, whole, "stock", true}, holed(30), holed(5));
}

// A fixed-period bucket whose last input is absent is delivered lazily on the
// first accepted input of the next period. The complete tape is the matched
// own-last-input control for the same authoritative bucket.
void test_fixed_period_late_completion_case(bool late) {
    namespace day = native_fixed_period_fixture::exchange;
    scenario = late
        ? "fixed-period late subscription completion"
        : "fixed-period late subscription own-last-input control";

    constexpr int kInputStep = 30;
    constexpr int kTargetMinutes = 75;
    const int whole_close = day::kCloseMinute;
    const auto complete_bars = day::bars(kInputStep, whole_close);
    const auto holed_bars = day::without(
        complete_bars, 0, 13 * 60, 14 * 60 + 30);
    CHECK(!complete_bars.empty());
    CHECK(!holed_bars.empty());
    CHECK(holed_bars.size() < complete_bars.size());
    if (complete_bars.empty() || holed_bars.empty()) return;

    std::vector<std::int64_t> missing_inputs;
    for (const Bar& bar : complete_bars) {
        const auto present = std::find_if(
            holed_bars.begin(), holed_bars.end(),
            [&bar](const Bar& candidate) { return candidate.timestamp == bar.timestamp; });
        if (present == holed_bars.end()) missing_inputs.push_back(bar.timestamp);
    }
    CHECK(missing_inputs.size() >= 2);
    if (missing_inputs.size() < 2) return;
    for (std::size_t i = 1; i < missing_inputs.size(); ++i) {
        CHECK(missing_inputs[i] == missing_inputs[i - 1]
              + kInputStep * kMinute);
    }

    const auto first_after_hole = std::find_if(
        holed_bars.begin(), holed_bars.end(),
        [last_missing = missing_inputs.back()](const Bar& bar) {
            return bar.timestamp > last_missing;
        });
    CHECK(first_after_hole != holed_bars.end());
    if (first_after_hole == holed_bars.end()) return;
    const std::int64_t first_after_hole_ms = first_after_hole->timestamp;

    NativeRunSpec spec = base_spec("30", "30", "native-fixed-late-completion-kind");
    spec.type = "stock";
    spec.timezone = day::kTimezone;
    spec.session = day::kSession;
    NativeTimeframeSubscription series;
    series.tf = "75";
    series.authoritative_bars = day::native(kTargetMinutes, whole_close);
    spec.subscriptions.push_back(series);

    const auto& tape = late ? holed_bars : complete_bars;
    SeriesHost host;
    host.probes = 1;
    const auto setup = host.configure_native(spec);
    CHECK(setup.status == NativeSetupStatus::Applied);
    if (setup.status != NativeSetupStatus::Applied) return;
    host.run(tape.data(), static_cast<int>(tape.size()), "30", "30", false, 4,
             MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    CHECK(host.bars_seen == static_cast<int>(tape.size()));
    if (!host.last_error().empty()) return;

    const auto& rows = series.authoritative_bars;
    const auto complete_closes =
        day::row_closes(rows, kTargetMinutes, complete_bars, kInputStep, true);
    const auto tape_closes =
        day::row_closes(rows, kTargetMinutes, tape, kInputStep, true);
    CHECK(complete_closes.size() == rows.size());
    CHECK(tape_closes.size() == rows.size());
    if (complete_closes.size() != rows.size() || tape_closes.size() != rows.size())
        return;

    // Select the bucket whose own last input is the first missing input. This
    // makes the late route unambiguous even if the same hole leaves another
    // bucket pending behind it.
    int target_count = 0;
    std::size_t target = 0;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto delivered =
            day::delivered_at(complete_closes[i], complete_bars, kInputStep);
        if (delivered == missing_inputs.front()) {
            ++target_count;
            target = i;
        }
    }
    CHECK(target_count == 1);
    if (target_count != 1) return;

    const Bar& target_row = rows[target];
    const std::int64_t bucket_open_ms = target_row.timestamp;
    const std::int64_t bucket_end_ms = day::nominal_end(target_row, kTargetMinutes);
    const std::int64_t complete_delivery_ms =
        day::delivered_at(complete_closes[target], complete_bars, kInputStep);
    const std::int64_t tape_delivery_ms =
        day::delivered_at(tape_closes[target], tape, kInputStep);
    CHECK(complete_delivery_ms == missing_inputs.front());
    CHECK(complete_delivery_ms >= bucket_open_ms);
    CHECK(complete_delivery_ms < bucket_end_ms);
    CHECK(tape_delivery_ms == (late ? first_after_hole_ms : complete_delivery_ms));
    if (late) {
        CHECK(tape_delivery_ms >= bucket_end_ms);
        CHECK(tape_delivery_ms > complete_delivery_ms);
        CHECK(std::none_of(
            holed_bars.begin(), holed_bars.end(),
            [bucket_end_ms, tape_delivery_ms](const Bar& bar) {
                return bar.timestamp >= bucket_end_ms
                    && bar.timestamp < tape_delivery_ms;
            }));
    }

    int complete_contributors = 0;
    int holed_contributors = 0;
    std::int64_t complete_last_contributor = 0;
    std::int64_t holed_last_contributor = 0;
    for (const Bar& bar : complete_bars) {
        if (bar.timestamp >= bucket_open_ms && bar.timestamp < bucket_end_ms) {
            ++complete_contributors;
            complete_last_contributor =
                std::max(complete_last_contributor, bar.timestamp);
        }
    }
    for (const Bar& bar : holed_bars) {
        if (bar.timestamp >= bucket_open_ms && bar.timestamp < bucket_end_ms) {
            ++holed_contributors;
            holed_last_contributor =
                std::max(holed_last_contributor, bar.timestamp);
        }
    }
    CHECK(complete_contributors > 0);
    CHECK(holed_contributors > 0);
    CHECK(holed_contributors < complete_contributors);
    CHECK(complete_last_contributor == complete_delivery_ms);
    CHECK(holed_last_contributor < complete_last_contributor);
    CHECK(std::none_of(
        holed_bars.begin(), holed_bars.end(),
        [complete_delivery_ms](const Bar& bar) {
            return bar.timestamp == complete_delivery_ms;
        }));

    int target_delivery_count = 0;
    std::size_t target_delivery = 0;
    for (std::size_t i = 0; i < host.deliveries.size(); ++i) {
        if (host.deliveries[i].bar.timestamp != target_row.timestamp) continue;
        ++target_delivery_count;
        target_delivery = i;
    }
    CHECK(target_delivery_count == 1);
    if (target_delivery_count != 1) return;
    const Delivery& delivery = host.deliveries[target_delivery];

    check_bucket(delivery.bar, target_row, late
        ? "late fixed-period payload" : "own-last-input control payload");
    CHECK(delivery.subscription == 0);
    CHECK(delivery.accessor_matches);
    CHECK(delivery.context.delivered_at_ms == tape_delivery_ms);
    CHECK(delivery.context.interval.open_ms == bucket_open_ms);
    CHECK(delivery.context.interval.next_period_open_ms == bucket_end_ms);
    CHECK(delivery.context.interval.last_traded_close_ms == bucket_end_ms);

    // series_at_bar records script calculations from SeriesHost::on_native_bar,
    // not every accepted input. Derive the row population from the fixture's
    // chart partition and identify this delivery's row by the live count of
    // calculations already completed before its callback. The fixed drain may
    // publish more than one bucket on this accepted input; each publication
    // updates the pull accessor, so the chart probe expects the final visible
    // row at this chart close, independently of the callback bucket.
    const auto charts = day::charts(tape, kInputStep, kInputStep);
    CHECK(host.series_at_bar.size() == charts.size());
    std::size_t calculated_before_delivery = 0;
    for (const auto& chart : charts) {
        if (chart.close_ms <= tape_delivery_ms) ++calculated_before_delivery;
    }
    CHECK(calculated_before_delivery
          == static_cast<std::size_t>(delivery.bars_before));
    const std::size_t row_index = static_cast<std::size_t>(delivery.bars_before);
    const auto chart_at_delivery = std::find_if(
        charts.begin(), charts.end(),
        [tape_delivery_ms](const auto& chart) {
            return chart.close_ms > tape_delivery_ms;
        });
    CHECK(chart_at_delivery != charts.end());
    if (chart_at_delivery == charts.end()) return;
    CHECK(static_cast<std::size_t>(chart_at_delivery - charts.begin()) == row_index);
    CHECK(row_index < charts.size());
    CHECK(row_index < host.series_at_bar.size());
    if (host.series_at_bar.size() != charts.size()
        || calculated_before_delivery != row_index
        || row_index >= charts.size()
        || row_index >= host.series_at_bar.size()) {
        return;
    }
    CHECK(charts[row_index].close_ms > tape_delivery_ms);
    if (charts[row_index].close_ms <= tape_delivery_ms) return;
    const int expected_visible_row =
        day::expected_row(tape_closes, charts[row_index].close_ms, 0, false);
    CHECK(expected_visible_row >= 0);
    CHECK(expected_visible_row < static_cast<int>(rows.size()));
    if (expected_visible_row < 0
        || expected_visible_row >= static_cast<int>(rows.size())) {
        return;
    }
    if (late) {
        CHECK(expected_visible_row != static_cast<int>(target));
    } else {
        CHECK(expected_visible_row == static_cast<int>(target));
    }
    CHECK(host.series_at_bar[row_index].size() == 1);
    if (host.series_at_bar[row_index].size() != 1) return;
    const auto& read = host.series_at_bar[row_index][0];
    CHECK(read.has_value());
    if (read) {
        check_bucket(*read, rows[static_cast<std::size_t>(expected_visible_row)],
                     late ? "late fixed-period visible accessor"
                          : "own-last-input control accessor");
    }

    const auto tape_input = std::find_if(
        tape.begin(), tape.end(),
        [tape_delivery_ms](const Bar& bar) { return bar.timestamp == tape_delivery_ms; });
    CHECK(tape_input != tape.end());
    if (tape_input == tape.end()) return;
    const int tape_input_index = static_cast<int>(tape_input - tape.begin());
    CHECK(delivery.bars_before == tape_input_index);

    const std::string input_event =
        "input:" + std::to_string(tape_input_index) + "@"
        + std::to_string(tape_delivery_ms);
    const std::string htf_event =
        "htf:0@" + std::to_string(target_row.timestamp);
    const std::string bar_event = "bar@" + std::to_string(tape_delivery_ms);
    CHECK(std::count(host.log.begin(), host.log.end(), input_event) == 1);
    CHECK(std::count(host.log.begin(), host.log.end(), htf_event) == 1);
    CHECK(std::count(host.log.begin(), host.log.end(), bar_event) == 1);
    const auto input_at = std::find(host.log.begin(), host.log.end(), input_event);
    const auto htf_at = std::find(host.log.begin(), host.log.end(), htf_event);
    const auto bar_at = std::find(host.log.begin(), host.log.end(), bar_event);
    if (input_at != host.log.end() && htf_at != host.log.end()
        && bar_at != host.log.end()) {
        CHECK(input_at < htf_at);
        CHECK(htf_at < bar_at);
    }

    if (late) {
        scenario =
            "fixed-period late subscription completion: expected LazyComplete on next-period first input";
        CHECK(delivery.context.completion == NativeCompletionKind::LazyComplete);
    } else {
        scenario =
            "fixed-period own-last-input control: expected Confirmed";
        CHECK(delivery.context.completion == NativeCompletionKind::Confirmed);
    }
}

// A sparse auxiliary feed leaves the 75-minute bucket open after the last
// feed bar. The next primary input has no feed bar in its slice, so the
// auxiliary tail drain is the only route that can deliver the bucket.
void test_fixed_period_auxiliary_no_feed_bar_tail() {
    scenario = "fixed-period auxiliary no-feed-bar tail";
    namespace fact = native_fixed_period_fixture;
    const auto primary = fact::input(60, 180);
    NativeRunSpec spec = base_spec("60", "60", "native-fixed-aux-no-feed-bar");
    NativeTimeframeSubscription series;
    series.tf = "75";
    series.authoritative_bars = fact::native();
    NativeAuxiliaryFeed feed;
    feed.tf = "10";
    feed.bars = fact::input(10, 60);
    spec.auxiliary_feed = feed;
    series.source = NativeSeriesSource::AuxiliaryFeed;
    spec.subscriptions.push_back(series);

    CHECK(primary.size() >= 3);
    CHECK(!feed.bars.empty());
    if (primary.size() < 3 || feed.bars.empty()) return;
    CHECK(feed.bars.back().timestamp < primary[1].timestamp);
    CHECK(std::none_of(
        feed.bars.begin(), feed.bars.end(),
        [from = primary[1].timestamp, to = primary[2].timestamp](const Bar& bar) {
            return bar.timestamp >= from && bar.timestamp < to;
        }));

    SeriesHost host;
    const auto setup = host.configure_native(spec);
    CHECK(setup.status == NativeSetupStatus::Applied);
    if (setup.status != NativeSetupStatus::Applied) return;
    host.run(primary.data(), static_cast<int>(primary.size()), "60", "60",
             false, 4, MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    if (!host.last_error().empty()) return;
    CHECK(host.bars_seen == static_cast<int>(primary.size()));

    const Bar& target_row = series.authoritative_bars.front();
    std::size_t target_delivery = 0;
    int target_delivery_count = 0;
    for (std::size_t i = 0; i < host.deliveries.size(); ++i) {
        if (host.deliveries[i].bar.timestamp != target_row.timestamp) continue;
        target_delivery = i;
        ++target_delivery_count;
    }
    CHECK(target_delivery_count == 1);
    if (target_delivery_count != 1) return;
    const Delivery& delivery = host.deliveries[target_delivery];
    check_bucket(delivery.bar, target_row, "auxiliary no-feed-bar payload");
    CHECK(delivery.accessor_matches);
    CHECK(delivery.context.completion == NativeCompletionKind::LazyComplete);
    CHECK(delivery.context.delivered_at_ms == primary[1].timestamp);
    CHECK(delivery.bars_before == 1);

    const std::string htf_event =
        "htf:0@" + std::to_string(target_row.timestamp);
    CHECK(std::count(host.log.begin(), host.log.end(), htf_event) == 1);
}

void test_fixed_period_auxiliary_prefix_own_close() {
    scenario = "fixed-period auxiliary prefix closes on its own last feed bar";
    const Bar primary[] = {
        {100, 101, 99, 100, 1, utc_ms(2024, 1, 2, 13, 30)},
        {110, 111, 109, 110, 1, utc_ms(2024, 1, 2, 14, 30)},
    };
    const Bar daily{200, 201, 199, 200, 2, utc_ms(2024, 1, 2, 13, 0)};
    const Bar authoritative{300, 301, 299, 300, 3, utc_ms(2024, 1, 2, 12, 50)};
    NativeRunSpec spec = base_spec("60", "60", "native-fixed-auxiliary-prefix");
    spec.type = "stock";
    spec.session = "0930-1600";
    NativeAuxiliaryFeed feed;
    feed.tf = "10";
    for (auto stamp = utc_ms(2024, 1, 2, 12, 50);
         stamp <= utc_ms(2024, 1, 2, 14, 10); stamp += 10 * kMinute) {
        feed.bars.push_back({120, 121, 119, 120, 1, stamp});
    }
    spec.auxiliary_feed = feed;
    NativeTimeframeSubscription series;
    series.tf = "75";
    series.source = NativeSeriesSource::AuxiliaryFeed;
    series.authoritative_bars = {authoritative};
    spec.subscriptions.push_back(series);

    SeriesHost host;
    const auto setup = host.configure_native(spec);
    CHECK(setup.status == NativeSetupStatus::Applied);
    if (setup.status != NativeSetupStatus::Applied) return;
    const bool daily_installed = host.set_native_security_feed("D", &daily, 1);
    CHECK(daily_installed);
    if (!daily_installed) return;
    host.run(primary, 2, "60", "60", false, 4, MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    CHECK(host.deliveries.size() == 1);
    if (host.deliveries.size() != 1) return;

    // The 13:00 late open places the first close at 14:15, but the
    // 12:50 observation supplies its label. The 14:10 feed bar reaches
    // 14:20 inside the primary slice labelled 13:30.
    const auto& delivery = host.deliveries.front();
    check_bucket(delivery.bar, authoritative, "auxiliary prefix payload");
    CHECK(delivery.bar.timestamp == 1704199800000LL);  // 12:50 UTC
    const auto& interval = delivery.context.interval;
    CHECK(interval.open_ms == delivery.bar.timestamp);
    CHECK(interval.eligible_open_ms == delivery.bar.timestamp);
    const auto end = utc_ms(2024, 1, 2, 14, 15);
    CHECK(interval.last_traded_close_ms == end);
    CHECK(interval.next_period_open_ms == end);
    CHECK(interval.next_input_open_ms == end);
    CHECK(delivery.context.delivered_at_ms == 1704202200000LL);  // 13:30 UTC
    CHECK(delivery.context.completion == NativeCompletionKind::Confirmed);
}

void test_fixed_period_gap_input_does_not_confirm() {
    scenario = "fixed-period gap input reveals a bucket it did not contribute to";
    const Bar bars[] = {
        {100, 101, 99, 100, 1, utc_ms(2024, 1, 2, 15, 0)},
        {110, 111, 109, 110, 1, utc_ms(2024, 1, 2, 16, 30)},
    };
    const Bar authoritative{200, 201, 199, 200, 2, utc_ms(2024, 1, 2, 15, 0)};
    NativeRunSpec spec = base_spec("30", "30", "native-fixed-gap-input");
    spec.type = "stock";
    spec.session = "0930-1600,1800-2000";
    NativeTimeframeSubscription series;
    series.tf = "110";
    series.authoritative_bars = {authoritative};
    spec.subscriptions.push_back(series);

    SeriesHost host;
    const auto setup = host.configure_native(spec);
    CHECK(setup.status == NativeSetupStatus::Applied);
    if (setup.status != NativeSetupStatus::Applied) return;
    host.run(bars, 2, "30", "30", false, 4, MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    CHECK(host.deliveries.size() == 1);
    if (host.deliveries.size() != 1) return;

    // Three 110-minute steps from 09:30 put this bucket at 15:00.
    // Trading ends at 16:00; the 16:30 input is wholly in the gap.
    const auto& delivery = host.deliveries.front();
    check_bucket(delivery.bar, authoritative, "gap-input payload");
    CHECK(delivery.context.interval.open_ms == 1704207600000LL);  // 15:00 UTC
    CHECK(delivery.context.interval.last_traded_close_ms == 1704211200000LL);  // 16:00 UTC
    CHECK(delivery.context.interval.next_period_open_ms == 1704214200000LL);  // 16:50 UTC
    CHECK(delivery.context.delivered_at_ms == 1704213000000LL);  // 16:30 UTC
    CHECK(delivery.context.completion == NativeCompletionKind::LazyComplete);
}

NativeRunSpec provider_label_subscription_spec() {
    NativeRunSpec spec = base_spec("30", "60", "native-fixed-provider-label");
    spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
    NativeTimeframeSubscription series;
    series.tf = "75";
    series.authoritative_bars = {{200, 201, 199, 200, 2, utc_ms(2024, 1, 2)}};
    spec.subscriptions.push_back(series);
    return spec;
}

void test_fixed_period_provider_input_label() {
    scenario = "fixed-period provider label on a 24-hour calendar";
    const Bar bars[] = {
        {100, 101, 99, 100, 1, utc_ms(2024, 1, 2, 0, 1)},
        {100, 101, 99, 100, 1, utc_ms(2024, 1, 2, 0, 31)},
        {100, 101, 99, 100, 1, utc_ms(2024, 1, 2, 1, 1)},
    };
    const auto spec = provider_label_subscription_spec();
    SeriesHost host;
    const auto setup = host.configure_native(spec);
    CHECK(setup.status == NativeSetupStatus::Applied);
    if (setup.status != NativeSetupStatus::Applied) return;
    host.run(bars, 3, "30", "60", false, 4, MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    CHECK(host.deliveries.size() == 1);
    if (host.deliveries.size() != 1) return;

    // The admitted 01:01 label is in the 01:00–01:30 input interval.
    // That interval reaches the 01:15 close of the 00:00 bucket.
    const auto& delivery = host.deliveries.front();
    check_bucket(delivery.bar, spec.subscriptions.front().authoritative_bars.front(),
                 "provider label payload");
    CHECK(delivery.context.interval.open_ms == 1704153600000LL);  // 00:00 UTC
    CHECK(delivery.context.interval.last_traded_close_ms == 1704158100000LL);  // 01:15 UTC
    CHECK(delivery.context.delivered_at_ms == 1704157260000LL);  // 01:01 UTC
    CHECK(delivery.context.completion == NativeCompletionKind::Confirmed);
}

void check_fixed_period_reopen_input(NativeSlotLabelPolicy label_policy,
                                     std::int64_t first_stamp, bool lookahead) {
    const Bar bars[] = {
        {100, 101, 99, 100, 1, first_stamp},
        {110, 111, 109, 110, 1, utc_ms(2024, 1, 2, 17, 30)},
        {120, 121, 119, 120, 1, utc_ms(2024, 1, 2, 18, 30)},
    };
    const Bar authoritative{200, 201, 199, 200, 2, utc_ms(2024, 1, 2, 17, 0)};
    NativeRunSpec spec = base_spec("60", "60", "native-fixed-reopen-input");
    spec.type = "stock";
    // derived from the separator rule (U joins): one grid from 09:30.
    spec.session = "0930-1600U1700-2000";
    spec.slot_label_policy = label_policy;
    NativeTimeframeSubscription series;
    series.tf = "75";
    series.lookahead = lookahead;
    series.authoritative_bars = {authoritative};
    spec.subscriptions.push_back(series);

    SeriesHost host;
    const auto setup = host.configure_native(spec);
    CHECK(setup.status == NativeSetupStatus::Applied);
    if (setup.status != NativeSetupStatus::Applied) return;
    host.run(bars, 3, "60", "60", false, 4, MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    CHECK(host.deliveries.size() == 2);
    if (host.deliveries.size() != 2) return;

    // The first input trades from 17:00 to 17:30. The 17:30 input
    // contributes to that bucket and extends beyond its 18:15 close.
    const auto& delivery = host.deliveries.front();
    check_bucket(delivery.bar, authoritative, "reopen payload");
    CHECK(delivery.context.interval.open_ms == 1704214800000LL);  // 17:00 UTC
    CHECK(delivery.context.interval.last_traded_close_ms == 1704219300000LL);  // 18:15 UTC
    CHECK(delivery.context.delivered_at_ms == (lookahead ? first_stamp : 1704216600000LL));
    CHECK(delivery.context.completion == NativeCompletionKind::Confirmed);
    CHECK(host.deliveries[1].bar.timestamp == 1704219300000LL);  // 18:15 UTC
    CHECK(host.deliveries[1].context.delivered_at_ms == 1704220200000LL);  // 18:30 UTC
}

void test_fixed_period_reopen_input() {
    scenario = "fixed-period initial nominal label before the reopen";
    check_fixed_period_reopen_input(NativeSlotLabelPolicy::Canonical,
                                    1704213000000LL, false);  // 16:30 UTC
    scenario = "fixed-period initial provider label before the reopen";
    check_fixed_period_reopen_input(NativeSlotLabelPolicy::FeedTolerant,
                                    1704213060000LL, true);  // 16:31 UTC

    scenario = "fixed-period provider label in a break inside one slot";
    const Bar bars[] = {
        {100, 101, 99, 100, 1, utc_ms(2024, 1, 2, 10, 5)},
        {110, 111, 109, 110, 1, utc_ms(2024, 1, 2, 10, 30)},
    };
    NativeRunSpec spec = base_spec("60", "60", "native-fixed-slot-break");
    spec.type = "stock";
    // derived from the separator rule (U joins): one grid from 09:30.
    spec.session = "0930-1000U1010-1600";
    spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
    NativeTimeframeSubscription series;
    // Use a coarser fixed bucket; its grid open is 09:30, but the fixed
    // clock can first seat the input at the 10:10 reopen.
    series.tf = "75";
    series.lookahead = true;
    series.authoritative_bars = {{200, 201, 199, 200, 2, utc_ms(2024, 1, 2, 9, 30)}};
    spec.subscriptions.push_back(series);

    SeriesHost host;
    const auto setup = host.configure_native(spec);
    CHECK(setup.status == NativeSetupStatus::Applied);
    if (setup.status != NativeSetupStatus::Applied) return;
    host.run(bars, 2, "60", "60", false, 4, MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    CHECK(host.deliveries.size() == 1);
    if (host.deliveries.size() != 1) return;
    const auto& delivery = host.deliveries.front();
    CHECK(delivery.bar.timestamp == 1704187800000LL);  // 09:30 UTC
    CHECK(delivery.context.delivered_at_ms == 1704189900000LL);  // 10:05 UTC
    CHECK(delivery.context.completion == NativeCompletionKind::Confirmed);
}

NativeRunSpec clipped_session_subscription_spec() {
    NativeRunSpec spec = base_spec("60", "60", "native-fixed-clipped-input");
    spec.type = "stock";
    // derived from the separator rule (U joins): one grid from 09:30.
    spec.session = "0930-1600U1700-2000";
    NativeTimeframeSubscription series;
    series.tf = "75";
    series.authoritative_bars = {
        {200.0, 204.0, 198.0, 203.0, 90.0, utc_ms(2024, 1, 2, 14, 30)},
    };
    spec.subscriptions.push_back(series);
    return spec;
}

void test_fixed_period_clipped_input_label() {
    scenario = "fixed-period clipped-session input label";
    const Bar bars[] = {
        {100.0, 105.0, 99.0, 102.0, 10.0, utc_ms(2024, 1, 2, 14, 30)},
        {110.0, 115.0, 109.0, 112.0, 20.0, utc_ms(2024, 1, 2, 17, 0)},
    };
    const auto spec = clipped_session_subscription_spec();
    SeriesHost host;
    const auto setup = host.configure_native(spec);
    CHECK(setup.status == NativeSetupStatus::Applied);
    if (setup.status != NativeSetupStatus::Applied) return;
    host.run(bars, 2, "60", "60", false, 4, MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    if (!host.last_error().empty()) return;
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    CHECK(host.deliveries.size() == 1);
    if (host.deliveries.size() != 1) return;

    // From the 09:30 grid, the 75-minute bucket is 14:30 to 15:45.
    // The 14:30 input ends at 15:30. With the 15:30 input absent, the
    // 17:00 eligible label of the 16:30 slot carries the late delivery.
    const auto& delivery = host.deliveries.front();
    CHECK(delivery.context.completion == NativeCompletionKind::LazyComplete);
    CHECK(delivery.bar.timestamp == 1704205800000LL);  // 14:30 UTC
    CHECK(delivery.context.interval.open_ms == 1704205800000LL);
    CHECK(delivery.context.interval.last_traded_close_ms == 1704210300000LL);  // 15:45 UTC
    CHECK(delivery.context.interval.next_period_open_ms == 1704210300000LL);
    CHECK(delivery.context.delivered_at_ms == 1704214800000LL);  // 17:00 UTC
}

enum class SubscriptionInputMismatch { Timestamp, Index, TimestampAndInterval };

class SubscriptionInputMismatchHost final : public NativeStrategyHost {
public:
    SubscriptionInputMismatchHost(SubscriptionInputMismatch mismatch, Bar& indexed_bar,
                                  int at_input, std::int64_t foreign_timestamp)
        : mismatch_(mismatch), indexed_bar_(indexed_bar), at_input_(at_input),
          foreign_timestamp_(foreign_timestamp) {}

    int inputs_seen = 0;
    int deliveries = 0;
    std::int64_t delivered_at_ms = 0;

    void on_native_input(const Bar&, const NativeInputContext& context) override {
        if (++inputs_seen != at_input_) return;
        // The tape is owned by this test, and the context is a mutable local.
        if (mismatch_ == SubscriptionInputMismatch::Index) {
            const_cast<NativeInputContext&>(context).input_index = 1 - context.input_index;
            return;
        }
        indexed_bar_.timestamp = foreign_timestamp_;
        if (mismatch_ == SubscriptionInputMismatch::TimestampAndInterval)
            const_cast<NativeInputContext&>(context).input_interval.eligible_open_ms =
                foreign_timestamp_;
    }

    void on_native_timeframe_bar(const Bar&, const NativeTimeframeBarContext& context) override {
        delivered_at_ms = context.delivered_at_ms;
        ++deliveries;
    }

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}

private:
    SubscriptionInputMismatch mismatch_;
    Bar& indexed_bar_;
    int at_input_;
    std::int64_t foreign_timestamp_;
};

void check_subscription_input_mismatch(const SubscriptionInputMismatchHost& host) {
    const auto state = host.native_state();
    CHECK(state.kind == NativeLifecycleKind::Failed);
    CHECK(state.failure.code == NativeFailureCode::Contract);
    CHECK(state.failure.operation == NativeFailureOperation::Input);
    CHECK(host.last_error() == "native timeframe subscription input identity mismatch");
    CHECK(host.deliveries == 0);
}

void test_fixed_period_foreign_input_identity(SubscriptionInputMismatch mismatch) {
    scenario = mismatch == SubscriptionInputMismatch::Timestamp
        ? "fixed-period subscription foreign input timestamp"
        : "fixed-period subscription foreign input index";
    Bar bars[] = {
        {100.0, 105.0, 99.0, 102.0, 10.0, utc_ms(2024, 1, 2, 14, 30)},
        {110.0, 115.0, 109.0, 112.0, 20.0, utc_ms(2024, 1, 2, 16, 30)},
    };
    const auto spec = clipped_session_subscription_spec();
    SubscriptionInputMismatchHost host(mismatch, bars[1], 2, utc_ms(2024, 1, 2, 17, 1));
    const auto setup = host.configure_native(spec);
    CHECK(setup.status == NativeSetupStatus::Applied);
    if (setup.status != NativeSetupStatus::Applied) return;
    host.run(bars, 2, "60", "60", false, 4, MagnifierDistribution::ENDPOINTS);
    CHECK(host.inputs_seen == 2);
    check_subscription_input_mismatch(host);
}

void test_fixed_period_foreign_provider_label() {
    scenario = "fixed-period subscription foreign provider label in the same slot";
    Bar bars[] = {
        {100, 101, 99, 100, 1, utc_ms(2024, 1, 2, 0, 1)},
        {100, 101, 99, 100, 1, utc_ms(2024, 1, 2, 0, 31)},
        {100, 101, 99, 100, 1, utc_ms(2024, 1, 2, 1, 1)},
    };
    const auto spec = provider_label_subscription_spec();
    SubscriptionInputMismatchHost host(SubscriptionInputMismatch::Timestamp,
                                       bars[2], 3, utc_ms(2024, 1, 2, 1, 2));
    const auto setup = host.configure_native(spec);
    CHECK(setup.status == NativeSetupStatus::Applied);
    if (setup.status != NativeSetupStatus::Applied) return;
    host.run(bars, 3, "30", "60", false, 4, MagnifierDistribution::ENDPOINTS);
    CHECK(host.inputs_seen == 3);
    check_subscription_input_mismatch(host);
}

void test_fixed_period_projected_input_identity(SubscriptionInputMismatch mismatch) {
    switch (mismatch) {
    case SubscriptionInputMismatch::Timestamp:
        scenario = "fixed-period lookahead rejects a foreign input timestamp";
        break;
    case SubscriptionInputMismatch::Index:
        scenario = "fixed-period lookahead rejects a foreign input index";
        break;
    case SubscriptionInputMismatch::TimestampAndInterval:
        scenario = "fixed-period lookahead rejects a foreign timestamp even with a changed interval";
        break;
    }
    Bar bars[] = {
        {100, 101, 99, 100, 1, utc_ms(2024, 1, 2, 0, 0)},
        {110, 111, 109, 110, 1, utc_ms(2024, 1, 2, 1, 0)},
        {120, 121, 119, 120, 1, utc_ms(2024, 1, 2, 2, 0)},
    };
    NativeRunSpec spec = base_spec("60", "60", "native-fixed-lookahead-input");
    NativeTimeframeSubscription series;
    series.tf = "75";
    series.lookahead = true;
    series.authoritative_bars = {{200, 201, 199, 200, 2, utc_ms(2024, 1, 2)}};
    spec.subscriptions.push_back(series);

    SubscriptionInputMismatchHost host(mismatch, bars[0], 1, utc_ms(2024, 1, 2, 0, 1));
    const auto setup = host.configure_native(spec);
    CHECK(setup.status == NativeSetupStatus::Applied);
    if (setup.status != NativeSetupStatus::Applied) return;
    host.run(bars, 3, "60", "60", false, 4, MagnifierDistribution::ENDPOINTS);
    check_subscription_input_mismatch(host);
    CHECK(host.inputs_seen == 1);
}

void test_fixed_period_live_input_identity() {
    scenario = "fixed-period live input rejects a foreign timestamp";
    const Bar warmup{100, 101, 99, 100, 1, utc_ms(2024, 1, 2)};
    Bar live{110, 111, 109, 110, 1, utc_ms(2024, 1, 2, 1, 0)};
    NativeRunSpec spec = base_spec("60", "60", "native-fixed-live-input");
    NativeTimeframeSubscription series;
    series.tf = "75";
    series.authoritative_bars = {{200, 201, 199, 200, 2, utc_ms(2024, 1, 2)}};
    spec.subscriptions.push_back(series);

    SubscriptionInputMismatchHost host(SubscriptionInputMismatch::Timestamp,
                                       live, 2, utc_ms(2024, 1, 2, 1, 1));
    const auto setup = host.configure_native(spec);
    CHECK(setup.status == NativeSetupStatus::Applied);
    if (setup.status != NativeSetupStatus::Applied) return;
    const bool started = host.stream_begin(&warmup, 1, "", "");
    CHECK(started);
    if (!started) return;
    CHECK(!host.stream_push_bar(live));
    CHECK(host.inputs_seen == 2);
    check_subscription_input_mismatch(host);
}

void test_fixed_period_alias_keeps_accepted_label() {
    scenario = "fixed-period lookahead keeps the accepted spelling of a slot";
    Bar bars[] = {
        {100, 101, 99, 100, 1, utc_ms(2024, 1, 2, 17, 0)},
        {110, 111, 109, 110, 1, utc_ms(2024, 1, 2, 17, 30)},
    };
    auto spec = clipped_session_subscription_spec();
    auto& series = spec.subscriptions.front();
    series.lookahead = true;
    series.authoritative_bars.front().timestamp = 1704214800000LL;
    SubscriptionInputMismatchHost host(SubscriptionInputMismatch::Timestamp,
                                       bars[0], 1, utc_ms(2024, 1, 2, 16, 30));
    const auto setup = host.configure_native(spec);
    CHECK(setup.status == NativeSetupStatus::Applied);
    if (setup.status != NativeSetupStatus::Applied) return;
    host.run(bars, 2, "60", "60", false, 4, MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_error().empty());
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    CHECK(host.deliveries == 1);
    CHECK(host.delivered_at_ms == 1704214800000LL);  // 17:00 UTC
}

class ChangeInputDuringDeliveryHost final : public NativeStrategyHost {
public:
    explicit ChangeInputDuringDeliveryHost(Bar& input) : input_(input) {}

    std::vector<std::int64_t> delivery_times;

    void on_native_timeframe_bar(const Bar&, const NativeTimeframeBarContext& context) override {
        delivery_times.push_back(context.delivered_at_ms);
        if (delivery_times.size() == 1)
            input_.timestamp = utc_ms(2024, 1, 2, 3, 1);
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}

private:
    Bar& input_;
};

void test_fixed_period_identity_between_deliveries() {
    scenario = "fixed-period input identity between deliveries on one input";
    Bar bars[] = {
        {100, 101, 99, 100, 1, utc_ms(2024, 1, 2)},
        {110, 111, 109, 110, 1, utc_ms(2024, 1, 2, 3, 0)},
    };
    NativeRunSpec spec = base_spec("30", "30", "native-fixed-delivery-input");
    NativeTimeframeSubscription series;
    series.tf = "75";
    series.authoritative_bars = {
        {200, 201, 199, 200, 2, utc_ms(2024, 1, 2)},
        {210, 211, 209, 210, 2, utc_ms(2024, 1, 2, 1, 15)},
    };
    spec.subscriptions.push_back(series);
    ChangeInputDuringDeliveryHost host(bars[1]);
    const auto setup = host.configure_native(spec);
    CHECK(setup.status == NativeSetupStatus::Applied);
    if (setup.status != NativeSetupStatus::Applied) return;
    host.run(bars, 2, "30", "30", false, 4, MagnifierDistribution::ENDPOINTS);
    CHECK(host.native_state().kind == NativeLifecycleKind::Failed);
    CHECK(host.last_error() == "native timeframe subscription input identity mismatch");
    CHECK(host.delivery_times.size() == 1);
    if (host.delivery_times.size() == 1)
        CHECK(host.delivery_times.front() == 1704164400000LL);  // 03:00 UTC
}

void test_fixed_period_subscription_input_identity() {
    test_fixed_period_clipped_input_label();
    test_fixed_period_foreign_input_identity(SubscriptionInputMismatch::Timestamp);
    test_fixed_period_foreign_input_identity(SubscriptionInputMismatch::Index);
    test_fixed_period_alias_keeps_accepted_label();
}

// ---- a supplied fixed-period bar off its requested grid -------------------

// The refusal of a supplied bar that does not open on its requested grid, as
// the public getters report it after the run. Over a 30-minute input on a UTC
// 24x7 session, a 75-minute request opens at 00:00, 01:15 and 02:30, and a
// 105-minute one at 00:00, 01:45 and 03:30. A second supplied bar one minute
// after its grid open is admitted at configure and refuses the run at begin,
// before any input reaches the host. The code is security_feed_refused, with
// the reason native_feed_grid and the timeframe the request named. The same
// bar on its grid open is the control: the run completes and delivers both
// supplied bars as they were supplied.
void test_fixed_period_off_grid_classification() {
    scenario = "fixed period off-grid classification";
    const std::int64_t origin = utc_ms(2024, 1, 1);
    std::vector<Bar> bars;
    for (int i = 0; i < 9; ++i) {
        Bar bar{};
        bar.open = 100.0 + i;
        bar.high = 103.0 + i;
        bar.low = 99.0 + i;
        bar.close = 102.0 + i;
        bar.volume = 10.0 + i;
        bar.timestamp = origin + static_cast<std::int64_t>(i) * 30 * kMinute;
        bars.push_back(bar);
    }
    struct Request {
        const char* tf;
        int second_open_minute;  // the second open of the requested grid
    };
    for (const Request& request : {Request{"75", 75}, Request{"105", 105}}) {
        for (const bool off_grid : {true, false}) {
            Bar first{};
            first.open = 200.0;
            first.high = 205.0;
            first.low = 198.0;
            first.close = 203.0;
            first.volume = 90.0;
            first.timestamp = origin;
            Bar second{};
            second.open = 210.0;
            second.high = 215.0;
            second.low = 208.0;
            second.close = 213.0;
            second.volume = 100.0;
            const int minute = request.second_open_minute + (off_grid ? 1 : 0);
            second.timestamp = origin + minute * kMinute;
            NativeRunSpec spec = base_spec("30", "30", "native-fixed-period-off-grid");
            NativeTimeframeSubscription series;
            series.tf = request.tf;
            series.authoritative_bars = {first, second};
            spec.subscriptions.push_back(series);
            SeriesHost host;
            const bool applied =
                host.configure_native(spec).status == NativeSetupStatus::Applied;
            if (applied) {
                host.run(bars.data(), static_cast<int>(bars.size()), "30", "30", false, 4,
                         MagnifierDistribution::ENDPOINTS);
            }
            // What the public getters report on this handle after the run.
            BacktestEngine& engine = host;
            const pf_strategy_t handle = static_cast<pf_strategy_t>(&engine);
            const std::string error = strategy_get_last_error(handle);
            const std::string code = strategy_get_last_error_code(handle);
            const std::string args = strategy_get_last_error_args(handle);
            // The deliveries that are a supplied bar as supplied: time and OHLCV.
            int supplied = 0;
            for (const Delivery& delivery : host.deliveries) {
                for (const Bar& row : {first, second}) {
                    if (delivery.bar.timestamp == row.timestamp
                        && same(delivery.bar.open, row.open) && same(delivery.bar.high, row.high)
                        && same(delivery.bar.low, row.low) && same(delivery.bar.close, row.close)
                        && same(delivery.bar.volume, row.volume)) {
                        ++supplied;
                    }
                }
            }
            std::printf("FEEDGRID request=%s second_open_minute=%d applied=%d log=%zu bars=%d "
                        "deliveries=%zu supplied=%d error=\"%s\" code=\"%s\" args=%s\n",
                        request.tf, minute, applied ? 1 : 0, host.log.size(), host.bars_seen,
                        host.deliveries.size(), supplied, error.c_str(), code.c_str(),
                        args.c_str());
            CHECK(applied);
            if (off_grid) {
                const std::string want_args =
                    std::string("{\"reason\":\"native_feed_grid\",\"requested_tf\":\"")
                    + request.tf + "\"}";
                // Refused at begin: nothing reached the host.
                CHECK(host.log.empty());
                CHECK(error == "native fixed-period bar is off the requested grid");
                CHECK(code == "security_feed_refused");
                CHECK(args == want_args);
            } else {
                CHECK(error.empty());
                CHECK(code.empty());
                CHECK(args.empty());
                CHECK(host.bars_seen == static_cast<int>(bars.size()));
                CHECK(supplied == 2);
            }
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    // Focused selectors keep the failing late-kind assertion and its control
    // independently runnable.
    if (argc == 3 && std::string(argv[1]) == "--only") {
        if (std::string(argv[2]) == "off-grid-classification") {
            test_fixed_period_off_grid_classification();
        } else if (std::string(argv[2]) == "late-fixed-subscription-completion") {
            test_fixed_period_late_completion_case(true);
        } else if (std::string(argv[2]) == "late-fixed-subscription-control") {
            test_fixed_period_late_completion_case(false);
        } else if (std::string(argv[2]) == "session-end-sliver") {
            test_fixed_period_session_end_sliver();
        } else if (std::string(argv[2]) == "auxiliary-no-feed-bar-tail") {
            test_fixed_period_auxiliary_no_feed_bar_tail();
        } else if (std::string(argv[2]) == "clipped-session-subscription-identity") {
            test_fixed_period_subscription_input_identity();
        } else if (std::string(argv[2]) == "auxiliary-prefix-own-close") {
            test_fixed_period_auxiliary_prefix_own_close();
        } else if (std::string(argv[2]) == "gap-input-completion") {
            test_fixed_period_gap_input_does_not_confirm();
        } else if (std::string(argv[2]) == "provider-input-identity") {
            test_fixed_period_provider_input_label();
            test_fixed_period_foreign_provider_label();
        } else if (std::string(argv[2]) == "projected-input-identity") {
            test_fixed_period_projected_input_identity(SubscriptionInputMismatch::Timestamp);
            test_fixed_period_projected_input_identity(SubscriptionInputMismatch::Index);
            test_fixed_period_projected_input_identity(SubscriptionInputMismatch::TimestampAndInterval);
        } else if (std::string(argv[2]) == "reopen-input-completion") {
            test_fixed_period_reopen_input();
        } else if (std::string(argv[2]) == "identity-between-deliveries") {
            test_fixed_period_identity_between_deliveries();
        } else if (std::string(argv[2]) == "live-input-identity") {
            test_fixed_period_live_input_identity();
        } else {
            std::printf(
                "usage: test_native_htf_subscriptions "
                "[--only off-grid-classification|late-fixed-subscription-completion|"
                "late-fixed-subscription-control|session-end-sliver|auxiliary-no-feed-bar-tail|"
                "clipped-session-subscription-identity|auxiliary-prefix-own-close|"
                "gap-input-completion|provider-input-identity|projected-input-identity|"
                "reopen-input-completion|identity-between-deliveries|live-input-identity]\n");
            return 2;
        }
        std::printf("native HTF subscriptions: %d checks, %d failures\n", checks, failures);
        return failures == 0 ? 0 : 1;
    }
    if (argc != 1) {
        std::printf(
            "usage: test_native_htf_subscriptions "
            "[--only off-grid-classification|late-fixed-subscription-completion|"
            "late-fixed-subscription-control|session-end-sliver|auxiliary-no-feed-bar-tail|"
            "clipped-session-subscription-identity|auxiliary-prefix-own-close|"
            "gap-input-completion|provider-input-identity|projected-input-identity|"
            "reopen-input-completion|identity-between-deliveries|live-input-identity]\n");
        return 2;
    }
    test_hourly_over_quarter_hour();
    test_split_session_late_open_interval();
    test_series_has_the_bars_of_its_width();
    test_hourly_lookahead();
    test_same_timeframe_instances();
    test_gaps_clears_between_deliveries();
    test_begin_time_declaration();
    test_begin_time_declaration_refusals();
    test_teardown_precedes_run_begin();
    test_authoritative_bars_override();
    test_finer_than_input_is_refused();
    test_hash_neutrality();
    test_lazy_seal_precedes_the_pump();
    test_fixed_period_native_subscription_replays();
    test_fixed_period_first_feed_contributor();
    test_fixed_period_fine_primary_retained_carry();
    test_fixed_period_fine_primary_and_sparse_boundary();
    test_fixed_period_confirmed_stream_and_tick_contract();
    test_fixed_period_exchange_early_close();
    test_fixed_period_session_end_sliver();
    test_fixed_period_early_close_gate();
    test_short_period_by_type();
    test_last_whole_slot_ends_a_day();
    test_named_weekend_days_end_a_week_and_a_month();
    test_fixed_period_session_hole_is_not_a_close();
    test_fixed_period_late_completion_case(true);
    test_fixed_period_late_completion_case(false);
    test_fixed_period_auxiliary_no_feed_bar_tail();
    test_fixed_period_auxiliary_prefix_own_close();
    test_fixed_period_gap_input_does_not_confirm();
    test_fixed_period_provider_input_label();
    test_fixed_period_foreign_provider_label();
    test_fixed_period_reopen_input();
    test_fixed_period_subscription_input_identity();
    test_fixed_period_projected_input_identity(SubscriptionInputMismatch::Timestamp);
    test_fixed_period_projected_input_identity(SubscriptionInputMismatch::Index);
    test_fixed_period_projected_input_identity(SubscriptionInputMismatch::TimestampAndInterval);
    test_fixed_period_identity_between_deliveries();
    test_fixed_period_live_input_identity();
    test_fixed_period_off_grid_classification();
    test_a_period_is_dated_by_its_first_traded_day();
    std::printf("native HTF subscriptions: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
