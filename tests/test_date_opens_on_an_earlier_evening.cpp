#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A date with hours of its own can open on the evening before it, earlier than the usual
// hours do or where they have no evening at all. Its first bar there begins the date: for
// time("D"), time_close("D"), time_tradingday and timeframe.change("D"), and in requests of
// a day and of four hours. The usual evening begins it no second time. A live run gives what
// the run over all bars gives. The dates, hours and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, step = 30 * minute;

// January 2030 in UTC. The 8th is a Tuesday, for hours that name their days open a Monday
// on Friday evening. The 10th has the hours of its own. The minutes count from midnight of
// the date and are below zero on the evening before it.
constexpr Stamp midnight(int date) { return (native_calendar::native_civil_days(2030, 1, 1) + date - 1) * 1440 * minute; }
constexpr int listed = 10;

// The first and the last bar of a stretch without a hole, in minutes.
using Piece = std::pair<int, int>;

struct Day {
    std::vector<Piece> bars;
    int opens, closes;
    // The requested bars of four hours: where each opens and how many bars it holds.
    std::vector<std::pair<int, int>> four_hours;
};

struct Row {
    const char* name;
    const char* usual;
    const char* own;
    Day usual_day, own_day;
    int day_off = 0;  // a listed date without trading of its own
};

// 18:00 is 6 * 60 = 360 minutes before midnight, 17:00 is 420 and 21:00 is 180. The last bar
// opens half an hour before the close: 17:00 is 1020, 16:00 is 960 and 11:30 is 690.
const std::vector<Row> rows{
    // 23 hours in cells of four from 18:00, the last one from 14:00 to 17:00. 24 from 17:00.
    {"an hour earlier", "1800-1700", "1700-1700",
     {{{-360, 990}}, -360, 1020, {{-360, 8}, {-120, 8}, {120, 8}, {360, 8}, {600, 8}, {840, 6}}},
     {{{-420, 990}}, -420, 1020, {{-420, 8}, {-180, 8}, {60, 8}, {300, 8}, {540, 8}, {780, 8}}}},
    // From 09:30 to 16:00 there are 13 bars, from 17:00 to 16:00 there are 46.
    {"an evening on a market without one", "0930-1600", "1700-1600",
     {{{570, 930}}, 570, 960, {{570, 8}, {810, 5}}},
     {{{-420, 930}}, -420, 960, {{-420, 8}, {-180, 8}, {60, 8}, {300, 8}, {540, 8}, {780, 6}}}},
    // The night and the day part each count their own cells.
    {"a night in front of a day part", "2200-2300,0900-1130:23456", "2100-2300,0900-1130",
     {{{-120, -90}, {540, 660}}, -120, 690, {{-120, 2}, {540, 5}}},
     {{{-180, -90}, {540, 660}}, -180, 690, {{-180, 4}, {540, 5}}}},
    // The 9th is off. The text names the evening before it, 1440 + 420 = 1860 minutes ahead of
    // its date, until 12:00 on the 9th. Requests of four hours are not compared here.
    {"with a day off in front", "1800-1700", "1700F2-1200F1,1700-1700",
     {{{-360, 990}}, -360, 1020, {}},
     {{{-1860, -750}, {-420, 990}}, -1860, 1020, {}}, 9},
    // The same with a night in front of the day part. From 21:00 on the 8th, 1440 + 180 = 1620 minutes ahead of the
    // date, the usual hours still count the 8th, which has closed at 11:30.
    {"a night in front of a day part, with a day off", "2200-2300,0900-1130:23456", "2100F2-2300F2,0900-1130",
     {{{-120, -90}, {540, 660}}, -120, 690, {}},
     {{{-1620, -1530}, {540, 660}}, -1620, 690, {}}, 9},
};

class Reader final : public source::PineStrategyHost {
public:
    struct Look {
        Stamp bar, date, opens, closes;
        bool changed;
    };
    std::vector<Look> looks;
    std::vector<std::pair<Stamp, int>> days, four_hours;  // the requested bars and how many bars each holds

    explicit Reader(const Row& row) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(row.usual);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
        register_security_eval(1, "240", input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) (id ? four_hours : days).emplace_back(bar.timestamp, static_cast<int>(bar.volume));
    }
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session, &chart = session_timeframe();
        const auto time = bar.timestamp;
        looks.push_back({time, pine_time_tradingday_calendar(time), pine_time(time, "D", "", "", chart, zone, hours),
                         pine_time_close(time, "D", "", "", chart, zone, hours),
                         !looks.empty() && tf_change(looks.back().bar, time, "D", zone, hours)});
    }
};

// The requested bars that open from `first` on and before `until`.
std::vector<std::pair<Stamp, int>> within(const std::vector<std::pair<Stamp, int>>& bars, Stamp first, Stamp until) {
    std::vector<std::pair<Stamp, int>> held;
    for (const auto& bar : bars)
        if (first <= bar.first && bar.first < until) held.push_back(bar);
    return held;
}

std::string written(const std::vector<std::pair<Stamp, int>>& bars) {
    std::string text;
    for (const auto& [time, count] : bars) text += ' ' + std::to_string(time) + '/' + std::to_string(count);
    return text.empty() ? " none" : text;
}

bool check(const Row& row, bool live) {
    const auto name = std::string(row.name) + (live ? ", live" : ", all bars at once");
    struct Place {
        int date;
        bool starts;
    };
    std::vector<Bar> bars;
    std::vector<Place> places;
    std::vector<std::pair<Stamp, int>> days, four_hours;  // as they should be, without the last date
    std::size_t history = 0;
    for (const int date : {8, 9, listed, 11}) {
        if (date == row.day_off) continue;
        const auto& day = date == listed ? row.own_day : row.usual_day;
        const auto first = bars.size();
        for (const auto& [from, to] : day.bars)
            for (auto time = midnight(date) + from * minute; time <= midnight(date) + to * minute; time += step) {
                const double price = 100 + static_cast<double>(bars.size());
                bars.push_back({price, price, price, price, 1, time});
                places.push_back({date, bars.size() == first + 1});
            }
        if (!history) history = bars.size();
        if (date == 8 || date == 11) continue;
        days.emplace_back(midnight(date) + day.opens * minute, static_cast<int>(bars.size() - first));
        for (const auto& [opens, count] : day.four_hours)
            four_hours.emplace_back(midnight(date) + opens * minute, count);
    }

    Reader host(row);
    bool ready = host.add_session_correction(20300100 + listed, row.own)
        && (!row.day_off || host.add_session_holiday(20300100 + row.day_off));
    if (live) {
        ready = ready && host.stream_begin(bars.data(), static_cast<int>(history), "30", "30");
        for (auto i = history; ready && i < bars.size(); ++i) ready = host.stream_push_bar(bars[i]);
        ready = ready && host.stream_end(false);
    } else if (ready) {
        host.run(bars.data(), static_cast<int>(bars.size()), "30", "30");
    }
    if (!ready || host.last_run_status() || !host.last_error().empty() || host.looks.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << bars.size() << " bars without an error, got "
                  << host.looks.size() << ", '" << host.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto [date, starts] = places[i];
        const auto& day = date == listed ? row.own_day : row.usual_day;
        const auto& look = host.looks[i];
        const Reader::Look want{bars[i].timestamp, midnight(date), midnight(date) + day.opens * minute,
                                midnight(date) + day.closes * minute, i > 0 && starts};
        if (look.bar == want.bar && look.date == want.date && look.opens == want.opens && look.closes == want.closes
            && look.changed == want.changed) continue;
        std::cerr << "FAIL " << name << ", the bar at " << want.bar << " of " << date
                  << " January: expected date/time/time_close/change " << want.date << '/' << want.opens << '/'
                  << want.closes << '/' << want.changed << ", got " << look.date << '/' << look.opens << '/'
                  << look.closes << '/' << look.changed << '\n';
        ok = false;
        break;
    }
    // The bars of the first date can begin before the requested data do, and the last date can
    // still be open.
    const auto compare = [&](const char* what, const std::vector<std::pair<Stamp, int>>& all,
                             const std::vector<std::pair<Stamp, int>>& want) {
        if (want.empty()) return;
        const auto got = within(all, days.front().first, midnight(listed) + row.own_day.closes * minute);
        if (got == want) return;
        std::cerr << "FAIL " << name << ", requested " << what << ": expected" << written(want) << ", got"
                  << written(got) << '\n';
        ok = false;
    };
    compare("days", host.days, days);
    compare("bars of four hours", host.four_hours, four_hours);
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows)
        for (const bool live : {false, true}) ok &= check(row, live);
    return ok ? 0 : 1;
}
