#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

// A requested bar shows on the first chart bar that reaches its own end. A list of trading
// days says when a day ends: the days that it names at their own close, the others at the
// usual one. Where the chart's bars stop before that, the first bar of the next day shows it.
// Without a list the kind of the symbol says whether the last bar of a day that stops early
// ends its requested bars. It does for no kind where the hours leave no close between two
// days. The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;

struct DailyReads final : source::PineStrategyHost {
    struct Read {
        std::int64_t stamp;
        double prepared;
        double added;
    };
    std::vector<Read> reads;
    const char* period = "D";
    double prepared = 0;
    double added = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, period, input_tf_, false, false);
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        if (complete) (site == 0 ? prepared : added) = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        // The second request joins after feed preparation, before the short day.
        // It takes the same minute slices without a native daily replacement.
        if (reads.empty()) register_security_eval(1, period, input_tf_, false, false);
        reads.push_back({bar.timestamp, prepared, added});
    }
};

constexpr std::int64_t minute = 60'000;
constexpr auto monday = native_calendar::native_civil_days(2035, 2, 5) * kMsPerDay;
constexpr auto first = monday + 8 * 60 * minute;

// The second of three days stops an hour before its usual close.
struct SessionFeed {
    SessionDates dates;
    std::vector<Bar> minutes, quarters, hours, days;

    SessionFeed() {
        for (int d = 0; d < 3; ++d) {
            const auto open = first + d * kMsPerDay;
            const int length = d == 1 ? 60 : 120;
            dates.emplace_back(open, open + length * minute);
            for (int m = 0; m < length; ++m) {
                const double price = 311 + d * 200 + m;
                minutes.push_back({price, price, price, price, 1, open + m * minute});
                if (m % 15 == 0)
                    quarters.push_back({price, price + 14, price, price + 14, 15, open + m * minute});
                if (m % 60 == 0)
                    hours.push_back({price, price + 59, price, price + 59, 60, open + m * minute});
            }
            const double close = minutes.back().close;
            const double start = close - length + 1;
            days.push_back({start, close, start, close, double(length), open});
        }
    }
};

// Every kind of symbol. The last one isn't given, and pineforge.h says: default "crypto".
struct Kind {
    const char* name;
    bool ends_early;  // without a list the last bar of a day that stops early ends its requested bars
};
constexpr Kind kinds[]{{"stock", true}, {"futures", true}, {"index", true}, {"fund", true}, {"bond", true},
                       {"forex", false}, {"cfd", false}, {"crypto", false}, {"", false}};

// What the run knows: nothing, a holiday on a later date, or the day's own close.
enum class List { none, other_date, own_close };
constexpr const char* list_names[]{"no list", "a list of another date", "a calendar with the short day"};

bool check(const SessionFeed& feed, const char* kind, List list, const char* tf,
           const std::vector<Bar>& chart, std::int64_t expected, const char* period) {
    const char* const list_name = list_names[static_cast<int>(list)];
    DailyReads host;
    host.period = period;
    host.set_syminfo_string("tickerid", "paper:spindle");
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("0800-1000:23456");
    host.set_syminfo_type(kind);
    if ((list == List::other_date && !host.add_session_holiday(20350209))
        || (list == List::own_close && !host.set_symbol_calendar(feed.dates))
        || !host.set_native_security_feed("D", feed.days.data(), static_cast<int>(feed.days.size()))
        || !host.set_aux_security_feed(feed.minutes.data(), static_cast<int>(feed.minutes.size()), "1")) {
        std::fprintf(stderr, "NOT COMPARED '%s' %s, %s: expected the list and both feeds, got setup error '%s'\n",
                     kind, tf, list_name, host.last_error().c_str());
        return false;
    }
    host.run(chart.data(), static_cast<int>(chart.size()), tf, tf);
    if (!host.last_error().empty() || host.reads.size() != chart.size()) {
        std::fprintf(stderr, "NOT COMPARED '%s' %s, %s: expected %zu bars and no error, got %zu and '%s'\n",
                     kind, tf, list_name, chart.size(), host.reads.size(), host.last_error().c_str());
        return false;
    }
    const double short_close = feed.days[1].close;
    std::int64_t prepared = 0, added = 0;
    for (std::size_t i = 0; i < chart.size(); ++i) {
        const auto& read = host.reads[i];
        if (read.stamp != chart[i].timestamp) {
            std::fprintf(stderr, "NOT COMPARED '%s' %s, %s: expected chart open %lld, got %lld\n",
                         kind, tf, list_name, (long long)chart[i].timestamp, (long long)read.stamp);
            return false;
        }
        if (!prepared && read.prepared == short_close) prepared = read.stamp;
        if (!added && read.added == short_close) added = read.stamp;
    }
    if (prepared == expected && added == expected) return true;
    std::fprintf(stderr, "FAIL '%s' %s, %s, period %s: expected first %g at %lld, got prepared %lld and added %lld\n",
                 kind, tf, list_name, period, short_close, (long long)expected, (long long)prepared, (long long)added);
    return false;
}

// One request on a chart whose price counts its bars: the close is the number of the bar that
// the requested one ended with. The kernel steps a request that is alone; beside one of 1,440
// minutes the host does.
struct Counted final : source::PineStrategyHost {
    const char* request = "D";
    bool alone = true;
    double close = 0;
    std::vector<double> reads;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, request, input_tf_, false, false);
        if (!alone) register_security_eval(1, "1440", input_tf_, false, false);
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        if (site == 0 && complete) close = bar.close;
    }
    void on_source_bar(const Bar&) override { reads.push_back(close); }
};

struct Row {
    const char *name, *hours, *chart, *request;
    std::vector<int> days;                   // the bars of each trading day, Monday first
    std::vector<std::pair<int, int>> reads;  // on this bar of the chart, the close. 0: none yet
    std::vector<std::pair<int, int>> ended{};  // the same for a kind whose bars end early, if it differs
    const char* listed = nullptr;            // the hours of the second day, where the run lists it
};

bool check(const Row& row, const Kind& type, bool alone) {
    const char* const kind = type.name;
    const int clock = std::atoi(row.hours), width = std::atoi(row.chart);
    std::vector<Bar> chart;
    for (std::size_t d = 0; d < row.days.size(); ++d) {
        // Hours that begin in the evening open on the date before.
        const auto date = static_cast<std::int64_t>(d / 5 * 7 + d % 5) - (clock >= 1200 ? 1 : 0);
        const auto open = monday + date * kMsPerDay + (clock / 100 * 60 + clock % 100) * minute;
        for (int i = 0; i < row.days[d]; ++i) {
            const double price = static_cast<double>(chart.size() + 1);
            chart.push_back({price, price, price, price, 1, open + i * width * minute});
        }
    }
    Counted host;
    host.request = row.request;
    host.alone = alone;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(row.hours);
    host.set_syminfo_type(kind);
    const bool set = !row.listed || host.add_session_correction(20350206, row.listed);
    if (set) host.run(chart.data(), static_cast<int>(chart.size()), row.chart, row.chart);
    if (!set || !host.last_error().empty() || host.reads.size() != chart.size()) {
        std::fprintf(stderr, "NOT COMPARED %s, %s for '%s': expected %zu bars and no error, got %zu and '%s'\n",
                     row.name, row.request, kind, chart.size(), host.reads.size(), host.last_error().c_str());
        return false;
    }
    bool same = true;
    for (const auto& read : type.ends_early && !row.ended.empty() ? row.ended : row.reads) {
        const double got = host.reads.at(static_cast<std::size_t>(read.first - 1));
        if (got == read.second) continue;
        std::fprintf(stderr, "FAIL %s, %s for '%s'%s: expected %d on bar %d, got %g\n", row.name, row.request,
                     kind, alone ? "" : ", beside another request", read.second, read.first, got);
        same = false;
    }
    return same;
}
}  // namespace

int main() {
    const SessionFeed feed;
    const auto short_day = feed.days[1].timestamp;  // also its only bar of 60 minutes
    const auto last_quarter = feed.dates[1].second - 15 * minute;
    const auto next_open = feed.days[2].timestamp;
    bool ok = true;
    // The bar that shows the short day first on a chart of 15 minutes, of 60 and of a day.
    // A daily bar reaches the usual close itself.
    const auto every_kind = [&](List list, const char* period) {
        for (const Kind& kind : kinds) {
            const bool ends = list == List::own_close || (list == List::none && kind.ends_early);
            ok &= check(feed, kind.name, list, "15", feed.quarters, ends ? last_quarter : next_open, period);
            ok &= check(feed, kind.name, list, "60", feed.hours, ends ? short_day : next_open, period);
            ok &= check(feed, kind.name, list, "D", feed.days, short_day, period);
        }
    };
    // Recorded for a stock and a cfd without a list, 15 minutes and a day: the stock's short day
    // shows with its last bar, that of the cfd with the next day's first one. 1440 minutes, derived,
    // are the same whole day. A day that the list leaves out keeps its usual close.
    for (const List list : {List::none, List::other_date})
        for (const char* period : {"D", "1440"}) every_kind(list, period);
    // Recorded for a kind that trades on an exchange: a listed early close ends the day there.
    every_kind(List::own_close, "D");

    // The rule at the top on charts of 15 and 60 minutes. Recorded are days and weeks of both
    // groups of kinds, and minutes of those that wait.
    constexpr const char *two_hours = "0800-1000:23456", *uneven = "0800-1546:23456",
                         *long_day = "0200-2200:23456", *shares = "0800-1430:23456",
                         *one_break = "1700-1600:23456", *no_close = "1700-1700:23456";
    // Days whose bars stop hours before the day ends, but for the second one, which is whole.
    const std::vector<int> of_23_hours{18, 23, 20, 20, 19, 18}, of_24_hours{18, 24, 20, 20, 19, 18};
    const Row rows[]{
        // On every day of a week the bars stop an hour before the hours end.
        {"bars that stop early", two_hours, "15", "D", {4, 4, 4, 4, 4, 4},
         {{4, 0}, {5, 4}, {8, 4}, {9, 8}, {12, 8}, {13, 12}, {16, 12}, {17, 16}, {20, 16}, {21, 20}},
         {{3, 0}, {4, 4}, {7, 4}, {8, 8}, {11, 8}, {12, 12}, {16, 16}, {19, 16}, {20, 20}, {21, 20}}},
        {"bars that stop early", two_hours, "15", "W", {4, 4, 4, 4, 4, 4}, {{20, 0}, {21, 20}},
         {{19, 0}, {20, 20}, {21, 20}}},
        {"bars up to the close", two_hours, "15", "D", {8, 8}, {{7, 0}, {8, 8}, {15, 8}, {16, 16}}},
        // Hours of 466 minutes. The last bar ends after 405, on the second day after 225.
        {"bars that stop early", uneven, "15", "30", {27, 15, 27},
         {{26, 26}, {27, 26}, {28, 27}, {41, 41}, {42, 41}, {43, 42}},
         {{26, 26}, {27, 27}, {28, 27}, {41, 41}, {42, 42}, {43, 42}}},
        {"bars that stop early", uneven, "15", "60", {27, 15, 27},
         {{24, 24}, {27, 24}, {28, 27}, {39, 39}, {42, 39}, {43, 42}},
         {{24, 24}, {27, 27}, {28, 27}, {39, 39}, {42, 42}, {43, 42}}},
        {"bars that stop early", uneven, "15", "240", {27, 15, 27},
         {{16, 16}, {27, 16}, {28, 27}, {42, 27}, {43, 42}},
         {{16, 16}, {27, 27}, {28, 27}, {41, 27}, {42, 42}, {43, 42}}},
        // Hours of 1,200 minutes. The last bar ends after 1,140.
        {"bars that stop early", long_day, "60", "120", {19, 19}, {{18, 18}, {19, 18}, {20, 19}},
         {{18, 18}, {19, 19}, {20, 19}}},
        {"bars that stop early", long_day, "60", "180", {19, 19}, {{18, 18}, {19, 18}, {20, 19}},
         {{18, 18}, {19, 19}, {20, 19}}},
        {"bars that stop early", long_day, "60", "240", {19, 19}, {{16, 16}, {19, 16}, {20, 19}},
         {{16, 16}, {19, 19}, {20, 19}}},
        // Hours of 390 minutes, which end the second bar of 240. The second day stops after 210.
        {"a half day in no list", shares, "15", "240", {26, 14, 26},
         {{16, 16}, {25, 16}, {26, 26}, {40, 26}, {41, 40}},
         {{16, 16}, {25, 16}, {26, 26}, {39, 26}, {40, 40}, {41, 40}}},
        {"a listed half day", shares, "15", "240", {26, 14, 26}, {{26, 26}, {39, 26}, {40, 40}}, {}, "0800-1130"},
        // An hour's break is a close, and the kind decides. Pairs of days count from 1 January 2035, a
        // Monday: the Monday of these bars is the second day of a pair that began before the chart, and
        // no bar shows that one.
        {"an hour's break", one_break, "60", "240", of_23_hours,
         {{16, 16}, {18, 16}, {19, 18}, {41, 41}, {61, 61}, {100, 97}, {101, 100}},
         {{16, 16}, {17, 16}, {18, 18}, {41, 41}, {61, 61}, {99, 97}, {100, 100}}},
        {"an hour's break", one_break, "60", "D", of_23_hours,
         {{18, 0}, {19, 18}, {40, 18}, {41, 41}, {61, 41}, {62, 61}, {100, 81}, {101, 100}},
         {{17, 0}, {18, 18}, {40, 18}, {41, 41}, {60, 41}, {61, 61}, {99, 81}, {100, 100}}},
        {"an hour's break", one_break, "60", "2D", of_23_hours,
         {{19, 0}, {61, 0}, {62, 61}, {100, 61}, {101, 100}}, {{18, 0}, {60, 0}, {61, 61}, {99, 61}, {100, 100}}},
        {"an hour's break", one_break, "60", "W", of_23_hours, {{100, 0}, {101, 100}}, {{99, 0}, {100, 100}}},
        // Without a close between two days every kind waits: for the bar that reaches the end, as on the
        // whole day, or for the first one behind it. Recorded for a bond.
        {"no close between two days", no_close, "60", "240", of_24_hours,
         {{16, 16}, {18, 16}, {19, 18}, {42, 42}, {62, 62}, {101, 98}, {102, 101}}},
        {"no close between two days", no_close, "60", "D", of_24_hours,
         {{18, 0}, {19, 18}, {41, 18}, {42, 42}, {62, 42}, {63, 62}, {101, 82}, {102, 101}}},
        {"no close between two days", no_close, "60", "2D", of_24_hours,
         {{19, 0}, {62, 0}, {63, 62}, {101, 62}, {102, 101}}},
        {"no close between two days", no_close, "60", "W", of_24_hours, {{101, 0}, {102, 101}}}};
    for (const Row& row : rows)
        for (const Kind& kind : kinds)
            for (const bool alone : {true, false}) ok &= check(row, kind, alone);
    return ok ? 0 : 1;
}
