#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <set>
#include <string>
#include <utility>
#include <vector>

// Hours can change on a date: 0900-1500#20341016/0900-1445 closes a quarter of an hour earlier from 16 October 2034 on.
// A Sunday or a Saturday that trades is a day like the others all the same (docs/pages/mtf.md), by the hours of its own
// date: it has its own day, the week holds its bars, a month that begins with it opens there, and ta.vwap begins anew.
// Without bars it is no day, and such a month opens on the Monday, as the week does. So a text whose entries all say
// the same gives every value that one entry gives over history, on each chart. A live run with it gives them, too, but
// for what nobody knows yet (known_live). The market, its dates and its prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// Date 0 is Monday, 18 September 2034, and the last one Friday, 3 November. Mondays to Fridays trade, and if weekend
// days do, Sunday, 1 October, and Saturday, 21 October. The second entry begins on Monday, 16 October.
constexpr Stamp first = native_calendar::native_civil_days(2034, 9, 18);
constexpr int dates = 47, sunday = 13, second_entry = 28, saturday = 33;
constexpr bool trades(int date, bool weekends) {
    return date % 7 < 5 || (weekends && (date == sunday || date == saturday));
}
constexpr int opens = 540, step = 15;
constexpr Stamp at(int date, int time) { return ((first + date) * 1440 + time) * 60'000; }

struct Hours {
    std::string text;
    int later_close = 900;  // of the second entry; the first one closes at 15:00
    int closes(int date) const { return date < second_entry ? 900 : later_close; }
};

using Table = std::vector<std::vector<double>>;
const std::vector<const char*> asked{"D", "2D", "W", "M"};
std::vector<std::string> names() {
    std::vector<std::string> all{"time", "time_close", "time_tradingday", "session.ismarket", "session.isfirstbar",
                                 "session.islastbar", "ta.vwap"};
    for (const std::string timeframe : asked) {
        for (const char* name : {"time ", "time_close ", "timeframe.change "}) all.push_back(name + timeframe);
        for (const std::string its : {" of the request ", " with lookahead "})
            for (const char* name : {"time", "close", "volume"}) all.push_back(name + its + timeframe);
    }
    return all;
}

struct Script final : source::PineStrategyHost {
    Table reads;
    std::vector<Bar> days;  // the bars of a day that the request has completed

    explicit Script(const Hours& hours) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours.text);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        // A chart asks for its own timeframe and for longer ones.
        const char unit = script_tf_.back();
        for (int id = unit == 'M' ? 6 : unit == 'W' ? 4 : 0; id < 8; ++id)
            register_security_eval(id, asked[static_cast<std::size_t>(id / 2)], input_tf_, id % 2 != 0, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id % 2) shown_[id] = bar;
        if (complete && id == 0) days.push_back(bar);
    }
    void on_source_bar(const Bar& bar) override {
        const auto now = bar.timestamp;
        const auto &tz = syminfo_.timezone, &hours = syminfo_.session, &chart = session_timeframe();
        std::vector<double> row{double(now), double(time_close()), double(pine_time_tradingday_calendar(now)),
                                double(bool(session_ismarket_)), double(bool(session_isfirstbar_)),
                                double(bool(session_islastbar_)),
                                average_.compute(bar.close, bar.volume, now, tz, hours)};
        for (std::size_t i = 0; i < asked.size(); ++i) {
            row.push_back(double(pine_time(now, asked[i], "", "", chart, tz, hours)));
            row.push_back(double(pine_time_close(now, asked[i], "", "", chart, tz, hours)));
            row.push_back(before_ && tf_change(before_, now, asked[i], tz, hours));
            for (const auto& its : {shown_[2 * i], shown_[2 * i + 1]})
                for (const double value : {double(its.timestamp), its.close, its.volume}) row.push_back(value);
        }
        reads.push_back(row);
        before_ = now;
    }

    ta::VWAP average_;
    Bar shown_[8]{};
    Stamp before_ = 0;
};

struct Way {
    std::string input, chart;
    bool live;      // from Thursday, 28 September, on
    bool weekends;  // whether the Sunday and the Saturday trade
};

std::string named(const Hours& hours, const Way& way) {
    return hours.text + ", bars of " + way.input + " on a chart of " + way.chart + (way.live ? ", live" : ", history")
        + (way.weekends ? "" : ", no bars on a weekend");
}

std::vector<Bar> rows_of(const Hours& hours, const Way& way) {
    std::vector<Bar> rows;
    for (int date = 0; date < dates; ++date) {
        if (!trades(date, way.weekends)) continue;
        for (int time = opens; time < hours.closes(date); time += step) {
            const auto i = rows.size();
            const double price = 100 + static_cast<double>(i * 7 % 11);
            rows.push_back({price, price + 1, price - 1, price, static_cast<double>(1 + i % 3), at(date, time)});
            if (way.input == "1D") break;
        }
    }
    return rows;
}

bool play(Script& script, const Hours& hours, const Way& way) {
    const auto rows = rows_of(hours, way);
    if (!way.live) {
        script.run(rows.data(), static_cast<int>(rows.size()), way.input, way.chart);
    } else {
        std::size_t known = 0;
        while (rows[known].timestamp < at(10, 0)) ++known;
        bool taken = script.stream_begin(rows.data(), static_cast<int>(known), way.input, way.chart);
        for (auto i = known; taken && i < rows.size(); ++i) {
            taken = script.stream_advance_time(rows[i].timestamp) && script.stream_push_bar(rows[i]);
            if (!taken) std::cerr << "the live bar at " << rows[i].timestamp << " was refused. ";
        }
        if (!taken && script.last_error().empty()) return false;
    }
    return !script.last_run_status() && script.last_error().empty() && !script.reads.empty();
}

// A live run reads what its backtest reads, but for what nobody knows yet. With lookahead a backtest shows the last
// price of a period from its first bar on. And nobody told the live run of the Sunday and the Saturday, so it learns
// of each with its first bar: the closes that it names before that leave the date out, and the requested week was
// given out on Friday (docs/pages/mtf.md, docs/pages/timeframes.md). One time isn't compared either: the data begin
// inside September, and on a chart of months a live run gives the request the time of their first bar there.
bool known_live(const std::string& value, const Way& way, std::size_t bar) {
    static const std::set<std::string> before_the_date{
        "time_close 2D", "time_close W", "time_close M", "time of the request W", "close of the request W",
        "volume of the request W", "time with lookahead W"};
    const bool last_price = value.rfind("close with", 0) == 0 || value.rfind("volume with", 0) == 0;
    const bool begun = way.chart == "1M" && bar == 0
        && (value == "time of the request M" || value == "time with lookahead M");
    return !last_price && !begun && !(way.weekends && before_the_date.count(value));
}

// Against the backtest of one entry, a live run as well. The live run of one entry says nothing here: beside hours that
// name their days it can leave out such a date itself. Every value that differs is named once, with its first bar.
bool alike(const Hours& one, const Hours& other, const Way& way) {
    Script want(one), got(other);
    const auto name = named(other, way);
    const bool played = play(want, one, {way.input, way.chart, false, way.weekends}), ran = play(got, other, way);
    if (!played || !ran || got.reads.size() != want.reads.size()) {
        std::cerr << "FAIL " << name << ": expected " << want.reads.size() << " bars without an error, as with one"
                  << " entry over history ('" << want.last_error() << "'), got " << got.reads.size() << ", '"
                  << got.last_error() << "'\n";
        return false;
    }
    const auto all = names();
    bool ok = true;
    for (std::size_t k = 0; k < all.size(); ++k) {
        std::size_t parted = 0, at_bar = 0;
        for (std::size_t i = 0; i < want.reads.size(); ++i) {
            if (way.live && !known_live(all[k], way, i)) continue;
            const double a = got.reads[i][k], b = want.reads[i][k];
            if (a != b && !(std::isnan(a) && std::isnan(b)) && !parted++) at_bar = i;
        }
        if (!parted) continue;
        std::cerr << "FAIL " << name << ", " << all[k] << " on " << parted << " of " << want.reads.size()
                  << " bars, first at " << static_cast<Stamp>(want.reads[at_bar][0]) << ": expected "
                  << std::to_string(want.reads[at_bar][k]) << " as with one entry over history, got "
                  << std::to_string(got.reads[at_bar][k]) << '\n';
        ok = false;
    }
    return ok;
}

// On a chart of 15 minutes, by the rule: each date that trades is a day, by the hours of its own entry.
bool by_the_rule(const Hours& hours, bool live, bool weekends) {
    const Way way{"15", "15", live, weekends};
    const auto name = named(hours, way);
    const auto rows = rows_of(hours, way);
    Script script(hours);
    if (!play(script, hours, way) || script.reads.size() != rows.size()) {
        std::cerr << "FAIL " << name << ": expected " << rows.size() << " bars without an error, got "
                  << script.reads.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    double paid = 0, volume = 0;
    std::vector<Stamp> openings;
    int before = -1;
    for (std::size_t i = 0; i < script.reads.size(); ++i) {
        const auto date = static_cast<int>(rows[i].timestamp / kMsPerDay - first);
        const bool begins = date != before;
        if (begins) {
            paid = volume = 0;
            openings.push_back(at(date, opens));
        }
        paid += rows[i].close * rows[i].volume;
        volume += rows[i].volume;
        // September opens on Friday the 1st, November on Wednesday the 1st, and October on the Sunday if it trades, or
        // on the Monday behind it.
        const int october = weekends ? sunday : sunday + 1;
        const int month = date < october ? -17 : date < 44 ? october : 44;
        const auto& read = script.reads[i];
        const auto same = [&](const char* what, double got, double want) {
            if (std::abs(got - want) < 1e-9) return;
            std::cerr << "FAIL " << name << ", " << what << " at " << rows[i].timestamp << ": expected "
                      << std::to_string(want) << ", got " << std::to_string(got) << '\n';
            ok = false;
        };
        same("ta.vwap", read[6], paid / volume);
        same("time(\"D\")", read[7], double(at(date, opens)));
        same("time_close(\"D\")", read[8], double(at(date, hours.closes(date))));
        same("timeframe.change(\"D\")", read[9], begins && i > 0);
        same("time(\"W\")", read[25], double(at(date - date % 7, opens)));
        same("time(\"M\")", read[34], double(at(month, opens)));
        same("timeframe.change(\"M\")", read[36], begins && (date == october || date == 44));
        before = date;
        if (!ok) return false;  // the later bars say no more
    }
    for (std::size_t i = 0; i + 1 < openings.size(); ++i) {
        if (i < script.days.size() && script.days[i].timestamp == openings[i]) continue;
        std::cerr << "FAIL " << name << ": expected day " << i << " of the request at " << openings[i] << ", got "
                  << script.days.size() << " days";
        if (i < script.days.size()) std::cerr << " and that one at " << script.days[i].timestamp;
        std::cerr << '\n';
        return false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    const std::string changes = "#20341016/", behind = "#20341204/";
    const std::vector<std::pair<std::string, std::string>> charts{  // the rows and the chart that they make
        {"15", "15"}, {"15", "60"}, {"15", "240"}, {"15", "1D"}, {"15", "1W"}, {"15", "1M"},
        {"1D", "1D"}, {"1D", "1W"}, {"1D", "1M"}};
    for (const std::string days : {"", ":23456"}) {
        const std::string usual = "0900-1500" + days, shorter = "0900-1445" + days;
        const Hours one{usual}, same{usual + changes + usual + behind + usual},
            changed{usual + changes + shorter + behind + usual, 885};
        for (const bool weekends : {true, false})
            for (const bool live : {false, true}) {
                ok &= by_the_rule(changed, live, weekends);
                for (const auto& [input, chart] : charts) {
                    // A live run refuses the bar of a weekend day of which nobody told it, with one entry, too, where
                    // the chart's week is over with Friday, and beside hours that name their days on every chart but
                    // that of 15 minutes. There such a date needs its hours in session_corrections.
                    const bool refused = live && weekends && (chart == "1W" || (!days.empty() && chart != "15"));
                    if (!refused) ok &= alike(one, same, {input, chart, live, weekends});
                }
            }
    }
    return ok ? 0 : 1;
}
