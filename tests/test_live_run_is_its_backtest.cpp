#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

// A live run shows its script what the finished run on the same rows shows it: at every chart bar the bar itself and
// the last whole bar of each request, and in the end the same trades; and a chart bar comes with its own last row,
// never with the first one behind it. The hours have one part, a night apart from the day (written in front of it,
// where it belongs to the next day, or behind it), an evening in front of the day, a break at noon, or they go round
// the clock until the weekend. The feed sends closing prints (one trade stamped at the close of each trading day, or
// at the weekend alone where the hours go round the clock, and the run is told of them), one at the end of every part
// of the hours (told with 2, the word `all`), or none. The live run begins behind a close or in the middle of a day.
// The requests are plain, or they look ahead and read close[1].
// The third week has a day off, and a day that closes early. The rows are of 15 minutes and the dates are made up.
// The prices jump, so that a wrong bar shows in the trades.
// NOT ASKED YET:
// - a day off where the night comes behind the day. The night before it runs into the day off, and a live chart bar
//   of a day ends without that night.
// - a closing print on a day that closes early. A finished chart bar in front of it already has the print's price.
// - lookahead with close[1] in a run that begins behind a close. A request within the day whose last bar the close
//   cuts short shows the bar before it until its first bar behind the start is over.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, whole_day = 1440 * minute;
constexpr Stamp monday = 1'736'121'600'000;  // 6 January 2025, 0:00 UTC, day 0
constexpr int live_from = 9, day_off = 16, short_day = 18, step = 15;
constexpr int written(int day) { return 20250106 + day; }  // all of them lie in January

struct Part {
    int opens, closes;  // in minutes of the day
};
struct Market {
    const char *name, *hours, *short_hours;
    std::vector<Part> parts, short_parts;
    bool night_of_the_next_day = false;  // then there is none on the evening before a day off
    bool has_day_off = true;
    std::size_t ends_with = 0;  // the part whose close is the trading day's
    bool prints_at_the_weekend_alone = false;
    bool careful = true;  // the requests with lookahead and close[1], too
    int last_day = 25;    // a Friday
};
const Market markets[]{
    {"one part", "0930-1600", "0930-1300", {{570, 960}}, {{570, 780}}},
    {"a night in front of the day", "1500-0500,0845-1345:23456", nullptr, {{525, 825}, {900, 1740}}, {}, true},
    {"a night behind the day", "0845-1345,1500-0500:23456", nullptr, {{525, 825}, {900, 1740}}, {}, false, false, 1},
    {"a break at noon", "0930-1200,1300-1600", "0930-1200", {{570, 720}, {780, 960}}, {{570, 720}}, false, true, 1},
    {"a night in front of the day, written with a U", "1500-0500U0845-1345:23456", nullptr,
     {{525, 825}, {900, 1740}}, {}, true, true, 0, false, false},
    {"an evening in front of the day", "1900-0745,0830-1315", nullptr, {{-300, 465}, {510, 795}}, {}, false, false, 1,
     false, true, 18},  // the Friday that ends a bar of two days
    {"round the clock until the weekend", "1700-1700", nullptr, {{-420, 1020}}, {}, false, false, 0, true}};

constexpr const char* charts[]{"15", "45", "60", "1D", "2D"};
constexpr const char* asked[]{"30", "45", "60", "120", "240", "1D", "2D", "1W"};
std::vector<std::string> requests_on(const std::string& chart) {
    const auto shortest = std::find(std::begin(asked), std::end(asked), chart == "15" ? std::string("30") : chart);
    return {shortest, std::end(asked)};
}

enum Prints { none, last_close, every_part };  // told as 1 and as 2, the word `all`
struct Play {
    Prints prints;
    bool ahead, from_the_middle;
};

pf_strategy_t handle(BacktestEngine& engine) { return static_cast<pf_strategy_t>(&engine); }

struct Script final : source::PineStrategyHost {
    std::vector<std::vector<Bar>> reads;  // at each chart bar: its own, then the last whole one of each request
    std::vector<std::size_t> came_with;   // the row that was given when the chart bar came
    std::size_t row = 0;
    bool taken = true;                    // the day off and the short day

    Script(const Market& market, const Play& play, std::vector<std::string> requests)
        : requests_(std::move(requests)), now_(requests_.size()), whole_(requests_.size()), ahead_(play.ahead) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
        if (play.prints) set_syminfo_metadata("closing_prints", play.prints);
        if (market.has_day_off) taken = strategy_add_syminfo_session_holiday(handle(*this), written(day_off)) == 0;
        if (const char* const hours = play.prints ? nullptr : market.short_hours)
            taken &= strategy_add_syminfo_session_correction(handle(*this), written(short_day), hours) == 0;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests_.size(); ++i)
            register_security_eval(static_cast<int>(i), requests_[i], input_tf_, ahead_, false);
    }
    // As the converter writes it: a bar is put away when it is whole, and close[1] is the close of the last of these.
    void evaluate_security(int id, const Bar& bar, bool whole) override {
        const auto i = static_cast<std::size_t>(id);
        if (ahead_) now_[i] = whole_[i];
        if (whole) (ahead_ ? whole_ : now_)[i] = bar;
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar& bar) override {
        std::vector<Bar> read{bar};
        read.insert(read.end(), now_.begin(), now_.end());
        reads.push_back(std::move(read));
        came_with.push_back(row);
        long long key = 0;
        for (std::size_t i = 0; i < now_.size(); ++i)
            key += static_cast<long long>(i + 1) * std::llround(now_[i].close);
        const bool up = key % 2 == 0;
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        strategy_entry(up ? "L" : "S", up, none, none, static_cast<double>(1 + key % 5));
    }
    // Each closed trade by itself. The last bar of a finished run can close one that the live run still has open.
    std::map<std::tuple<Stamp, bool, double, double>, int> own_trades(Stamp before) const {
        std::map<std::tuple<Stamp, bool, double, double>, int> all;
        for (int i = 0; i < trade_count(); ++i) {
            const auto one = closed_trade(static_cast<std::size_t>(i));
            if (one.open_at_end || one.exit_time >= before) continue;
            ++all[{one.entry_time, one.is_long, one.entry_price, one.qty}];
        }
        return all;
    }

private:
    std::vector<std::string> requests_;
    std::vector<Bar> now_, whole_;
    bool ahead_;
};

struct Rows {
    std::vector<pf_bar_t> all;
    std::size_t known = 0;  // so many come before the live run begins
};
Rows rows_of(const Market& market, const Play& play) {
    Rows rows;
    int k = 0;
    const auto price = [&] {
        ++k;
        return 1000.0 + (k * 7919LL + k / 7 * 131) % 997;
    };
    for (int day = 0; day <= market.last_day; ++day) {
        if (day % 7 > 4 || (day == day_off && market.has_day_off)) continue;
        const auto begins = rows.all.size();
        const bool closes_early = day == short_day && market.short_hours && !play.prints;
        const auto& parts = closes_early ? market.short_parts : market.parts;
        for (std::size_t i = 0; i < parts.size(); ++i) {
            if (market.night_of_the_next_day && i && day + 1 == day_off) continue;
            for (int time = parts[i].opens; time < parts[i].closes; time += step) {
                const double p = price();
                rows.all.push_back({p, p + 1, p - 1, p + 0.5, 1.0 + k % 7, monday + day * whole_day + time * minute});
            }
            if (!play.prints) continue;
            if (play.prints == last_close && i != std::min(market.ends_with, parts.size() - 1)) continue;
            if (market.prints_at_the_weekend_alone && day % 7 != 4) continue;
            const double p = price();
            rows.all.push_back({p, p, p, p, 1, monday + day * whole_day + parts[i].closes * minute});
        }
        if (day == live_from) rows.known = play.from_the_middle ? (begins + rows.all.size()) / 2 : begins;
    }
    return rows;
}

bool alike(const Bar& one, const Bar& other) {
    return one.timestamp == other.timestamp && one.open == other.open && one.high == other.high
        && one.low == other.low && one.close == other.close && one.volume == other.volume;
}
std::string told(Stamp time) {
    if (time == 0) return "no bar";
    const auto day = (time - monday) / whole_day, minutes = (time - monday) % whole_day / minute;
    return "day " + std::to_string(day) + ", " + std::to_string(minutes / 60) + (minutes % 60 < 10 ? ":0" : ":")
        + std::to_string(minutes % 60);
}
std::string told(const Bar& bar) { return told(bar.timestamp) + " with close " + std::to_string(bar.close); }

bool check(const Market& market, const Play& play, const char* chart) {
    const auto say = [&](const std::string& what) {
        std::cerr << market.name
                  << (play.prints == every_part ? ", a print at every part's end" : play.prints ? ", closing prints" : "")
                  << (play.ahead ? ", lookahead with close[1]" : "")
                  << (play.from_the_middle ? ", from the middle of a day" : ", from behind a close") << ", chart "
                  << chart << ": " << what << '\n';
        return false;
    };
    const auto rows = rows_of(market, play);
    const auto requests = requests_on(chart);
    std::vector<Bar> bars;
    for (const auto& row : rows.all)
        bars.push_back({row.open, row.high, row.low, row.close, row.volume, row.timestamp});
    Script finished(market, play, requests), live(market, play, requests);
    if (!finished.taken || !live.taken) return say("the run doesn't take the day off or the short day");
    finished.run(bars.data(), static_cast<int>(bars.size()), std::to_string(step), chart);
    if (!finished.last_error().empty()) return say("the finished run stops: " + finished.last_error());
    const auto stream = handle(live);
    bool goes = strategy_stream_begin(stream, rows.all.data(), static_cast<int>(rows.known),
                                      std::to_string(step).c_str(), chart) == 0;
    for (live.row = rows.known; goes && live.row < rows.all.size(); ++live.row)
        goes = strategy_stream_push_bar(stream, &rows.all[live.row]) == 0;
    if (!goes || strategy_stream_end(stream, 0) != 0)
        return say(std::string("the live run stops: ") + strategy_get_last_error(stream));

    // The rows can end inside the last chart bar. Only the finished run shows it.
    const auto all = finished.reads.size(), got = live.reads.size();
    if (got == 0 || (all != got && all != got + 1))
        return say(std::to_string(all) + " finished bars and " + std::to_string(got) + " live ones");
    for (std::size_t i = 0; i < got; ++i) {
        for (std::size_t j = 0; j <= requests.size(); ++j) {
            const Bar &want = finished.reads[i][j], &is = live.reads[i][j];
            if (alike(want, is)) continue;
            return say((j ? "\"" + requests[j - 1] + "\"" : std::string("the chart's own bar")) + " on "
                       + told(finished.reads[i][0].timestamp) + ": the finished run has the bar of " + told(want)
                       + ", the live one that of " + told(is));
        }
    }
    for (std::size_t i = 0, behind = 0; i < got; ++i) {
        // the first row that belongs to the next chart bar
        while (behind < rows.all.size()
               && (i + 1 == all || rows.all[behind].timestamp < finished.reads[i + 1][0].timestamp)) ++behind;
        if (live.came_with[i] >= behind && live.came_with[i] >= rows.known)
            return say("the bar of " + told(live.reads[i][0].timestamp) + " comes late, "
                       + (live.came_with[i] < rows.all.size()
                              ? "with the row of " + told(rows.all[live.came_with[i]].timestamp)
                              : std::string("when the run is ended")));
    }
    const auto before = live.reads.back()[0].timestamp;
    return finished.own_trades(before) == live.own_trades(before) || say("other trades");
}
}  // namespace

int main() {
    int plays = 0, unlike = 0;
    for (const Market& market : markets)
        for (const Prints prints : {none, last_close, every_part})
            for (const bool ahead : {false, true})
                for (const bool from_the_middle : {false, true})
                    for (const char* chart : charts) {
                        if (ahead && (!from_the_middle || !market.careful)) continue;  // see above
                        ++plays;
                        unlike += !check(market, {prints, ahead, from_the_middle}, chart);
                    }
    std::cout << plays << " live runs beside their finished runs, " << unlike << " unlike\n";
    return unlike != 0;
}
