#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/na.hpp>
#include <pineforge/ta.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
using namespace pineforge;
using Millis = std::int64_t;
constexpr Millis minute = 60'000, day = 1440 * minute;
constexpr Millis monday = 17903 * day;  // Monday, January 7, 2019, UTC
constexpr char session[] = "1500-0500,0845-1345:23456";
constexpr int last_day = 75;
constexpr int chart_width = 15;
enum Site { H, D, W, M, site_count };
constexpr const char* frames[] = {"240", "D", "W", "M"};
const double absent = na<double>();
int failures = 0;

// TradingView side of these rows (#1380, #1390), by class:
// - Daily, weekly and monthly first bucket: TradingView emits no requested
//   daily, weekly or monthly bar whose period began before the chart's first
//   bar; the first one is the first whole period after it. Measured on
//   TradingView with owned scripts (2026-12-07), on a 15-minute futures chart
//   with a night and a day leg whose first bar is a day leg.
// - Four-hour first cell: four-hour requests keep main's first-cell
//   behaviour. No dated measurement of it is written here: rows marked
//   "four-hour first cell as on main" assert main's behaviour, kept and not
//   measured on TradingView.
// - One-window daily first day: a D request on a one-window session keeps its
//   partial first day. That is the "no other" side of the rule measured on
//   TradingView with owned scripts (2026-12-04, 12-05), written above the
//   single-feed cut in src/source/pine_security_eval.cpp: a W/M, or a D or
//   coarser request on a two-leg session, holds no bucket open at the chart's
//   first bar; no other. Rows marked "one-window daily first day" are
//   instances.
// - Warm-up: rows marked "warm-up" are instances of the requested ta.ema
//   warm-up measured on TradingView with owned scripts (2026-12-07): na until
//   the length-th requested close, then their mean (see
//   test_finer_request_ema_series_origin). ta.atr and ta.rsi keep their own
//   warm-up; their rows move only with the first bucket.
// - Rows marked "no TradingView side" pin engine-only plumbing: feed layouts,
//   the two-leg grid anchoring of session_grid_policy, official-close bounds
//   and equality between inputs.

// Trading day zero is Tuesday. Every Monday's night leg trades on Friday
// night; it and Monday morning are one daily candle. There are no holidays.
Millis date(int n) {
    const int weekday = ((n + 1) % 5 + 5) % 5;
    return monday + (7 * ((n + 1 - weekday) / 5) + weekday) * day;
}
Millis night(int n) { return date(n - 1) + 900 * minute; }
Millis morning(int n) { return date(n) + 525 * minute; }
Bar candle(Millis t, double price, double volume) {
    return Bar{price, price + 1, price - 1, price, volume, t};
}

struct Feeds {
    std::vector<Bar> chart, finer, daily;
};

Feeds make_feeds(Millis start, bool history) {
    Feeds f;
    for (int n = -400; n <= last_day; ++n) {
        const double price = n < 0 ? 9000 : 100 + n;
        if (history || night(n) >= start)
            f.daily.push_back(candle(night(n), price, 1140));
        // The finer feed has earlier prints, but none in the partial first
        // month. Evidence of a print near the cut must not decide the cut.
        for (const auto open : {night(n), morning(n)}) {
            const int length = open == night(n) ? 840 : 300;
            for (int offset = 0; offset < length; offset += chart_width) {
                const auto t = open + offset * minute;
                if (t >= start) f.chart.push_back(candle(t, price, chart_width));
                if (t >= start || (history && n == -400)) {
                    for (int j = 0; j < chart_width; j += 5)
                        f.finer.push_back(candle(t + j * minute, price, 5));
                }
            }
        }
    }
    return f;
}

struct Value {
    double index = absent, time = absent, close = absent, ema = absent, atr = absent, rsi = absent;
};
using Values = std::array<Value, site_count>;
struct Reading { Millis time; Values sites; };
struct Indicators { ta::EMA ema{50}; ta::ATR atr{14}; ta::RSI rsi{14}; };

class Requests : public source::PineStrategyHost {
public:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int id = 0; id < site_count; ++id)
            register_security_eval(id, frames[id], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        auto& ta = indicators[id];
        values[id] = {static_cast<double>(pineforge::ta::bar_context().bar_index),
                      static_cast<double>(bar.timestamp), bar.close, ta.ema.compute(bar.close),
                      ta.atr.compute(bar.high, bar.low, bar.close), ta.rsi.compute(bar.close)};
    }
    void on_source_bar(const Bar& bar) override { reads.push_back({bar.timestamp, values}); }
    std::vector<Reading> reads;
private:
    Values values{};
    std::array<Indicators, site_count> indicators{};
};

bool run(const char* row, Requests& h, const Feeds& f, bool finer, bool daily,
         const char* windows = session, const char* chart_tf = "15") {
    h.set_syminfo_timezone("UTC");
    h.set_syminfo_session(windows);
    h.set_syminfo_type("futures");
    if (f.chart.empty() || (finer && f.finer.empty()) || (daily && f.daily.empty())) {
        std::fprintf(stderr, "NOT COMPARED %s: chart/finer/daily counts %zu/%zu/%zu, "
                     "expected positive counts for each installed feed\n",
                     row, f.chart.size(), f.finer.size(), f.daily.size());
    } else if ((finer && !h.set_aux_security_feed(f.finer.data(), static_cast<int>(f.finer.size()), "5"))
        || (daily && !h.set_native_security_feed("D", f.daily.data(), static_cast<int>(f.daily.size())))) {
        std::fprintf(stderr, "NOT COMPARED %s: expected accepted feeds, got %s\n", row, h.last_error().c_str());
    } else {
        h.run(f.chart.data(), static_cast<int>(f.chart.size()), chart_tf, chart_tf);
        if (h.last_error().empty() && h.reads.size() == f.chart.size()) {
            for (std::size_t k = 0; k < f.chart.size(); ++k) {
                if (h.reads[k].time == f.chart[k].timestamp) continue;
                std::fprintf(stderr, "NOT COMPARED %s: chart bar %zu, time %lld, expected %lld\n",
                             row, k, static_cast<long long>(h.reads[k].time),
                             static_cast<long long>(f.chart[k].timestamp));
                ++failures;
                return false;
            }
            return true;
        }
        std::fprintf(stderr, "NOT COMPARED %s: chart reads %zu, expected %zu; error '%s', expected none\n",
                     row, h.reads.size(), f.chart.size(), h.last_error().c_str());
    }
    ++failures;
    return false;
}

bool equal(double a, double b) { return a == b || (is_na(a) && is_na(b)); }
bool expect(const char* row, std::size_t k, double got, double want) {
    if (equal(got, want)) return true;
    std::fprintf(stderr, "FAIL %s: chart bar %zu, got %.17g, expected %.17g\n", row, k, got, want);
    ++failures;
    return false;
}

// A lookahead-off site holds na on every preceding chart bar; on its
// completion bar it publishes the value and the actual requested slot.
void first(const char* row, const Requests& h, Site id, double Value::*field,
           std::size_t k, double want, int index) {
    if (h.reads.size() <= k) {
        std::fprintf(stderr, "NOT COMPARED %s: chart reads %zu, need at least %zu\n",
                     row, h.reads.size(), k + 1);
        ++failures;
        return;
    }
    for (std::size_t i = 0; i < k; ++i)
        if (!expect(row, i, h.reads[i].sites[id].*field, absent)) return;
    expect(row, k, h.reads[k].sites[id].*field, want);
    expect(row, k, h.reads[k].sites[id].index, index);
}

void partial_start() {
    const Feeds f = make_feeds(morning(0) + 15 * minute, true);
    Requests split, single, native_only;
    if (!run("split", split, f, true, true) || !run("single", single, f, false, false)) return;

    // Tuesday has 19 chart bars left. Each whole day has 56 night + 20
    // morning bars. Wednesday is requested D bar 0; day n closes at 100+n.
    const auto end_day = [](int n) -> std::size_t { return 18 + 76 * n; };
    // 1. Exactly 3818 chart bars read na; (101 + ... + 150) / 50 = 125.5.
    // Warm-up, on the daily first bucket.
    first("daily EMA with 400 earlier days", split, D, &Value::ema, end_day(50), 125.5, 49);
    expect("daily EMA held after completion", end_day(50) + 1,
           split.reads[end_day(50) + 1].sites[D].ema, 125.5);
    // 2. Main keeps the partial 08:45 cell. Two 240 cells complete on
    // Tuesday (08:45-12:45 and 12:45-13:45), then six per day.
    // The fiftieth close is at end_day(8):
    // (2*100 + 6*(101+...+108))/50 = 104.32.
    // Warm-up; four-hour first cell as on main (main's behaviour, not measured on TradingView).
    first("four-hour EMA", split, H, &Value::ema, end_day(8), 104.32, 49);
    // The same first 50 daily closes with just the daily feed installed.
    // Warm-up, on the daily first bucket.
    if (run("native daily only", native_only, f, false, true))
        first("native daily EMA", native_only, D, &Value::ema, end_day(50), 125.5, 49);
    // A daily file starting at the chart's first print cannot redate the
    // missing night leg. The finer feed still has pre-chart history. The
    // first full daily, weekly and monthly closes are still 101, 108, 137.
    // Each timeframe's first bucket; the clipped stamp has no TradingView side.
    Feeds clipped = f;
    clipped.daily.erase(clipped.daily.begin(), clipped.daily.begin() + 400);
    clipped.daily.front().timestamp = clipped.chart.front().timestamp;
    Requests clipped_daily;
    if (run("truncated daily partition", clipped_daily, clipped, true, true)) {
        // The clipped daily stamp leaves main's four-hour first cell in place.
        // Warm-up; four-hour first cell as on main (main's behaviour, not measured on
        // TradingView); the grid has no TradingView side.
        first("truncated four-hour EMA", clipped_daily, H, &Value::ema, end_day(8), 104.32, 49);
        first("truncated first day", clipped_daily, D, &Value::close, end_day(1), 101, 0);
        first("truncated first week", clipped_daily, W, &Value::close, end_day(8), 108, 0);
        first("truncated first month", clipped_daily, M, &Value::close, end_day(37), 137, 0);
    }

    // 5 and 8, daily: the partial Tuesday and its overnight open are absent.
    // The 14th whole day has TR 2 throughout; 14 positive changes give RSI 100
    // one day later. The 50th close above supplies EMA at index 49.
    // The daily first bucket.
    first("first daily close", split, D, &Value::close, end_day(1), 101, 0);
    first("first daily index", split, D, &Value::index, end_day(1), 0, 0);
    expect("first daily open", end_day(1), split.reads[end_day(1)].sites[D].time, night(1));
    first("daily ATR", split, D, &Value::atr, end_day(14), 2, 13);
    first("daily RSI", split, D, &Value::rsi, end_day(15), 100, 14);
    // 5 and 8, weekly: the first Friday is day 3, still in the partial week.
    // The next Friday (day 8) closes the first full Monday-Friday week.
    // The weekly first bucket.
    first("first weekly close", split, W, &Value::close, end_day(8), 108, 0);
    first("first weekly index", split, W, &Value::index, end_day(8), 0, 0);
    expect("first weekly open", end_day(8), split.reads[end_day(8)].sites[W].time, night(4));
    // 8, monthly: January is partial. February has 20 weekdays, day 18
    // through day 37 inclusive. Its final close is 137, in requested slot 0.
    // The monthly first bucket.
    first("first monthly close", split, M, &Value::close, end_day(37), 137, 0);
    first("first monthly index", split, M, &Value::index, end_day(37), 0, 0);
    expect("first monthly open", end_day(37), split.reads[end_day(37)].sites[M].time, night(18));
    // 8, weekly ATR: (Friday+1) - (Monday-1) = 6, also the true range
    // across consecutive weeks. Friday number 14 is day 8 + 13*5 = 73.
    // The weekly first bucket.
    first("weekly ATR", split, W, &Value::atr, end_day(73), 6, 13);

    // expectation corrected: matching first four-hour slots -> a cut on the chart-only path,
    // because its first four-hour label precedes the first chart bar.
    // Basis: measured on TradingView 2026-12-08 (cut before the chart start).
    // D, W and M still compare the providers at every chart close.
    first("chart-only four-hour close after the cut", single, H, &Value::close, end_day(0), 100, 0);
    for (int id = D; id < site_count; ++id) {
        for (auto field : {&Value::index, &Value::time, &Value::close,
                           &Value::ema, &Value::atr, &Value::rsi}) {
            for (std::size_t k = 0; k < split.reads.size(); ++k)
                if (!expect(frames[id], k, split.reads[k].sites[id].*field,
                            single.reads[k].sites[id].*field)) break;
        }
    }

    // Day first, with the weekday mask: main's 09:00 grid counts 100 twice.
    // Two closes of 100 and six each of 101..108 give
    // (2*100 + 6*(101+...+108))/50 = 104.32 at index 49 on read end_day(8).
    // Warm-up; four-hour first cell as on main (main's behaviour, not measured on TradingView).
    {
        Requests day_first;
        const char* row = "day-first masked four-hour EMA";
        if (run(row, day_first, clipped, true, true, "0845-1345,1500-0500:23456"))
            first(row, day_first, H, &Value::ema, end_day(8), 104.32, 49);
    }

    // Night first, without a mask: main's 09:00 grid adds a second day-zero
    // close. At end_day(8) there are 2+8*6 closes:
    // (2*100 + 6*(101+...+108))/50 = 104.32 at index 49.
    // Warm-up; four-hour first cell as on main (main's behaviour, not measured on TradingView).
    {
        Requests unmasked;
        const char* row = "night-first unmasked four-hour EMA";
        if (run(row, unmasked, clipped, true, true, "1500-0500,0845-1345"))
            first(row, unmasked, H, &Value::ema, end_day(8), 104.32, 49);
    }
}

void aligned_start() {
    // 3. Both request feeds start at the chart's first night open. The
    // first 50 complete daily closes are 100..149; 50*76-1 chart bars read
    // na and the fiftieth final bar reads their mean, 124.5.
    // Warm-up; no partial bucket here.
    const Feeds f = make_feeds(night(0), false);
    Requests h;
    if (run("feeds start with chart", h, f, true, true))
        first("daily EMA at shared start", h, D, &Value::ema, 50 * 76 - 1, 124.5, 49);

    // 8, control: Friday's night open starts Monday's trading day and the
    // whole week. Its fifth day closes at 108 on chart bar 5*76-1.
    // A whole first week is the first one emitted. Not measured on TradingView: the weekly
    // first-bucket measurement's chart starts on a day leg and this run starts on a night leg.
    const Feeds week = make_feeds(night(4), true);
    Requests on_open;
    if (run("week starts with chart", on_open, week, true, true))
        first("whole first week", on_open, W, &Value::index, 5 * 76 - 1, 0, 0);
}

void controls() {
    // 4. The chart starts a whole trading day before the finer feed. There
    // are no five-minute inputs on day zero, so day zero's chart bars fill its
    // daily candle: the daily closes are 100 (day zero), 101, 102, ...
    // No TradingView side for the late feed layout; the EMA row is warm-up.
    Feeds later = make_feeds(night(0), false);
    later.finer.erase(later.finer.begin(), later.finer.begin() + 76 * 3);
    Requests h;
    if (run("later finer feed", h, later, true, false)) {
        // expectation corrected: first daily close 101 at chart bar 2 * 76 - 1 -> 100 (index 0)
        // by chart bar 76, because the chart bars before a late feed fill a coarser request's
        // bucket whatever the feed's timeframe. Chart bar 75 is not read: whether day zero
        // completes on its own last chart bar or on day one's first belongs to the completion
        // rule, not to this row.
        for (std::size_t k = 0; k < 75; ++k)
            if (!expect("late first daily close", k, h.reads[k].sites[D].close, absent)) break;
        expect("late first daily close", 76, h.reads[76].sites[D].close, 100);
        expect("late first daily close", 76, h.reads[76].sites[D].index, 0);
        // Days 0..49 close at 100..149.
        // expectation corrected: 101 at index 0 -> 125.5 at index 49, because a fixed-timeframe requested ta.ema warms up from its first requested bar (#1380).
        // expectation corrected: 125.5 at chart bar 51 * 76 - 1 -> 124.5 at chart bar
        // 50 * 76 - 1, because day zero's chart bars now make the first requested daily bar.
        first("late first daily EMA", h, D, &Value::ema, 50 * 76 - 1, 124.5, 49);
        expect("late day-two daily close", 3 * 76 - 1, h.reads[3 * 76 - 1].sites[D].close, 102);
    }

    // 7. The chart starts inside its first day. The separate feed keeps that
    // day under its own rules; the chart-only request starts with the next.
    Feeds one;
    one.finer.push_back(candle(monday - 7 * day, 9000, 5));
    for (int d = 0; d < 2; ++d) {
        for (int i = d == 0 ? 1 : 0; i < 4; ++i) {
            const auto t = monday + d * day + (540 + 15 * i) * minute;
            const double price = 9 + 4 * d + i;
            one.chart.push_back(candle(t, price, 15));
            for (int j = 0; j < 15; j += 5) one.finer.push_back(candle(t + j * minute, price, 5));
        }
    }
    for (bool split : {false, true}) {
        Requests kept;
        // expectation corrected: (2, 12) -> (6, 16) for chart-only, because its day is cut.
        // Basis: measured on TradingView 2026-12-08 (cut before the chart start).
        if (run("one-window daily", kept, one, split, false, "0900-1000"))
            first("one-window daily first close", kept, D, &Value::close,
                  split ? 2 : 6, split ? 12 : 16, 0);
    }
    // An official bar stamped before 09:15 cannot supply its 9000 close
    // to the kept bucket. The following day's stamp is in range and its
    // official close of 42, distinct from the chart close of 16, must win.
    // The kept partial day: one-window daily first day (cited in the header). The
    // official-close bounds have no TradingView side.
    one.daily = {candle(monday + 540 * minute, 9000, 60),
                 candle(monday + day + 540 * minute, 42, 60)};
    Requests official;
    if (run("bounded native prices", official, one, true, true, "0900-1000")) {
        first("partial daily has only chart prices", official, D, &Value::close, 2, 12, 0);
        expect("next full daily has official close", 6, official.reads[6].sites[D].close, 42);
    }
}

void one_leg_grids() {
    constexpr char window[] = "0845-1345";
    constexpr int days = 26;
    Feeds one;
    one.finer.push_back(candle(morning(-1), 9000, 5));
    for (int d = 0; d < days; ++d) {
        for (int q = d == 0 ? 1 : 0; q < 20; ++q) {
            const auto t = morning(d) + q * chart_width * minute;
            const double price = 100 + d + q;
            one.chart.push_back(candle(t, price, chart_width));
            for (int j = 0; j < chart_width; j += 5)
                one.finer.push_back(candle(t + j * minute, price, 5));
        }
    }
    Feeds clipped = one;
    for (int d = 0; d < days; ++d) {
        const int start_q = d == 0 ? 1 : 0;
        auto daily = candle(morning(d), 119 + d, (20 - start_q) * chart_width);
        daily.open = 100 + d + start_q;
        daily.low = daily.open - 1;
        clipped.daily.push_back(daily);
    }
    clipped.daily.front().timestamp = clipped.chart.front().timestamp;

    struct PartitionRequests : Requests {
        const std::vector<Millis>& day_stamps = chart_day_partition_.stamps;
    };

    // This window has no per-leg grid. Its clipped daily stamp stays at
    // 09:00: the 12:45 candle closes the first four hours at 116 (read 15).
    // Day zero ends at 119. Days 1..24 close at 115+d and 119+d, so slot 49
    // reads (25*234 + 2*(1+...+24) + 1)/50 = 129.02 on read 18+24*20 = 498.
    // The four-hour rows: four-hour first cell as on main (main's behaviour, not measured on
    // TradingView); the EMA row is also warm-up. The daily row: one-window daily first day.
    // The stamp has no TradingView side.
    PartitionRequests shifted;
    if (run("one-leg clipped daily feed", shifted, clipped, true, true, window)) {
        expect("one-leg daily stamp count", 0, shifted.day_stamps.size(), days);
        first("one-leg clipped four-hour close", shifted, H, &Value::close, 15, 116, 0);
        first("one-leg clipped daily open", shifted, D, &Value::time, 18, morning(0) + 15 * minute, 0);
        first("one-leg clipped four-hour EMA", shifted, H, &Value::ema, 498, 6451.0 / 50, 49);
    }

    // Guard: the first-stamp change cannot make this row fail at either head.
    // With no daily feed a one-leg chart keeps its nominal calendar. The first
    // four hours end at 12:45 (read 14, close 115); the day ends at 13:45
    // (read 18, close 119). Two closes per day give (25*234+2*300)/50 = 129
    // at index 49 on read 498, with no extra unit from a shifted first close.
    // The stamp count has no TradingView side. The daily rows: one-window daily first day.
    // The four-hour rows: four-hour first cell as on main (main's behaviour, not measured on
    // TradingView); the EMA row is also warm-up.
    PartitionRequests nominal;
    if (run("one-leg nominal calendar", nominal, one, true, false, window)) {
        expect("one-leg nominal stamp count", 0, nominal.day_stamps.size(), 0);
        first("one-leg nominal four-hour close", nominal, H, &Value::close, 14, 115, 0);
        first("one-leg nominal daily open", nominal, D, &Value::time, 18, morning(0), 0);
        first("one-leg nominal daily close", nominal, D, &Value::close, 18, 119, 0);
        first("one-leg nominal four-hour EMA", nominal, H, &Value::ema, 498, 129, 49);
    }
}
// The first requested close of a site seeds its ta.ema with that close: the
// EMA reads the close itself, at requested slot 0. The value check compares the
// EMA with the engine's own requested close: it tells a first-value seed from a
// warm-up (na), and pins no price of its own.
// A row that reads at a later requested slot passes it as `slot`.
void seeded(const char* row, const Requests& h, Site id, double slot = 0) {
    for (std::size_t k = 0; k < h.reads.size(); ++k) {
        const Value& v = h.reads[k].sites[id];
        if (is_na(v.close)) continue;
        expect(row, k, v.ema, v.close);
        expect(row, k, v.index, slot);
        return;
    }
    std::fprintf(stderr, "NOT COMPARED %s: no requested close in %zu chart reads\n",
                 row, h.reads.size());
    ++failures;
}

// A daily chart: one candle per trading day from day zero, stamped at its
// night open, with day n's close 100 + n. The chart-start rules were measured
// on intraday charts only; a daily chart keeps the earlier rules.
// Not measured on TradingView: a daily chart keeps the behaviour it had before them.
void daily_chart() {
    const auto daily_chart_feeds = [](bool history) {
        Feeds f = make_feeds(night(0), history);
        f.chart.clear();
        f.daily.clear();
        for (int n = 0; n <= last_day; ++n) f.chart.push_back(candle(night(n), 100 + n, 1140));
        return f;
    };
    // The five-minute feed also holds day -400's prints, before the chart.
    // A four-hour request is finer than the chart and takes the auxiliary
    // route; its ta.ema seeds from its first requested close.
    // No TradingView side: a daily chart keeps the earlier warm-up; engine-only.
    // The first chart read lands at requested slot 5 here, as on main's engine.
    Requests finer;
    if (run("daily chart finer request", finer, daily_chart_feeds(true), true, false,
            session, "D"))
        seeded("daily chart four-hour EMA seed", finer, H, 5);
    // The five-minute feed starts with the chart. A weekly request is the
    // chart's daily bars aggregated (the native route); its ta.ema seeds from
    // its first requested close.
    Requests weekly;
    if (run("daily chart weekly request", weekly, daily_chart_feeds(false), true, false,
            session, "D"))
        seeded("daily chart weekly EMA seed", weekly, W);
}
}  // namespace

int main() {
    partial_start();
    aligned_start();
    controls();
    one_leg_grids();
    daily_chart();
    return failures == 0 ? 0 : 1;
}
