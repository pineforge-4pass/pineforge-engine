// test_security_range_start_na_warmup — pins the opt-in HTF warmup flag.
//
// The engine run flag ``security_range_start_na_warmup`` (carried through the
// existing syminfo_metadata channel as an epoch-ms range start) makes every
// ``request.security`` series:
//   (a) start aggregation at the range start (drop pre-range input bars);
//   (b) na-warm its embedded ``ta.ema`` per TradingView's *built-in* semantics
//       — na until ``length`` HTF bars accumulate, then seed with the SMA of
//       those first ``length`` values, then recurse (NOT the engine's default
//       src-seed); and
//   (c) expose plain security expressions (here the completed HTF close) only
//       from the first COMPLETED HTF bar at/after the range start.
//
// This fixture drives one HTF ("60" aggregated from "15") request.security with
// an embedded ta.ema(close, 3) end-to-end through the engine and asserts the
// exact per-completed-bar sequence with the flag ON, then asserts the flag OFF
// run is byte-identical to the prior src-seed behavior (opt-in / no regression).
//
// It FAILS without the fix: without the flag machinery the ON run would drop
// nothing and src-seed the EMA, so both the trimmed-count and the na-warm-seed
// assertions below would fail.

#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>
#include <pineforge/na.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

using namespace pineforge;

static int failures = 0;

// Bit-exact: the seed/recursion reference values are chosen to be exact
// doubles, so any drift (or a wrong warmup shape) is a hard mismatch.
static bool exact_eq(double a, double b) {
    if (is_na(a) && is_na(b)) return true;
    if (is_na(a) || is_na(b)) return false;
    return a == b;
}

#define CHECK(cond, tag) do { \
    if (!(cond)) { \
        std::printf("FAIL: %s (line %d)\n", (tag), __LINE__); \
        ++failures; \
    } \
} while (0)

// One HTF request.security ("60" from "15"), lookahead_off, with an embedded
// ta.ema(close, 3). Records every completed HTF bar's plain close and embedded
// EMA value, in order.
class RangeStartWarmupHarness : public pineforge::source::PineStrategyHost {
public:
    ta::EMA sec_ema_{3};
    std::vector<double> htf_close_seq;
    std::vector<double> htf_ema_seq;

    RangeStartWarmupHarness() {
        register_security_eval(0, "60", "15", /*lookahead_on=*/false,
                               /*gaps_on=*/false);
    }

    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0 || !is_complete) {
            return;
        }
        htf_close_seq.push_back(bar.close);
        htf_ema_seq.push_back(sec_ema_.compute(bar.close));
    }

    void on_source_bar(const Bar&) override {}
};

// 8 hours of 15m bars (4 bars/hour). Hour k's four bars all carry close
// hour_close[k], so the aggregated hourly close is unambiguously hour_close[k].
// Hour 0 (ts 0..2.7e6) lies BEFORE the range start (3.6e6) and is dropped when
// the flag is on. Hour 7 never completes (no following bar), matching the
// aggregator's boundary-flush rule.
static std::vector<Bar> make_feed() {
    const double hour_close[8] = {999.0, 10.0, 20.0, 30.0, 40.0, 50.0, 60.0, 70.0};
    std::vector<Bar> bars;
    for (int h = 0; h < 8; ++h) {
        for (int q = 0; q < 4; ++q) {
            int64_t ts = static_cast<int64_t>(h) * 3600000
                       + static_cast<int64_t>(q) * 900000;
            double c = hour_close[h];
            bars.push_back(Bar{c, c, c, c, 100.0, ts});
        }
    }
    return bars;
}

// range start = start of hour 1 (drops hour 0).
static const double kRangeStartMs = 3600000.0;

void test_flag_on_na_warm_and_trim() {
    RangeStartWarmupHarness strat;
    strat.set_syminfo_metadata("security_range_start_na_warmup", kRangeStartMs);
    auto bars = make_feed();
    strat.run(bars.data(), static_cast<int>(bars.size()), "15", "15");

    // (a)+(c): hour 0 trimmed -> completed HTF bars are hours 1..7 (7 of them;
    // hour 7 is flushed as the final bucket at end-of-run). First completed
    // close is hour 1's (10), NOT hour 0's (999).
    const double exp_close[7] = {10.0, 20.0, 30.0, 40.0, 50.0, 60.0, 70.0};
    CHECK(strat.htf_close_seq.size() == 7,
          "flag-on: hour0 trimmed -> 7 completed HTF bars");
    for (std::size_t i = 0; i < strat.htf_close_seq.size() && i < 7; ++i) {
        CHECK(exact_eq(strat.htf_close_seq[i], exp_close[i]),
              "flag-on: completed HTF close sequence");
    }

    // (b): ta.ema(3) na-warm. na, na, then SMA(10,20,30)=20 at the 3rd HTF bar,
    // then EMA recursion with alpha = 2/(3+1) = 0.5:
    //   bar4: 0.5*40 + 0.5*20 = 30
    //   bar5: 0.5*50 + 0.5*30 = 40
    //   bar6: 0.5*60 + 0.5*40 = 50
    //   bar7: 0.5*70 + 0.5*50 = 60
    const double na_ = na<double>();
    const double exp_ema[7] = {na_, na_, 20.0, 30.0, 40.0, 50.0, 60.0};
    CHECK(strat.htf_ema_seq.size() == 7, "flag-on: 7 embedded-EMA values");
    for (std::size_t i = 0; i < strat.htf_ema_seq.size() && i < 7; ++i) {
        CHECK(exact_eq(strat.htf_ema_seq[i], exp_ema[i]),
              "flag-on: embedded ta.ema na-warm + SMA-first-length seed");
    }

    std::printf("test_flag_on_na_warm_and_trim: %s\n",
                failures ? "FAIL" : "ok");
}

void test_flag_off_byte_identical_srcseed() {
    int before = failures;
    RangeStartWarmupHarness strat;  // range-start flag NOT set; explicit opt-out of chart-only EMA default
    strat.set_syminfo_metadata("security_chart_only_range", 0.0);
    auto bars = make_feed();
    strat.run(bars.data(), static_cast<int>(bars.size()), "15", "15");

    // No trim: hour 0 (close 999) is a valid HTF bar -> hours 0..7 complete (8;
    // hour 7 flushed as the final bucket at end-of-run).
    const double exp_close[8] = {999.0, 10.0, 20.0, 30.0, 40.0, 50.0, 60.0, 70.0};
    CHECK(strat.htf_close_seq.size() == 8,
          "flag-off: hour0 NOT trimmed -> 8 completed HTF bars");
    for (std::size_t i = 0; i < strat.htf_close_seq.size() && i < 8; ++i) {
        CHECK(exact_eq(strat.htf_close_seq[i], exp_close[i]),
              "flag-off: completed HTF close sequence");
    }

    // Default src-seed EMA: never na; seeds at the first HTF close (999), then
    //   bar2: 0.5*10  + 0.5*999   = 504.5
    //   bar3: 0.5*20  + 0.5*504.5 = 262.25
    const double exp_ema[4] = {
        999.0, 504.5, 262.25,
        0.5 * 30.0 + 0.5 * 262.25,
    };
    CHECK(strat.htf_ema_seq.size() == 8, "flag-off: 8 embedded-EMA values");
    CHECK(!strat.htf_ema_seq.empty() && !is_na(strat.htf_ema_seq.front()),
          "flag-off: EMA non-na from the first HTF bar (src-seed)");
    for (std::size_t i = 0; i < strat.htf_ema_seq.size() && i < 4; ++i) {
        CHECK(exact_eq(strat.htf_ema_seq[i], exp_ema[i]),
              "flag-off: EMA src-seed recursion (byte-identical to prior)");
    }

    std::printf("test_flag_off_byte_identical_srcseed: %s\n",
                (failures > before) ? "FAIL" : "ok");
}

namespace {

constexpr std::int64_t start = 1'744'243'200'000;  // 2025-04-10 00:00 UTC
constexpr std::int64_t quarter = 900'000;
constexpr std::int64_t day = 96 * quarter;
constexpr int chart_days = 14;
constexpr int history_days = 12;
constexpr const char* other_symbol = "TEST:OTHERUSD";

std::vector<Bar> request_bars(std::int64_t step, int history, double base) {
    std::vector<Bar> bars;
    for (auto t = start - history * day; t < start + chart_days * day; t += step) {
        const double price = base + static_cast<double>(bars.size() % 17);
        bars.push_back({price, price, price, price, 1.0, t});
    }
    return bars;
}

using Presence = std::pair<bool, bool>;  // close, EMA

struct Request {
    const char* timeframe;
    bool other = false;
    ta::EMA average{10};
    Presence latest{};
    std::vector<Presence> reads{};
};

class RangeRequests final : public source::PineStrategyHost {
public:
    explicit RangeRequests(std::initializer_list<Request> sites) : requests(sites) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_type("crypto");
        set_syminfo_string("tickerid", "TEST:CHARTUSD");
        set_syminfo_metadata("series_origin_ms", start);
        set_syminfo_metadata("security_range_start_na_warmup", start);
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int i = 0; i < static_cast<int>(requests.size()); ++i) {
            const auto& site = requests[i];
            if (site.other)
                register_security_eval(i, other_symbol, site.timeframe, input_tf_, false, false, false);
            else
                register_security_eval(i, site.timeframe, input_tf_, false, false);
        }
    }

    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        auto& site = requests.at(id);
        site.latest = {!is_na(bar.close), !is_na(site.average.compute(bar.close))};
    }

    void on_source_bar(const Bar& bar) override {
        if (bar.timestamp < start) return;
        opens.push_back(bar.timestamp);
        for (auto& site : requests) site.reads.push_back(site.latest);
    }

    bool observe(const std::vector<Bar>& chart, bool magnified,
                 const char* timeframe = "15") {
        run(chart.data(), static_cast<int>(chart.size()), timeframe, timeframe, magnified);
        const std::size_t in_range = static_cast<std::size_t>(chart_days)
            * (timeframe == std::string("1D") ? 1 : 96);
        if (!last_error().empty() || opens.size() != in_range) {
            std::printf("NOT COMPARED: expected %zu chart bars and no error, got %zu and '%s'\n",
                        in_range, opens.size(), last_error().c_str());
            ++failures;
            return false;
        }
        for (std::size_t i = 0; i < opens.size(); ++i) {
            const auto expected = start
                + static_cast<std::int64_t>(i)
                    * (timeframe == std::string("1D") ? day : quarter);
            if (opens[i] == expected) continue;
            std::printf("NOT COMPARED: chart bar %zu opens at %lld, expected %lld\n", i,
                        static_cast<long long>(opens[i]), static_cast<long long>(expected));
            ++failures;
            return false;
        }
        return true;
    }

    std::vector<Request> requests;
    std::vector<std::int64_t> opens;
};

void check_presence(const Request& site, int close_first, int ema_first) {
    const auto& reads = site.reads;
    const auto first = [&](bool Presence::*field) {
        const auto at = std::find_if(reads.begin(), reads.end(),
                                     [field](const Presence& p) { return p.*field; });
        return at == reads.end() ? -1 : at - reads.begin();
    };
    const auto close = first(&Presence::first);
    const auto ema = first(&Presence::second);
    if (close != close_first || ema != ema_first) {
        std::printf("FAIL: %s first present close/EMA: %td/%td, expected %d/%d\n",
                    site.timeframe, close, ema, close_first, ema_first);
        ++failures;
    }
    for (int i = 0; i < static_cast<int>(reads.size()); ++i) {
        const bool day_open = i <= 1248 && i % 96 == 0;
        if (i > 96 && (i < 958 || i > 960) && !day_open) continue;
        const Presence expected{i >= close_first, i >= ema_first};
        if (reads[i] == expected) continue;
        std::printf("FAIL: %s chart bar %d close/EMA presence %d/%d, expected %d/%d\n",
                    site.timeframe, i, reads[i].first, reads[i].second, expected.first, expected.second);
        ++failures;
        return;
    }
}

// measured on TradingView with owned scripts (2026-12-05)
void other_symbol_daily_presence() {
    const int before = failures;
    const auto chart = request_bars(quarter, 0, 100);
    const auto daily = request_bars(day, history_days, 200);
    std::vector<std::int64_t> closes;
    for (const auto& bar : daily) closes.push_back(bar.timestamp + day);
    for (bool magnified : {false, true}) {
        RangeRequests run{{"D", true}};
        if (!run.set_symbol_feed(other_symbol, "1D", daily.data(), closes.data(),
                                 static_cast<int>(daily.size()))) {
            std::printf("NOT COMPARED: expected %zu daily bars, feed refused: %s\n",
                        daily.size(), run.last_error().c_str());
            ++failures;
            return;
        }
        if (!run.observe(chart, magnified)) return;
        check_presence(run.requests[0], 95, 959);
    }
    std::printf("other_symbol_daily_presence: %s\n", failures == before ? "ok" : "FAIL");
}

// keeps the behaviour before the range-start rule: a chart-timeframe request
// on a daily chart evaluates the complete installed feed, including its
// earlier bars, so both fields are present on the first chart bar.
void other_symbol_chart_timeframe_keeps_pre_range_context() {
    const int before = failures;
    const auto chart = request_bars(day, 0, 100);
    const auto daily = request_bars(day, history_days, 200);
    std::vector<std::int64_t> closes;
    for (const auto& bar : daily) closes.push_back(bar.timestamp + day);
    for (bool magnified : {false, true}) {
        RangeRequests run{{"D", true}};
        if (!run.set_symbol_feed(other_symbol, "1D", daily.data(), closes.data(),
                                 static_cast<int>(daily.size()))) {
            std::printf("NOT COMPARED: expected %zu daily bars, feed refused: %s\n",
                        daily.size(), run.last_error().c_str());
            ++failures;
            return;
        }
        if (!run.observe(chart, magnified, "1D")) return;
        check_presence(run.requests[0], 0, 0);
    }
    std::printf("other_symbol_chart_timeframe_keeps_pre_range_context: %s\n",
                failures == before ? "ok" : "FAIL");
}

// measured on TradingView with owned scripts (2026-12-05)
void chart_symbol_requests_warm_independently() {
    const int before = failures;
    const auto chart = request_bars(quarter, history_days, 100);
    for (bool magnified : {false, true}) {
        RangeRequests both{{"60"}, {"D"}}, hourly{{"60"}}, daily{{"D"}};
        if (!both.observe(chart, magnified) || !hourly.observe(chart, magnified)
            || !daily.observe(chart, magnified)) return;
        check_presence(both.requests[0], 3, 39);
        check_presence(both.requests[1], 95, 959);
        check_presence(hourly.requests[0], 3, 39);
        check_presence(daily.requests[0], 95, 959);
        CHECK(both.requests[0].reads == hourly.requests[0].reads, "hourly presence together and alone");
        CHECK(both.requests[1].reads == daily.requests[0].reads, "daily presence together and alone");
    }
    std::printf("chart_symbol_requests_warm_independently: %s\n", failures == before ? "ok" : "FAIL");
}

}  // namespace

int main() {
    test_flag_on_na_warm_and_trim();
    test_flag_off_byte_identical_srcseed();
    other_symbol_daily_presence();
    other_symbol_chart_timeframe_keeps_pre_range_context();
    chart_symbol_requests_warm_independently();
    if (failures) {
        std::printf("%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("test_security_range_start_na_warmup passed.\n");
    return 0;
}
