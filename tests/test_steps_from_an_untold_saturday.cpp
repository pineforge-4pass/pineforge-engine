#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A Saturday that the hours leave out trades, and nobody tells the run. "The market traded on it, and the date is
// a day like the others" (docs/pages/mtf.md). So one bar ahead of its last one is Monday's first bar, and a step
// back from there is the Saturday's last period and not one of Friday.
//
// With a night apart from the day the Saturday goes on into Monday's day, week and month (the same page). That is
// recorded on TradingView: one daily bar runs from Friday's evening over the Saturday to Monday's close, and the new
// week opens with it. So Monday's day and its week open on Friday's evening, as in any other week. A step back from
// Monday's first bar is Friday's day, and a step ahead from the Saturday leads to Tuesday's day and to the next week.
//
// It is the same whether the data end with the Saturday or go on, and Monday's own bar says so in a live run that
// begins behind the Saturday. The hours, the date and the prices are made up. So are the rows by day of a Saturday
// behind such a night: within the day TradingView has no bar there, and Monday's date is the only one that fits
// those on both sides.

namespace {
using namespace pineforge;
using Time = std::int64_t;

// An hour of a day, in UTC. Day 0 is Monday, 6 January 2025, and day 5 the Saturday.
constexpr Time hour = 3'600'000;
constexpr Time at(int day, int clock) { return 1'736'121'600'000 + (day * 24 + clock) * hour; }

struct Word {
    const char* timeframe;
    int bars_back, steps;
    bool close;
    Time expected;
};

struct Market {
    const char *hours, *regular;
    const char* timeframe;  // of the rows and of the chart
    Time width;
    int night;  // when the night begins on the evening before a date, or 0
    int opens, closes;
    std::vector<Word> words;
};

const std::vector<Market> markets{
    // The chart has early and late bars, and it is told the regular hours.
    {"0600-1800:23456", "0900-1500:23456", "30", hour / 2, 0, 6, 18,
     {{"60", -1, 1, false, at(5, 17)}, {"60", -1, 1, true, at(5, 18)}, {"30", -1, 2, false, at(5, 17)}}},
    // Two hours are counted from 17:00 on, so the last ones by day begin at 13:00.
    // expectation corrected: the days of day 6, 4, 6 and 7 and the week of day 6 -> those of day 4, 3, 7 and 8 and
    // of day 11, because the Saturday and Monday are one recorded day, with which Monday's week opens.
    {"1700-0100,0900-1500", "", "60", hour, 17, 9, 15,
     {{"120", -1, 1, false, at(5, 13)}, {"120", -1, 1, true, at(5, 15)},
      {"D", -1, 0, false, at(4, 17)}, {"D", -1, 1, false, at(3, 17)},
      {"D", 0, -1, false, at(7, 17)}, {"D", 0, -2, false, at(8, 17)}, {"W", 0, -1, false, at(11, 17)}}}};

struct Host final : source::PineStrategyHost {
    const Market& market;
    const Time asked;         // the Saturday's last bar
    std::vector<Time> shown;  // on that bar
    Time day = 0, week = 0;   // time("D") and time("W") on Monday's first bar

    Host(const Market& played, Time last) : market(played), asked(last) {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
    }
    Time ask(Time bar, const Word& word) const {
        return pine_time_offset(bar, word.bars_back, word.timeframe, "", "", word.steps, word.close);
    }
    void on_source_bar(const Bar& bar) override {
        if (bar.timestamp == asked)
            for (const Word& word : market.words) shown.push_back(ask(bar.timestamp, word));
        if (bar.timestamp <= asked || day) return;
        day = ask(bar.timestamp, {"D", 0, 0, false, 0});
        week = ask(bar.timestamp, {"W", 0, 0, false, 0});
    }
};

// Where the rows end: with the Saturday, or with Tuesday. A live run gets those behind the Saturday one by one.
enum class Way { ends, goes_on, live };
constexpr const char* ways[]{"data that end with the Saturday", "data that go on", "a live run behind the Saturday"};

bool check(const Market& market, Way way) {
    std::vector<Bar> rows;
    const auto trade = [&](Time from, Time until) {
        for (auto time = from; time < until; time += market.width) {
            const double price = 100 + static_cast<double>(rows.size());
            rows.push_back({price, price, price, price, 1, time});
        }
    };
    std::size_t known = 0;  // the rows up to the Saturday's last one
    int before = -3;
    for (const int date : {0, 1, 2, 3, 4, 5, 7, 8}) {
        // The Saturday has taken the evening that is Monday's in any other week.
        if (market.night && date != 7) trade(at(before, market.night), at(before, 25));
        trade(at(date, market.opens), at(date, market.closes));
        if (date == 5) known = rows.size();
        before = date;
    }

    Host host(market, rows[known - 1].timestamp);
    const std::string name = std::string(market.hours) + ", " + ways[static_cast<int>(way)];
    bool taken = true;
    if (*market.regular)
        taken = host.set_syminfo_string("session_kind", "extended")
            && host.set_syminfo_string("extended_hours", market.hours)
            && host.set_syminfo_string("regular_hours", market.regular);
    const auto first = static_cast<int>(known), all = static_cast<int>(rows.size());
    if (taken && way == Way::live) {
        taken = host.stream_begin(rows.data(), first, market.timeframe, market.timeframe);
        for (auto row = known; taken && row < rows.size(); ++row)
            taken = host.stream_advance_time(rows[row].timestamp) && host.stream_push_bar(rows[row]);
    } else if (taken) {
        host.run(rows.data(), way == Way::ends ? first : all, market.timeframe, market.timeframe);
    }
    if (!taken || !host.last_error().empty() || host.shown.size() != market.words.size()
        || (way != Way::ends && !host.day)) {
        std::cerr << "NOT COMPARED [" << name << "]: '" << host.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    const auto compare = [&](const std::string& what, Time got, Time expected) {
        if (got == expected) return;
        ok = false;
        const auto told = [](Time time) { return std::to_string((time - at(0, 0)) / 60'000); };
        std::cerr << "FAIL [" << name << "] " << what << ": expected minute " << told(expected) << ", got "
                  << told(got) << '\n';
    };
    for (std::size_t i = 0; i < market.words.size(); ++i) {
        const Word& word = market.words[i];
        compare(std::string(word.close ? "time_close(\"" : "time(\"") + word.timeframe + "\", \"\", \"\", "
                    + std::to_string(word.bars_back) + ", " + std::to_string(word.steps) + ") on the Saturday",
                host.shown[i], word.expected);
    }
    // expectation corrected: the evening of day 6 -> that of day 4, a Friday, because of the same recorded day.
    if (way != Way::ends && market.night) {
        compare("time(\"D\") on Monday", host.day, at(4, market.night));
        compare("time(\"W\") on Monday", host.week, at(4, market.night));
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Way way : {Way::ends, Way::goes_on, Way::live}) {
            // A stream takes a weekend's bars where the hours name no days (docs/pages/native-engine.md).
            if (way != Way::live || market.night) ok = check(market, way) && ok;
        }
    return ok ? 0 : 1;
}
