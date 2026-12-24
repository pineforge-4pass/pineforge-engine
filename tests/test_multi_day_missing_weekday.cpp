#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

struct Daily final : source::PineStrategyHost {
    struct Read { std::int64_t stamp; double close; bool changed; };
    std::vector<Read> reads;
    double confirmed = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "8D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) confirmed = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        reads.push_back({bar.timestamp, confirmed,
                         tf_change(prev_bar_timestamp_, bar.timestamp, "8D",
                                   syminfo_.timezone, syminfo_.session)});
    }
};

struct EightDay final : source::PineStrategyHost {
    std::vector<Bar> bars;
    void on_source_bar(const Bar& bar) override { bars.push_back(bar); }
};

struct Changes final : source::PineStrategyHost {
    struct Row { std::int64_t open; bool one, two, three, week; };
    std::vector<Row> rows[3];

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "TEST:PEER", "1D", input_tf_, false, false, false);
        register_security_eval(1, "TEST:OTHER", "1D", input_tf_, false, false, false);
    }
    void read(int site, const Bar& bar) {
        auto& out = rows[site];
        const auto previous = out.empty() ? 0 : out.back().open;
        const auto changed = [&](const char* tf) {
            return tf_change(previous, bar.timestamp, tf, syminfo_.timezone, syminfo_.session);
        };
        out.push_back({bar.timestamp, changed("1D"), changed("2D"), changed("3D"), changed("1W")});
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        if (complete) read(site, bar);
    }
    void on_source_bar(const Bar& bar) override { read(2, bar); }
};

bool requested_changes(const std::vector<Bar>& bars, const SessionDates& weekdays) {
    Changes host;
    constexpr char hours[] = "0800-1600:23456";
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(hours);
    host.set_syminfo_type("stock");
    std::string listed;
    std::vector<Bar> other;
    std::vector<std::int64_t> ends, other_ends;
    for (const auto& [open, close] : weekdays) {
        listed += std::to_string(open) + "," + std::to_string(close) + "\n";
        if (open > bars.back().timestamp) continue;
        if (open != weekdays[2].first) ends.push_back(close);  // No Wednesday print on PEER.
        if (open == weekdays[3].first) continue;  // OTHER trades Wednesday but not Thursday.
        other.push_back({10, 10, 10, 10, 1, open});
        other_ends.push_back(close);
    }
    const auto install = [&](const char* symbol, const auto& feed, const auto& closes) {
        return host.set_symbol_facts(symbol, "timezone", "UTC")
            && host.set_symbol_facts(symbol, "session", hours)
            && host.set_symbol_facts(symbol, "type", "stock")
            && host.set_symbol_feed(symbol, "1D", feed.data(), closes.data(), static_cast<int>(feed.size()));
    };
    if (!host.set_syminfo_string("tickerid", "TEST:HOME") || !host.set_symbol_calendar(weekdays)
        || !host.set_symbol_facts("TEST:PEER", "session_calendar", listed)
        || !install("TEST:PEER", bars, ends) || !install("TEST:OTHER", other, other_ends)) {
        std::fprintf(stderr, "NOT COMPARED: expected accepted calendars and feeds, got '%s'\n",
                     host.last_error().c_str());
        return false;
    }
    host.run(bars.data(), static_cast<int>(bars.size()), "1D", "1D");
    for (int site = 0; site < 3; ++site) {
        const auto& input = site == 1 ? other : bars;
        const auto& rows = host.rows[site];
        if (host.last_run_status() || !host.last_error().empty() || rows.size() != input.size()) {
            std::fprintf(stderr, "NOT COMPARED site %d: want status 0, no error, %zu bars; got %d '%s' %zu\n",
                         site, input.size(), host.last_run_status(), host.last_error().c_str(), rows.size());
            return false;
        }
        // HOME and PEER count Jan 3 even without a print: 1 2 (3) 4 5 | 8 9 10 11 12 | 15.
        // Pairs begin on 1,3,5,9,11,15 (3 first seen on 4); triples on 1,4,9,12.
        // OTHER has no list, so count prints: 1 2 3 5 | 8 9 10 11 12 | 15.
        // Pairs begin on 1,3,8,10,12; triples on 1,5,10,15. Row 0 has no predecessor.
        // Every later row starts a day; the new weeks start on Mondays 8 and 15.
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const auto& r = rows[i];
            if (r.open != input[i].timestamp) {
                std::fprintf(stderr, "NOT COMPARED site %d row %zu: want open %lld, got %lld\n",
                             site, i, (long long)input[i].timestamp, (long long)r.open);
                return false;
            }
            const bool one = i != 0, week = i == 4 || i == 9;
            const bool two = site == 1 ? i == 2 || i == 4 || i == 6 || i == 8
                                       : i == 2 || i == 3 || i == 5 || i == 7 || i == 9;
            const bool three = site == 1 ? i == 3 || i == 6 || i == 9 : i == 2 || i == 5 || i == 8;
            if (r.one != one || r.two != two || r.three != three || r.week != week) {
                std::fprintf(stderr, "FAIL site %d row %zu: want 1D/2D/3D/1W %d/%d/%d/%d, got %d/%d/%d/%d\n",
                             site, i, one, two, three, week, r.one, r.two, r.three, r.week);
                return false;
            }
        }
    }
    return true;
}

// A holiday after the bars: that list says nothing about the days they miss.
constexpr std::int32_t later_holiday = 20350601;

bool run(const std::vector<Bar>& bars, const char* type, const SessionDates& dates,
         bool another_date_listed, std::size_t first_group_size) {
    const auto start = [&](source::PineStrategyHost& host, const char* tf) {
        host.set_syminfo_string("tickerid", "paper:loom");
        host.set_syminfo_timezone("UTC");
        host.set_syminfo_session("0800-1600:23456");
        host.set_syminfo_type(type);
        if ((!dates.empty() && !host.set_symbol_calendar(dates))
            || (another_date_listed && !host.add_session_holiday(later_holiday))) {
            std::fprintf(stderr, "NOT COMPARED %s %s: expected %zu dates or the holiday, list rejected\n",
                         type, tf, dates.size());
            return false;
        }
        host.run(bars.data(), static_cast<int>(bars.size()), "1D", tf);
        if (!host.last_error().empty() || host.symbol_calendar().size() != dates.size()) {
            std::fprintf(stderr, "NOT COMPARED %s %s: expected %zu dates and no error, got %zu '%s'\n",
                         type, tf, dates.size(), host.symbol_calendar().size(), host.last_error().c_str());
            return false;
        }
        return true;
    };

    Daily daily;
    EightDay chart;
    if (!start(daily, "1D") || !start(chart, "8D")) return false;
    if (daily.reads.size() != bars.size() || chart.bars.size() != 2) {
        std::fprintf(stderr, "NOT COMPARED %s: expected %zu daily and 2 chart bars, got %zu and %zu\n",
                     type, bars.size(), daily.reads.size(), chart.bars.size());
        return false;
    }
    for (std::size_t i = 0; i < bars.size(); ++i) {
        if (daily.reads[i].stamp != bars[i].timestamp) {
            std::fprintf(stderr, "NOT COMPARED %s: expected daily stamp %lld, got %lld\n",
                         type, (long long)bars[i].timestamp, (long long)daily.reads[i].stamp);
            return false;
        }
    }

    // multi_day_periods.hpp: the last trading date in the group supplies its close.
    const double close = bars[first_group_size - 1].close;
    // multi_day_periods.hpp: the next trading date opens the next chart bar.
    const auto next = bars[first_group_size].timestamp;
    bool ok = true;
    if (chart.bars[0].timestamp != bars.front().timestamp || chart.bars[0].close != close
        || chart.bars[1].timestamp != next) {
        std::fprintf(stderr, "FAIL %s chart: expected open/close/next %lld/%g/%lld, got %lld/%g/%lld\n",
                     type, (long long)bars.front().timestamp, close, (long long)next,
                     (long long)chart.bars[0].timestamp, chart.bars[0].close,
                     (long long)chart.bars[1].timestamp);
        ok = false;
    }
    for (std::size_t i = 0; i <= first_group_size; ++i) {
        const auto& read = daily.reads[i];
        // multi_day_periods.hpp: the request finishes on the group's eighth trading date.
        const double visible = i + 1 < first_group_size ? 0 : close;
        // multi_day_periods.hpp: timeframe.change marks the first date of the new group.
        const bool changed = i == first_group_size;
        if (read.close == visible && read.changed == changed) continue;
        std::fprintf(stderr, "FAIL %s daily bar %zu: expected request/change %g/%d, got %g/%d\n",
                     type, i, visible, changed, read.close, read.changed);
        ok = false;
    }
    return ok;
}

struct Pairs final : source::PineStrategyHost {
    std::vector<double> reads;
    double pair = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "2D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) pair = bar.close;
    }
    void on_source_bar(const Bar&) override { reads.push_back(pair); }
};

// The session opens after noon. January 1 and 2 are the first pair of days,
// 3 and 4 the second. Friday 5 opens the third pair without a bar, with a list
// that doesn't name it and without any.
bool evening_pairs(std::int64_t first, bool another_date_listed) {
    constexpr std::int64_t minute = 60'000;
    std::vector<Bar> bars;
    for (const int date : {1, 2, 3, 4, 8}) {
        for (const int at : {31, 44}) {  // 19:31 and the session's last minute
            const double price = date;
            bars.push_back({price, price, price, price, 1,
                            first + (date - 1) * kMsPerDay + (19 * 60 + at) * minute});
        }
    }
    Pairs host;
    host.set_syminfo_string("tickerid", "paper:loom");
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("1930-1945");
    host.set_syminfo_type("cfd");
    const char* const name = another_date_listed ? "evening with a list" : "evening";
    const bool listed = !another_date_listed || host.add_session_holiday(later_holiday);
    if (listed) host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    if (!listed || !host.last_error().empty() || host.reads.size() != bars.size()) {
        std::fprintf(stderr, "NOT COMPARED %s: expected %zu bars and no error, got %zu '%s'\n",
                     name, bars.size(), host.reads.size(), host.last_error().c_str());
        return false;
    }
    // A pair shows its close from the last bar of its second date. The run's
    // last bar has no next one and is left out.
    const std::vector<double> want{0, 0, 0, 2, 2, 2, 2, 4, 4};
    bool ok = true;
    for (std::size_t i = 0; i < want.size(); ++i) {
        if (host.reads[i] == want[i]) continue;
        std::fprintf(stderr, "FAIL %s bar %zu: expected pair close %g, got %g\n",
                     name, i, want[i], host.reads[i]);
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    // The year starts on Monday. The first Wednesday has no bar.
    constexpr auto first = native_calendar::native_civil_days(2035, 1, 1) * kMsPerDay;
    constexpr std::int64_t hour = 3'600'000;
    SessionDates weekdays;
    std::vector<Bar> bars;
    for (int d = 0; d < 28; ++d) {
        if (d % 7 >= 5) continue;
        const auto open = first + d * kMsPerDay + 8 * hour;
        weekdays.emplace_back(open, open + 8 * hour);
        // The second chart bar needs all of its eight days, too.
        if (d == 2 || d > 22) continue;
        const double price = 831 + d;
        bars.push_back({price, price, price, price, 1, open});
    }
    // multi_day_periods.hpp: a listed feed counts its eight actual sessions.
    bool ok = run(bars, "stock", {}, false, 8);
    // multi_day_periods.hpp: a quote stream counts the missing weekday, leaving seven bars.
    ok &= run(bars, "cfd", {}, false, 7);
    // So does a listed feed whose list doesn't name the missing weekday.
    ok &= run(bars, "stock", {}, true, 7);
    // multi_day_periods.hpp: a supplied session calendar counts its listed Wednesday too.
    ok &= run(bars, "stock", weekdays, false, 7);
    bars.resize(10);  // Up to January 15.
    ok &= requested_changes(bars, weekdays);
    ok &= evening_pairs(first, true);
    ok &= evening_pairs(first, false);
    return ok ? 0 : 1;
}
