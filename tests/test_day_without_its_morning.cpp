#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// Hours with a break at noon. A day can lose its morning: its first bar opens at 13:00 then, or at 14:00. Recorded on
// TradingView, this moves no opening. The day, "2D", the week and the month open with the first hours of their first
// date, for time() and for a request, and "240" counts from where the hours go on behind the break.
// timeframe.change() turns on the first bar that traded.
//
// Recorded as well: a date of the timetable counts also if it has no bar at all. A month opens on it, "2D" takes it in,
// and a week that ends with it ends at its close. Here the list of all trading days names such a date, or hours of its
// own do.
//
// A chart bar shows the latest requested bar whose end isn't later than its own, and with lookahead the one that
// holds it. The dates are made up.

namespace {
using namespace pineforge;
using Time = std::int64_t;

constexpr Time minute = 60'000;
// The bars count from 9:00, and trading goes on a little behind both closes.
constexpr const char* hours = "0930-1200A0900E0920-1206U1300-1600E1300-1611";
constexpr std::pair<int, int> chart[]{{570, 600}, {600, 660}, {660, 726}, {780, 840}, {840, 900}, {900, 971}};
constexpr int opening = 570, closing = 960, behind_noon = 780, last_trade = 971;

constexpr Time date(int month, int day) { return native_calendar::native_civil_days(2033, month, day); }
constexpr int weekday(Time on) { return static_cast<int>((on + 3) % 7); }  // Monday is 0
constexpr Time at(Time on, int minutes) { return (on * 1440 + minutes) * minute; }

// The data begin with the year's first trading date. Of two Fridays without a bar the first one opens a month.
constexpr Time first = date(1, 3), last = date(4, 29), compared_from = date(3, 14), compared_to = date(4, 26);
constexpr Time from_13 = date(3, 21), from_14 = date(4, 18), quiet_first = date(4, 1), quiet_second = date(4, 8);
static_assert(weekday(first) == 0 && weekday(from_13) == 0 && weekday(from_14) == 0);
static_assert(weekday(quiet_first) == 4 && weekday(quiet_second) == 4);

constexpr const char* asked[]{"240", "D", "2D", "W", "M"};
constexpr std::size_t timeframes = std::size(asked);

const std::vector<Time>& trading_dates() {
    static const std::vector<Time> dates = [] {
        std::vector<Time> all;
        for (Time on = first; on < last + 60; ++on)
            if (weekday(on) < 5) all.push_back(on);
        return all;
    }();
    return dates;
}

struct Row {
    std::size_t place;  // of its date among the trading dates
    int opens, ends;
};

// Where a requested bar opens, where it ends for a request, and where time_close() on the chart has its end.
struct Asked {
    Time open, end, chart_end;
};

Time number_of(const std::string& timeframe, std::size_t place) {
    const Time on = trading_dates()[place];
    if (timeframe == "2D") return static_cast<Time>(place / 2);
    if (timeframe == "W") return (on + 3) / 7;
    if (timeframe == "M") return native_calendar::native_civil_date(on).month;
    return on;
}

Asked bar_at(const std::string& timeframe, const Row& row) {
    const auto& dates = trading_dates();
    const Time on = dates[row.place];
    if (timeframe == "240") {
        const bool late = row.opens >= behind_noon;
        const Time end = at(on, late ? last_trade : behind_noon);
        return {at(on, late ? behind_noon : opening), end, end};
    }
    auto from = row.place, to = row.place;
    while (from && number_of(timeframe, from - 1) == number_of(timeframe, row.place)) --from;
    while (number_of(timeframe, to + 1) == number_of(timeframe, row.place)) ++to;
    const Time end = at(dates[to], closing);
    return {at(dates[from], opening), end, timeframe == "D" ? end : at(dates[to + 1], opening)};
}

std::string text(Time ms) {
    if (is_na(ms)) return "na";
    const auto minutes = ms / minute, days = minutes / 1440, of_day = minutes % 1440;
    const auto civil = native_calendar::native_civil_date(days);
    const auto two = [](Time n) { return (n < 10 ? "0" : "") + std::to_string(n); };
    return two(civil.month) + '-' + two(civil.day) + ' ' + two(of_day / 60) + ':' + two(of_day % 60);
}
std::string span(Time open, Time end) { return text(open) + " to " + text(end); }

constexpr const char* columns[]{"time() to time_close()", "timeframe.change()", "a request with lookahead",
                                "a request without lookahead"};
using Cells = std::array<std::array<std::string, std::size(columns)>, timeframes>;

class Script final : public source::PineStrategyHost {
public:
    std::vector<Cells> reads;       // by chart bar
    std::vector<Time> trading_day;  // time_tradingday

    Script() {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_string("tickerid", "TEST:NOON");
        for (auto& cells : now_) cells[2] = cells[3] = "nothing";
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < 2 * timeframes; ++i)
            register_security_eval(static_cast<int>(i), asked[i / 2], input_tf_, i % 2 == 0, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto i = static_cast<std::size_t>(id);
        if (i % 2 == 0 || complete) now_[i / 2][2 + i % 2] = span(bar.timestamp, time_close());
    }
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &session = syminfo_.session;
        for (std::size_t i = 0; i < timeframes; ++i) {
            now_[i][0] = span(pine_time(bar.timestamp, asked[i], "", "", script_tf_, zone, session),
                              pine_time_close(bar.timestamp, asked[i], "", "", script_tf_, zone, session));
            now_[i][1] = tf_change(before_, bar.timestamp, asked[i], zone, session) ? "yes" : "no";
        }
        before_ = bar.timestamp;
        reads.push_back(now_);
        trading_day.push_back(pine_time_tradingday(bar.timestamp, session, zone));
    }

    Cells now_{};
    Time before_ = na<Time>();
};

enum class Told { Nobody, List, OwnHours };

std::int32_t written(Time on) {
    const auto civil = native_calendar::native_civil_date(on);
    return static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
}

bool check(Told told, const std::string& scene) {
    const auto& dates = trading_dates();
    std::vector<Row> rows;
    std::vector<Bar> bars;
    for (std::size_t place = 0; dates[place] <= last; ++place) {
        const Time on = dates[place];
        // Nobody can know that a date without a bar was on the timetable. So both trade there.
        if (told != Told::Nobody && (on == quiet_first || on == quiet_second)) continue;
        const int begins = on == from_13 ? 780 : on == from_14 ? 840 : opening;
        for (const auto& [opens, ends] : chart) {
            if (opens < begins) continue;
            const double price = static_cast<double>(rows.size() + 1);
            rows.push_back({place, opens, ends});
            bars.push_back({price, price, price, price, 1, at(on, opens)});
        }
    }
    Script script;
    bool taken = true;
    if (told == Told::List) {
        std::vector<std::pair<Time, Time>> list;
        for (const Time on : dates) list.emplace_back(at(on, opening), at(on, closing));
        taken = script.set_symbol_calendar(std::move(list));
    }
    if (told == Told::OwnHours)
        for (const Time on : {quiet_first, quiet_second})
            taken = taken && script.add_session_correction(written(on), hours);
    script.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    if (!taken || script.last_run_status() || !script.last_error().empty() || script.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << scene << ": expected " << rows.size() << " chart bars, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    const auto compare = [&](std::size_t i, const std::string& what, const std::string& want, const std::string& got) {
        if (want == got) return true;
        std::cerr << "FAIL " << scene << ", " << what << ", chart bar of " << text(bars[i].timestamp) << ": expected "
                  << want << ", got " << got << '\n';
        ok = false;
        return false;
    };
    const auto compared = [&](std::size_t i) {
        return dates[rows[i].place] >= compared_from && dates[rows[i].place] <= compared_to;
    };
    for (std::size_t i = 0; i < rows.size(); ++i)
        if (compared(i) && !compare(i, "time_tradingday", text(at(dates[rows[i].place], 0)),
                                    text(script.trading_day[i]))) break;
    for (std::size_t frame = 0; frame < timeframes; ++frame) {
        const std::string timeframe = asked[frame];
        std::array<bool, std::size(columns)> failed{};
        std::vector<Asked> begun;  // the requested bars that these rows have opened
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const auto now = bar_at(timeframe, rows[i]);
            const bool changes = begun.empty() || begun.back().open != now.open;
            if (changes) begun.push_back(now);
            if (!compared(i)) continue;
            const bool over = now.end <= at(dates[rows[i].place], rows[i].ends);
            const auto& ended = over ? now : begun[begun.size() - 2];
            const std::array<std::string, std::size(columns)> want{
                span(now.open, now.chart_end), changes ? "yes" : "no", span(now.open, now.end),
                span(ended.open, ended.end)};
            for (std::size_t column = 0; column < want.size(); ++column)
                failed[column] = failed[column] || !compare(i, "\"" + timeframe + "\", " + columns[column],
                                                            want[column], script.reads[i][frame][column]);
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = check(Told::Nobody, "nobody told");
    ok = check(Told::List, "two dates without a bar, all trading days listed") && ok;
    ok = check(Told::OwnHours, "two dates without a bar, each with hours of its own") && ok;
    return ok ? 0 : 1;
}
