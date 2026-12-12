#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

using namespace pineforge;

namespace {

constexpr int quarters_per_day = 96;
constexpr std::int64_t quarter_ms = 15 * 60 * 1000;
constexpr std::int64_t day_ms = quarters_per_day * quarter_ms;
constexpr std::int64_t monday = 11 * day_ms;  // Monday after the second Sunday of 1970.

struct Feed {
    std::array<Bar, 14> daily{};
    std::vector<Bar> quarters;

    Feed() {
        for (std::size_t d = 0; d < daily.size(); ++d) {
            for (int q = 0; q < quarters_per_day; ++q) {
                const double price = 300 + 100 * static_cast<int>(3 * d % 17) + (17 * q % 97);
                const auto stamp = monday + static_cast<std::int64_t>(d) * day_ms + q * quarter_ms;
                quarters.push_back({price, price, price, price, 1, stamp});
                auto& day = daily[d];
                if (q == 0) {
                    day = quarters.back();
                } else {
                    day.high = std::max(day.high, price);
                    day.low = std::min(day.low, price);
                    day.close = price;
                    day.volume += 1;
                }
            }
        }
    }
};

struct Reading {
    std::int64_t day_open;
    double week_close;
    Bar half_hour;
    double confirmed_close;
};

struct DailyRequests final : source::PineStrategyHost {
    double week_close = na<double>();
    double confirmed_close = na<double>();
    Bar half_hour{};
    std::vector<Reading> reads;
    const char* target = "W";
    bool ahead = true;
    bool native = false;
    CalendarPeriod period = CalendarPeriod::NONE;

    DailyRequests() {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_type("crypto");
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, target, input_tf_, ahead, false, false);
        register_security_eval(1, "30", input_tf_, false, false, false);
    }

    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (id == 0) {
            week_close = bar.close;
            if (complete) confirmed_close = bar.close;
        }
        if (id == 1) half_hour = bar;
    }

    void on_source_bar(const Bar& bar) override {
        if (reads.empty() && !security_eval_states_.empty()) {
            const auto& agg = security_eval_states_.front().aggregator;
            native = agg.has_native_periods();
            period = agg.calendar_period();
        }
        reads.push_back({bar.timestamp, week_close, half_hour, confirmed_close});
    }
};

int not_compared(const std::string& reason) {
    for (const char* row : {"R1", "R2", "R3"})
        std::fprintf(stderr, "%s NOT COMPARED: %s\n", row, reason.c_str());
    return 1;
}

int check_close(const char* row, std::size_t day, double actual, double expected) {
    const bool ok = actual == expected || (is_na(expected) && is_na(actual));
    std::printf("%s day=%zu %s close expected=%g actual=%g\n",
                row, day, ok ? "PASS" : "FAIL", expected, actual);
    return ok ? 0 : 1;
}

bool aligned(const char* row, const DailyRequests& host, const std::vector<Bar>& chart,
             CalendarPeriod period) {
    if (!host.last_error().empty() || host.reads.size() != chart.size()
        || !host.native || host.period != period) {
        std::fprintf(stderr, "%s NOT COMPARED: expected %zu chart reads, native=1 period=%d; "
                     "actual %zu native=%d period=%d error='%s'\n", row, chart.size(),
                     int(period), host.reads.size(), host.native, int(host.period),
                     host.last_error().c_str());
        return false;
    }
    for (std::size_t i = 0; i < chart.size(); ++i) {
        if (host.reads[i].day_open == chart[i].timestamp) continue;
        std::fprintf(stderr, "%s NOT COMPARED: chart open expected=%lld actual=%lld\n", row,
                     static_cast<long long>(chart[i].timestamp),
                     static_cast<long long>(host.reads[i].day_open));
        return false;
    }
    return true;
}

int short_week(const char* type, bool listed, bool ahead) {
    // Each daily stamp is 17:00 New York on the evening before its trading
    // date. April 11 has a bar; April 18 does not. The next stamp is April 20.
    constexpr std::int64_t april6 = 1'743'973'200'000;  // 2025-04-06 21:00 UTC
    std::vector<Bar> chart, quarters;
    for (const int date : {6, 7, 8, 9, 10, 13, 14, 15, 16, 20, 21}) {
        const auto stamp = april6 + (date - 6) * day_ms;
        const double close = 100 + date;
        chart.push_back({close, close, close, close, 2, stamp});
        for (const int q : {4, 95})
            quarters.push_back({close, close, close, close, 1, stamp + q * quarter_ms});
    }
    DailyRequests host;
    host.ahead = ahead;
    host.set_syminfo_timezone("America/New_York");
    host.set_syminfo_session("1800-1700");
    host.set_syminfo_type(type);
    // Use the ordinary evaluator in both modes so the control observes real
    // completions as well as the price visible while the week is forming.
    host.set_syminfo_metadata("historical_security_lookahead_projection", 0);
    if (listed) {
        // A dated roster lists every session of these weeks, 18:00 to 17:00,
        // and omits the Friday without a bar (stamp 17); one more session
        // bounds the last week.
        std::vector<std::pair<std::int64_t, std::int64_t>> sessions;
        for (const int date : {6, 7, 8, 9, 10, 13, 14, 15, 16, 20, 21, 22, 23, 24, 27}) {
            const auto stamp = april6 + (date - 6) * day_ms;
            sessions.emplace_back(stamp + 4 * quarter_ms, stamp + day_ms);
        }
        host.set_syminfo_metadata("symbol_calendar_days", static_cast<double>(sessions.size()));
        for (std::size_t i = 0; i < sessions.size(); ++i) {
            const auto index = std::to_string(i);
            host.set_syminfo_metadata("symbol_calendar_open:" + index,
                                      static_cast<double>(sessions[i].first));
            host.set_syminfo_metadata("symbol_calendar_close:" + index,
                                      static_cast<double>(sessions[i].second));
        }
    }
    const char* row = ahead ? "short-week-ahead" : listed ? "short-week-listed" : "short-week-unlisted";
    if (!host.set_aux_security_feed(quarters.data(), static_cast<int>(quarters.size()), "15")) {
        std::fprintf(stderr, "%s NOT COMPARED: expected accepted quarter-hour feed, got '%s'\n",
                     row, host.last_error().c_str());
        return 1;
    }
    host.run(chart.data(), static_cast<int>(chart.size()), "1D", "1D");
    if (!aligned(row, host, chart, CalendarPeriod::WEEK)) return 1;
    int failures = check_close("full-week", 3, host.reads[3].confirmed_close, na<double>());
    failures += check_close("full-week", 4, host.reads[4].confirmed_close, 110);
    failures += check_close(row, 7, host.reads[7].confirmed_close, 110);
    // Row 8 is the short week's Thursday. With the roster: TradingView weekly
    // reading W2, a week whose calendar omits its last weekday completes on its
    // last listed session's daily bar. Without it: TradingView weekly reading
    // W3, a week whose last scheduled session has no print completes on the
    // next week's first bar. Read ahead, the forming week already shows Thursday.
    failures += check_close(row, 8, host.reads[8].confirmed_close, listed || ahead ? 116 : 110);
    failures += check_close(row, 9, host.reads[9].confirmed_close, 116);
    failures += check_close(row, 9, host.reads[9].week_close, ahead ? 120 : 116);
    return failures;
}

int sparse_two_day_ratio() {
    // A two-day duration in minutes uses the fixed ratio grid. Each daily
    // stamp is a late open. The two sparse minutes do not reach session end.
    constexpr auto minute = quarter_ms / 15;
    std::vector<Bar> chart, days;
    for (int d = 0; d < 3; ++d) {
        const auto open = monday + d * day_ms + (19 * 60 + 31) * minute;
        const double price = 10 + d;
        days.push_back({price, price, price, price, 2, open});
        for (const int offset : {0, 5})
            chart.push_back({price, price, price, price, 1, open + offset * minute});
    }
    DailyRequests host;
    host.target = "2880";
    host.ahead = false;
    host.set_syminfo_session("1930-1945");
    host.set_syminfo_type("cfd");
    const char* row = "sparse-two-day-ratio";
    if (!host.set_native_security_feed("D", days.data(), static_cast<int>(days.size()))) {
        std::fprintf(stderr, "%s NOT COMPARED: expected accepted daily feed, got '%s'\n",
                     row, host.last_error().c_str());
        return 1;
    }
    host.run(chart.data(), static_cast<int>(chart.size()), "1", "1");
    if (!aligned(row, host, chart, CalendarPeriod::NONE)) return 1;
    int failures = check_close(row, 1, host.reads[1].week_close, na<double>());
    failures += check_close(row, 2, host.reads[2].week_close, 10);
    failures += check_close(row, 3, host.reads[3].week_close, 10);
    failures += check_close(row, 4, host.reads[4].week_close, 11);
    return failures;
}

} // namespace

int main() {
    const Feed feed;
    DailyRequests requests;
    if (!requests.set_aux_security_feed(feed.quarters.data(),
                                        static_cast<int>(feed.quarters.size()), "15"))
        return not_compared("quarter-hour input expected=accepted actual=refused: "
                            + requests.last_error());
    requests.run(feed.daily.data(), static_cast<int>(feed.daily.size()), "1D", "1D");
    if (!requests.last_error().empty())
        return not_compared("daily run expected=success actual=" + requests.last_error());
    if (requests.reads.size() != feed.daily.size())
        return not_compared("daily count expected=" + std::to_string(feed.daily.size())
                            + " actual=" + std::to_string(requests.reads.size()));
    for (std::size_t d = 0; d < feed.daily.size(); ++d) {
        if (requests.reads[d].day_open != feed.daily[d].timestamp)
            return not_compared("daily timestamp expected=" + std::to_string(feed.daily[d].timestamp)
                                + " actual=" + std::to_string(requests.reads[d].day_open));
    }

    int failures = 0;
    for (std::size_t d = 0; d < feed.daily.size(); ++d) {
        const auto& read = requests.reads[d];
        if (d % 7 != 6) {
            // R1: own symbol, weekly close on historical daily bars, lookahead on, gaps off,
            // no offset. Each Monday through Saturday reads the following Sunday's close.
            // measured on TradingView with owned scripts (2026-12-03)
            failures += check_close("R1", d, read.week_close, feed.daily[d - d % 7 + 6].close);
        } else {
            // R2: own symbol, weekly close on historical daily bars, lookahead on, gaps off,
            // no offset. Each Sunday reads its own week's final close.
            // measured on TradingView with owned scripts (2026-12-03)
            failures += check_close("R2", d, read.week_close, feed.daily[d].close);
        }
        // R3: own symbol, half-hour close on historical daily bars, lookahead off, gaps off,
        // no offset. The last half-hour opens on the penultimate quarter and ends at the daily close.
        // measured on TradingView with owned scripts (2026-12-03)
        const auto expected_open = feed.quarters[(d + 1) * quarters_per_day - 2].timestamp;
        const bool ok = read.half_hour.timestamp == expected_open
            && read.half_hour.close == feed.daily[d].close;
        std::printf("R3 day=%zu %s open expected=%lld actual=%lld close expected=%g actual=%g\n",
                    d, ok ? "PASS" : "FAIL", static_cast<long long>(expected_open),
                    static_cast<long long>(read.half_hour.timestamp),
                    feed.daily[d].close, read.half_hour.close);
        if (!ok) ++failures;
    }
    failures += short_week("cfd", false, false);
    failures += short_week("futures", true, false);
    failures += short_week("cfd", false, true);
    failures += sparse_two_day_ratio();
    return failures == 0 ? 0 : 1;
}
