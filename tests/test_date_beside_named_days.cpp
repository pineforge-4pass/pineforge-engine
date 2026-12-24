#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// Hours can name their days, as 0930-1600:23456 does. Where the rows hold another date inside such
// hours, the market traded there, and the date is a day like the others: it has a daily bar of its
// own, several days count it, and its week takes it (docs/pages/mtf.md). A Tuesday with the same
// rows gives the same. "Hours that run over midnight follow the same rule". The dates and the volumes
// are made up. For a Saturday from 9:30 to 16:00 the day and the week are those of 1.16.0, which added
// the Saturday to the pair before it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day = 1440 * minute;
constexpr int width = 30;  // of a row, in minutes
// A date in January 2025, times a day, counts from here. The 6th is a Monday. UTC.
constexpr Stamp january = (native_calendar::native_civil_days(2025, 1, 1) - 1) * day;

struct Span {
    int from, to;  // in minutes of the date. The evening before it is below zero.
};
// The date on which a requested bar opens, and its volume.
using Held = std::pair<int, double>;

struct Case {
    const char* name;
    const char* session;
    const char* chart;
    bool ahead;
    std::vector<int> dates;
    std::vector<Span> usual;                         // the rows of a date
    std::vector<std::pair<int, std::vector<Span>>> own;  // of a date that has others
    std::vector<int> begun;                          // where timeframe.change("D") is true
    std::vector<Held> days, pairs, weeks;            // that are over. No pair or week: not compared.
    std::vector<std::pair<int, Span>> listed = {};   // the hours of each date in the list of all trading days
    std::vector<std::pair<int, const char*>> told = {};  // the hours that the run is given for one date
};

struct Chart final : source::PineStrategyHost {
    const bool ahead;
    std::vector<Held> over[3];  // of each request, in order
    std::vector<int> begun;
    Stamp before = 0;

    explicit Chart(bool lookahead) : ahead(lookahead) {}
    static int date_of(Stamp at) { return static_cast<int>((at - january) / day); }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        int id = 0;
        for (const char* timeframe : {"D", "2D", "W"})
            register_security_eval(id++, timeframe, input_tf_, ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        auto& list = over[static_cast<std::size_t>(id)];
        const int date = date_of(bar.timestamp);
        if (!complete || (!list.empty() && list.back().first == date)) return;
        list.emplace_back(date, bar.volume);
    }
    void on_source_bar(const Bar& bar) override {
        if (before && tf_change(before, bar.timestamp, "D", syminfo_.timezone, syminfo_.session))
            begun.push_back(date_of(bar.timestamp));
        before = bar.timestamp;
    }
};

std::ostream& operator<<(std::ostream& out, const Held& held) {
    return out << held.first << ':' << held.second;
}

template<class Values>
bool same(const Case& c, const char* what, const Values& want, const Values& got) {
    if (want == got) return true;
    std::cerr << "FAIL [" << c.name << ", chart " << c.chart << "] " << what << ": expected";
    for (const auto& value : want) std::cerr << ' ' << value;
    std::cerr << ", got";
    for (const auto& value : got) std::cerr << ' ' << value;
    std::cerr << '\n';
    return false;
}

bool check(const Case& c) {
    std::vector<Bar> rows;
    for (const int date : c.dates) {
        // Each minute has the place of its date in the week as its volume.
        const int share = date > 11 ? date - 12 : date - 5;
        const auto* spans = &c.usual;
        for (const auto& [other, its] : c.own)
            if (other == date) spans = &its;
        for (const Span& span : *spans)
            for (int at = span.from; at < span.to; at += width) {
                const double price = static_cast<double>(rows.size() + 1);
                rows.push_back({price, price, price, price, static_cast<double>(width * share),
                                january + date * day + at * minute});
            }
    }
    Chart chart(c.ahead);
    chart.set_syminfo_type("stock");
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session(c.session);
    std::vector<std::pair<Stamp, Stamp>> listed;
    for (const auto& [date, hours] : c.listed)
        listed.emplace_back(january + date * day + hours.from * minute, january + date * day + hours.to * minute);
    if (!listed.empty() && !chart.set_symbol_calendar(listed)) {
        std::cerr << "NOT COMPARED [" << c.name << "]: the list was refused\n";
        return false;
    }
    for (const auto& [date, hours] : c.told) {
        if (chart.add_session_correction(20250100 + date, hours)) continue;
        std::cerr << "NOT COMPARED [" << c.name << "]: the hours of a date were refused\n";
        return false;
    }
    chart.run(rows.data(), static_cast<int>(rows.size()), std::to_string(width), c.chart);
    if (chart.last_run_status() || !chart.last_error().empty()) {
        std::cerr << "NOT COMPARED [" << c.name << ", chart " << c.chart << "]: expected status 0, got "
                  << chart.last_run_status() << " and '" << chart.last_error() << "'\n";
        return false;
    }
    bool ok = same(c, "days begun on", c.begun, chart.begun);
    ok &= same(c, "D", c.days, chart.over[0]);
    if (!c.pairs.empty()) ok &= same(c, "2D", c.pairs, chart.over[1]);
    if (!c.weeks.empty()) ok &= same(c, "W", c.weeks, chart.over[2]);
    return ok;
}
}  // namespace

int main() {
    const std::vector<int> week{6, 7, 8, 9, 10, 11, 13}, opens{7, 8, 9, 10, 11, 13};
    const std::vector<Span> whole{{570, 960}}, halves{{570, 720}, {780, 960}}, late_and_early{{420, 1080}};
    constexpr char named[] = "0930-1600:23456";
    constexpr char at_noon[] = "0930-1200,1300-1600:23456", any_noon[] = "0930-1200,1300-1600";

    // 1 to 3 January are trading dates by the hours, so the pairs open on the 3rd, before the data,
    // and on the 7th, the 9th and the 11th. Without the Saturday the last one would open on the 13th.
    const std::vector<Held> days{{6, 390}, {7, 780}, {8, 1170}, {9, 1560}, {10, 1950}, {11, 2340}, {13, 390}};
    const std::vector<Held> pairs{{7, 1950}, {9, 3510}, {11, 2730}}, weeks{{6, 8190}};
    const std::vector<Held> noon_days{{6, 330}, {7, 660}, {8, 990}, {9, 1320}, {10, 1650}, {11, 1980}, {13, 330}};
    const std::vector<Held> noon_pairs{{7, 1650}, {9, 2970}, {11, 2310}}, noon_weeks{{6, 6930}};

    std::vector<Case> cases;
    for (const char* chart : {"60", "D"}) {
        cases.push_back({"a Saturday beside named days", named, chart, false, week, whole, {}, opens,
                         days, pairs, weeks});
        cases.push_back({"the same with a break at noon", at_noon, chart, false, week, halves, {}, opens,
                         noon_days, noon_pairs, noon_weeks});
        cases.push_back({"a break at noon and no named days", any_noon, chart, false, week, halves, {}, opens,
                         noon_days, noon_pairs, noon_weeks});
    }
    // A U joins the halves of a date, so the hourly bar of 12:00 opens in the break and trades from 12:30 on. It
    // "belongs to the day in which it trades" (tests/test_chart_bar_opens_in_break.cpp), a Saturday's, too.
    const std::vector<Span> joined{{540, 690}, {750, 900}};
    const std::vector<Held> joined_days{{6, 300}, {7, 600}, {8, 900}, {9, 1200}, {10, 1500}, {11, 1800}, {13, 300}};
    const std::vector<Held> joined_pairs{{7, 1500}, {9, 2700}, {11, 2100}}, joined_weeks{{6, 6300}};
    for (const bool ahead : {false, true}) {
        cases.push_back({ahead ? "a bar that opens in the break, lookahead" : "a bar that opens in the break",
                         "0900-1130U1230-1500:23456", "60", ahead, week, joined, {}, opens, joined_days, joined_pairs,
                         joined_weeks});
        cases.push_back({ahead ? "the same without named days, lookahead" : "the same without named days",
                         "0900-1130U1230-1500", "60", ahead, week, joined, {}, opens, joined_days, joined_pairs,
                         joined_weeks});
    }
    // Rows from 7:00 to 18:00. On an hourly chart a day takes the chart bars that open inside the
    // hours, here up to 16:30, and the week holds the same ones. A daily chart that the run joins from
    // the rows leaves out those outside the hours, so it has the bars of a date without them.
    // expectation corrected: a daily chart bar took the rows up to the next day's opening, those from
    // 7:00 to 9:30 belonged to the day before, and the week had every row -> none of them counts,
    // because such a chart "leaves such bars out, too, so it has the bars that a request shows"
    // (docs/pages/mtf.md).
    cases.push_back({"a long Saturday", named, "60", false, week, whole, {{11, late_and_early}}, opens,
                     {{6, 390}, {7, 780}, {8, 1170}, {9, 1560}, {10, 1950}, {11, 2520}, {13, 390}},
                     {{7, 1950}, {9, 3510}, {11, 2910}}, {{6, 8370}}});
    cases.push_back({"a long Tuesday", named, "60", false, week, whole, {{7, late_and_early}}, opens,
                     {{6, 390}, {7, 840}, {8, 1170}, {9, 1560}, {10, 1950}, {11, 2340}, {13, 390}},
                     {{7, 2010}, {9, 3510}, {11, 2730}}, {{6, 8250}}});
    cases.push_back({"a long Saturday", named, "D", false, week, whole, {{11, late_and_early}}, opens,
                     days, pairs, weeks});
    cases.push_back({"a long Tuesday", named, "D", false, week, whole, {{7, late_and_early}}, opens,
                     days, pairs, weeks});
    // If the run is told these hours for the date, its day has all of the rows on either chart.
    for (const char* chart : {"60", "D"}) {
        cases.push_back({"a long Saturday with hours of its own", named, chart, false, week, whole,
                         {{11, late_and_early}}, opens,
                         {{6, 390}, {7, 780}, {8, 1170}, {9, 1560}, {10, 1950}, {11, 3960}, {13, 390}},
                         {{7, 1950}, {9, 3510}, {11, 4350}}, {{6, 9810}}, {}, {{11, "0700-1800"}}});
        cases.push_back({"a long Tuesday with hours of its own", named, chart, false, week, whole,
                         {{7, late_and_early}}, opens,
                         {{6, 390}, {7, 1320}, {8, 1170}, {9, 1560}, {10, 1950}, {11, 2340}, {13, 390}},
                         {{7, 2490}, {9, 3510}, {11, 2730}}, {{6, 8730}}, {}, {{7, "0700-1800"}}});
    }
    // The list of all trading days has the Saturday, too, up to 13:00. It gives all the hours of its
    // dates, so the rows from 14:00 to 15:00 are in no day. Hours that name no days go on until 16:00
    // on every date. There 13:00 is an early close, and behind one the next day begins without a
    // change of "D" (docs/pages/mtf.md).
    const std::vector<int> from_tuesday{7, 8, 9, 10, 11, 13};
    const std::vector<std::pair<int, std::vector<Span>>> goes_on{{11, {{570, 780}, {840, 900}}}};
    const std::vector<Held> short_days{{7, 780}, {8, 1170}, {9, 1560}, {10, 1950}, {11, 1260}, {13, 390}};
    const std::vector<Held> short_pairs{{7, 1950}, {9, 3510}, {11, 1650}};
    std::vector<std::pair<int, Span>> listed;
    for (const int date : {1, 2, 3, 6, 7, 8, 9, 10, 11, 13, 14})
        listed.push_back({date, {570, date == 11 ? 780 : 960}});
    cases.push_back({"rows behind a listed Saturday's close", named, "60", false, from_tuesday, whole, goes_on,
                     {8, 9, 10, 11, 13}, short_days, short_pairs, {}, listed});
    cases.push_back({"the same, and the hours name no days", "0930-1600", "60", false, from_tuesday, whole, goes_on,
                     {8, 9, 10, 11}, short_days, short_pairs, {}, listed});
    listed.erase(listed.begin(), listed.begin() + 4);
    cases.push_back({"the same with a list that begins with the rows", named, "60", false, from_tuesday, whole,
                     goes_on, {8, 9, 10, 11, 13}, short_days, short_pairs, {}, listed});
    // With lookahead the days are read ahead. The last one isn't over: its rows end at noon.
    for (const char* session : {named, at_noon})
        cases.push_back({"the data end inside a Saturday, lookahead", session, "60", true,
                         {6, 7, 8, 9, 10, 11}, {{570, 720}}, {{11, {{570, 690}}}}, {7, 8, 9, 10, 11},
                         {{6, 150}, {7, 300}, {8, 450}, {9, 600}, {10, 750}}, {}, {}});
    // Each day opens on the evening before it, at 17:00, and so does a Saturday: "the bars from Friday 17:00
    // to Saturday 16:00 are Saturday's day, and those between Friday's close at 16:00 and 17:00 are in none".
    // expectation corrected: no day for the Saturday, and no place in a pair or in its week -> all three,
    // because a date with bars inside the hours is a day like the others, as in 1.16.0.
    constexpr char over_midnight[] = "1700-1600:23456";
    const std::vector<int> without_saturday{6, 7, 8, 9, 10, 13};
    const std::vector<Span> overnight{{-420, 960}}, evening_alone{{-420, -180}}, and_the_pause{{-420, 1020}};
    const auto with = [](std::vector<Held> held, const std::vector<Held>& more) {
        held.insert(held.end(), more.begin(), more.end());
        return held;
    };
    const std::vector<Held> five{{5, 1380}, {6, 2760}, {7, 4140}, {8, 5520}, {9, 6900}}, two{{6, 6900}, {8, 12420}};
    for (const char* chart : {"60", "D"}) {
        // The day opens on Friday's evening also without a row there, and a daily chart bar has that time.
        const int begins = *chart == 'D' ? 10 : 11;
        cases.push_back({"a Saturday beside hours over midnight", over_midnight, chart, false, week, overnight,
                         {{11, whole}}, {6, 7, 8, 9, begins, 12}, with(five, {{10, 2340}, {12, 1380}}),
                         with(two, {{10, 3720}}), {{5, 23040}}});
        cases.push_back({"rows from Friday 17:00 on", over_midnight, chart, false, week, overnight,
                         {{11, evening_alone}}, {6, 7, 8, 9, 10, 12}, with(five, {{10, 1440}, {12, 1380}}),
                         with(two, {{10, 2820}}), {{5, 22140}}});
        cases.push_back({"rows between Friday's close and 17:00", over_midnight, chart, false, without_saturday,
                         overnight, {{10, and_the_pause}}, {6, 7, 8, 9, 12}, with(five, {{12, 1380}}), two,
                         {{5, 20700}}});
    }
    bool ok = true;
    for (const auto& c : cases) ok &= check(c);
    return ok ? 0 : 1;
}
