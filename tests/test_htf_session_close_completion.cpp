// request.security HTF buckets on exchange-calendar sessions complete on the
// period's LAST chart bar, the way TradingView finalizes them (findings
// 451/452):
//
//   A. an intraday bucket that straddles the RTH close ('240' 13:30-17:30
//      holds 10 of 16 fifteen-minute sub-bars) completes on the 15:45 ET bar,
//      not on the next session's 09:30 bar;
//   B. an equity week completes on Friday 15:45 ET (Friday + 24h is Saturday,
//      still the same week, so the old same-wall-clock-tomorrow test missed
//      it) and a month whose last calendar day is a weekend completes on its
//      last Friday;
//   C. the forex (1700-1700) week / month completes on Friday 16:45 ET, not on
//      Sunday 17:00 (the Friday-17:00 instant is the Friday-open session-day —
//      Saturday's trading date — so the next-bar crossing never fired).
//
// 24x7 / UTC feeds must stay bit-identical: the count / boundary / projection
// rules are the only ones that run there.
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include <pineforge/native_host.hpp>
#include <pineforge/timeframe.hpp>
#include <pineforge/bar.hpp>

using namespace pineforge;

static int tests_passed = 0;
static int tests_failed = 0;

#define CHECK(expr)                                                            \
    do {                                                                        \
        if (!(expr)) {                                                          \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);     \
            ++tests_failed;                                                     \
        } else {                                                                \
            ++tests_passed;                                                     \
        }                                                                       \
    } while (0)

#define CHECK_EQ_MS(actual, expected)                                          \
    do {                                                                        \
        const int64_t _a = (actual), _e = (expected);                          \
        if (_a != _e) {                                                         \
            std::printf("  FAIL  %s:%d  %s == %s  (got %lld, want %lld)\n",     \
                        __FILE__, __LINE__, #actual, #expected,                 \
                        (long long)_a, (long long)_e);                          \
            ++tests_failed;                                                     \
        } else {                                                                \
            ++tests_passed;                                                     \
        }                                                                       \
    } while (0)

namespace {

// Unix ms of a UTC civil date-time (Howard Hinnant's days_from_civil).
int64_t utc_ms(int y, int m, int d, int h = 0, int mi = 0) {
    y -= (m <= 2);
    long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153u * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    long days = era * 146097L + (long)doe - 719468L;
    return (static_cast<int64_t>(days) * 86400 + h * 3600 + mi * 60) * 1000;
}

// Every date below is in EDT (UTC-4); the tests never straddle a DST edge.
int64_t edt_ms(int y, int m, int d, int h, int mi) {
    return utc_ms(y, m, d, h + 4, mi);
}

// India Standard Time is fixed UTC+05:30.
int64_t ist_ms(int y, int m, int d, int h, int mi) {
    return utc_ms(y, m, d, h, mi) - (5 * 60 + 30) * 60 * 1000;
}

const std::string NY  = "America/New_York";
const std::string RTH = "0930-1600";
const std::string FX  = "1700-1700";
const std::string IST = "Asia/Kolkata";
const std::string NIFTY = "0915-1530";
const int64_t k15m = 15 * 60 * 1000;

Bar bar_at(int64_t ts) {
    Bar b;
    b.timestamp = ts;
    b.open = 100.0; b.high = 101.0; b.low = 99.0; b.close = 100.0;
    b.volume = 1.0;
    return b;
}

struct Completion {
    int64_t at;         // timestamp of the input bar that finalized the bucket
    int64_t bucket_ts;  // timestamp of the completed HTF bar (its first sub-bar)
    int subs;
};

// Feed 15m bars and record every completion.
std::vector<Completion> drive(TimeframeAggregator& agg, const std::vector<int64_t>& ts) {
    std::vector<Completion> out;
    for (int64_t t : ts) {
        AggregatedBar r = agg.feed(bar_at(t));
        if (r.is_complete) out.push_back({t, r.bar.timestamp, r.sub_bar_count});
    }
    return out;
}

// RTH 15m grid for one date: 09:30 .. 15:45 ET (26 bars).
void rth_day(std::vector<int64_t>& v, int y, int m, int d) {
    for (int i = 0; i < 26; ++i) v.push_back(edt_ms(y, m, d, 9, 30) + i * k15m);
}

// NSE cash session: 09:15 .. 15:15 IST (25 bars).  On a 60m grid the first
// six buckets contain four children and the final 15:15 bucket is a singleton.
void nifty_day(std::vector<int64_t>& v, int y, int m, int d) {
    for (int i = 0; i < 25; ++i) v.push_back(ist_ms(y, m, d, 9, 15) + i * k15m);
}

// Forex 15m grid for one session-day: 17:00 ET on (y,m,d) .. 16:45 ET next day.
void fx_session(std::vector<int64_t>& v, int y, int m, int d) {
    for (int i = 0; i < 96; ++i) v.push_back(edt_ms(y, m, d, 17, 0) + i * k15m);
}

bool has_completion_at(const std::vector<Completion>& c, int64_t at) {
    for (const auto& x : c) if (x.at == at) return true;
    return false;
}

const Completion* completion_at(const std::vector<Completion>& c, int64_t at) {
    for (const auto& x : c) if (x.at == at) return &x;
    return nullptr;
}

}  // namespace

// ─── helper ───────────────────────────────────────────────────────────────────

static void test_last_traded_close_helper() {
    std::printf("test_last_traded_close_helper\n");
    // Equity week containing Wed 2025-06-04 closes Fri 2025-06-06 16:00 ET.
    CHECK_EQ_MS(session_period_last_traded_close_ms(edt_ms(2025, 6, 4, 11, 0), NY, RTH,
                                                    CalendarPeriod::WEEK),
                edt_ms(2025, 6, 6, 16, 0));
    // DAY is the plain session close.
    CHECK_EQ_MS(session_period_last_traded_close_ms(edt_ms(2025, 6, 4, 11, 0), NY, RTH,
                                                    CalendarPeriod::DAY),
                edt_ms(2025, 6, 4, 16, 0));
    // August 2025 ends on a Sunday: last traded session-day is Fri 08-29.
    CHECK_EQ_MS(session_period_last_traded_close_ms(edt_ms(2025, 8, 12, 11, 0), NY, RTH,
                                                    CalendarPeriod::MONTH),
                edt_ms(2025, 8, 29, 16, 0));
    // October 2025 ends on a Friday: nothing to skip.
    CHECK_EQ_MS(session_period_last_traded_close_ms(edt_ms(2025, 10, 7, 11, 0), NY, RTH,
                                                    CalendarPeriod::MONTH),
                edt_ms(2025, 10, 31, 16, 0));
    // Forex week: Sun 17:00 ET .. Fri 17:00 ET (Friday-open session is
    // Saturday's trading date and never trades).
    CHECK_EQ_MS(session_period_last_traded_close_ms(edt_ms(2025, 6, 4, 3, 0), NY, FX,
                                                    CalendarPeriod::WEEK),
                edt_ms(2025, 6, 6, 17, 0));
    // Forex daily: the session-day containing Fri 16:45 closes Fri 17:00.
    CHECK_EQ_MS(session_period_last_traded_close_ms(edt_ms(2025, 6, 6, 16, 45), NY, FX,
                                                    CalendarPeriod::DAY),
                edt_ms(2025, 6, 6, 17, 0));
    // May 2025 ends on a Saturday: the forex month closes Fri 05-30 17:00 ET.
    CHECK_EQ_MS(session_period_last_traded_close_ms(edt_ms(2025, 5, 14, 3, 0), NY, FX,
                                                    CalendarPeriod::MONTH),
                edt_ms(2025, 5, 30, 17, 0));
    // 24x7 / UTC: no weekend to skip — identical to session_period_close_ms.
    const int64_t t = utc_ms(2025, 6, 4, 11, 0);
    CHECK_EQ_MS(session_period_last_traded_close_ms(t, "UTC", "", CalendarPeriod::WEEK),
                session_period_close_ms(t, "UTC", "", CalendarPeriod::WEEK));
    CHECK_EQ_MS(session_period_last_traded_close_ms(t, "UTC", "", CalendarPeriod::WEEK),
                utc_ms(2025, 6, 9, 0, 0));
    CHECK_EQ_MS(session_period_last_traded_close_ms(t, "UTC", "24x7", CalendarPeriod::MONTH),
                utc_ms(2025, 7, 1, 0, 0));
}

// ─── A: RTH intraday buckets ──────────────────────────────────────────────────

static void test_nifty_60_singleton_session_final_completes_immediately() {
    std::printf("test_nifty_60_singleton_session_final_completes_immediately\n");
    TimeframeAggregator agg("60", "15", IST, NIFTY);
    std::vector<int64_t> ts;
    nifty_day(ts, 2025, 5, 29);
    nifty_day(ts, 2025, 5, 30);
    auto c = drive(agg, ts);

    const Completion* first_final =
        completion_at(c, ist_ms(2025, 5, 29, 15, 15));
    CHECK(first_final != nullptr);
    if (first_final) {
        CHECK(first_final->subs == 1);
        CHECK_EQ_MS(first_final->bucket_ts,
                    ist_ms(2025, 5, 29, 15, 15));
    }
    CHECK(!has_completion_at(c, ist_ms(2025, 5, 30, 9, 15)));
    CHECK(has_completion_at(c, ist_ms(2025, 5, 30, 15, 15)));
    CHECK(c.size() == 14);
}

static void test_nifty_60_ordinary_full_hour_unchanged() {
    std::printf("test_nifty_60_ordinary_full_hour_unchanged\n");
    TimeframeAggregator agg("60", "15", IST, NIFTY);
    std::vector<int64_t> ts;
    nifty_day(ts, 2025, 5, 29);
    auto c = drive(agg, ts);

    const Completion* first =
        completion_at(c, ist_ms(2025, 5, 29, 10, 0));
    CHECK(first != nullptr);
    if (first) {
        CHECK(first->subs == 4);
        CHECK_EQ_MS(first->bucket_ts, ist_ms(2025, 5, 29, 9, 15));
    }
    const Completion* last_full =
        completion_at(c, ist_ms(2025, 5, 29, 15, 0));
    CHECK(last_full != nullptr);
    if (last_full) {
        CHECK(last_full->subs == 4);
        CHECK_EQ_MS(last_full->bucket_ts,
                    ist_ms(2025, 5, 29, 14, 15));
    }
    CHECK(c.size() == 7);
}

static void test_us_eq_a_60_two_child_session_final_unchanged() {
    std::printf("test_us_eq_a_60_two_child_session_final_unchanged\n");
    TimeframeAggregator agg("60", "15", NY, RTH);
    std::vector<int64_t> ts;
    rth_day(ts, 2025, 6, 2);
    rth_day(ts, 2025, 6, 3);
    auto c = drive(agg, ts);

    CHECK(!has_completion_at(c, edt_ms(2025, 6, 2, 15, 30)));
    const Completion* final =
        completion_at(c, edt_ms(2025, 6, 2, 15, 45));
    CHECK(final != nullptr);
    if (final) {
        CHECK(final->subs == 2);
        CHECK_EQ_MS(final->bucket_ts, edt_ms(2025, 6, 2, 15, 30));
    }
    CHECK(!has_completion_at(c, edt_ms(2025, 6, 3, 9, 30)));
    CHECK(c.size() == 14);
}

static void test_24x7_singleton_boundary_remains_lazy() {
    std::printf("test_24x7_singleton_boundary_remains_lazy\n");
    TimeframeAggregator agg("60", "15", "UTC", "24x7");
    const std::vector<int64_t> ts = {
        utc_ms(2025, 6, 2, 0, 0),
        utc_ms(2025, 6, 2, 0, 15),
        utc_ms(2025, 6, 2, 0, 30),
        utc_ms(2025, 6, 2, 0, 45),
        utc_ms(2025, 6, 2, 1, 0),
        utc_ms(2025, 6, 2, 2, 0),
    };
    auto c = drive(agg, ts);

    CHECK(has_completion_at(c, utc_ms(2025, 6, 2, 0, 45)));
    CHECK(!has_completion_at(c, utc_ms(2025, 6, 2, 1, 0)));
    const Completion* lazy =
        completion_at(c, utc_ms(2025, 6, 2, 2, 0));
    CHECK(lazy != nullptr);
    if (lazy) {
        CHECK(lazy->subs == 1);
        CHECK_EQ_MS(lazy->bucket_ts, utc_ms(2025, 6, 2, 1, 0));
    }
    CHECK(c.size() == 2);
}

static void test_rth_240_completes_at_1545() {
    std::printf("test_rth_240_completes_at_1545\n");
    TimeframeAggregator agg("240", "15", NY, RTH);
    std::vector<int64_t> ts;
    rth_day(ts, 2025, 6, 2);   // Monday
    rth_day(ts, 2025, 6, 3);   // Tuesday
    auto c = drive(agg, ts);
    // Monday: 09:30-13:30 completes by count at 13:15; 13:30-17:30 completes
    // at the session's last bar 15:45 with 10 sub-bars.
    const Completion* first = completion_at(c, edt_ms(2025, 6, 2, 13, 15));
    CHECK(first != nullptr);
    if (first) { CHECK(first->subs == 16); CHECK_EQ_MS(first->bucket_ts, edt_ms(2025, 6, 2, 9, 30)); }
    const Completion* last = completion_at(c, edt_ms(2025, 6, 2, 15, 45));
    CHECK(last != nullptr);
    if (last) { CHECK(last->subs == 10); CHECK_EQ_MS(last->bucket_ts, edt_ms(2025, 6, 2, 13, 30)); }
    // Nothing completes on Tuesday 09:30 (pre-fix: the lazy boundary
    // completion of Monday's 13:30 bucket landed here).
    CHECK(!has_completion_at(c, edt_ms(2025, 6, 3, 9, 30)));
    // Tuesday behaves like Monday.
    CHECK(has_completion_at(c, edt_ms(2025, 6, 3, 13, 15)));
    CHECK(has_completion_at(c, edt_ms(2025, 6, 3, 15, 45)));
    CHECK(c.size() == 4);
}

static void test_rth_60_and_45_complete_at_1545() {
    std::printf("test_rth_60_and_45_complete_at_1545\n");
    {
        TimeframeAggregator agg("60", "15", NY, RTH);
        std::vector<int64_t> ts;
        rth_day(ts, 2025, 6, 2);
        rth_day(ts, 2025, 6, 3);
        auto c = drive(agg, ts);
        // 09:30-10:30 .. 14:30-15:30 by count (6), 15:30-16:30 at 15:45 (2 subs).
        const Completion* last = completion_at(c, edt_ms(2025, 6, 2, 15, 45));
        CHECK(last != nullptr);
        if (last) { CHECK(last->subs == 2); CHECK_EQ_MS(last->bucket_ts, edt_ms(2025, 6, 2, 15, 30)); }
        CHECK(!has_completion_at(c, edt_ms(2025, 6, 3, 9, 30)));
        CHECK(c.size() == 14);
    }
    {
        TimeframeAggregator agg("45", "15", NY, RTH);
        std::vector<int64_t> ts;
        rth_day(ts, 2025, 6, 2);
        rth_day(ts, 2025, 6, 3);
        auto c = drive(agg, ts);
        // 09:30, 10:15, .., 14:45-15:30 by count (8), 15:30-16:15 at 15:45 (2 subs).
        const Completion* last = completion_at(c, edt_ms(2025, 6, 2, 15, 45));
        CHECK(last != nullptr);
        if (last) { CHECK(last->subs == 2); CHECK_EQ_MS(last->bucket_ts, edt_ms(2025, 6, 2, 15, 30)); }
        CHECK(!has_completion_at(c, edt_ms(2025, 6, 3, 9, 30)));
        CHECK(c.size() == 18);
    }
}

// A program's declared series over bars that print outside its hours too: half
// hours from 04:00 to 20:00 on a Thursday, a Friday, the Monday and the
// Tuesday. Bar k of a date opens at 100 + k (32 more on each later date),
// closes 0.25 higher and has a volume of 1: bar 23 opens at 15:30, bar 14 at
// 11:00. A row names the series bars around the close, {first bar, last bar}.
// Each is dated by its first bar and comes with its last one.
//
// Source: docs/pages/native-engine.md at version 1.16.0, "Delivery": a bar comes
// on "its last contributing input bar when that bar closes it (Confirmed, a
// bucket the session close or a break in the session clips short of its nominal
// end included ...)". Version 1.16.0 gives the first bar of the rows without a U
// so; hours joined by U are newer and go by the same words. The bar that opens
// at the close was in none of its bars; it is no trade of the hours, so what is
// left of that cell of the grid is a bar of its own.
//
// Behind the close no early end cuts a bar short. The one that holds the last
// bar of a date, 19:30, comes with the next input, on a Friday as on a Thursday
// and in a batch as in a stream: "for a bucket only a later input reveals as
// complete (a hole over its last slot), the next period's first input bar".
static void test_the_hours_end_the_bar_they_cut() {
    std::printf("test_the_hours_end_the_bar_they_cut\n");
    struct Series final : NativeStrategyHost {
        struct Told {
            Bar bar;
            int64_t at;
            bool confirmed;
        };
        std::vector<Told> told;
        void on_native_timeframe_bar(const Bar& bar, const NativeTimeframeBarContext& context) override {
            told.push_back({bar, context.delivered_at_ms,
                            context.completion == NativeCompletionKind::Confirmed});
        }
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    };
    std::vector<Bar> bars;
    for (int date : {5, 6, 9, 10}) {
        for (int half = 8; half < 40; ++half) {
            const double open = 100.0 + static_cast<double>(bars.size());
            bars.push_back({open, open + 0.25, open, open + 0.25, 1.0,
                            utc_ms(2025, 6, date, half / 2, half % 2 * 30)});
        }
    }
    const int a_date = 32, warmup = 2 * a_date;
    const struct {
        const char* hours;
        const char* tf;
        bool live;
        std::vector<std::pair<int, int>> want;
    } rows[] = {
        {"0930-1600", "60", false, {{23, 23}, {24, 24}}},
        {"0930-1600", "240", false, {{19, 23}, {24, 26}, {27, 31}}},
        {"0930-1600:23456", "60", true, {{23, 23}, {24, 24}}},
        {"0930-1600:23456", "240", true, {{19, 23}, {24, 26}, {27, 31}}},
        // A break that outlasts the cell ends a bar as the close does.
        {"0900-1130,1230-1500", "60", false, {{14, 14}, {15, 15}}},
        {"0900-1130U1230-1500", "60", false, {{14, 14}, {15, 15}}},
        {"0900-1130U1230-1500:23456", "60", true, {{14, 14}, {15, 15}}},
        // Trading that goes on inside the cell does not end its bar.
        {"0930-1130U1300-1600", "240", false, {{11, 18}, {19, 23}, {24, 26}}},
        // Several bars on each side of a stop go by one answer of the calendar.
        // It ends there: at 11:30, 13:00, 16:00 and 17:00.
        {"0900-1130U1400-1600", "240", false, {{10, 14}, {15, 17}, {18, 23}, {24, 25}}},
        {"0900-1130U1400-1600:23456", "240", true, {{10, 14}, {15, 17}, {18, 23}, {24, 25}}},
    };
    for (const auto& row : rows) {
        NativeRunSpec spec;
        spec.identity = {"hours-end-a-bar", 1};
        spec.input_tf = spec.script_tf = "30";
        spec.tickerid = "TEST:HOURS";
        spec.timezone = "UTC";
        spec.session = row.hours;
        spec.initial_capital = 10000;
        spec.point_value = spec.account_fx = 1;
        spec.price_tick = 0.01;
        if (row.live) spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
        spec.subscriptions.emplace_back().tf = row.tf;

        Series host;
        const int before = tests_failed;
        bool ran = host.configure_native(spec).status == NativeSetupStatus::Applied;
        if (ran && row.live) {
            ran = host.stream_begin(bars.data(), warmup, "30", "30");
            for (std::size_t i = warmup; ran && i < bars.size(); ++i) ran = host.stream_push_bar(bars[i]);
            ran = ran && host.stream_end(false);
        } else if (ran) {
            host.run(bars.data(), static_cast<int>(bars.size()));
        }
        CHECK(ran && host.last_error().empty());

        std::vector<std::pair<int, int>> want;
        for (int date = 0; date < 4; ++date)
            for (const auto& [first, last] : row.want)
                if (date < 3 || last < a_date - 1)  // else no input follows it
                    want.push_back({date * a_date + first, date * a_date + last});
        std::size_t seen = 0;
        for (const auto& told : host.told) {
            const int first = static_cast<int>(told.bar.open) - 100;
            const int last = static_cast<int>(told.bar.close) - 100;
            if (first % a_date < row.want.front().first || first % a_date > row.want.back().first) continue;
            const bool late = last % a_date == a_date - 1;
            const bool same = seen < want.size() && want[seen] == std::pair{first, last}
                && told.bar.volume == last - first + 1
                && told.bar.timestamp == bars[static_cast<std::size_t>(first)].timestamp
                && told.at == bars[static_cast<std::size_t>(late ? last + 1 : last)].timestamp
                && told.confirmed == !late;
            CHECK(same);
            if (!same) std::printf("        bars %d to %d\n", first, last);
            ++seen;
        }
        CHECK(seen == want.size());
        if (tests_failed != before)
            std::printf("        hours %s, series %s, %s: %s\n", row.hours, row.tf,
                        row.live ? "stream" : "batch", host.last_error().c_str());
    }
}

// The same series with NativeRunSpec::series_on_chart_grid, whose hours cut no
// bar. Source: docs/pages/native-engine.md, "Bars on the grid of a chart". Half
// hours of a Wednesday and of Thursday 5 June 2025; a stream has the first of
// them as its history. A row names one bucket of the Thursday by its opening: how
// many inputs it holds, the input that it comes with, and whether that input is
// its own last one. The bucket's interval begins with the bucket.
static void test_the_hours_cut_no_bar_on_the_grid_of_a_chart() {
    std::printf("test_the_hours_cut_no_bar_on_the_grid_of_a_chart\n");
    struct Told {
        Bar bar;
        int64_t from;
        int64_t at;
        bool confirmed;
    };
    struct Series final : NativeStrategyHost {
        std::vector<Told> told;
        void on_native_timeframe_bar(const Bar& bar, const NativeTimeframeBarContext& context) override {
            told.push_back({bar, context.interval.open_ms, context.delivered_at_ms,
                            context.completion == NativeCompletionKind::Confirmed});
        }
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    };
    const struct {
        const char* hours;
        const char* tf;
        bool live;
        std::vector<std::pair<int, int>> trades;  // half hours from midnight
        int opens;
        int inputs;
        int comes;
        bool confirmed;
    } rows[] = {
        // 15:30 and 16:00, and 13:30 to 17:00.
        {"0930-1600", "60", false, {{8, 40}}, 31, 2, 32, true},
        {"0930-1600", "240", false, {{8, 40}}, 27, 8, 34, true},
        // A stream does not know the next input at 15:30. What prints at 16:00 is in
        // no bucket, so the next one begins at 16:30.
        {"0930-1600:23456", "60", true, {{8, 40}}, 31, 1, 31, true},
        {"0930-1600:23456", "60", true, {{8, 40}}, 33, 2, 34, true},
        // The bar of 11:00 comes with the input of 12:30.
        {"0900-1130U1230-1500", "60", false, {{18, 23}, {25, 30}}, 22, 1, 25, false},
        {"0900-1130U1230-1500:23456", "60", true, {{18, 23}, {25, 30}}, 22, 1, 25, false},
        // The night counts from its own start, so the grid of the day ends at 13:30.
        {"0830-1330,1500-0500", "240", false, {{17, 27}, {30, 48}}, 25, 2, 26, true},
    };
    for (const auto& row : rows) {
        const auto at = [](int date, int half) { return utc_ms(2025, 6, date, half / 2, half % 2 * 30); };
        std::vector<Bar> bars;
        std::size_t history = 0;
        for (int date : {4, 5}) {
            history = bars.size();
            for (const auto& [from, until] : row.trades)
                for (int half = from; half < until; ++half)
                    bars.push_back({100.0, 101.0, 99.0, 100.0, 1.0, at(date, half)});
        }
        NativeRunSpec spec;
        spec.identity = {"grid-of-a-chart", 1};
        spec.input_tf = spec.script_tf = "30";
        spec.tickerid = "TEST:GRID";
        spec.timezone = "UTC";
        spec.session = row.hours;
        spec.initial_capital = 10000;
        spec.point_value = spec.account_fx = 1;
        spec.price_tick = 0.01;
        spec.series_on_chart_grid = true;
        if (row.live) spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
        spec.subscriptions.emplace_back().tf = row.tf;

        Series host;
        const int before = tests_failed;
        bool ran = host.configure_native(spec).status == NativeSetupStatus::Applied;
        if (ran && row.live) {
            ran = host.stream_begin(bars.data(), static_cast<int>(history), "30", "30");
            for (std::size_t i = history; ran && i < bars.size(); ++i) ran = host.stream_push_bar(bars[i]);
            ran = ran && host.stream_end(false);
        } else if (ran) {
            host.run(bars.data(), static_cast<int>(bars.size()));
        }
        CHECK(ran && host.last_error().empty());
        int seen = 0;
        for (const auto& told : host.told) {
            if (told.bar.timestamp != at(5, row.opens)) continue;
            ++seen;
            CHECK(told.bar.volume == row.inputs);
            CHECK_EQ_MS(told.from, at(5, row.opens));
            CHECK_EQ_MS(told.at, at(5, row.comes));
            CHECK(told.confirmed == row.confirmed);
        }
        CHECK(seen == 1);
        if (tests_failed != before)
            std::printf("        hours %s, series %s, %s: %s\n", row.hours, row.tf,
                        row.live ? "stream" : "batch", host.last_error().c_str());
    }
}

// ─── B: equity W / M ──────────────────────────────────────────────────────────

static void test_rth_week_completes_friday_1545() {
    std::printf("test_rth_week_completes_friday_1545\n");
    TimeframeAggregator agg("W", "15", NY, RTH);
    std::vector<int64_t> ts;
    for (int d = 2; d <= 6; ++d) rth_day(ts, 2025, 6, d);   // Mon 06-02 .. Fri 06-06
    rth_day(ts, 2025, 6, 9);                                  // Mon 06-09
    auto c = drive(agg, ts);
    const Completion* w = completion_at(c, edt_ms(2025, 6, 6, 15, 45));
    CHECK(w != nullptr);
    if (w) { CHECK(w->subs == 130); CHECK_EQ_MS(w->bucket_ts, edt_ms(2025, 6, 2, 9, 30)); }
    // Never on an interior session close, never on Monday's first bar.
    for (int d = 2; d <= 5; ++d) CHECK(!has_completion_at(c, edt_ms(2025, 6, d, 15, 45)));
    CHECK(!has_completion_at(c, edt_ms(2025, 6, 9, 9, 30)));
    CHECK(c.size() == 1);
    // The new week is a fresh bucket.
    CHECK_EQ_MS(agg.current().timestamp, edt_ms(2025, 6, 9, 9, 30));
}

static void test_rth_month_ending_on_weekend_completes_last_friday() {
    std::printf("test_rth_month_ending_on_weekend_completes_last_friday\n");
    TimeframeAggregator agg("M", "15", NY, RTH);
    std::vector<int64_t> ts;
    for (int d = 25; d <= 29; ++d) rth_day(ts, 2025, 8, d);   // Mon 08-25 .. Fri 08-29
    rth_day(ts, 2025, 9, 2);                                   // Tue 09-02 (Labor Day gap)
    auto c = drive(agg, ts);
    const Completion* m = completion_at(c, edt_ms(2025, 8, 29, 15, 45));
    CHECK(m != nullptr);
    if (m) { CHECK(m->subs == 130); CHECK_EQ_MS(m->bucket_ts, edt_ms(2025, 8, 25, 9, 30)); }
    CHECK(!has_completion_at(c, edt_ms(2025, 9, 2, 9, 30)));
    CHECK(c.size() == 1);
}

static void test_rth_month_ending_on_weekday_unchanged() {
    std::printf("test_rth_month_ending_on_weekday_unchanged\n");
    // October 2025 ends on a Friday: the pre-existing eager rule already
    // completed it at 15:45; the new rule must not double-complete.
    TimeframeAggregator agg("M", "15", NY, RTH);
    std::vector<int64_t> ts;
    rth_day(ts, 2025, 10, 30);
    rth_day(ts, 2025, 10, 31);
    rth_day(ts, 2025, 11, 3);
    auto c = drive(agg, ts);
    CHECK(has_completion_at(c, edt_ms(2025, 10, 31, 15, 45)));
    CHECK(c.size() == 1);
}

static void test_daily_close_without_successor() {
    // 04Z = midnight EDT, 05Z and 06Z are both 01:00. Only 06Z + 1h
    // reaches 02:00 EST (07Z). End each feed with no successor known.
    for (int end : {5, 6}) {
        TimeframeAggregator agg("D", "60", NY, "0000-0200:1234567");
        AggregatedBar last{};
        for (int h = 4; h <= end; ++h)
            last = agg.feed(bar_at(utc_ms(2025, 11, 2, h)));
        CHECK(last.is_complete == (end == 6));
        CHECK(last.sub_bar_count == end - 4 + 1);
    }

    struct Live final : NativeStrategyHost {
        std::vector<Bar> days;
        void on_native_timeframe_bar(const Bar& bar, const NativeTimeframeBarContext&) override {
            days.push_back(bar);
        }
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    } live;
    NativeRunSpec spec;
    spec.identity = {"daily-fall-back", 1};
    spec.input_tf = spec.script_tf = "30";
    spec.tickerid = "TEST:FOLD";
    spec.timezone = NY;
    spec.session = "0000-0200:1234567";
    spec.initial_capital = 10000;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 0.01;
    spec.subscriptions.emplace_back().tf = "D";
    // Warm up through Saturday's 02:00 EDT (06Z); all six Sunday bars are live.
    const Bar warmup[]{bar_at(utc_ms(2025, 11, 1, 5)), bar_at(utc_ms(2025, 11, 1, 5, 30))};
    if (live.configure_native(spec).status != NativeSetupStatus::Applied
        || !live.stream_begin(warmup, 2, "30", "30") || live.days.size() != 1) {
        std::printf("NOT COMPARED: expected 1 warmup day, got %zu, '%s'\n",
                    live.days.size(), live.last_error().c_str());
        ++tests_failed;
        return;
    }
    // 04:00Z + 6 half hours = 07:00Z. The first 01:30 (05:30Z)
    // closes at 01:00 EST; only the second (06:30Z) reaches 02:00.
    for (int i = 0; i < 6; ++i) {
        if (!live.stream_push_bar(bar_at(utc_ms(2025, 11, 2, 4) + i * 2 * k15m))) {
            std::printf("NOT COMPARED: expected 6 live bars, got %d, '%s'\n", i, live.last_error().c_str());
            ++tests_failed;
            return;
        }
        CHECK(live.days.size() == (i == 5 ? 2u : 1u));
    }
    CHECK(live.days.back().volume == 6);
    CHECK(live.stream_end(false));
}

static void test_rth_daily_rule_unchanged() {
    std::printf("test_rth_daily_rule_unchanged\n");
    TimeframeAggregator agg("D", "15", NY, RTH);
    std::vector<int64_t> ts;
    rth_day(ts, 2025, 6, 5);
    rth_day(ts, 2025, 6, 6);
    rth_day(ts, 2025, 6, 9);
    auto c = drive(agg, ts);
    // The pre-existing eager DAY rule completes every session on its 15:45
    // last bar — all three fed days finalize.
    CHECK(c.size() == 3);
    CHECK(has_completion_at(c, edt_ms(2025, 6, 5, 15, 45)));
    CHECK(has_completion_at(c, edt_ms(2025, 6, 6, 15, 45)));
    CHECK(has_completion_at(c, edt_ms(2025, 6, 9, 15, 45)));
}

static void test_native_day_closes_before_overnight_roll() {
    // Thursday 17:00 to Friday 16:00 Chicago time. No successor at the 17:00 roll.
    const auto open = utc_ms(2025, 8, 14, 22);
    const auto last = utc_ms(2025, 8, 15, 20, 45);
    TimeframeAggregator agg("D", "15", "America/Chicago", "1700-1600");
    agg.set_native_periods({open}, {last}, CalendarPeriod::DAY);
    CHECK(agg.has_native_periods());
    const auto c = drive(agg, {open, last - k15m, last});
    CHECK(c.size() == 1);
    CHECK(has_completion_at(c, last));
}

static void test_native_continuous_day_closes_before_next_stamp() {
    // No Saturday stamp: the chart partition still holds Friday at midnight.
    const std::vector<int64_t> stamps{utc_ms(2025, 8, 15), utc_ms(2025, 8, 17)};
    const auto last = utc_ms(2025, 8, 15, 23, 45);
    const Bar bars[] = {bar_at(last - k15m), bar_at(last)};
    NativeDayPartition days;
    CHECK(build_native_day_partition(days, "UTC", "24x7", stamps, bars, 2));
    NativeDayPartitionScope scope(&days);
    TimeframeAggregator agg("D", "15", "UTC", "24x7");
    agg.set_native_periods(stamps, {last, stamps.back()}, CalendarPeriod::DAY);
    CHECK(!agg.feed(bars[0]).is_complete);
    CHECK(agg.feed(bars[1]).is_complete);
}

// ─── C: forex W / M ───────────────────────────────────────────────────────────

static void test_fx_week_completes_friday_1645() {
    std::printf("test_fx_week_completes_friday_1645\n");
    TimeframeAggregator agg("W", "15", NY, FX);
    std::vector<int64_t> ts;
    for (int d = 1; d <= 5; ++d) fx_session(ts, 2025, 6, d);  // Sun 06-01 17:00 .. Fri 06-06 16:45
    fx_session(ts, 2025, 6, 8);                                // Sun 06-08 17:00 ..
    auto c = drive(agg, ts);
    const Completion* w = completion_at(c, edt_ms(2025, 6, 6, 16, 45));
    CHECK(w != nullptr);
    if (w) { CHECK(w->subs == 480); CHECK_EQ_MS(w->bucket_ts, edt_ms(2025, 6, 1, 17, 0)); }
    // Not on an interior session close (Thu 16:45), not on Sunday 17:00.
    CHECK(!has_completion_at(c, edt_ms(2025, 6, 5, 16, 45)));
    CHECK(!has_completion_at(c, edt_ms(2025, 6, 8, 17, 0)));
    CHECK(c.size() == 1);
    CHECK_EQ_MS(agg.current().timestamp, edt_ms(2025, 6, 8, 17, 0));
}

static void test_fx_month_ending_on_weekend_completes_friday_1645() {
    std::printf("test_fx_month_ending_on_weekend_completes_friday_1645\n");
    // May 2025 ends on Saturday: the last traded session-day opens Thu 05-29
    // 17:00 and closes Fri 05-30 17:00 ET.
    TimeframeAggregator agg("M", "15", NY, FX);
    std::vector<int64_t> ts;
    for (int d = 25; d <= 29; ++d) fx_session(ts, 2025, 5, d);
    fx_session(ts, 2025, 6, 1);   // Sun 06-01 17:00: June
    auto c = drive(agg, ts);
    const Completion* m = completion_at(c, edt_ms(2025, 5, 30, 16, 45));
    CHECK(m != nullptr);
    if (m) CHECK_EQ_MS(m->bucket_ts, edt_ms(2025, 5, 25, 17, 0));
    CHECK(!has_completion_at(c, edt_ms(2025, 6, 1, 17, 0)));
    CHECK(c.size() == 1);
}

static void test_fx_month_ending_on_weekday_unchanged() {
    std::printf("test_fx_month_ending_on_weekday_unchanged\n");
    // April 2025 ends on Wednesday: the session opening Tue 04-29 17:00 is
    // the 30th's trading date; the next bar (Wed 17:00) is May. The
    // next-bar crossing already completed it at Wed 16:45 — no double.
    TimeframeAggregator agg("M", "15", NY, FX);
    std::vector<int64_t> ts;
    fx_session(ts, 2025, 4, 28);
    fx_session(ts, 2025, 4, 29);
    fx_session(ts, 2025, 4, 30);
    auto c = drive(agg, ts);
    CHECK(has_completion_at(c, edt_ms(2025, 4, 30, 16, 45)));
    CHECK(c.size() == 1);
}

static void test_fx_daily_unchanged() {
    std::printf("test_fx_daily_unchanged\n");
    TimeframeAggregator agg("D", "15", NY, FX);
    std::vector<int64_t> ts;
    fx_session(ts, 2025, 6, 4);
    fx_session(ts, 2025, 6, 5);
    fx_session(ts, 2025, 6, 8);
    auto c = drive(agg, ts);
    // Every forex session finalizes on its 16:45 last bar (existing DAY rule).
    CHECK(c.size() == 3);
    CHECK(has_completion_at(c, edt_ms(2025, 6, 5, 16, 45)));
    CHECK(has_completion_at(c, edt_ms(2025, 6, 6, 16, 45)));
    CHECK(has_completion_at(c, edt_ms(2025, 6, 9, 16, 45)));  // Sun-open session closes Mon 16:45
}

static void test_fx_240_unchanged() {
    std::printf("test_fx_240_unchanged\n");
    // Forex 4h buckets are anchored 17:00 ET and always hold 16 sub-bars;
    // the session-close rule fires on the same bar as the count rule.
    TimeframeAggregator agg("240", "15", NY, FX);
    std::vector<int64_t> ts;
    fx_session(ts, 2025, 6, 5);
    fx_session(ts, 2025, 6, 8);
    auto c = drive(agg, ts);
    CHECK(c.size() == 12);
    for (const auto& x : c) CHECK(x.subs == 16);
    CHECK(has_completion_at(c, edt_ms(2025, 6, 6, 16, 45)));
    CHECK(!has_completion_at(c, edt_ms(2025, 6, 8, 17, 0)));
}

// ─── 24x7 identity ────────────────────────────────────────────────────────────

static void test_24x7_identity() {
    std::printf("test_24x7_identity\n");
    // UTC 15m grid Fri 2025-06-06 00:00 .. Mon 2025-06-09 04:00, with the
    // 23:45 bar of Friday missing so the 20:00-00:00 '240' bucket never
    // reaches its count.
    std::vector<int64_t> ts;
    for (int64_t t = utc_ms(2025, 6, 6); t < utc_ms(2025, 6, 9, 4, 0); t += k15m) {
        if (t == utc_ms(2025, 6, 6, 23, 45)) continue;
        ts.push_back(t);
    }
    const std::string forms[3][2] = {{"UTC", ""}, {"UTC", "24x7"}, {"", ""}};
    for (const auto& f : forms) {
        TimeframeAggregator w(std::string("W"), std::string("15"), f[0], f[1]);
        auto cw = drive(w, ts);
        // Projection rule: Sun 23:45 + 15m crosses into Monday.
        CHECK(cw.size() == 1);
        CHECK(has_completion_at(cw, utc_ms(2025, 6, 8, 23, 45)));
        CHECK(!has_completion_at(cw, utc_ms(2025, 6, 6, 23, 30)));

        TimeframeAggregator r(std::string("240"), std::string("15"), f[0], f[1]);
        auto cr = drive(r, ts);
        // The short bucket completes lazily on the next bucket's first bar.
        const Completion* lazy = completion_at(cr, utc_ms(2025, 6, 7, 0, 0));
        CHECK(lazy != nullptr);
        if (lazy) { CHECK(lazy->subs == 15); CHECK_EQ_MS(lazy->bucket_ts, utc_ms(2025, 6, 6, 20, 0)); }
        CHECK(!has_completion_at(cr, utc_ms(2025, 6, 6, 23, 30)));
    }
    // tz-less constructor: same completions as the UTC forms.
    TimeframeAggregator w0("W", "15");
    auto c0 = drive(w0, ts);
    CHECK(c0.size() == 1 && has_completion_at(c0, utc_ms(2025, 6, 8, 23, 45)));
    TimeframeAggregator r0("240", "15");
    auto cr0 = drive(r0, ts);
    CHECK(has_completion_at(cr0, utc_ms(2025, 6, 7, 0, 0)));
    CHECK(!has_completion_at(cr0, utc_ms(2025, 6, 6, 23, 30)));
}

int main() {
    test_last_traded_close_helper();
    test_nifty_60_singleton_session_final_completes_immediately();
    test_nifty_60_ordinary_full_hour_unchanged();
    test_us_eq_a_60_two_child_session_final_unchanged();
    test_24x7_singleton_boundary_remains_lazy();
    test_rth_240_completes_at_1545();
    test_rth_60_and_45_complete_at_1545();
    test_the_hours_end_the_bar_they_cut();
    test_the_hours_cut_no_bar_on_the_grid_of_a_chart();
    test_rth_week_completes_friday_1545();
    test_rth_month_ending_on_weekend_completes_last_friday();
    test_rth_month_ending_on_weekday_unchanged();
    test_daily_close_without_successor();
    test_rth_daily_rule_unchanged();
    test_native_day_closes_before_overnight_roll();
    test_native_continuous_day_closes_before_next_stamp();
    test_fx_week_completes_friday_1645();
    test_fx_month_ending_on_weekend_completes_friday_1645();
    test_fx_month_ending_on_weekday_unchanged();
    test_fx_daily_unchanged();
    test_fx_240_unchanged();
    test_24x7_identity();
    std::printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}
