// Kernel correctness at session boundaries (R5 lane F14; AUDIT3-opus2 H1 and
// H13).
//
// A session that declares a BREAK -- two windows on one session day,
// "0000-0230,0330-0600", or the acid test's lunch break
// "0900-1130,1230-1500:23456" -- is still ONE session day. Its buckets are
// clipped where trading stops (the break, the day's close) and nowhere else.
// The session helpers the higher-timeframe aggregator keys on
// (src/timeframe.cpp) read the first window alone, so the day "closed" at the
// break: every later bar was taken for the session's last and completed its
// bucket on its own first bar (AUDIT3-opus2 probe4: v = 1/1/1 after the break
// where the hand aggregation reads 2/4/4). Witnesses, each against a hand
// aggregation of the tape, never against the code under test:
//
//   1. the public TimeframeAggregator("60", "15") on the two-window tape
//      completes 4, 4, 2 (clipped at the 02:30 break), 2 (opened by the 03:30
//      reopen), 4, 4, each on its own last bar. The one-window control
//      "0000-0600" keeps its six full buckets;
//   2. "D" over the same tape completes ONCE, on the day's last bar, with all
//      twenty inputs, and the day's close is the last window's, 06:00;
//   3. a native "60" subscription over the 15-minute input counts the whole
//      day from 00:00 and delivers 4, 4, 2 (clipped at the 02:30 break), 2
//      (opened by the 03:30 reopen), 4, 4, each Confirmed on its own last
//      input, in a batch and on a stream's live pump alike, and with a "60"
//      script interval the subscription's buckets equal the script bars the
//      native calendar builds from the same inputs;
//   4. the acid tape (Asia/Tokyo 15m, three session days) with a "60" series
//      from the input and a "10" and a "60" series from a "5" auxiliary feed:
//      every bucket, before and after the lunch break, equals the hand
//      aggregation, rides on the input holding its last contributing bar, and
//      the feed's "60" equals the input's "60" bucket for bucket.
//
// Ruling on a bucket a session window clips (the 02:00 bucket at 02:30, the
// acid 11:00 bucket at the 11:30 lunch): it is delivered Confirmed, on its own
// last input. The declared calendar proves where the window closes, so no
// later input is needed to reveal the bucket complete -- the one case
// LazyComplete names ("the next period's first input closed it"). A stream's
// live pump, which knows no next input at all, delivers it on the same bar.
//
// H13. A confirmed-bar stream crosses a CLOSED session the same way under
// both slot-label policies: engine.hpp promises "Closed-session gaps may be
// skipped", and Canonical labels always did. FeedTolerant labels at an equal
// input/script pairing are a raw label partition with no calendar successor,
// and their expected next label was the previous label plus one input step
// -- so Mon 15:45 -> Tue 09:30 on an RTH stream was refused as "native stream
// has an in-session gap" although every slot between lies in the declared
// closed night (AUDIT3-opus2 waveE stream_gap, the RTH 15 -> 15 case).
// Witness 5: the RTH stream, warmed up to Mon 15:00, takes 15:15 .. 15:45 and
// Tue 09:30 .. 10:30 under Canonical and FeedTolerant alike; a missing
// IN-session slot is still refused under both, and the refusal leaves the
// stream where it stood; FeedTolerant still keeps a provider's off-session
// label (Mon 16:00) and then skips the night after it.
//
// Source-free: this TU links the generic kernel alone and runs in the
// kernel-only profile.

#include <pineforge/native_host.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;

int checks = 0;
int failures = 0;
const char* scenario = "initialization";

#define CHECK(expression)                                                      \
    do {                                                                       \
        ++checks;                                                              \
        if (!(expression)) {                                                   \
            ++failures;                                                        \
            std::printf("FAIL [%s] line %d: %s\n", scenario, __LINE__,        \
                        #expression);                                          \
        }                                                                      \
    } while (false)

constexpr std::int64_t kMinute = 60000;
constexpr std::int64_t kHour = 60 * kMinute;
constexpr std::int64_t kDay = 24 * kHour;

bool same(double a, double b) {
    return std::isfinite(a) && std::isfinite(b) && std::abs(a - b) <= 1e-9;
}

bool same_bar(const Bar& a, const Bar& b) {
    return same(a.open, b.open) && same(a.high, b.high) && same(a.low, b.low)
        && same(a.close, b.close) && same(a.volume, b.volume);
}

// Wall-clock HH:MM of `ms` on a clock whose midnight is `midnight`.
std::string hhmm(std::int64_t ms, std::int64_t midnight = 0) {
    const std::int64_t minutes = ((ms - midnight) / kMinute) % 1440;
    char text[8];
    std::snprintf(text, sizeof text, "%02lld:%02lld",
                  static_cast<long long>(minutes / 60), static_cast<long long>(minutes % 60));
    return text;
}

// One hand-aggregated bucket: the consecutive inputs [first, first + count)
// that share one bucket key. The bucket is complete on its last input.
struct Group {
    std::int64_t key_ms = 0;  // the bucket's grid open
    std::size_t first = 0;
    std::size_t count = 0;
    Bar bar{};
};

// Read only the declared window clocks. Form the sample keys by hand.
std::vector<Group> hand_groups(const std::vector<Bar>& bars, std::int64_t origin,
                               std::int64_t width, const char* session) {
    const auto calendar = native_calendar::parse_session(session, "UTC");
    CHECK(calendar.has_value());
    if (!calendar) return {};
    std::vector<Group> groups;
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto elapsed = bars[i].timestamp - origin;
        const auto& hours = calendar->on_day(bars[i].timestamp / kDay);
        const auto day = origin + (elapsed / kDay) * kDay;
        auto start = day;
        for (const auto& window : hours.windows()) {
            const auto offset = (window.start_minutes() - hours.origin_minutes() + 1440) % 1440;
            const auto open = day + offset * kMinute;
            if (width < kDay && !window.joins_previous() && open <= bars[i].timestamp)
                start = std::max(start, open);
        }
        const std::int64_t key = start + ((bars[i].timestamp - start) / width) * width;
        if (groups.empty() || groups.back().key_ms != key) {
            Group group;
            group.key_ms = key;
            group.first = i;
            group.count = 1;
            group.bar = bars[i];
            groups.push_back(group);
            continue;
        }
        Group& group = groups.back();
        group.bar.high = std::max(group.bar.high, bars[i].high);
        group.bar.low = std::min(group.bar.low, bars[i].low);
        group.bar.close = bars[i].close;
        group.bar.volume += bars[i].volume;
        ++group.count;
    }
    return groups;
}

// The two-window tape of AUDIT3-opus2 probe3/probe4: 15-minute bars at the
// UTC minutes-of-day `minutes`, the close a function of the minute so every
// bucket's OHLC names its inputs.
Bar minute_bar(int minute) {
    const double base = 100.0 + minute / 100.0;
    return Bar{base, base + 1.0, base - 1.0, base, 1.0, minute * kMinute};
}

std::vector<Bar> tape_of(const std::vector<int>& minutes) {
    std::vector<Bar> bars;
    for (int minute : minutes) bars.push_back(minute_bar(minute));
    return bars;
}

std::vector<int> one_window_minutes() {
    std::vector<int> minutes;
    for (int m = 0; m < 360; m += 15) minutes.push_back(m);
    return minutes;
}

std::vector<int> two_window_minutes() {
    std::vector<int> minutes;
    for (int m = 0; m < 150; m += 15) minutes.push_back(m);    // 00:00 .. 02:15
    for (int m = 210; m < 360; m += 15) minutes.push_back(m);  // 03:30 .. 05:45
    return minutes;
}

const char* const kOneWindow = "0000-0600";
const char* const kTwoWindows = "0000-0230,0330-0600";

// ---- 1. the public aggregator, "60" over "15" ------------------------------

struct Completion {
    std::int64_t on_ms = 0;  // the input bar the bucket completed on
    Bar bucket{};
    int sub_bars = 0;
};

std::vector<Completion> aggregate(const std::string& target, const std::string& session,
                                  const std::vector<Bar>& bars) {
    TimeframeAggregator aggregator(target, "15", "UTC", session);
    std::vector<Completion> out;
    for (const Bar& bar : bars) {
        const AggregatedBar step = aggregator.feed(bar);
        if (!step.is_complete) continue;
        Completion completion;
        completion.on_ms = bar.timestamp;
        completion.bucket = step.bar;
        completion.sub_bars = step.sub_bar_count;
        out.push_back(completion);
    }
    return out;
}

void check_hourly_completions(const char* session, const std::vector<int>& minutes) {
    const std::vector<Bar> bars = tape_of(minutes);
    const std::vector<Group> want = hand_groups(bars, 0, kHour, session);
    const std::vector<Completion> got = aggregate("60", session, bars);
    CHECK(want.size() == 6);
    CHECK(got.size() == want.size());
    for (std::size_t k = 0; k < std::min(want.size(), got.size()); ++k) {
        const Group& w = want[k];
        const Bar& last = bars[w.first + w.count - 1];
        const bool ok = got[k].on_ms == last.timestamp && got[k].bucket.timestamp == w.key_ms
            && same_bar(got[k].bucket, w.bar)
            && got[k].sub_bars == static_cast<int>(w.count);
        CHECK(ok);
        if (!ok) {
            std::printf("    bucket %s: want v=%g on %s | got v=%g on %s (bucket %s)\n",
                        hhmm(w.key_ms).c_str(), w.bar.volume, hhmm(last.timestamp).c_str(),
                        got[k].bucket.volume, hhmm(got[k].on_ms).c_str(),
                        hhmm(got[k].bucket.timestamp).c_str());
        }
    }
}

void test_aggregator_hourly_across_a_break() {
    scenario = "aggregator 60 over 15, one window";
    check_hourly_completions(kOneWindow, one_window_minutes());
    scenario = "aggregator 60 over 15, two windows";
    check_hourly_completions(kTwoWindows, two_window_minutes());
    // The buckets the break shapes, by volume: 02:00 is clipped at 02:30,
    // 03:00 opens at the 03:30 reopen.
    // expectation corrected: 4, 4, 2, 4, 4, 2 -> 4, 4, 2, 2, 4, 4, because the class
    // counts both windows from the first one's opening, as a run does (native-engine.md:
    // "Windows joined by a comma lie on one grid"). 1.16.0 gave the same six.
    const std::vector<Completion> got = aggregate("60", kTwoWindows, tape_of(two_window_minutes()));
    std::vector<double> volumes;
    for (const Completion& c : got) volumes.push_back(c.bucket.volume);
    CHECK((volumes == std::vector<double>{4, 4, 2, 2, 4, 4}));
}

// ---- 2. the session day, "D" over "15" --------------------------------------

void test_daily_bucket_is_the_whole_day() {
    for (const auto& sample : {std::make_pair(kOneWindow, one_window_minutes()),
                               std::make_pair(kTwoWindows, two_window_minutes())}) {
        const auto* session = sample.first;
        scenario = session;
        const std::vector<Bar> bars = tape_of(sample.second);
        const std::vector<Group> want = hand_groups(bars, 0, kDay, session);
        const std::vector<Completion> got = aggregate("D", session, bars);
        CHECK(want.size() == 1);
        CHECK(got.size() == 1);
        if (!got.empty()) {
            CHECK(got[0].on_ms == bars.back().timestamp);
            CHECK(got[0].bucket.timestamp == 0);
            CHECK(same_bar(got[0].bucket, want[0].bar));
            CHECK(got[0].sub_bars == static_cast<int>(bars.size()));
        }
        if (got.size() != 1 || got[0].on_ms != bars.back().timestamp) {
            for (const Completion& c : got) {
                std::printf("    D completed on %s with v=%g\n", hhmm(c.on_ms).c_str(),
                            c.bucket.volume);
            }
        }
        // The session day closes at its LAST window's close, whichever bar
        // asks, and opens at its first window's open.
        int wrong_close = 0, wrong_open = 0;
        std::int64_t first_wrong_close = 0;
        for (const Bar& bar : bars) {
            const std::int64_t close =
                session_period_close_ms(bar.timestamp, "UTC", session, CalendarPeriod::DAY);
            if (close != 6 * kHour && wrong_close++ == 0) first_wrong_close = close;
            if (session_period_open_ms(bar.timestamp, "UTC", session, CalendarPeriod::DAY) != 0) {
                ++wrong_open;
            }
        }
        CHECK(wrong_close == 0);
        CHECK(wrong_open == 0);
        if (wrong_close != 0) {
            std::printf("    %d of %zu bars read the day's close at %s, not 06:00\n", wrong_close,
                        bars.size(), hhmm(first_wrong_close).c_str());
        }
    }
}

// ---- 3. a native "60" subscription ------------------------------------------

struct Delivery {
    std::size_t subscription = 0;
    Bar bucket{};
    NativeCompletionKind completion = NativeCompletionKind::Confirmed;
    std::int64_t delivered_at_ms = 0;
};

class SessionHost final : public NativeStrategyHost {
public:
    std::vector<Delivery> deliveries;
    std::vector<Bar> script_bars;

    void on_native_timeframe_bar(const Bar& bar,
                                 const NativeTimeframeBarContext& context) override {
        Delivery delivery;
        delivery.subscription = context.subscription;
        delivery.bucket = bar;
        delivery.completion = context.completion;
        delivery.delivered_at_ms = context.delivered_at_ms;
        deliveries.push_back(delivery);
    }

    void on_native_bar(const Bar& bar, const NativeDecisionContext&) override {
        script_bars.push_back(bar);
    }
};

NativeRunSpec session_spec(const char* key, const char* session, const char* script_tf,
                           const char* timezone = "UTC") {
    NativeRunSpec spec;
    spec.identity = {key, 1};
    spec.input_tf = "15";
    spec.script_tf = script_tf;
    spec.ticker = "BREAK";
    spec.tickerid = "TEST:BREAK";
    spec.type = "futures";
    spec.currency = "USD";
    spec.basecurrency = "USD";
    spec.description = "session-break fixture";
    spec.volumetype = "base";
    spec.timezone = timezone;
    spec.session = session;
    spec.initial_capital = 10000.0;
    spec.point_value = 1.0;
    spec.account_fx = 1.0;
    spec.price_tick = 0.01;
    spec.fee_kind = NativeFeeKind::CashPerExecution;
    spec.fee_value = 0.0;
    return spec;
}

// Series `subscription` of `host` against the hand groups: one Confirmed
// delivery per group, on the input `carrier(group)`.
template <typename Carrier>
void check_series(const std::vector<Delivery>& deliveries, std::size_t subscription,
                  const std::vector<Group>& want, const std::vector<Bar>& inputs,
                  std::int64_t midnight, Carrier carrier) {
    std::vector<const Delivery*> got;
    for (const Delivery& d : deliveries) {
        if (d.subscription == subscription) got.push_back(&d);
    }
    CHECK(got.size() == want.size());
    int shown = 0;
    for (std::size_t k = 0; k < std::min(got.size(), want.size()); ++k) {
        const std::int64_t on = inputs[carrier(want[k])].timestamp;
        const bool ok = got[k]->bucket.timestamp == want[k].key_ms
            && same_bar(got[k]->bucket, want[k].bar) && got[k]->delivered_at_ms == on
            && got[k]->completion == NativeCompletionKind::Confirmed;
        CHECK(ok);
        if (!ok && shown++ < 8) {
            std::printf("    series %zu bucket %s: want v=%g Confirmed on %s | got bucket %s v=%g "
                        "%s on %s\n",
                        subscription, hhmm(want[k].key_ms, midnight).c_str(), want[k].bar.volume,
                        hhmm(on, midnight).c_str(),
                        hhmm(got[k]->bucket.timestamp, midnight).c_str(), got[k]->bucket.volume,
                        got[k]->completion == NativeCompletionKind::Confirmed ? "Confirmed"
                                                                             : "LazyComplete",
                        hhmm(got[k]->delivered_at_ms, midnight).c_str());
        }
    }
}

std::size_t last_input_of(const Group& group) { return group.first + group.count - 1; }

void test_subscription_across_a_break() {
    const std::vector<Bar> inputs = tape_of(two_window_minutes());
    // expectation corrected: 4, 4, 2, 4, 4, 2 -> 4, 4, 2, 2, 4, 4, because a
    // run counts both windows from the first one's opening (native-engine.md:
    // "The first declared window start is the civil-cycle origin").
    const std::vector<Group> want = hand_groups(inputs, 0, kHour, kOneWindow);
    for (const char* script_tf : {"15", "60"}) {
        scenario = std::string(script_tf) == "15" ? "subscription 60, script 15, batch"
                                                  : "subscription 60, script 60, batch";
        NativeRunSpec spec = session_spec("f14-sub-batch", kTwoWindows, script_tf);
        NativeTimeframeSubscription hourly;
        hourly.tf = "60";
        spec.subscriptions = {hourly};
        SessionHost host;
        CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
        host.run(inputs.data(), static_cast<int>(inputs.size()));
        CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
        check_series(host.deliveries, 0, want, inputs, 0, last_input_of);
        if (std::string(script_tf) != "60") continue;
        // The script path builds its "60" bars from the native calendar: the
        // subscription's buckets are those bars, bar for bar.
        CHECK(host.script_bars.size() == want.size());
        for (std::size_t k = 0; k < std::min(host.script_bars.size(), want.size()); ++k) {
            CHECK(same_bar(host.script_bars[k], want[k].bar));
            if (k < host.deliveries.size()) {
                CHECK(same_bar(host.script_bars[k], host.deliveries[k].bucket));
            }
        }
    }
    // A stream continues the same aggregator live, where no input knows its
    // successor: the calendar alone closes the clipped bucket.
    scenario = "subscription 60, script 15, stream";
    NativeRunSpec spec = session_spec("f14-sub-stream", kTwoWindows, "15");
    NativeTimeframeSubscription hourly;
    hourly.tf = "60";
    spec.subscriptions = {hourly};
    SessionHost host;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    constexpr int kWarmup = 3;
    CHECK(host.stream_begin(inputs.data(), kWarmup, "15", "15"));
    for (std::size_t i = kWarmup; i < inputs.size(); ++i) {
        const bool pushed = host.stream_push_bar(inputs[i]);
        CHECK(pushed);
        if (!pushed) {
            std::printf("    push %s refused: %s\n", hhmm(inputs[i].timestamp).c_str(),
                        host.last_error().c_str());
            break;
        }
    }
    CHECK(host.stream_end(false));
    check_series(host.deliveries, 0, want, inputs, 0, last_input_of);
}

// ---- 4. the acid tape --------------------------------------------------------

// AUDIT3-opus2's acid tape: Mon/Tue 2026-06-15/16 whole session days and the
// Wed morning, 15-minute inputs, each split into three 5-minute feed bars that
// aggregate to it exactly.
constexpr std::int64_t kAcidOrigin = 1781481600000LL;  // 2026-06-15 09:00 JST (00:00Z)
constexpr std::int64_t kJstMidnight = kAcidOrigin - 9 * kHour;
const char* const kAcidSession = "0900-1130,1230-1500:23456";

struct AcidTape {
    std::vector<Bar> inputs;
    std::vector<Bar> feed;
};

AcidTape acid_tape() {
    // Session-day slots: 09:00 .. 11:15 and 12:30 .. 14:45 JST (ten each).
    std::vector<int> slots;
    for (int m = 0; m < 150; m += 15) slots.push_back(m);
    for (int m = 210; m < 360; m += 15) slots.push_back(m);
    AcidTape tape;
    double price = 100.0;
    for (int day = 0; day < 3; ++day) {
        for (int slot : slots) {
            if (day == 2 && slot >= 150) break;  // Wed: morning only
            const std::int64_t ts = kAcidOrigin + day * kDay + slot * kMinute;
            const double o = price;
            const double c = price + ((tape.inputs.size() % 3 == 0) ? 0.35 : -0.15);
            const double h = std::max(o, c) + 0.20;
            const double l = std::min(o, c) - 0.25;
            tape.inputs.push_back(Bar{o, h, l, c, 30.0, ts});
            const double m = (o + h) / 2.0;
            const double n = (l + c) / 2.0;
            tape.feed.push_back(Bar{o, h, std::min(o, m), m, 10.0, ts});
            tape.feed.push_back(Bar{m, std::max(m, n), l, n, 10.0, ts + 5 * kMinute});
            tape.feed.push_back(Bar{n, std::max(n, c), std::min(n, c), c, 10.0, ts + 10 * kMinute});
            price = c;
        }
    }
    return tape;
}

void test_acid_tape() {
    scenario = "acid tape, three series";
    const AcidTape tape = acid_tape();
    CHECK(tape.inputs.size() == 50);
    CHECK(tape.feed.size() == 150);
    NativeRunSpec spec = session_spec("f14-acid", kAcidSession, "15", "Asia/Tokyo");
    NativeTimeframeSubscription hourly;          // 0: "60" of the input
    hourly.tf = "60";
    NativeTimeframeSubscription ten;             // 1: "10" of the "5" feed
    ten.tf = "10";
    ten.source = NativeSeriesSource::AuxiliaryFeed;
    NativeTimeframeSubscription hourly_feed;     // 2: "60" of the "5" feed
    hourly_feed.tf = "60";
    hourly_feed.source = NativeSeriesSource::AuxiliaryFeed;
    spec.subscriptions = {hourly, ten, hourly_feed};
    NativeAuxiliaryFeed feed;
    feed.tf = "5";
    feed.bars = tape.feed;
    spec.auxiliary_feed = feed;
    SessionHost host;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    host.run(tape.inputs.data(), static_cast<int>(tape.inputs.size()));
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);

    // Hourly buckets on the 09:00 origin: per whole day 09:00 (4), 10:00 (4),
    // 11:00 (2, clipped by the lunch break), 12:00 (2, opened by the 12:30
    // reopen), 13:00 (4), 14:00 (4); Wednesday's three morning buckets.
    // expectation corrected: 12:30 (4), 13:30 (4), 14:30 (2) -> 12:00 (2),
    // 13:00 (4), 14:00 (4), because one count runs over the whole day.
    constexpr char one_count[] = "0900-1500";
    const std::vector<Group> hours = hand_groups(tape.inputs, kAcidOrigin, kHour, one_count);
    CHECK(hours.size() == 15);
    scenario = "acid tape, series 0 (\"60\" of the input)";
    check_series(host.deliveries, 0, hours, tape.inputs, kJstMidnight, last_input_of);
    // Ten-minute buckets of two feed bars each, riding on the input whose
    // period holds the second (three feed bars per input).
    const std::vector<Group> tens = hand_groups(tape.feed, kAcidOrigin, 10 * kMinute, one_count);
    CHECK(tens.size() == 75);
    scenario = "acid tape, series 1 (\"10\" of the feed)";
    check_series(host.deliveries, 1, tens, tape.inputs, kJstMidnight,
                 [](const Group& group) { return last_input_of(group) / 3; });
    const std::vector<Group> feed_hours = hand_groups(tape.feed, kAcidOrigin, kHour, one_count);
    scenario = "acid tape, series 2 (\"60\" of the feed)";
    check_series(host.deliveries, 2, feed_hours, tape.inputs, kJstMidnight,
                 [](const Group& group) { return last_input_of(group) / 3; });
    // The feed's hourly series IS the input's, delivery point included.
    std::vector<const Delivery*> s0, s2;
    for (const Delivery& d : host.deliveries) {
        if (d.subscription == 0) s0.push_back(&d);
        if (d.subscription == 2) s2.push_back(&d);
    }
    CHECK(s0.size() == s2.size());
    for (std::size_t k = 0; k < std::min(s0.size(), s2.size()); ++k) {
        CHECK(s0[k]->bucket.timestamp == s2[k]->bucket.timestamp);
        CHECK(same_bar(s0[k]->bucket, s2[k]->bucket));
        CHECK(s0[k]->completion == s2[k]->completion);
        CHECK(s0[k]->delivered_at_ms == s2[k]->delivered_at_ms);
    }
}

// ---- 5. a chart-timeframe stream across a closed session (H13) -------------

// America/New_York wall clock on Mon 2026-04-06 + `day` (EDT, UTC-4).
std::int64_t et(int day, int hour, int minute) {
    constexpr std::int64_t kMonday = 20549;  // days_from_civil(2026, 4, 6)
    return ((kMonday + day) * 1440 + hour * 60 + minute) * kMinute + 4 * kHour;
}

Bar rth_bar(std::int64_t ts) { return Bar{10.0, 11.0, 9.0, 10.0, 1.0, ts}; }

class CountingHost final : public NativeStrategyHost {
public:
    int bars = 0;
    void on_native_bar(const Bar&, const NativeDecisionContext&) override { ++bars; }
};

const char* policy_name(NativeSlotLabelPolicy policy) {
    return policy == NativeSlotLabelPolicy::Canonical ? "Canonical" : "FeedTolerant";
}

// Warm up an RTH 15 -> 15 stream on Mon 09:30 .. 15:00 (23 bars).
bool begin_rth_stream(CountingHost& host, NativeSlotLabelPolicy policy) {
    NativeRunSpec spec = session_spec("f14-stream-gap", "0930-1600", "15", "America/New_York");
    spec.type = "stock";
    spec.slot_label_policy = policy;
    if (host.configure_native(spec).status != NativeSetupStatus::Applied) return false;
    std::vector<Bar> warmup;
    for (std::int64_t ts = et(0, 9, 30); ts <= et(0, 15, 0); ts += 15 * kMinute) {
        warmup.push_back(rth_bar(ts));
    }
    return host.stream_begin(warmup.data(), static_cast<int>(warmup.size()), "15", "15");
}

bool push(CountingHost& host, std::int64_t ts) {
    const bool pushed = host.stream_push_bar(rth_bar(ts));
    if (!pushed) {
        std::printf("    push %s refused: '%s'\n", hhmm(ts, 4 * kHour).c_str(),
                    host.last_error().c_str());
    }
    return pushed;
}

void test_stream_across_a_closed_session() {
    for (NativeSlotLabelPolicy policy :
         {NativeSlotLabelPolicy::Canonical, NativeSlotLabelPolicy::FeedTolerant}) {
        const std::string label = std::string("stream RTH 15 -> 15, ") + policy_name(policy);
        scenario = label.c_str();
        CountingHost host;
        CHECK(begin_rth_stream(host, policy));
        for (std::int64_t ts : {et(0, 15, 15), et(0, 15, 30), et(0, 15, 45), et(1, 9, 30),
                                et(1, 9, 45), et(1, 10, 0), et(1, 10, 15), et(1, 10, 30)}) {
            CHECK(push(host, ts));
        }
        CHECK(host.bars == 31);
        CHECK(host.stream_end(false));

        const std::string gap_label = label + ", in-session gap";
        scenario = gap_label.c_str();
        CountingHost gapped;
        CHECK(begin_rth_stream(gapped, policy));
        for (std::int64_t ts : {et(0, 15, 15), et(0, 15, 30), et(0, 15, 45), et(1, 9, 30)}) {
            CHECK(push(gapped, ts));
        }
        const int before = gapped.bars;
        // Tue 09:45 never arrived: 10:00 is refused, and nothing ran for it.
        CHECK(!gapped.stream_push_bar(rth_bar(et(1, 10, 0))));
        // expectation corrected: the first clause alone -> the whole text, because a
        // refusal names the first missing bar, the call that says the market was
        // closed, and the lists that take a closed day (docs/pages/streaming.md).
        // expectation corrected: "add a day off to the run's session_holidays" -> the date in session_corrections,
        // because its entries join a market profile's, and a list of one's own replaces the whole of its days off.
        CHECK(gapped.last_error() == "native stream has an in-session gap: the first missing bar opens at "
            "2026-04-07 09:45 (America/New_York). If the market was closed, call stream_advance_time with the "
            "opening time of your next bar, or name the date in the run's session_corrections, beside all other days "
            "off and short days, also those of the same year ahead of your first bar, such as 1 January: a day off as "
            "20260407=DAYOFF, a short day with its hours.");
        CHECK(gapped.bars == before);
        CHECK(push(gapped, et(1, 9, 45)));
        CHECK(gapped.bars == before + 1);
        CHECK(gapped.stream_end(false));
    }
    // FeedTolerant preserves a provider's off-session label -- a Mon 16:00
    // bar right after 15:45 -- and the night after it is still skipped.
    scenario = "stream RTH 15 -> 15, FeedTolerant, off-session label";
    CountingHost host;
    CHECK(begin_rth_stream(host, NativeSlotLabelPolicy::FeedTolerant));
    for (std::int64_t ts : {et(0, 15, 15), et(0, 15, 30), et(0, 15, 45), et(0, 16, 0),
                            et(1, 9, 30)}) {
        CHECK(push(host, ts));
    }
    CHECK(host.bars == 28);
    CHECK(host.stream_end(false));
}

// ---- 6. hours that end within the missing bar -------------------------------

// The bars of Monday 2026-04-06 in UTC, and one behind a missing bar. The times are
// minutes from Monday's midnight.
struct GapRow {
    const char* name;
    const char* hours;
    const char* own;      // the hours that Monday is listed with, or null
    int width, first, last, next;
    const char* missing;
    const char* advice;   // behind the words that every gap has
    const char* written;  // the hours, or Monday's own, with the window of the advice
};

// Where the hours end within the missing bar, the refusal writes them so that the bar
// before it takes the rest. The same bars then follow without a gap.
void test_hours_that_end_within_the_missing_bar() {
    constexpr std::int64_t kMonday = 20549 * kDay;  // days_from_civil(2026, 4, 6)
    constexpr const char* kMinuteLeft = " The hours 0845-1346 end 1 minute into the missing bar. If trading "
        "ends at 13:45, write this window as 0845-1345E0845-1346.";
    const GapRow rows[] = {
        // The bars of 08:45 to 13:30, then Tuesday's of 08:45.
        {"one window", "0845-1346", nullptr, 15, 525, 810, 1965, "13:45", kMinuteLeft, "0845-1345E0845-1346"},
        // The night behind the same day opens at 15:00.
        {"beside a night", "1500-0500,0845-1346", nullptr, 15, 525, 810, 900, "13:45", kMinuteLeft,
         "1500-0500,0845-1345E0845-1346"},
        // The bars of 09:30 to 14:30, then Tuesday's of 09:30.
        {"half a bar", "0930-1600", nullptr, 60, 570, 870, 2010, "15:30", " The hours 0930-1600 end 30 minutes "
         "into the missing bar. If trading ends at 15:30, write this window as 0930-1530E0930-1600.",
         "0930-1530E0930-1600"},
        // Monday is a short day. Its last bar is the one of 11:45.
        {"a listed day", "0845-1345", "0845-1201", 15, 525, 705, 1965, "12:00", " The hours 0845-1201 end 1 "
         "minute into the missing bar. If trading ends at 12:00, write this window as 0845-1200E0845-1201.",
         "0845-1200E0845-1201"},
        // The bar of noon alone is missing, and the hours go on behind it.
        {"a gap at noon", "0845-1346", nullptr, 15, 525, 705, 735, "12:00", "", nullptr},
    };
    for (const GapRow& row : rows) {
        const std::string tf = std::to_string(row.width);
        std::vector<Bar> bars;
        for (int minute = row.first; minute <= row.last; minute += row.width) {
            bars.push_back(rth_bar(kMonday + minute * kMinute));
        }
        const std::size_t before = bars.size();
        bars.push_back(rth_bar(kMonday + row.next * kMinute));
        // What a stream says with the first `warm` bars as its warmup; nothing when it takes them all.
        const auto refusal = [&](bool written, NativeSlotLabelPolicy policy, std::size_t warm) -> std::string {
            const char* hours = written && !row.own ? row.written : row.hours;
            NativeRunSpec spec = session_spec("f14-early-end", hours, tf.c_str());
            spec.input_tf = tf;
            spec.slot_label_policy = policy;
            if (row.own) spec.session_corrections.emplace_back(20260406, written ? row.written : row.own);
            CountingHost host;
            if (host.configure_native(spec).status != NativeSetupStatus::Applied) return "not configured";
            bool taken = host.stream_begin(bars.data(), static_cast<int>(warm), tf, tf);
            for (std::size_t i = warm; taken && i < bars.size(); ++i) taken = host.stream_push_bar(bars[i]);
            return taken ? "" : host.last_error();
        };
        const auto check = [&](const char* place, NativeSlotLabelPolicy policy, std::size_t warm,
                               const std::string& want) {
            const std::string label = std::string(row.name) + ", " + place + ", " + policy_name(policy);
            scenario = label.c_str();
            const std::string got = refusal(false, policy, warm);
            CHECK(got == want);
            if (got != want) std::printf("    got '%s'\n", got.c_str());
            if (row.written) CHECK(refusal(true, policy, warm).empty());
        };
        const std::string missing = std::string(": the first missing bar opens at 2026-04-06 ") + row.missing
            + " (UTC). If the market was closed, ";
        // expectation corrected: as in the gap above, for the same reason.
        const std::string lists = std::string("name the date in the run's session_corrections, beside all other days "
            "off and short days, also those of the same year ahead of your first bar, such as 1 January: a day off as "
            "20260406=DAYOFF, a short day with its hours.") + row.advice;
        const std::string live = "native stream has an in-session gap" + missing
            + "call stream_advance_time with the opening time of your next bar, or " + lists;
        check("live", NativeSlotLabelPolicy::Canonical, before, live);
        check("live", NativeSlotLabelPolicy::FeedTolerant, before, live);
        // A warmup is handed over as a whole, so no call can close the market within it.
        check("warmup", NativeSlotLabelPolicy::Canonical, bars.size(),
              "bar[" + std::to_string(before) + "].timestamp follows an in-session gap" + missing + lists);
    }
}

}  // namespace

int main() {
    test_aggregator_hourly_across_a_break();
    test_daily_bucket_is_the_whole_day();
    test_subscription_across_a_break();
    test_acid_tape();
    test_stream_across_a_closed_session();
    test_hours_that_end_within_the_missing_bar();
    std::printf("native session boundaries: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
