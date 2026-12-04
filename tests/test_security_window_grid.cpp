#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/timeframe.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <string>
#include <vector>

namespace {

using pineforge::Bar;
namespace nc = pineforge::native_calendar;
namespace source = pineforge::source;

constexpr std::int64_t kMinute = 60000;
constexpr std::int64_t kTuesday = 1704153600000LL;  // 2024-01-02 at midnight UTC
constexpr char kZone[] = "Etc/GMT-8";
constexpr char kDayNight[] = "0845-1346,1500-0500";
constexpr char kNightDay[] = "1500-0500,0845-1346";
constexpr char kLateNightDay[] = "1725-0500,0845-1346";

// Wall times in HHMM form, with hours 24 and up on the following date.
constexpr int kOpens[] = {
    1725, 1825, 1925, 2025, 2125, 2225, 2325, 2425, 2525, 2625, 2725, 2825,
    3245, 3345, 3445, 3545, 3645,
};

std::int64_t stamp(int date, int hhmm) {
    return kTuesday + (date * 1440 + hhmm / 100 * 60 + hhmm % 100 - 480) * kMinute;
}

void append_window(std::vector<Bar>& chart, int date, int open, int close, int step = 15) {
    for (auto at = stamp(date, open); at < stamp(date, close); at += step * kMinute)
        chart.push_back(Bar{100, 100, 100, 100, 1, at});
}

class SecurityGridProbe final : public source::PineStrategyHost {
public:
    SecurityGridProbe(const char* session, const char* tf, bool read_forming)
        : requested_tf_(tf), read_forming_(read_forming) {
        set_syminfo_timezone(kZone);
        set_syminfo_session(session);
        set_syminfo_type("futures");
        source::PineStrategyConfig config{};
        config.src_series_active = false;
        configure_pine_strategy(config);
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, requested_tf_, input_tf_, read_forming_, false);
    }

    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0) return;
        if (read_forming_) {
            if (opens.empty() || opens.back() != bar.timestamp) opens.push_back(bar.timestamp);
        } else if (is_complete) {
            opens.push_back(bar.timestamp);
        }
    }

    void on_source_bar(const Bar&) override {}

    std::vector<std::int64_t> opens;

private:
    std::string requested_tf_;
    bool read_forming_;
};

struct Result {
    std::string expected;
    std::string observed;
};

Result read_request(const char* session, const char* tf, const std::vector<Bar>& chart,
                    const std::vector<std::int64_t>& expected,
                    const std::string& chart_tf = "15", bool read_forming = false) {
    SecurityGridProbe probe(session, tf, read_forming);
    probe.run(chart.data(), static_cast<int>(chart.size()), chart_tf, chart_tf);
    if (!probe.last_error().empty())
        return {"completed chart run", "NOT COMPARED: " + probe.last_error()};
    for (std::size_t i = 0; i < std::min(expected.size(), probe.opens.size()); ++i) {
        if (probe.opens[i] != expected[i])
            return {"requested open " + std::to_string(expected[i]),
                    std::to_string(probe.opens[i])};
    }
    if (probe.opens.size() != expected.size())
        return {"request labels " + std::to_string(expected.size()), std::to_string(probe.opens.size())};
    return {};
}

Result run_request() {
    std::vector<Bar> chart;
    std::vector<std::int64_t> expected;
    for (int date = 0; date < 3; ++date) {
        append_window(chart, date, 1725, 2900);
        append_window(chart, date, 3245, 3745);
        for (const int open : kOpens) expected.push_back(stamp(date, open));
    }
    return read_request("1725-0500,0845-1345:23456", "60", chart, expected);
}

struct Cell { int open, end; };

constexpr Cell kDayNightCells[] = {
    {845, 1245}, {1245, 1346}, {1500, 1900}, {1900, 2300}, {2300, 2700}, {2700, 2900},
};
constexpr Cell kNightDayCells[] = {
    {1500, 1900}, {1900, 2300}, {2300, 2700}, {2700, 2900}, {3245, 3645}, {3645, 3746},
};
constexpr Cell kLateNightDayCells[] = {
    {1725, 2125}, {2125, 2525}, {2525, 2900}, {3245, 3645}, {3645, 3746},
};

Result difference(const char* what, std::int64_t at, std::int64_t want, std::int64_t got) {
    return {std::string(what) + " at " + std::to_string(at) + ": " + std::to_string(want),
            std::to_string(got)};
}

constexpr auto no_limit = std::numeric_limits<std::int64_t>::max();

template <class Cells>
Result feed_cells(const char* session, int step, const Cells& cells, const char* tf,
                  std::int64_t last_input, bool check_delivery = false, std::int64_t label_only = no_limit) {
    const std::string chart_tf = std::to_string(step);
    const auto stride = step * kMinute;
    pineforge::TimeframeAggregator series(tf, chart_tf, kZone, session);
    for (const auto& cell : cells) {
        const auto open = stamp(0, cell.open), end = stamp(0, cell.end);
        for (auto at = open; at < end && at <= last_input; at += stride) {
            if (at == label_only) {
                const auto label = series.bucket_open_ms(at);
                if (label != open) return difference("closing minute open", at, open, label);
                continue;
            }
            const auto update = series.feed(Bar{100, 100, 100, 100, 1, at});
            const auto label = series.current().timestamp;
            if (label != open) return difference("bucket open", at, open, label);
            if (check_delivery && (at == stamp(0, 1315) || at == last_input)) {
                // derived from the measured rule; not measured on TradingView
                const bool due = at == last_input;
                if (update.is_complete != due) return difference("last slot completes", at, due, update.is_complete);
                if (due && update.bar.timestamp != open)
                    return difference("delivered open", at, open, update.bar.timestamp);
            }
        }
    }
    return {};
}

template <class Cells>
Result cell_bounds(const char* session, int step, const Cells& cells, const char* tf,
                   std::int64_t last_input = no_limit, std::int64_t label_only = no_limit) {
    const std::string chart_tf = std::to_string(step);
    const auto stride = step * kMinute;
    const auto calendar = nc::parse_session(session, kZone);
    const auto width = nc::parse_timeframe(tf), chart_width = nc::parse_timeframe(chart_tf);
    if (!calendar || !width || !chart_width) return {"calendar and timeframes", "could not parse"};
    for (const auto& cell : cells) {
        const auto open = stamp(0, cell.open), end = stamp(0, cell.end);
        const auto last = std::min(last_input, open + (end - open - 1) / stride * stride);
        const auto at = last == label_only ? open : last;
        const auto close = pineforge::timeframe_time_close(at, tf, "", "", chart_tf, kZone, session);
        if (close != end) return difference("bucket close", at, end, close);
        const auto interval = nc::interval_containing(*calendar, *width, *chart_width, at);
        if (!interval) return {"calendar interval at " + std::to_string(at), "none"};
        if (interval->open_ms != open)
            return difference("calendar open", at, open, interval->open_ms);
        if (interval->last_traded_close_ms != end)
            return difference("calendar close", at, end, interval->last_traded_close_ms);
    }
    return {};
}

Result first_difference(std::initializer_list<Result> results) {
    for (const auto& result : results)
        if (!result.expected.empty()) return result;
    return {};
}

template <class Cells>
Result check_cells(const char* session, int step, const Cells& cells, const char* tf, std::int64_t label_only) {
    return first_difference({feed_cells(session, step, cells, tf, no_limit, false, label_only),
                             cell_bounds(session, step, cells, tf, no_limit, label_only)});
}

template <class Cells>
Result both_readers(const char* session, const Cells& cells, std::initializer_list<Cell> legs,
                    const char* tf = "240", int step = 15, std::int64_t next_open = 0,
                    bool read_forming = false) {
    const auto chart_tf = std::to_string(step);
    std::vector<Bar> chart;
    for (const auto& leg : legs) append_window(chart, 0, leg.open, leg.end, step);
    const auto members = chart.size();
    // A later leg can reveal the final request label without a bar in the closing minute.
    if (next_open) chart.push_back(Bar{100, 100, 100, 100, 1, next_open});
    std::vector<std::int64_t> expected;
    for (const auto& cell : cells) expected.push_back(stamp(0, cell.open));
    const Result request = read_request(session, tf, chart, expected, chart_tf, read_forming);
    std::size_t i = 0;
    for (std::size_t j = 0; j < members; ++j) {
        const auto at = chart[j].timestamp;
        while (i + 1 < expected.size() && at >= expected[i + 1]) ++i;
        const auto label = pineforge::timeframe_time(at, tf, "", "", chart_tf, kZone, session);
        if (label != expected[i]) return difference("time open", at, expected[i], label);
    }
    return request;
}

using Edges = std::initializer_list<int>;

Result closing_label(const char* session, const char* tf, int step, int minute, int final_open) {
    const auto at = stamp(0, minute), open = stamp(0, final_open);
    const auto label = pineforge::timeframe_time(at, tf, "", "", std::to_string(step), kZone, session);
    return label == open ? Result{} : difference("closing minute open", at, open, label);
}

Result origins(const char* session, const char* tf, Edges night, Edges day) {
    std::vector<Cell> cells;
    for (const auto& leg : {night, day})
        for (auto p = leg.begin() + 1; p != leg.end(); ++p) cells.push_back({p[-1], *p});
    const auto last = stamp(1, 1330);
    return first_difference({feed_cells(session, 15, cells, tf, last),
                             cell_bounds(session, 15, cells, tf, last),
                             closing_label(session, tf, 15, 3745, cells.back().open)});
}

Result last_slot(const char* session, const char* tf, int previous, int final_open,
                 int step, int last_bar, bool check_delivery = false) {
    const Cell cells[] = {{previous, final_open}, {final_open, 1346}};
    const auto last = stamp(0, last_bar);
    const auto open = stamp(0, final_open), end = stamp(0, 1346);
    const auto close = pineforge::timeframe_time_close(open, tf, "", "", std::to_string(step), kZone, session);
    return first_difference({feed_cells(session, step, cells, tf, last, check_delivery),
                             cell_bounds(session, step, cells, tf, last),
                             both_readers(session, cells, {{previous, 1345}}, tf, step, 0, !check_delivery),
                             closing_label(session, tf, step, 1345, final_open),
                             close == end ? Result{} : difference("close from first input", open, end, close)});
}

bool print_row(const char* name, Result result) {
    if (result.expected.empty()) {
        std::printf("ROW %s PASS\n", name);
        return true;
    }
    for (char& ch : result.observed)
        if (ch == '\n' || ch == '\r') ch = ' ';
    std::printf("ROW %s FAIL \"%s\" \"%s\"\n", name, result.expected.c_str(), result.observed.c_str());
    return false;
}

}  // namespace

int main() {
    bool ok = print_row("security_a_15m_to_60m", run_request());
    // derived from the measured rule; not measured on TradingView
    ok &= print_row("day_then_night", check_cells(kDayNight, 15, kDayNightCells, "240", stamp(0, 1345)));
    // derived from the measured rule; not measured on TradingView
    ok &= print_row("night_first_1500", check_cells(kNightDay, 15, kNightDayCells, "240", stamp(1, 1345)));
    // derived from the measured rule; not measured on TradingView
    ok &= print_row("late_night_then_day", check_cells("0845-1346,1725-0500", 5, kLateNightDayCells, "240",
                                                      stamp(1, 1345)));
    // derived from the measured rule; not measured on TradingView
    ok &= print_row("night_first_1725", check_cells(kLateNightDay, 5, kLateNightDayCells, "240", stamp(1, 1345)));
    // derived from the measured rule; not measured on TradingView
    ok &= print_row("request_and_time", both_readers(kDayNight, kDayNightCells, {{845, 1345}, {1500, 2900}}));
    // derived from the measured rule; not measured on TradingView
    ok &= print_row("night_first_request_and_time",
                    both_readers(kNightDay, kNightDayCells, {{1500, 2900}, {3245, 3745}}, "240", 15,
                                 stamp(1, 1500)));
    const Edges day60 = {3245, 3345, 3445, 3545, 3645, 3746};
    const Edges day90 = {3245, 3415, 3545, 3715, 3746};
    const Edges day180 = {3245, 3545, 3746};
    // derived from the measured rule; not measured on TradingView
    ok &= print_row("txf_origin_60", origins(kNightDay, "60", {1500, 1600, 1700, 1800, 1900,
        2000, 2100, 2200, 2300, 2400, 2500, 2600, 2700, 2800, 2900}, day60));
    // derived from the measured rule; not measured on TradingView
    ok &= print_row("cdf_origin_60", origins(kLateNightDay, "60", {1725, 1825, 1925, 2025, 2125,
        2225, 2325, 2425, 2525, 2625, 2725, 2825, 2900}, day60));
    // derived from the measured rule; not measured on TradingView
    ok &= print_row("txf_origin_90", origins(kNightDay, "90", {1500, 1630, 1800, 1930, 2100,
        2230, 2400, 2530, 2700, 2830, 2900}, day90));
    // derived from the measured rule; not measured on TradingView
    ok &= print_row("cdf_origin_90", origins(kLateNightDay, "90", {1725, 1855, 2025, 2155, 2325,
        2455, 2625, 2755, 2900}, day90));
    // derived from the measured rule; not measured on TradingView
    ok &= print_row("txf_origin_180", origins(kNightDay, "180", {1500, 1800, 2100, 2400, 2700, 2900},
                                              day180));
    // derived from the measured rule; not measured on TradingView
    ok &= print_row("cdf_origin_180", origins(kLateNightDay, "180", {1725, 2025, 2325, 2625, 2900},
                                              day180));
    const Cell short90[] = {{2830, 2900}, {3715, 3746}};
    // derived from the measured rule; not measured on TradingView
    ok &= print_row("txf_short_90", cell_bounds(kNightDay, 15, short90, "90", stamp(1, 1330)));
    // derived from the measured rule; not measured on TradingView
    ok &= print_row("txf_extended_60", last_slot(kNightDay, "60", 1145, 1245, 15, 1330, true));
    // derived from the measured rule; not measured on TradingView
    ok &= print_row("cdf_extended_60", last_slot(kLateNightDay, "60", 1145, 1245, 15, 1330, true));
    const Cell night75[] = {{2845, 2900}};
    // derived from the measured rule; not measured on TradingView
    ok &= print_row("txf_extended_75", first_difference({
        last_slot(kNightDay, "75", 1115, 1230, 15, 1330, true), cell_bounds(kNightDay, 15, night75, "75")}));
    // derived from the measured rule; not measured on TradingView
    ok &= print_row("cdf_extended_75", last_slot(kLateNightDay, "75", 1115, 1230, 15, 1330, true));
    // derived from the measured rule; not measured on TradingView
    ok &= print_row("one_minute_last_slot", first_difference({last_slot(kNightDay, "60", 1145, 1245, 1, 1344),
                                                              last_slot(kNightDay, "75", 1115, 1230, 1, 1344)}));
    // derived from the measured rule; not measured on TradingView
    ok &= print_row("five_minute_last_slot", first_difference({last_slot(kNightDay, "60", 1145, 1245, 5, 1340),
                                                               last_slot(kNightDay, "75", 1115, 1230, 5, 1340)}));
    return ok ? 0 : 1;
}
