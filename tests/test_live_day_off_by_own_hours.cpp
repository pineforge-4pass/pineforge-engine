#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// Trading on a day off belongs to the next trading day (docs/pages/timeframes.md), and hours can name the days ahead of
// a date on which that date trades: 0900F2-1900F2,0900F1-1900F1,0800-2350 has a Monday with its Saturday and its Sunday.
// So a live run knows from them when each part ends and for which date it counts:
// - A Monday off is told by its date. The chart bar of several days in front of it doesn't wait for the weekend, for what
//   trades there counts for the Tuesday, in a later bar.
// - A Friday off trades for the Monday, and that Monday's own hours have it in front. If the feed sends a print at each
//   break, one comes at the end of each of these parts as well. It joins the bar that the end cuts short, or stands alone
//   in a bar of its own, and the bar that Friday has opened goes on up to Monday's close. A feed that sends one at the
//   last close of a trading day alone has none there, and no bar waits for it, also where Friday trades up to its usual
//   close.
// - With a night ahead a Monday off trades by day for the Tuesday, half an hour less than usual. A chart bar within the
//   day goes on there by the clock, though all of it counts for a later date.
// On each chart bar the script reads what a run over history reads, for itself and from a longer request, and the bar
// comes with its own last row. In the run over history a requested day is the last one that is over, counted by hand:
// the print at the end of Friday's part is none by itself, also where the run has the list of all trading days. The
// hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, step = 10;
constexpr Stamp monday = native_calendar::native_civil_days(2030, 3, 11);
constexpr int first_live_day = 7, last_day = 25;

struct Scene {
    const char *name, *hours, *own;  // `own` are those of the date behind the day off, or none
    int day_off, told;               // the date that is off, and the one with hours of its own
    int prints;                      // 1: at the last close of each trading day, 2: at each break as well
};
const Scene quiet_monday{"a Monday off, by its date", "0800-2350:3456|0900F2-1900F2,0900F1-1900F1,0800-2350:2", "", 14, 0,
                         0};
const Scene friday{"a Friday off, by the Monday's hours", quiet_monday.hours,
                   "0900F3-1900F3,0900F2-1900F2,0900F1-1900F1,0800-2350", 11, 14, 2};
const Scene whole_friday{"a Friday off up to its usual close, by the Monday's hours", quiet_monday.hours,
                         "0800F3-2350F3,0900F2-1900F2,0900F1-1900F1,0800-2350", 11, 14, 1};
const Scene night{"a Monday off by day, by the Tuesday's hours", "1630F-0600U0840-1550:3456|1630F3-0600F2U0840-1550:2",
                  "1630F4-0600F3U0840F-1520FU1630F-0600U0840-1520", 14, 15, 0};

struct Play {
    const Scene& scene;
    const char *chart, *request = "";
    int others = 0;  // so many days off behind New Year. A year counts its days: a bar ends right ahead of the Monday then
    bool listed = false;  // the run has the list of all trading days as well
};

struct Look {
    Stamp opens;
    double close, asked;  // the last whole bar of the request
    bool operator==(const Look& other) const {
        return opens == other.opens && close == other.close && asked == other.asked;
    }
};

struct Script final : source::PineStrategyHost {
    std::vector<Look> looks;
    std::string request;
    double shown = 0;

    explicit Script(const Play& play) : request(play.request) {
        const auto date = [](int day) { return 20300311 + day; };  // all of them lie in March
        set_syminfo_type("futures");
        set_syminfo_timezone("Etc/UTC");
        set_syminfo_session(play.scene.hours);
        for (int day = 1; day <= play.others; ++day) add_session_holiday(20300100 + day);
        add_session_holiday(date(play.scene.day_off));
        if (*play.scene.own) add_session_correction(date(play.scene.told), play.scene.own);
        if (play.scene.prints) set_syminfo_metadata("closing_prints", play.scene.prints);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!request.empty()) register_security_eval(0, request, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) shown = bar.close;
    }
    void on_source_bar(const Bar& bar) override { looks.push_back({bar.timestamp, bar.close, shown}); }
};

bool check(const Play& play) {
    const Scene& scene = play.scene;
    std::vector<Bar> rows;
    std::vector<std::size_t> ends;  // how many rows there are when a trading day is over
    SessionDates days;
    std::size_t known = 0;
    const auto time = [](int day, int at) { return ((monday + day) * 1440 + at) * minute; };
    const auto add = [&](int day, int at) {
        const auto price = static_cast<double>(rows.size() + 1);
        rows.push_back({price, price, price, price, 1, time(day, at)});
    };
    const auto part = [&](int day, int from, int until) {
        for (int at = from; at < until; at += step) add(day, at);
        if (scene.prints > 1) add(day, until);
    };
    for (int day = 0; day <= last_day; ++day) {
        if (day == first_live_day) known = rows.size();
        if (day % 7 > 4) continue;
        const bool off = day == scene.day_off;
        const auto first = rows.size();
        if (&scene == &night) {
            part(day % 7 ? day - 1 : day - 3, 990, 1800);
            part(day, 520, off || day == scene.told ? 920 : 950);
            if (off) continue;
        } else {
            if (off) continue;
            if (&scene == &friday && day == scene.told) part(day - 3, 540, 1140);
            if (&scene == &whole_friday && day == scene.told) part(day - 3, 480, 1430);
            if (day % 7 == 0) part(day - 2, 540, 1140), part(day - 1, 540, 1140);
            part(day, 480, 1430);
            if (scene.prints == 1) add(day, 1430);
            days.emplace_back(rows[first].timestamp, time(day, 1430));
        }
        ends.push_back(rows.size());
    }
    const auto fail = [&](const std::string& what) {
        std::cerr << "FAIL [" << scene.name << (play.listed ? " and the list" : "") << ", chart " << play.chart << ", asks "
                  << play.request << "]: " << what << '\n';
        return false;
    };
    Script finished(play), live(play);
    if (play.listed) finished.set_symbol_calendar(days), live.set_symbol_calendar(days);
    const auto input = std::to_string(step);
    finished.run(rows.data(), static_cast<int>(rows.size()), input, play.chart);
    if (std::string(play.request) == "1D")
        for (const Look& look : finished.looks) {
            double day = 0;  // the close of the last one that is over with this chart bar
            for (const auto end : ends) if (static_cast<double>(end) <= look.close) day = static_cast<double>(end);
            if (look.asked == day) continue;
            return fail("over history the chart bar that ends with row " + std::to_string(static_cast<int>(look.close))
                        + " has the day up to row " + std::to_string(static_cast<int>(look.asked)) + ", not up to "
                        + std::to_string(static_cast<int>(day)));
        }
    if (!live.stream_begin(rows.data(), static_cast<int>(known), input, play.chart))
        return fail("the live run doesn't begin: " + live.last_error());
    auto shown = live.looks.size();
    for (auto row = known; row < rows.size(); ++row) {
        if (!live.stream_push_bar(rows[row])) return fail("it stops at row " + std::to_string(row) + ": " + live.last_error());
        for (; shown < live.looks.size(); ++shown) {
            if (shown >= finished.looks.size() || !(live.looks[shown] == finished.looks[shown]))
                return fail("chart bar " + std::to_string(shown) + " isn't that of the finished run");
            const auto last = static_cast<std::size_t>(live.looks[shown].close) - 1;
            if (last != row)
                return fail("chart bar " + std::to_string(shown) + " ends with row " + std::to_string(last)
                            + " and comes with row " + std::to_string(row));
        }
    }
    // The newest chart bar can still wait for its end.
    return shown + 1 >= finished.looks.size() || fail("only " + std::to_string(shown) + " chart bars came");
}
}  // namespace

int main() {
    const std::vector<Play> plays{
        {quiet_monday, "2D", "", 1}, {quiet_monday, "3D", "", 2}, {quiet_monday, "4D", "", 3},
        {friday, "60"},       {friday, "240"},       {friday, "1D"},       {friday, "2D"},        {friday, "1W"},
        {friday, "60", "90"}, {friday, "60", "240"}, {friday, "60", "1D"}, {friday, "10", "180"}, {friday, "1D", "1D"},
        {friday, "60", "1D", 0, true}, {friday, "1D", "1D", 0, true}, {friday, "1W", "", 0, true},
        {whole_friday, "60"}, {whole_friday, "240"}, {whole_friday, "1D"}, {whole_friday, "240", "1D"},
        {night, "60"},       {night, "240"},        {night, "1D"},        {night, "60", "240"},
    };
    bool ok = true;
    for (const Play& play : plays) ok &= check(play);
    return ok ? 0 : 1;
}
