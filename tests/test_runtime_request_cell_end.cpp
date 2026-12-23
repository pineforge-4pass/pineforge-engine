#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <optional>
#include <vector>

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60'000;
constexpr auto day = 1440 * minute;
constexpr auto start = 4 * day;
constexpr char anchored[] = "0930-1200A0900U1300-1600";

Bar at(int minutes, double price) {
    return {price, price, price, price, 1, start + minutes * minute};
}

struct Site {
    double value = na<double>();
    std::vector<double> history;

    void publish(const Bar& bar) {
        value = bar.close;
        history.push_back(value);
    }
};

struct Host final : source::PineStrategyHost {
    struct Read { std::int64_t time; double known, runtime; };
    std::vector<Read> reads;
    Site known, runtime;
    std::optional<source::PineRuntimeSecurityCursor> cursor;
    const char* target = "60";
    bool gaps = false;

    explicit Host(const char* session) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(session);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, target, input_tf_, false, gaps);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) known.publish(bar);
    }
    void on_source_bar(const Bar& bar) override {
        if (!cursor) cursor.emplace(make_runtime_security_cursor(target, false, gaps, false));
        if (gaps) runtime.value = na<double>();
        const auto i = static_cast<std::uint64_t>(reads.size());
        cursor->feed({bar, i, i + 1}, [&](const Bar& requested, bool complete) {
            if (complete) runtime.publish(requested);
        }, [] {});
        reads.push_back({bar.timestamp, known.value, runtime.value});
    }

    bool check(const char* row, const std::vector<Bar>& bars, const std::vector<double>& expected,
               const std::vector<double>& history) const {
        if (!last_error().empty() || reads.size() != bars.size() || bars.size() != expected.size()) {
            std::cerr << "NOT COMPARED " << row << ": expected " << expected.size()
                      << " bars and reads without error, got " << bars.size() << " bars, "
                      << reads.size() << " reads, error='" << last_error() << "'\n";
            return false;
        }
        for (std::size_t i = 0; i < bars.size(); ++i) {
            const auto& read = reads[i];
            if (read.time != bars[i].timestamp) {
                std::cerr << "NOT COMPARED " << row << ": expected stamp " << bars[i].timestamp
                          << ", got " << read.time << '\n';
                return false;
            }
            const auto matches = [&](double x) { return is_na(expected[i]) ? is_na(x) : x == expected[i]; };
            if (!matches(read.known) || !matches(read.runtime)) {
                std::cerr << "FAIL " << row << " bar " << i << ": expected " << expected[i]
                          << ", registered " << read.known << ", runtime " << read.runtime << '\n';
                return false;
            }
        }
        if (known.history == history && runtime.history == history) return true;
        std::cerr << "FAIL " << row << ": expected " << history.size()
                  << " ordered completions, registered " << known.history.size()
                  << ", runtime " << runtime.history.size() << '\n';
        return false;
    }
};

bool batch(const char* row, const char* session, const char* chart, const std::vector<Bar>& bars,
           const std::vector<double>& expected, const std::vector<double>& history,
           const SessionDates& dates = {}, const char* target = "60", const char* type = nullptr,
           bool gaps = false, bool another_date_listed = false) {
    Host host(session);
    host.target = target;
    host.gaps = gaps;
    if (type) host.set_syminfo_type(type);
    // A holiday after the bars.
    if ((!dates.empty() && !host.set_symbol_calendar(dates))
        || (another_date_listed && !host.add_session_holiday(19700202))) {
        std::cerr << "NOT COMPARED " << row << ": expected " << dates.size()
                  << " scheduled days, got calendar rejection: " << host.last_error() << '\n';
        return false;
    }
    host.run(bars.data(), static_cast<int>(bars.size()), chart, chart);
    return host.check(row, bars, expected, history);
}

bool uneven_hour() {
    constexpr auto session = "0900-1600";
    const std::vector<Bar> bars{at(540, 10), at(585, 20), at(630, 30), at(675, 40),
                                at(720, 50), at(1440 + 540, 60)};
    // 09:45 < 10:00: one input cannot prove an hour.
    TimeframeAggregator count("60", "45", "UTC", session);
    if (count.feed(bars.front()).is_complete) {
        std::cerr << "FAIL 45 to 60: expected the first input to leave its hour open\n";
        return false;
    }
    // The run has no finer bars: an hour is put together from the chart bars
    // that open in it (test_request_no_multiple.cpp). Their ends (10:30, 11:15,
    // 12:00) each cross one hour, and tomorrow's open ends the last one.
    return batch("45 to 60", session, "45", bars, {na<double>(), 20, 30, 40, 50, 50},
                 {20, 30, 40, 50}, {}, "60", "stock");
}

bool live() {
    Host host(anchored);
    // The warmup hour lacks its last child. The next bar ends both hours.
    const Bar warmup = at(15 * 60, 5);
    const auto first = at(1440 + 9 * 60 + 30, 10);
    if (!host.stream_begin(&warmup, 1, "30", "30")
        || !host.stream_push_tick({first.timestamp + 15 * minute, 1, first.close, 1})) {
        std::cerr << "NOT COMPARED live: expected a warmup and one print, got '"
                  << host.last_error() << "'\n";
        return false;
    }
    if (host.reads.size() != 1) {
        std::cerr << "FAIL live: expected only the warmup read before the hour ended, got "
                  << host.reads.size() << '\n';
        return false;
    }
    if (!host.stream_advance_time(first.timestamp + 30 * minute)) {
        std::cerr << "NOT COMPARED live: expected clock advance, got '" << host.last_error() << "'\n";
        return false;
    }
    const bool ok = host.check("live", {warmup, first}, {na<double>(), 10}, {5, 10});
    if (!host.stream_end()) {
        std::cerr << "NOT COMPARED live: expected stream end, got '" << host.last_error() << "'\n";
        return false;
    }
    return ok;
}
} // namespace

int main() {
    const double missing = na<double>();
    const std::vector<Bar> pair{at(570, 10), at(600, 20)};
    bool ok = batch("anchored open", anchored, "30", pair, {10, 10}, {10});
    ok &= batch("full hour", "0930-1600", "30", pair, {missing, 20}, {20});
    const std::vector<Bar> short_day{at(540, 10), at(570, 20), at(600, 30), at(630, 40),
                                     at(660, 50), at(690, 60), at(720, 70), at(750, 80), at(1440 + 540, 90)};
    // Stock: 09:00 + 8 half hours = 13:00. Tomorrow's 09:00 proves 12:30
    // was the last input: publish its 80 there, then hold 80 at the reopen.
    ok &= batch("early close 1440", "0900-1600", "30", short_day,
                {missing, missing, missing, missing, missing, missing, missing, 80, 80},
                {80}, {}, "1440", "stock");
    // CFD: no inferred short day. 13:00 < 16:00, so only tomorrow's first bar delivers 80.
    ok &= batch("cfd close 1440", "0900-1600", "30", short_day,
                {missing, missing, missing, missing, missing, missing, missing, missing, 80},
                {80}, {}, "1440", "cfd");
    // Nor for a stock whose list names another date.
    ok &= batch("another date listed 1440", "0900-1600", "30", short_day,
                {missing, missing, missing, missing, missing, missing, missing, missing, 80},
                {80}, {}, "1440", "stock", false, true);
    // Listed, 13:00 is that day's close: 12:30 publishes 80, and the reopen holds it.
    ok &= batch("listed early close 1440", "0900-1600", "30", short_day,
                {missing, missing, missing, missing, missing, missing, missing, 80, 80}, {80},
                {{start + 540 * minute, start + 780 * minute},
                 {start + day + 540 * minute, start + day + 960 * minute}}, "1440", "stock");
    // 09:30 + 390 minutes = 16:00, the clipped 1440 close. Each
    // input finishes its own day, so both closes appear even with gaps on.
    ok &= batch("one input per 1440", "0930-1600", "390",
                {at(570, 10), at(1440 + 570, 20)}, {10, 20}, {10, 20}, {}, "1440", nullptr, true);
    // Each window lasts 150 minutes, shorter than both 240 and 1440.
    // 09:00 closes at 11:30; the comma restarts both clocks at 12:30
    // for the 15:00 close. Two completions per day for three days, no gaps.
    ok &= batch("one input per 1440 window", "0900-1130,1230-1500", "240",
                {at(540, 10), at(750, 20), at(1440 + 540, 30), at(1440 + 750, 40),
                 at(2880 + 540, 50), at(2880 + 750, 60)},
                {10, 20, 30, 40, 50, 60}, {10, 20, 30, 40, 50, 60}, {}, "1440", nullptr, true);
    ok &= batch("last half hour", "0900-1530", "30",
                {at(900, 10), at(1440 + 540, 20)}, {10, 10}, {10});
    ok &= batch("late first print", "0900-1600", "30", pair, {10, 10}, {10});
    ok &= batch("dated half day", "0900-1600", "30",
                {at(720, 10), at(1440 + 540, 20)}, {10, 10}, {10},
                {{start + 540 * minute, start + 750 * minute},
                 {start + day + 540 * minute, start + day + 960 * minute}});
    // Lunch still ends the 11:00 bar at 11:30. Count from 12:30:
    // +1h ends at 13:30, +3h opens 15:30, +4h ends 16:30 (close 50).
    // The listing clips the last hour to 16:30-17:00 (close 60).
    constexpr auto split = "0900-1130,1230-1500";
    ok &= batch("listed split day", split, "30",
                {at(660, 10), at(750, 20), at(780, 30), at(930, 40), at(960, 50), at(990, 60)},
                {10, 10, 30, 30, 50, 60}, {10, 30, 50, 60},
                {{start + 540 * minute, start + 1020 * minute}});
    // With an earlier listing, 08:30 + 60 = 09:30: both inputs share the first hour.
    ok &= batch("listed split open", split, "30",
                {at(510, 10), at(540, 20)}, {missing, 20}, {20},
                {{start + 510 * minute, start + 1020 * minute}});
    ok &= batch("missing middle", "0900-1600", "15",
                {at(540, 10), at(570, 20), at(585, 30), at(600, 40)},
                {missing, missing, 30, 30}, {30});
    // The 11:00 hour ends inside the joined break. A script reads its close
    // of 11:15 (60) with the first bar after the break, 12:30, not at 11:15.
    ok &= batch("hour cut by a joined break", "0900-1130U1230-1500", "15",
                {at(600, 10), at(615, 20), at(630, 30), at(645, 40), at(660, 50), at(675, 60),
                 at(750, 70), at(765, 80), at(780, 90)},
                {missing, missing, missing, 40, 40, 40, 60, 80, 80}, {40, 60, 80});
    ok &= uneven_hour();
    ok &= live();
    return ok ? 0 : 1;
}
