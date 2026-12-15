// Issue #1339: one run serves a seconds request and a minute request of the
// same symbol.
//
// A run takes one auxiliary feed, and every same-symbol request.security site
// is aggregated from it. With the 1m file as that feed, a "5S" site has no
// loaded bar and reads na on every chart bar. The second, finer auxiliary feed
// (strategy_set_aux_security_finer_feed) carries the seconds bars beside it:
// the site the first feed cannot serve is evaluated on the second feed's bars,
// and every other site keeps the first feed.
//
// Every expected value below is read off the synthetic bars written here: a
// minute bar closes at 100 + its ordinal, a 5-second bar at 1000 + its ordinal.
// The rule those values follow in R1, R2, R3 and the 15S row is that a served
// site reads the close of its timeframe's last bar inside the chart bar, and a
// site whose timeframe comes from an input reads as that literal timeframe. The
// rule is measured on TradingView with owned scripts (2026-12-05). Checks marked
// "engine guard" have no TradingView side: how many feed bars the engine
// evaluates, what a chart bar with no seconds bar holds or reads, R4 and R5.
//
//   R1  "5S" beside "1": the seconds site is served and the minute site is
//       still aggregated from the minute feed, also on a chart bar that holds
//       no seconds bar.
//   R2  the same beside "5", "15" and "30".
//   R3  the same beside a minute timeframe that comes from an input.
//   R4  the second feed is refused when it is not finer than the first, when
//       it does not divide it, and when its stamps do not increase.
//   R5  without the second feed the seconds site still reads na.
#include <pineforge/pineforge.h>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

using namespace pineforge;

#ifndef PINEFORGE_HAS_AUX_SECURITY_FINER_FEED_V1
#error "this test drives the second, finer auxiliary feed"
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

// One plain request.security site per timeframe, lookahead off, gaps off. An
// empty timeframe is read from the "entry_tf" input when the run configures
// its sites, as a script's input.timeframe() value is.
class TwoFeedProbe final : public source::PineStrategyHost {
    std::vector<std::string> sites_;

public:
    explicit TwoFeedProbe(std::vector<std::string> sites)
        : sites_(std::move(sites)),
          dispatches(sites_.size(), 0),
          latest(sites_.size(), na<double>()) {}

    std::vector<int> dispatches;
    std::vector<double> latest;
    std::vector<std::vector<double>> at_chart_bar;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < sites_.size(); ++i) {
            const std::string tf = sites_[i].empty()
                ? get_input_string("entry_tf", "") : sites_[i];
            register_security_eval(static_cast<int>(i), tf, input_tf_, false, false);
        }
    }

    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        const auto i = static_cast<std::size_t>(sec_id);
        ++dispatches[i];
        if (is_complete) latest[i] = bar.close;
    }

    void on_source_bar(const Bar&) override { at_chart_bar.push_back(latest); }
};

constexpr int64_t kSecond = 1000;
constexpr int64_t kMinute = 60 * kSecond;
constexpr int64_t kHour = 60 * kMinute;
constexpr int64_t kT0 = 1767564000000;  // 2026-01-04 22:00 UTC

// Two 60-minute chart bars.
const Bar kChart[] = {
    {100.0, 160.0, 99.0, 159.0, 60.0, kT0},
    {160.0, 220.0, 159.0, 219.0, 60.0, kT0 + kHour},
};

// 120 minute bars over the two chart bars; a bar closes at 100 + its ordinal,
// so the last minute of the first chart bar closes at 159 and the last minute
// of the second at 219.
std::vector<Bar> minute_feed() {
    std::vector<Bar> out;
    for (int i = 0; i < 120; ++i) {
        const double v = 100.0 + i;
        out.push_back({v, v + 0.5, v - 0.5, v, 1.0, kT0 + i * kMinute});
    }
    return out;
}

// 24 five-second bars: the first two minutes of the first chart bar and
// nothing after, so the second chart bar holds no seconds bar. A bar closes
// at 1000 + its ordinal; the last one closes at 1023.
std::vector<Bar> seconds_feed() {
    std::vector<Bar> out;
    for (int i = 0; i < 24; ++i) {
        const double v = 1000.0 + i;
        out.push_back({v, v + 0.5, v - 0.5, v, 1.0, kT0 + i * 5 * kSecond});
    }
    return out;
}

int install_first(TwoFeedProbe& probe, const std::vector<Bar>& bars, const char* tf) {
    return strategy_set_aux_security_feed(
        static_cast<pf_strategy_t>(&probe),
        reinterpret_cast<const pf_bar_t*>(bars.data()),
        static_cast<int>(bars.size()), tf);
}

int install_second(TwoFeedProbe& probe, const std::vector<Bar>& bars, const char* tf) {
    return strategy_set_aux_security_finer_feed(
        static_cast<pf_strategy_t>(&probe),
        reinterpret_cast<const pf_bar_t*>(bars.data()),
        static_cast<int>(bars.size()), tf);
}

void run_chart(TwoFeedProbe& probe) {
    probe.run(kChart, 2, "60", "60", false, 4, MagnifierDistribution::ENDPOINTS);
}

void report(const std::string& scenario, int failures_before) {
    std::printf("%s: %s\n", scenario.c_str(),
                g_failures == failures_before ? "ok" : "FAILED");
}

// Site 0 is "5S", site 1 the minute site. Both feeds are installed.
void check_seconds_beside_minute(TwoFeedProbe& probe, const std::string& scenario) {
    const int before = g_failures;
    const std::vector<Bar> minutes = minute_feed();
    const std::vector<Bar> seconds = seconds_feed();
    CHECK(install_first(probe, minutes, "1") == 0);
    CHECK(install_second(probe, seconds, "5S") == 0);
    run_chart(probe);
    CHECK(probe.last_error().empty());
    if (!probe.last_error().empty()) std::printf("  error: %s\n", probe.last_error().c_str());
    CHECK(probe.at_chart_bar.size() == 2);
    if (probe.at_chart_bar.size() == 2) {
        // The seconds site is served: every 5-second bar is evaluated, and the
        // first chart bar reads its last one. The second chart bar holds no
        // seconds bar, so with gaps off the value is held.
        CHECK(probe.dispatches[0] == 24);  // engine guard
        // the value the rule gives; measured on TradingView with owned scripts (2026-12-05)
        CHECK(probe.at_chart_bar[0][0] == 1023.0);
        CHECK(probe.at_chart_bar[1][0] == 1023.0);  // engine guard
        // The minute site is aggregated from the minute feed: each chart bar
        // reads the close of its own last minute, the second one included,
        // where the seconds feed has no bar.
        // the value the rule gives; measured on TradingView with owned scripts (2026-12-05)
        CHECK(probe.at_chart_bar[0][1] == 159.0);
        CHECK(probe.at_chart_bar[1][1] == 219.0);  // engine guard
    }
    report(scenario, before);
}

// R1.
void test_seconds_beside_minute_1() {
    TwoFeedProbe probe({"5S", "1"});
    check_seconds_beside_minute(probe, "R1 5S beside 1");
    // A minute bar is one requested bar of the "1" site: 120 of them, none
    // taken from the seconds feed.
    CHECK(probe.dispatches[1] == 120);  // engine guard
}

// R2: one row per minute timeframe.
void test_seconds_beside_minute_5_15_30() {
    for (const char* minute_tf : {"5", "15", "30"}) {
        TwoFeedProbe probe({"5S", minute_tf});
        check_seconds_beside_minute(probe, std::string("R2 5S beside ") + minute_tf);
    }
}

// R3: the minute timeframe is the value of an input, read when the run
// configures its sites. That an input timeframe reads as the same literal
// timeframe is measured on TradingView with owned scripts (2026-12-05).
void test_seconds_beside_minute_from_input() {
    TwoFeedProbe probe({"5S", ""});
    probe.set_input("entry_tf", "5");
    check_seconds_beside_minute(probe, "R3 5S beside an input timeframe of 5");
}

// A second site on the seconds feed whose timeframe is a multiple of it is
// aggregated from the seconds bars: three 5-second bars per 15-second bar,
// the last one closing at 1023.
void test_multiple_of_the_seconds_feed() {
    const int before = g_failures;
    const std::vector<Bar> minutes = minute_feed();
    const std::vector<Bar> seconds = seconds_feed();
    TwoFeedProbe probe({"15S", "1"});
    CHECK(install_first(probe, minutes, "1") == 0);
    CHECK(install_second(probe, seconds, "5S") == 0);
    run_chart(probe);
    CHECK(probe.last_error().empty());
    CHECK(probe.at_chart_bar.size() == 2);
    if (probe.at_chart_bar.size() == 2) {
        // the value the rule gives; measured on TradingView with owned scripts (2026-12-05)
        CHECK(probe.at_chart_bar[0][0] == 1023.0);
        CHECK(probe.at_chart_bar[0][1] == 159.0);
        CHECK(probe.at_chart_bar[1][1] == 219.0);  // engine guard
    }
    report("15S aggregated from the 5S feed", before);
}

// The finer feed starts halfway through the first chart bar. Only the
// requested feed has all sixty closes needed to seed the EMA on that bar.
void test_requested_feed_at_range_start(bool bind_requested) {
    struct Probe final : source::PineStrategyHost {
        ta::EMA ema{60};
        double close = na<double>();
        double average = na<double>();
        std::vector<Bar> completed;
        std::vector<std::pair<double, double>> chart;

        void configure_security_evaluators() override {
            security_eval_states_.clear();
            register_security_eval(0, "15S", input_tf_, false, false);
        }
        void evaluate_security(int, const Bar& bar, bool complete) override {
            if (!complete) return;
            completed.push_back(bar);
            close = bar.close;
            average = ema.compute(close);
        }
        void on_source_bar(const Bar&) override { chart.emplace_back(close, average); }
    } probe;
    const int before = g_failures;
    const auto row = [](int seconds, double price) {
        return Bar{price, price, price, price, 1, kT0 + seconds * kSecond};
    };
    const Bar chart[] = {row(0, 90), row(900, 91)};
    std::vector<Bar> minutes, finer, requested;
    for (int i = 0; i < 30; ++i) minutes.push_back(row(i * 60, 80));
    for (int i = 0; i < 90; ++i) finer.push_back(row(450 + i * 5, 70 + i % 3));
    for (int i = 0; i < 60; ++i) requested.push_back(row(i * 15, i < 30 ? 20 : 40));
    requested.push_back(row(900, 50));

    const bool first = probe.set_aux_security_feed(minutes.data(), 30, "1");
    const bool second = probe.set_aux_security_finer_feed(finer.data(), 90, "5S");
    const bool bound = !bind_requested || probe.set_native_security_feed(
        "15S", requested.data(), static_cast<int>(requested.size()));
    if (!first || !second || !bound) {
        std::fprintf(stderr, "NOT COMPARED: minute %d/1, finer %d/1, requested setup %d/1\n",
                     first, second, bound);
        ++g_failures;
        return;
    }
    probe.run(chart, 2, "15", "15");
    if (!probe.last_error().empty() || probe.chart.size() != 2) {
        std::fprintf(stderr, "NOT COMPARED: error '%s'/empty, chart bars %zu/2\n",
                     probe.last_error().c_str(), probe.chart.size());
        ++g_failures;
        return;
    }
    if (bind_requested) {
        CHECK(probe.chart[0].first == 40);
        CHECK(probe.chart[0].second == 30);  // (30 * 20 + 30 * 40) / 60
        CHECK(probe.chart[1].first == 50);
    } else {
        CHECK(probe.chart[0].first == 72);
        CHECK(std::isnan(probe.chart[0].second));
        CHECK(probe.chart[1].first == 72);
    }
    // No requested value exists before the first delivered slot.
    const std::size_t expected = bind_requested ? requested.size() : finer.size() / 3;
    if (probe.completed.size() != expected) {
        std::fprintf(stderr, "NOT COMPARED: requested rows %zu/%zu\n",
                     probe.completed.size(), expected);
        ++g_failures;
        return;
    }
    for (std::size_t i = 0; i < expected; ++i) {
        CHECK(probe.completed[i].timestamp ==
              (bind_requested ? requested[i] : finer[3 * i]).timestamp);
        CHECK(probe.completed[i].close ==
              (bind_requested ? requested[i] : finer[3 * i + 2]).close);
    }
    report(bind_requested ? "15S from range start" : "15S from first 5S row", before);
}

// Both hours contain four requested closes, even when the declared end
// falls on the second requested open of the last hour.
void test_requested_feed_on_last_chart_bar() {
    TwoFeedProbe probe({"15"});
    std::vector<Bar> quarters;
    for (int i = 0; i < 8; ++i) {
        const double price = 30 + i;
        quarters.push_back({price, price, price, price, 1, kT0 + i * 15 * kMinute});
    }
    probe.set_syminfo_metadata("series_end_ms", kT0 + kHour + 15 * kMinute);
    const bool bound = probe.set_native_security_feed("15", quarters.data(), 8);
    if (!bound) {
        std::fprintf(stderr, "NOT COMPARED: requested feed %d/1, error '%s'/empty\n",
                     bound, probe.last_error().c_str());
        ++g_failures;
        return;
    }
    run_chart(probe);
    if (!probe.last_error().empty() || probe.at_chart_bar.size() != 2) {
        std::fprintf(stderr, "NOT COMPARED: error '%s'/empty, chart bars %zu/2\n",
                     probe.last_error().c_str(), probe.at_chart_bar.size());
        ++g_failures;
        return;
    }
    CHECK(probe.dispatches[0] == 8 && probe.at_chart_bar[0][0] == 33
          && probe.at_chart_bar[1][0] == 37);
}

// Recorded on TradingView: actual minutes in order, no padding or holdback
// from the first calculation, even when the final minute is missing.
void test_sparse_minutes_at_first_calculation() {
    struct Minutes final : source::PineStrategyHost {
        std::vector<Bar> current;
        std::vector<std::vector<Bar>> rows;
        void configure_security_evaluators() override {
            security_eval_states_.clear();
            register_security_lower_tf_eval(0, "1", input_tf_);
        }
        void clear_security(int) override { current.clear(); }
        void evaluate_security(int id, const Bar& bar, bool publish) override {
            if (!publish) return;
            const int index = security_lower_tf_sub_bar_index(id);
            if (index == 0) current.clear();
            CHECK(index == static_cast<int>(current.size()));
            current.push_back(bar);
        }
        void on_source_bar(const Bar&) override { rows.push_back(current); }
    } host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    constexpr auto start = kT0 + 105 * kMinute;  // 23:45 UTC
    const Bar chart[] = {
        {1440, 1450, 1440, 1445, 12, start},
        {1445, 1445, 1440, 1440, 1, start + 15 * kMinute},
        {1440, 1440, 1440, 1440, 0, start + 30 * kMinute},
    };
    const Bar coarse[] = {
        {1440, 1450, 1440, 1450, 5, start},
        {1450, 1450, 1445, 1445, 3, start + 5 * kMinute},
        {1445, 1445, 1445, 1445, 4, start + 10 * kMinute},
        chart[1],
    };
    // Recreate the recorded offsets, directions, endpoints and reduction
    // with illustrative prices for the intervening minutes.
    const int offsets[] = {0, 1, 2, 3, 4, 6, 7, 8, 10, 12, 13, 14};
    const double closes[] = {1440, 1445, 1450, 1450, 1450, 1450, 1450, 1445, 1445, 1445, 1445, 1445};
    std::vector<Bar> minutes;
    for (int i = 0; i < 12; ++i) {
        const double open = i == 1 ? 1440 : closes[i];
        minutes.push_back({open, closes[i], open, closes[i], 1, start + offsets[i] * kMinute});
    }
    minutes.push_back(chart[1]);
    const bool first = host.set_aux_security_feed(coarse, 4, "5");
    const bool second = host.set_aux_security_finer_feed(minutes.data(), 13, "1");
    if (!first || !second) {
        std::fprintf(stderr, "NOT COMPARED: coarse feed %d/1, minute feed %d/1\n", first, second);
        ++g_failures;
        return;
    }
    host.run(chart, 3, "15", "15");
    if (!host.last_error().empty() || host.rows.size() != 3) {
        std::fprintf(stderr, "NOT COMPARED: error '%s'/empty, chart bars %zu/3\n",
                     host.last_error().c_str(), host.rows.size());
        ++g_failures;
        return;
    }
    if (host.rows[0].size() != 12 || host.rows[1].size() != 1 || !host.rows[2].empty()) {
        std::fprintf(stderr, "NOT COMPARED: minutes %zu/12, %zu/1, %zu/0\n",
                     host.rows[0].size(), host.rows[1].size(), host.rows[2].size());
        ++g_failures;
        return;
    }
    double sum = 0;
    std::string directions;
    for (std::size_t i = 0; i < 12; ++i) {
        const auto& bar = host.rows[0][i];
        CHECK(bar.timestamp == start + offsets[i] * kMinute);
        sum += bar.close;
        directions += bar.close > bar.open ? '1' : '0';
    }
    CHECK(directions == "010000000000");
    CHECK(host.rows[0].front().close == 1440 && host.rows[0].back().close == 1445);
    CHECK(sum - 15 * chart[0].close == -4315);
    CHECK(host.rows[1].front().timestamp == chart[1].timestamp);
}

// R4. Engine guard: the refusals have no TradingView side.
void test_second_feed_refusals() {
    const int before = g_failures;
    const std::vector<Bar> minutes = minute_feed();
    const std::vector<Bar> seconds = seconds_feed();
    {
        // Not finer than the first feed: the same timeframe.
        TwoFeedProbe probe({"5S", "1"});
        CHECK(install_first(probe, minutes, "1") == 0);
        CHECK(install_second(probe, minutes, "1") == 0);
        run_chart(probe);
        CHECK(probe.last_error()
              == "second auxiliary feed input_tf must be fixed and strictly finer "
                 "than the first auxiliary feed's");
    }
    {
        // Does not divide the first feed: 45 seconds into one minute.
        TwoFeedProbe probe({"45S", "1"});
        CHECK(install_first(probe, minutes, "1") == 0);
        CHECK(install_second(probe, seconds, "45S") == 0);
        run_chart(probe);
        CHECK(probe.last_error()
              == "second auxiliary feed input_tf must evenly divide the first "
                 "auxiliary feed's");
    }
    {
        // Stamps that do not strictly increase: refused when installed.
        std::vector<Bar> repeated = seconds;
        repeated[3].timestamp = repeated[2].timestamp;
        TwoFeedProbe probe({"5S", "1"});
        CHECK(install_first(probe, minutes, "1") == 0);
        CHECK(install_second(probe, repeated, "5S") == -1);
        CHECK(probe.last_error()
              == "second auxiliary feed timestamps must be strictly increasing");
    }
    {
        // A timeframe with no fixed period: refused when installed.
        TwoFeedProbe probe({"5S", "1"});
        CHECK(install_second(probe, seconds, "1M") == -1);
        CHECK(probe.last_error()
              == "second auxiliary feed requires a fixed positive input_tf");
    }
    report("R4 refusals of the second feed", before);
}

// R5: without the second feed the run is the one it was: the seconds site is
// never evaluated and reads na, the minute site is served. Engine guard: no
// TradingView side.
void test_without_the_second_feed_the_seconds_site_reads_na() {
    const int before = g_failures;
    const std::vector<Bar> minutes = minute_feed();
    TwoFeedProbe probe({"5S", "1"});
    CHECK(install_first(probe, minutes, "1") == 0);
    run_chart(probe);
    CHECK(probe.last_error().empty());
    CHECK(probe.at_chart_bar.size() == 2);
    CHECK(probe.dispatches[0] == 0);
    if (probe.at_chart_bar.size() == 2) {
        CHECK(std::isnan(probe.at_chart_bar[0][0]));
        CHECK(std::isnan(probe.at_chart_bar[1][0]));
        CHECK(probe.at_chart_bar[0][1] == 159.0);
        CHECK(probe.at_chart_bar[1][1] == 219.0);
    }
    CHECK(probe.dispatches[1] == 120);
    // Installing the second feed and clearing it again leaves the same run.
    const std::vector<Bar> seconds = seconds_feed();
    TwoFeedProbe cleared({"5S", "1"});
    CHECK(install_first(cleared, minutes, "1") == 0);
    CHECK(install_second(cleared, seconds, "5S") == 0);
    CHECK(strategy_set_aux_security_finer_feed(
              static_cast<pf_strategy_t>(&cleared), nullptr, 0, nullptr) == 0);
    run_chart(cleared);
    CHECK(cleared.last_error().empty());
    CHECK(cleared.dispatches[0] == 0);
    CHECK(cleared.dispatches[1] == 120);
    report("R5 no second feed", before);
}

}  // namespace

int main() {
    test_requested_feed_at_range_start(true);
    test_requested_feed_at_range_start(false);
    test_requested_feed_on_last_chart_bar();
    test_sparse_minutes_at_first_calculation();
    test_seconds_beside_minute_1();
    test_seconds_beside_minute_5_15_30();
    test_seconds_beside_minute_from_input();
    test_multiple_of_the_seconds_feed();
    test_second_feed_refusals();
    test_without_the_second_feed_the_seconds_site_reads_na();
    std::printf("%d/%d checks passed\n", g_checks - g_failures, g_checks);
    return g_failures == 0 ? 0 : 1;
}
