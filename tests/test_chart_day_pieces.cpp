#include <pineforge/pineforge.h>
#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp step = 1'800'000;
constexpr Stamp day = 48 * step;
constexpr Stamp start = 1'893'542'400'000 + 16 * step;

struct Chart final : source::PineStrategyHost {
    struct Row {
        Stamp at, open;
        bool change, first, last;
        double confirmed;
    };
    std::vector<Row> rows;
    double confirmed = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) confirmed = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        const auto& tz = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        const auto open = pine_time(bar.timestamp, "D", "", "", session_timeframe(), tz, hours);
        const bool change = !rows.empty() && tf_change(rows.back().at, bar.timestamp, "D", tz, hours);
        rows.push_back({bar.timestamp, open, change, session_isfirstbar_, session_islastbar_, confirmed});
    }
};

bool read(Chart& chart, int result, std::initializer_list<Stamp> stamps) {
    if (result != 0) {
        std::cerr << "NOT COMPARED: expected setter result 0, got " << result << '\n';
        return false;
    }
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session("0800-1100:23456");
    std::vector<Bar> bars;
    for (const auto stamp : stamps) {
        const double price = 40 + static_cast<double>(bars.size());
        bars.push_back({price, price, price, price, 1, stamp});
    }
    chart.run(bars.data(), static_cast<int>(bars.size()), "30", "30");
    if (chart.last_run_status() || !chart.last_error().empty() || chart.rows.size() != bars.size()) {
        std::cerr << "NOT COMPARED: expected status 0, no error and " << bars.size()
                  << " bars, got " << chart.last_run_status() << ", '" << chart.last_error()
                  << "' and " << chart.rows.size() << " bars\n";
        return false;
    }
    for (std::size_t i = 0; i < bars.size(); ++i) {
        if (chart.rows[i].at != bars[i].timestamp) {
            std::cerr << "NOT COMPARED: expected bar " << bars[i].timestamp
                      << ", got " << chart.rows[i].at << '\n';
            return false;
        }
    }
    return true;
}

bool piece_edges() {
    Chart chart;
    const auto result = strategy_add_syminfo_session_holiday(static_cast<BacktestEngine*>(&chart), 20300103);
    if (!read(chart, result, {start, start + 5 * step, start + day, start + day + 2 * step,
                              start + 2 * day, start + 2 * day + 5 * step})) return false;
    // Rule: each piece has its own first and last bar even when both pieces share a day; made-up dates and prices
    const auto& rows = chart.rows;
    if (rows[2].first && rows[3].last && rows[4].first && rows[5].last) return true;
    std::cerr << "FAIL: expected first/last for each piece 1/1 and 1/1, got "
              << rows[2].first << '/' << rows[3].last << " and "
              << rows[4].first << '/' << rows[5].last << '\n';
    return false;
}

bool piece_day() {
    Chart chart;
    const auto result = strategy_add_syminfo_session_holiday(static_cast<BacktestEngine*>(&chart), 20300103);
    if (!read(chart, result, {start, start + 5 * step, start + day, start + day + 2 * step,
                              start + 2 * day, start + 2 * day + 5 * step})) return false;
    // Rule: a holiday's piece and the next session are one trading day; made-up dates and prices
    const auto& rows = chart.rows;
    if (rows[2].change && !rows[4].change && rows[4].open == rows[2].open) return true;
    std::cerr << "FAIL: expected day changes 1/0 and one daily open, got " << rows[2].change << '/'
              << rows[4].change << " and opens " << rows[2].open << '/' << rows[4].open << '\n';
    return false;
}

bool missing_day() {
    Chart chart;
    const auto result = strategy_add_syminfo_session_correction(
        static_cast<BacktestEngine*>(&chart), 20300103, "0800-0900");
    if (!read(chart, result, {start, start + 5 * step, start + day, start + day + step,
                              start + day + 2 * step, start + 2 * day})) return false;
    // Rule: an unowned bar has no daily open or change; made-up dates and prices. The day before had
    // no print at its close, so the bar at the early one is trading behind it (docs/pages/mtf.md).
    // Behind it the next day begins without a change. Recorded on TradingView with bars behind
    // an early close, on a chart of the regular hours.
    // expectation corrected: 1 -> 0, because the value before was taken from a recording with
    // early and late bars, whose hours hold each of them.
    const auto& rows = chart.rows;
    if (is_na(rows[4].open) && !rows[4].change && !rows[5].change
        && rows[3].confirmed == 43 && rows[4].confirmed == 43) return true;
    std::cerr << "FAIL: expected missing open, changes 0/0, confirmed 43/43; got "
              << rows[4].open << ", " << rows[4].change << '/' << rows[5].change << ", "
              << rows[3].confirmed << '/' << rows[4].confirmed << '\n';
    return false;
}

bool early_print() {
    Chart chart;
    const auto result = strategy_add_syminfo_session_correction(
        static_cast<BacktestEngine*>(&chart), 20300103, "0800-0900");
    if (!read(chart, result, {start, start + 5 * step, start + 6 * step, start + day, start + day + step,
                              start + day + 2 * step, start + 2 * day})) return false;
    // Rule: the bar at the early close, with no other behind it on that date, is the print there and
    // belongs to the day that ends, where the day before ended with its print as well
    // (docs/pages/mtf.md); made-up dates and prices. What comes behind such a bar has no day: that
    // is in short_friday.
    const auto& rows = chart.rows;
    if (rows[5].open == rows[4].open && !is_na(rows[5].open) && !rows[5].change && rows[6].change
        && rows[4].confirmed == 42 && rows[5].confirmed == 45) return true;
    std::cerr << "FAIL: expected the daily open " << rows[4].open << ", changes 0/1, confirmed 42/45; got "
              << rows[5].open << ", " << rows[5].change << '/' << rows[6].change << ", "
              << rows[4].confirmed << '/' << rows[5].confirmed << '\n';
    return false;
}

constexpr std::array<const char*, 5> periods{"D", "2D", "3D", "4D", "5D"};

struct DayChanges final : source::PineStrategyHost {
    struct Row {
        Stamp at, open;
        std::array<bool, periods.size()> changed;
    };
    std::vector<Row> rows;

    void on_source_bar(const Bar& bar) override {
        const auto& tz = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        Row row{bar.timestamp, pine_time(bar.timestamp, "D", "", "", session_timeframe(), tz, hours), {}};
        for (std::size_t i = 0; i < periods.size(); ++i)
            row.changed[i] = tf_change(prev_bar_timestamp_, bar.timestamp, periods[i], tz, hours);
        rows.push_back(row);
    }
};

enum class Gap { None, AfterClose, BeforeOpen, Overnight };

bool short_friday(const std::string& scenario, Gap gap, int days_off) {
    // 1 January was a Friday. Through 26 November there are 47 full weeks and one Friday.
    const std::size_t before = 47 * 5 + 1 - days_off;
    const auto name = scenario + " (" + std::to_string(before) + " trading days through Friday)";
    DayChanges chart;
    const bool night = gap == Gap::Overnight;
    chart.set_syminfo_timezone("America/New_York");
    chart.set_syminfo_session(night ? "1700-1600" : "0930-1600");
    chart.set_syminfo_type("stock");
    bool ready = chart.add_session_correction(20211126, night ? "1700-1300" : "0930-1300");
    // November starts on Monday. Take earlier weekdays off to move the period boundaries.
    for (int i = 0; i < days_off; ++i)
        ready &= chart.add_session_holiday(20211101 + i + 2 * (i / 5));
    if (!ready) {
        std::cerr << name << " NOT COMPARED: expected accepted dates, got a rejection\n";
        return false;
    }

    // Local midnight is 05:00 UTC. An overnight day starts at 17:00 the evening before.
    constexpr Stamp hour = 3'600'000, quarter = hour / 4;
    constexpr Stamp friday = native_calendar::native_civil_days(2021, 11, 26) * day + 5 * hour;
    constexpr Stamp close = friday + 13 * hour;
    const Stamp open = friday + (night ? -7 * hour : 9 * hour + 2 * quarter);
    const Stamp monday = open + 3 * day;
    std::vector<Bar> bars;
    const auto add = [&](Stamp at) { bars.push_back({40, 40, 40, 40, 1, at}); };
    add(open);
    add(close - quarter);
    if (gap == Gap::AfterClose || night) {
        add(close);
        add(close + quarter);
    }
    if (gap == Gap::BeforeOpen) add(monday - quarter);
    add(monday);
    add(monday + quarter);
    chart.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (chart.last_run_status() || !chart.last_error().empty() || chart.rows.size() != bars.size()) {
        std::cerr << name << " NOT COMPARED: expected status 0, no error and " << bars.size()
                  << " bars, got " << chart.last_run_status() << ", '" << chart.last_error()
                  << "' and " << chart.rows.size() << " bars\n";
        return false;
    }
    for (std::size_t i = 0; i < bars.size(); ++i) {
        if (chart.rows[i].at != bars[i].timestamp) {
            std::cerr << name << " NOT COMPARED: expected bar " << bars[i].timestamp
                      << ", got " << chart.rows[i].at << '\n';
            return false;
        }
    }

    bool ok = true;
    for (const auto& row : chart.rows) {
        // Outside hours there is no daily open, but the longer periods continue.
        const Stamp daily = row.at < close ? open : row.at < monday ? na<Stamp>() : monday;
        if (row.open != daily) {
            std::cerr << name << " FAIL at " << row.at << ": expected daily open " << daily
                      << ", got " << row.open << '\n';
            ok = false;
        }
        // Monday starts a new day, and a new group after a whole number of groups. Behind a
        // bar that came after Friday's early close timeframe.change("D") doesn't show the
        // day: recorded on TradingView by day, and the night goes by the same rule.
        // expectation corrected: 1 -> 0 there, because the bar before has no day.
        const bool no_day_before = gap == Gap::AfterClose || night;
        for (std::size_t i = 0; i < periods.size(); ++i) {
            const bool want = row.at == monday && before % (i + 1) == 0 && !(i == 0 && no_day_before);
            if (row.changed[i] == want) continue;
            std::cerr << name << " FAIL at " << row.at << ": expected " << periods[i]
                      << " change " << want << ", got " << row.changed[i] << '\n';
            ok = false;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = piece_edges();
    ok &= piece_day();
    ok &= missing_day();
    ok &= early_print();
    // Trading dates through Friday: 236 starts 2D and 4D on Monday, 235 starts
    // 5D, 234 starts 2D and 3D, and 228 starts 2D, 3D and 4D together.
    for (const int off : {0, 1, 2, 8}) {
        ok &= short_friday("after Friday's close", Gap::AfterClose, off);
        ok &= short_friday("regular bars only", Gap::None, off);
    }
    ok &= short_friday("before Monday's open", Gap::BeforeOpen, 8);
    ok &= short_friday("overnight session", Gap::Overnight, 8);
    return ok ? 0 : 1;
}
