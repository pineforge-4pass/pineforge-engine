// Lane K-RUNERR: a plain request.security whose requested timeframe is finer
// than the finest feed the host supplied.
//
// TradingView reads a lower timeframe from that timeframe's own bars and keeps
// the last 2,000,000 of them: on BINANCE:ETHUSDT.P 15m and 1D over
// 2025-04-01..2026-05-01, request.security(tickerid, "5S", close) is na up to
// 2026-01-04 22:45 UTC and "15S" up to 2025-05-18 03:15 UTC, and a gaps_on
// read is na on the 27 chart bars that hold no 5S bar (lab tv
// pf-krunerr-ltf-horizon, -ltf-values, -ltf-count2, 2026-09-26). A chart bar
// holding no loaded bar of the requested timeframe reads na.
//
// The campaign lanes' finest bars are 1m, so a "5S" or "15S" site has no
// loaded bar on any chart bar: it is never evaluated and reads na throughout.
// request.security_lower_tf gives an empty array there, not na: on a 1D chart
// TradingView gives size 0 on the 1,191 bars before its first "1" bar, and the
// script runs on (recorded 2026-12-23). That holds whichever way the bars came
// in, also for a chart fed by its own bars alone, and for a timeframe chosen in
// the run. The run names such a request in the warning request_bars_not_loaded.
//
//   1. 15m chart + 1m auxiliary slice: "5S" (lookahead_off, gaps_off), "15S"
//      (lookahead_on, gaps_on) and "30S" are never evaluated and read na; the
//      "1" site beside them is served as before.
//   2. 1D chart + 1m auxiliary slice: the same for "5S".
//   3. single 1m input aggregated to a 15m script: the same for "5S".
//   4. NSE:NIFTY 1D + 1m auxiliary slice across an after-close Muhurat
//      session: each native bar keeps its own slice (the split feed used to
//      stop on the Muhurat bar's duplicate trading-period identity).
//   5. a 15m chart fed alone (input == script): "5S", "5" and "15S" read na,
//      with lookahead and gaps on and off.
//   6. a value and an array, registered and chosen in the run, on every chart
//      and every way the bars come in that has none as fine as the request.
//   7. a feed of 1m bars beside a 15m chart: a timeframe chosen in the run reads
//      them like a registered one.
#include <pineforge/pineforge.h>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace pineforge;

#ifndef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
#error "the finer-than-feed test drives the auxiliary security feed"
#endif

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        ++g_checks;                                                            \
        if (!(cond)) {                                                         \
            ++g_failures;                                                      \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond);                \
        }                                                                      \
    } while (0)

struct Site {
    std::string tf;
    bool lookahead_on;
    bool gaps_on;
};

class FinerProbe final : public source::PineStrategyHost {
    std::vector<Site> sites_;

public:
    explicit FinerProbe(std::vector<Site> sites)
        : sites_(std::move(sites)),
          dispatches(sites_.size(), 0),
          latest(sites_.size(), na<double>()) {}

    std::vector<int> dispatches;
    std::vector<double> latest;
    std::vector<std::vector<double>> at_chart_bar;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < sites_.size(); ++i) {
            register_security_eval(static_cast<int>(i), sites_[i].tf, input_tf_,
                                   sites_[i].lookahead_on, sites_[i].gaps_on);
        }
    }

    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        const auto i = static_cast<std::size_t>(sec_id);
        ++dispatches[i];
        if (is_complete) latest[i] = bar.close;
    }

    void on_source_bar(const Bar&) override { at_chart_bar.push_back(latest); }
};

// What one chart bar reads of one timeframe.
struct Read {
    double value = na<double>();
    double chosen_value = na<double>();
    std::vector<double> array;
    std::vector<double> chosen_array;
};

// One timeframe as a value and as an array, each registered and chosen in the
// run. `input` is what the run is given.
class EveryForm final : public source::PineStrategyHost {
    const std::string tf_;
    const std::vector<Bar>& input_;
    std::size_t next_ = 0;
    std::optional<source::PineRuntimeSecurityCursor> value_;
    std::optional<source::PineRuntimeSecurityCursor> array_;
    Read now_;

public:
    EveryForm(std::string tf, const std::vector<Bar>& input)
        : tf_(std::move(tf)), input_(input) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }

    std::vector<Read> at_chart_bar;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, tf_, input_tf_, false, false);
        register_security_lower_tf_eval(1, tf_, input_tf_);
    }

    void clear_security(int sec_id) override {
        if (sec_id == 1) now_.array.clear();
    }

    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (!is_complete) return;
        if (sec_id == 0) {
            now_.value = bar.close;
            return;
        }
        if (security_lower_tf_sub_bar_index(1) == 0) now_.array.clear();
        now_.array.push_back(bar.close);
    }

    void on_source_bar(const Bar&) override {
        if (!value_) {
            value_.emplace(make_runtime_security_cursor(tf_, false, false, false));
            array_.emplace(make_runtime_security_cursor(tf_, false, false, true));
        }
        const int64_t end = chart_time_close();
        for (; next_ < input_.size() && input_[next_].timestamp < end; ++next_) {
            const RuntimeContextEvent event{input_[next_], next_, next_ + 1};
            value_->feed(event, [&](const Bar& bar, bool) { now_.chosen_value = bar.close; }, [] {});
            array_->feed(event, [&](const Bar& bar, bool) { now_.chosen_array.push_back(bar.close); },
                         [&] { now_.chosen_array.clear(); });
        }
        at_chart_bar.push_back(now_);
    }
};

constexpr int64_t kMinute = 60000;
constexpr int64_t kQuarter = 15 * kMinute;
constexpr int64_t kDay = 96 * kQuarter;
constexpr int64_t kT0 = 1767566700000;  // 2026-01-04 22:45 UTC

// Bars whose close is their ordinal, counted from 100.
std::vector<Bar> bars_every(int64_t from, int64_t step, int count) {
    std::vector<Bar> out;
    for (int i = 0; i < count; ++i) {
        const double v = 100.0 + i;
        out.push_back({v, v + 0.5, v - 0.5, v, 1.0, from + i * step});
    }
    return out;
}

// Minute bars: the chart bar's last minute is readable off the "1" site.
std::vector<Bar> minutes(int64_t from, int count) {
    return bars_every(from, kMinute, count);
}

void report(const char* scenario, int failures_before) {
    std::printf("%s: %s\n", scenario,
                g_failures == failures_before ? "ok" : "FAILED");
}

bool all_na(const std::vector<std::vector<double>>& rows, std::size_t site) {
    for (const auto& row : rows) {
        if (!std::isnan(row[site])) return false;
    }
    return !rows.empty();
}

void test_split_feed_intraday_chart() {
    const int before = g_failures;
    const Bar chart[] = {
        {100.0, 114.5, 99.5, 114.0, 15.0, kT0},
        {115.0, 129.5, 114.5, 129.0, 15.0, kT0 + kQuarter},
        {130.0, 144.5, 129.5, 144.0, 15.0, kT0 + 2 * kQuarter},
    };
    const std::vector<Bar> aux = minutes(kT0, 45);
    FinerProbe probe({{"5S", false, false},
                      {"15S", true, true},
                      {"1", false, false},
                      {"30S", false, false}});
    CHECK(strategy_set_aux_security_feed(
              static_cast<pf_strategy_t>(&probe),
              reinterpret_cast<const pf_bar_t*>(aux.data()),
              static_cast<int>(aux.size()), "1") == 0);
    probe.run(chart, 3, "15", "15", false, 4, MagnifierDistribution::ENDPOINTS);
    CHECK(probe.last_error().empty());
    if (!probe.last_error().empty()) std::printf("  error: %s\n", probe.last_error().c_str());
    CHECK(probe.at_chart_bar.size() == 3);
    CHECK(probe.dispatches[0] == 0);
    CHECK(probe.dispatches[1] == 0);
    CHECK(probe.dispatches[3] == 0);
    CHECK(all_na(probe.at_chart_bar, 0));
    CHECK(all_na(probe.at_chart_bar, 1));
    CHECK(all_na(probe.at_chart_bar, 3));
    // The 1m site beside them is served by the slice: every minute is
    // evaluated and each chart bar reads its own last minute.
    CHECK(probe.dispatches[2] == 45);
    if (probe.at_chart_bar.size() == 3) {
        CHECK(probe.at_chart_bar[0][2] == 114.0);
        CHECK(probe.at_chart_bar[1][2] == 129.0);
        CHECK(probe.at_chart_bar[2][2] == 144.0);
    }
    report("split feed, 15m chart", before);
}

void test_split_feed_daily_chart() {
    const int before = g_failures;
    constexpr int64_t day = 86400000;
    constexpr int64_t d0 = 1767484800000;  // 2026-01-04 00:00 UTC
    const Bar chart[] = {
        {100.0, 101.0, 99.0, 100.5, 1.0, d0},
        {101.0, 102.0, 100.0, 101.5, 1.0, d0 + day},
    };
    std::vector<Bar> aux = minutes(d0, 3);
    for (const Bar& b : minutes(d0 + day, 3)) aux.push_back(b);
    FinerProbe probe({{"5S", false, false}, {"1", false, false}});
    CHECK(strategy_set_aux_security_feed(
              static_cast<pf_strategy_t>(&probe),
              reinterpret_cast<const pf_bar_t*>(aux.data()),
              static_cast<int>(aux.size()), "1") == 0);
    probe.run(chart, 2, "1D", "1D", false, 4, MagnifierDistribution::ENDPOINTS);
    CHECK(probe.last_error().empty());
    CHECK(probe.dispatches[0] == 0);
    CHECK(all_na(probe.at_chart_bar, 0));
    CHECK(probe.dispatches[1] == 6);
    report("split feed, 1D chart", before);
}

void test_single_minute_input_aggregated_chart() {
    const int before = g_failures;
    const std::vector<Bar> input = minutes(kT0, 45);
    FinerProbe probe({{"5S", false, false}, {"1", false, false}});
    probe.run(input.data(), static_cast<int>(input.size()), "1", "15", false, 4,
              MagnifierDistribution::ENDPOINTS);
    CHECK(probe.last_error().empty());
    CHECK(probe.at_chart_bar.size() == 3);
    CHECK(probe.dispatches[0] == 0);
    CHECK(all_na(probe.at_chart_bar, 0));
    CHECK(probe.dispatches[1] == 45);
    report("single 1m input, 15m script", before);
}

// The nifty-1d lane's chart feed (TradingView's own NSE:NIFTY 1D bars) holds
// Muhurat sessions after the regular close -- Sunday 2023-11-12 18:15 IST,
// Monday 2022-10-24 18:15 IST. Keyed by the session it covers, such a bar
// claims the NEXT regular session's key, the key of the native bar after it.
// The native bars are the partition (each routes [its timestamp, the next
// one's)), so both keep their own slices; the split feed used to stop on the
// duplicate identity -- where the 5-second security-request
// strategy on nifty-1d stopped once its "5S" sites stopped refusing.
void test_after_close_muhurat_keeps_its_own_slice() {
    const int before = g_failures;
    constexpr int64_t friday = 1699587900000;   // 2023-11-10 09:15 IST
    constexpr int64_t muhurat = 1699793100000;  // 2023-11-12 18:15 IST, Sunday
    constexpr int64_t monday = 1699847100000;   // 2023-11-13 09:15 IST
    const Bar chart[] = {
        {100.0, 160.0, 90.0, 150.0, 1000.0, friday},
        {200.0, 260.0, 190.0, 250.0, 2000.0, muhurat},
        {300.0, 360.0, 290.0, 350.0, 3000.0, monday},
    };
    const Bar aux[] = {
        {10.0, 11.5, 9.5, 11.0, 10.0, friday},
        {11.0, 12.5, 10.5, 12.0, 11.0, friday + kMinute},
        {20.0, 21.5, 19.5, 21.0, 20.0, muhurat},
        {21.0, 22.5, 20.5, 22.0, 21.0, muhurat + kMinute},
        {30.0, 31.5, 29.5, 31.0, 30.0, monday},
        {31.0, 32.5, 30.5, 32.0, 31.0, monday + kMinute},
    };
    FinerProbe probe({{"1", false, false}, {"5S", false, false}});
    strategy_set_syminfo_timezone(static_cast<pf_strategy_t>(&probe), "Asia/Kolkata");
    strategy_set_syminfo_session(static_cast<pf_strategy_t>(&probe), "0915-1530");
    CHECK(strategy_set_aux_security_feed(
              static_cast<pf_strategy_t>(&probe),
              reinterpret_cast<const pf_bar_t*>(aux), 6, "1") == 0);
    probe.run(chart, 3, "1D", "1D", false, 4, MagnifierDistribution::ENDPOINTS);
    CHECK(probe.last_error().empty());
    if (!probe.last_error().empty()) std::printf("  error: %s\n", probe.last_error().c_str());
    CHECK(probe.at_chart_bar.size() == 3);
    if (probe.at_chart_bar.size() == 3) {
        CHECK(probe.at_chart_bar[0][0] == 12.0);
        CHECK(probe.at_chart_bar[1][0] == 22.0);
        CHECK(probe.at_chart_bar[2][0] == 32.0);
    }
    CHECK(probe.dispatches[1] == 0);
    CHECK(all_na(probe.at_chart_bar, 1));
    report("nifty 1D, after-close Muhurat", before);
}

// expectation corrected: a refusal that stops the run -> na, because TradingView
// reads na where it has no bars of the requested timeframe, and the script runs
// on (the recordings above).
void test_chart_fed_alone() {
    const int before = g_failures;
    const std::vector<Bar> chart = bars_every(kT0, kQuarter, 2);
    FinerProbe probe({{"5S", false, false}, {"5", false, true}, {"5", true, false}, {"15S", true, true}});
    probe.run(chart.data(), 2, "15", "15", false, 4, MagnifierDistribution::ENDPOINTS);
    CHECK(probe.last_error().empty());
    if (!probe.last_error().empty()) std::printf("  error: %s\n", probe.last_error().c_str());
    CHECK(probe.at_chart_bar.size() == 2);
    for (std::size_t site = 0; site < 4; ++site) {
        CHECK(probe.dispatches[site] == 0);
        CHECK(all_na(probe.at_chart_bar, site));
    }
    report("15m chart fed alone", before);
}

// The four forms of a request read the same on every chart bar.
void expect_reads(const std::string& scenario, const EveryForm& probe,
                  const std::vector<double>& values,
                  const std::vector<std::vector<double>>& arrays) {
    const int before = g_failures;
    CHECK(probe.last_error().empty());
    if (!probe.last_error().empty()) std::printf("  error: %s\n", probe.last_error().c_str());
    CHECK(probe.at_chart_bar.size() == values.size());
    if (probe.at_chart_bar.size() == values.size()) {
        const auto same = [](double got, double want) {
            return got == want || (std::isnan(got) && std::isnan(want));
        };
        for (std::size_t i = 0; i < values.size(); ++i) {
            const Read& read = probe.at_chart_bar[i];
            CHECK(same(read.value, values[i]));
            CHECK(same(read.chosen_value, values[i]));
            CHECK(read.array == arrays[i]);
            CHECK(read.chosen_array == arrays[i]);
        }
    }
    report(scenario.c_str(), before);
}

void test_bars_that_nobody_handed_in() {
    struct Way {
        const char* name;
        const char* input;
        const char* chart;
        int64_t from, step;  // the input's bars
        int count;
        const char* beside;  // 5m bars beside the chart's own, or none
        std::vector<std::string> requested;
    };
    constexpr int64_t monday = 1767571200000;  // 2026-01-05 00:00 UTC
    const Way ways[] = {
        {"15m chart alone", "15", "15", kT0, kQuarter, 2, "", {"5S", "1", "7"}},
        {"1D chart alone", "1D", "1D", monday, kDay, 2, "", {"1", "60"}},
        {"1W chart alone", "1W", "1W", monday, 7 * kDay, 2, "", {"60", "1D"}},
        // From 2026-01-01, which has 31 days.
        {"1M chart alone", "1M", "1M", monday - 4 * kDay, 31 * kDay, 2, "", {"60", "1D", "1W"}},
        {"5m bars cut into 15m", "5", "15", kT0, 5 * kMinute, 6, "", {"5S", "1", "2"}},
        {"5m bars beside 15m", "15", "15", kT0, kQuarter, 2, "5", {"5S", "1", "2"}},
    };
    const std::vector<Bar> beside = bars_every(kT0, 5 * kMinute, 6);
    for (const Way& way : ways) {
        const std::vector<Bar> input = bars_every(way.from, way.step, way.count);
        for (const std::string& tf : way.requested) {
            EveryForm probe(tf, input);
            if (*way.beside) CHECK(probe.set_aux_security_feed(beside.data(), 6, way.beside));
            probe.run(input.data(), way.count, way.input, way.chart);
            expect_reads(std::string(way.name) + ", " + tf, probe,
                         {na<double>(), na<double>()}, {{}, {}});
        }
    }
}

// Three chart bars, and minutes beside the first and the third. The second one
// has no element in its array, and its value stays the one before.
void test_a_chosen_timeframe_reads_the_bars_beside_the_chart() {
    const std::vector<Bar> chart = bars_every(kT0, kQuarter, 3);
    std::vector<Bar> beside = minutes(kT0, 45);
    beside.erase(beside.begin() + 15, beside.begin() + 30);
    EveryForm probe("5", chart);
    CHECK(probe.set_aux_security_feed(beside.data(), static_cast<int>(beside.size()), "1"));
    probe.run(chart.data(), 3, "15", "15");
    // Minute i closes at 100 + i, and minutes 4, 9 and 14 end the first three
    // five-minute bars.
    expect_reads("5m chosen beside a 15m chart", probe, {114.0, 114.0, 144.0},
                 {{104.0, 109.0, 114.0}, {}, {134.0, 139.0, 144.0}});
}

}  // namespace

int main() {
    test_split_feed_intraday_chart();
    test_split_feed_daily_chart();
    test_single_minute_input_aggregated_chart();
    test_after_close_muhurat_keeps_its_own_slice();
    test_chart_fed_alone();
    test_bars_that_nobody_handed_in();
    test_a_chosen_timeframe_reads_the_bars_beside_the_chart();
    std::printf("%d/%d checks passed\n", g_checks - g_failures, g_checks);
    return g_failures == 0 ? 0 : 1;
}
