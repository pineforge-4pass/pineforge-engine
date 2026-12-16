// With the requested symbol's clock, VWAP restarts on its daily bar,
// or at its session open when no daily bar covers the hour. The chart's
// day start does not restart it. A timestamp alone still uses UTC.
//
// With no clock or daily feed for the request, the chart's native daily
// partition still dates only the chart.
//
// The script the row stands for, on a 15-minute chart:
//   o = request.security("TEST:OTHER", "60", ta.vwap)
//
// Invented bars. The chart is the futures-like symbol of
// test_requested_vwap_day_partition: session 1700-1600 America/Chicago, a
// full session A, a session B halted after 12 hours, the reopen session C and
// two hours of a session D, with a native daily feed in which B and C are one
// daily bar. The other symbol has no declared clock, so its day is the UTC
// day. Its feed holds four hourly bars inside the chart's session C, across a
// UTC midnight, each of volume 1:
//   Wed 2025-06-04 22:00Z  100
//   Wed 2025-06-04 23:00Z  100
//   Thu 2025-06-05 00:00Z  300
//   Thu 2025-06-05 01:00Z  300
//
// Expected numbers:
//   the other symbol's nominal day (UTC)      100, 100, 300, 300
//   the chart's daily bar, if it applied      100, 100, 166.67, 200
// The chart's daily bar holds all four hours, so a ta.vwap dated by it would
// not restart at the UTC midnight.

#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/na.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/ta.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace pineforge;

namespace {

int failures = 0;

#define CHECK(cond, row, tag) do { \
    if (!(cond)) { \
        std::printf("FAIL: %s: %s (line %d)\n", (row), (tag), __LINE__); \
        ++failures; \
    } \
} while (0)

constexpr std::int64_t kMinute = 60'000;
constexpr std::int64_t kBar = 15 * kMinute;
constexpr std::int64_t kHour = 60 * kMinute;

// Unix ms of a UTC civil date-time (days_from_civil).
std::int64_t utc_ms(int y, int m, int d, int h = 0, int mi = 0) {
    y -= (m <= 2);
    const long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153u * static_cast<unsigned>(m + (m > 2 ? -3 : 9)) + 2) / 5
        + static_cast<unsigned>(d) - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const long days = era * 146097L + static_cast<long>(doe) - 719468L;
    return (static_cast<std::int64_t>(days) * 86400 + h * 3600 + mi * 60) * 1000;
}

// One lookahead_off "60" evaluator of another symbol holding a
// default-anchored ta.vwap. The site passes the clock of the symbol it runs
// for, as a generated strategy does: inside the request that is the other
// symbol's.
class OtherSymbolVwapHarness : public pineforge::source::PineStrategyHost {
public:
    OtherSymbolVwapHarness() {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "TEST:OTHER", "60", input_tf_, false, false, false);
    }
    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0 || !is_complete) return;
        if (!opens.empty() && opens.back() == bar.timestamp) return;
        opens.push_back(bar.timestamp);
        clock_is_the_charts = clock_is_the_charts
            || (syminfo_.timezone == chart_timezone && syminfo_.session == chart_session);
        values.push_back(vwap_.compute(
            (bar.high + bar.low + bar.close) / 3.0, bar.volume, bar.timestamp,
            syminfo_.timezone, syminfo_.session));
    }
    void on_source_bar(const Bar&) override {}

    std::string chart_timezone;
    std::string chart_session;
    bool clock_is_the_charts = false;
    std::vector<std::int64_t> opens;
    std::vector<double> values;

private:
    ta::VWAP vwap_;
};

void append_session(std::vector<Bar>& bars, std::int64_t open_ms, int hours, double close,
                    double high, double volume) {
    for (std::int64_t t = open_ms; t < open_ms + hours * kHour; t += kBar) {
        bars.push_back(Bar{close, high, close, close, volume, t});
    }
}

void test_other_symbol_keeps_its_nominal_day() {
    const char* row = "other symbol";
    const int before = failures;
    const std::int64_t open_a = utc_ms(2025, 6, 2, 22);
    const std::int64_t open_b = utc_ms(2025, 6, 3, 22);
    const std::int64_t open_c = utc_ms(2025, 6, 4, 22);
    const std::int64_t open_d = utc_ms(2025, 6, 5, 22);
    std::vector<Bar> chart;
    append_session(chart, open_a, 23, 100.0, 100.0, 1.0);
    append_session(chart, open_b, 12, 200.0, 200.0, 0.25);
    append_session(chart, open_c, 23, 290.0, 320.0, 1.0);
    append_session(chart, open_d, 2, 400.0, 400.0, 1.0);
    // B and C are one daily bar: no stamp at C's open.
    const std::vector<Bar> daily = {Bar{100.0, 100.0, 100.0, 100.0, 92.0, open_a},
                                    Bar{200.0, 320.0, 200.0, 290.0, 104.0, open_b},
                                    Bar{400.0, 400.0, 400.0, 400.0, 8.0, open_d}};
    const double price[4] = {100.0, 100.0, 300.0, 300.0};
    std::vector<Bar> other;
    std::vector<std::int64_t> other_ends;
    for (int i = 0; i < 4; ++i) {
        const std::int64_t open = open_c + i * kHour;
        other.push_back(Bar{price[i], price[i], price[i], price[i], 1.0, open});
        other_ends.push_back(open + kHour);
    }

    OtherSymbolVwapHarness h;
    h.chart_timezone = "America/Chicago";
    h.chart_session = "1700-1600";
    strategy_set_syminfo_timezone(static_cast<pf_strategy_t>(&h), "America/Chicago");
    strategy_set_syminfo_session(static_cast<pf_strategy_t>(&h), "1700-1600");
    strategy_set_syminfo_type(static_cast<pf_strategy_t>(&h), "futures");
    CHECK(h.set_native_security_feed("D", daily.data(), static_cast<int>(daily.size())),
          row, "the native daily feed is attached");
    CHECK(h.set_symbol_feed("TEST:OTHER", "60", other.data(), other_ends.data(),
                            static_cast<int>(other.size())),
          row, "the other symbol's hourly feed is attached");
    h.run(chart.data(), static_cast<int>(chart.size()), "15", "15", false, 4,
          MagnifierDistribution::ENDPOINTS);
    CHECK(h.last_error().empty(), row, "the run succeeds");
    if (!h.last_error().empty()) std::printf("   engine error: %s\n", h.last_error().c_str());
    CHECK(h.chart_day_partition_installed(), row, "the chart has a native daily partition");
    CHECK(!h.clock_is_the_charts, row,
          "the request runs on the other symbol's clock, not the chart's");

    if (h.values.size() != 4) {
        std::printf("FAIL: %s: C4 NOT COMPARED: %zu requested bars of the other symbol were "
                    "evaluated, want 4\n", row, h.values.size());
        ++failures;
    }
    for (std::size_t i = 0; i < 4 && i < h.values.size(); ++i) {
        if (h.opens[i] != other[i].timestamp || !(h.values[i] == price[i])) {
            std::printf("FAIL: %s: C4 requested ta.vwap of the other symbol, hour %zu: reads "
                        "%.17g on the bar opening at %lld, want %.17g on %lld\n",
                        row, i + 1, h.values[i], static_cast<long long>(h.opens[i]), price[i],
                        static_cast<long long>(other[i].timestamp));
            ++failures;
        }
    }
    std::printf("test_other_symbol_keeps_its_nominal_day: %s\n",
                failures > before ? "FAIL" : "ok");
}

class SessionVwapHarness final : public OtherSymbolVwapHarness {
public:
    static constexpr const char* key = "0";

    void configure_security_evaluators() override {
        register_security_eval(0, key, "60", input_tf_, false, false, false);
    }
    void evaluate_security(int sec_id, const Bar& bar, bool complete) override {
        OtherSymbolVwapHarness::evaluate_security(sec_id, bar, complete);
        if (implicit.size() < values.size())
            implicit.push_back(vwap.compute(bar.close, bar.volume, bar.timestamp));
    }

    ta::VWAP vwap;
    std::vector<double> implicit;
};

void test_requested_session_open_and_short_day() {
    const auto evening = utc_ms(2025, 6, 2, 19);
    const auto short_open = evening + 24 * kHour;
    const auto reopen = short_open + 24 * kHour;
    const auto next = reopen + 24 * kHour;
    // One hour before the halt, the evening open, local midnight, UTC
    // midnight, then one print in each of three successive sessions.
    const std::vector<Bar> hours{
        {2, 2, 2, 2, 1, evening - 2 * kHour},
        {6, 6, 6, 6, 1, evening},
        {10, 10, 10, 10, 1, evening + 3 * kHour},
        {14, 14, 14, 14, 1, evening + 5 * kHour},
        {18, 18, 18, 18, 1, short_open},
        {22, 22, 22, 22, 1, reopen},
        {26, 26, 26, 26, 1, next},
    };
    std::vector<std::int64_t> closes;
    for (const Bar& bar : hours) closes.push_back(bar.timestamp + kHour);
    std::vector<Bar> chart;
    append_session(chart, hours.front().timestamp, 76, 1, 1, 1);

    // Only this daily bar joins the short session and the reopen. With the
    // symbol's clock the reopen gives (18 + 22) / 2 = 20 instead of 22.
    // With a timestamp alone it still gives 22.
    const Bar daily{18, 22, 18, 22, 2, short_open};
    const auto end = next - kHour;
    for (const int days : {0, 1}) {
        SessionVwapHarness h;
        const char* row = days ? "short day" : "evening open";
        if (!h.set_symbol_facts(h.key, "timezone", "UTC+2")
            || !h.set_symbol_facts(h.key, "session", "2100-2000")
            || !h.set_symbol_feed(h.key, "60", hours.data(), closes.data(),
                                  static_cast<int>(hours.size()))
            || (days && !h.set_symbol_feed(h.key, "D", &daily, &end, days))) {
            std::printf("FAIL: %s NOT COMPARED: setup error '%s', want none\n",
                        row, h.last_error().c_str());
            ++failures;
            continue;
        }
        h.run(chart.data(), static_cast<int>(chart.size()), "15", "15");
        if (!h.last_error().empty() || h.values.size() != hours.size()
            || h.implicit.size() != hours.size()) {
            std::printf("FAIL: %s NOT COMPARED: error '%s', counts %zu/%zu, want none and %zu each\n",
                        row, h.last_error().c_str(), h.values.size(), h.implicit.size(), hours.size());
            ++failures;
            continue;
        }
        const double utc_day[] = {2, 4, 6, 14, 16, 22, 26};
        const double session_day[] = {2, 6, 8, 10, 18, days ? 20.0 : 22.0, 26};
        for (std::size_t i = 0; i < hours.size(); ++i) {
            if (h.opens[i] != hours[i].timestamp) {
                std::printf("FAIL: %s NOT COMPARED: open %lld, want %lld\n", row,
                            static_cast<long long>(h.opens[i]), static_cast<long long>(hours[i].timestamp));
                ++failures;
            } else if (h.implicit[i] != utc_day[i] || h.values[i] != session_day[i]) {
                std::printf("FAIL: %s bar %zu: implicit %.17g, want %.17g; explicit %.17g, want %.17g\n",
                            row, i, h.implicit[i], utc_day[i], h.values[i], session_day[i]);
                ++failures;
            }
        }
    }
}

void test_requested_daily_boundary() {
    const char* row = "requested daily boundary";
    // Both clocks use UTC. The requested daily bars open at 22:00,
    // two hours before the chart starts a new day.
    const auto open = utc_ms(2025, 6, 2, 22);
    const std::vector<Bar> hours{
        {10, 10, 10, 10, 1, open - 2 * kHour},
        {16, 16, 16, 16, 2, open - kHour},
        {30, 34, 28, 28, 3, open},
        {38, 38, 38, 38, 1, open + kHour},
        {44, 44, 44, 44, 2, open + 2 * kHour},
    };
    std::vector<std::int64_t> closes;
    for (const Bar& bar : hours) closes.push_back(bar.timestamp + kHour);
    const Bar daily[] = {{10, 16, 10, 16, 3, open - 24 * kHour},
                         {30, 44, 28, 44, 6, open}};
    const std::int64_t ends[] = {open, open + 24 * kHour};
    std::vector<Bar> chart;
    append_session(chart, hours.front().timestamp, 6, 1, 1, 1);

    SessionVwapHarness h;
    strategy_set_syminfo_timezone(static_cast<pf_strategy_t>(&h), "UTC");
    strategy_set_syminfo_session(static_cast<pf_strategy_t>(&h), "0000-0000");
    if (!h.set_symbol_facts(h.key, "timezone", "UTC")
        || !h.set_symbol_facts(h.key, "session", "0000-0000")
        || !h.set_symbol_feed(h.key, "60", hours.data(), closes.data(),
                              static_cast<int>(hours.size()))
        || !h.set_symbol_feed(h.key, "D", daily, ends, 2)) {
        std::printf("FAIL: %s NOT COMPARED: setup error '%s', want none\n",
                    row, h.last_error().c_str());
        ++failures;
        return;
    }
    h.run(chart.data(), static_cast<int>(chart.size()), "15", "15");
    if (!h.last_error().empty() || h.values.size() != hours.size()) {
        std::printf("FAIL: %s NOT COMPARED: error '%s', count %zu, want none and %zu\n",
                    row, h.last_error().c_str(), h.values.size(), hours.size());
        ++failures;
        return;
    }
    const double want[] = {
        10,  // 20:00: 10 * 1 / 1
        14,  // 21:00: (10 * 1 + 16 * 2) / 3 ends the old day.
        30,  // 22:00: (34 + 28 + 28) / 3 starts the new day.
        32,  // 23:00: (30 * 3 + 38 * 1) / (3 + 1)
        36,  // 00:00: (30 * 3 + 38 * 1 + 44 * 2) / 6 crosses chart midnight.
    };
    for (std::size_t i = 0; i < hours.size(); ++i) {
        if (h.opens[i] != hours[i].timestamp) {
            std::printf("FAIL: %s NOT COMPARED: open %lld, want %lld\n", row,
                        static_cast<long long>(h.opens[i]), static_cast<long long>(hours[i].timestamp));
            ++failures;
        } else if (h.values[i] != want[i]) {
            std::printf("FAIL: %s bar %zu: explicit %.17g, want %.17g\n", row, i, h.values[i], want[i]);
            ++failures;
        }
    }
}

}  // namespace

int main() {
    test_other_symbol_keeps_its_nominal_day();
    test_requested_session_open_and_short_day();
    test_requested_daily_boundary();
    if (failures) {
        std::printf("%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("test_requested_vwap_other_symbol passed.\n");
    return 0;
}
