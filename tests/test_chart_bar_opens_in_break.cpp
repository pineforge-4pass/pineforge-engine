#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// A chart bar can open in a break of the hours and trade behind it, such as the one of 12:00
// where trading goes on at 12:30. It belongs to the day in which it trades. time() and
// time_close() of one day and of two give that day, it begins none, and a request of a day has
// its prices and its volume. It is in market, however the hours tell the break, and in a request
// where a U tells it (docs/pine_v6_coverage_detail.md). TradingView's own charts of 60 minutes have
// such a bar (tests/test_split_session_htf_buckets.cpp). A bar that also ends in the break belongs
// to no day and is not in market, as one outside the hours (docs/pages/mtf.md). The dates and the
// prices here are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr const char* zone = "Asia/Tokyo";  // always nine hours ahead of UTC
constexpr int opening = 540, closing = 900, days = 4;

// Day 0 is Monday, 10 March 2031.
constexpr Stamp at(int day, int minutes) {
    return ((native_calendar::native_civil_days(2031, 3, 10) + day) * 1440 - 540 + minutes) * minute;
}

struct Row {
    const char* name;
    const char* hours;
    const char* chart;
    std::vector<int> opens;  // of a day's bars, in minutes from midnight
    int in_break;            // the one among them that opens in the break
    bool trades;             // it also trades, behind the break
    bool by_bars;            // a live run takes it
};

// The bar in the break has the highest and the lowest price of its day and most of its volume.
Bar bar_of(const Row& row, int day, std::size_t place) {
    const double price = 100.0 + static_cast<double>(place);
    const auto open = at(day, row.opens[place]);
    if (row.opens[place] == row.in_break) return {price, 200, 50, price, 10, open};
    return {price, price, price, price, 1, open};
}

struct Look {
    Stamp open;
    Stamp day, day_end, pair, pair_end;  // time() and time_close() of "D" and of "2D"
    bool begins, first;                  // timeframe.change("D") and session.isfirstbar
    bool market;                         // session.ismarket
    // The last whole day that a request gave, one known before the run and one made during it.
    Bar asked, asked_in_run;
    // The same bar in a request of the chart's own timeframe, and session.ismarket there.
    Stamp own_open;
    bool own_market;
};

class Script final : public source::PineStrategyHost {
public:
    std::vector<Look> looks;

    Script(const Row& row, const std::vector<Bar>& bars) : bars_(bars), chart_(row.chart) {
        set_syminfo_type("stock");
        set_syminfo_timezone(zone);
        set_syminfo_session(row.hours);
        runtime_contexts().enable_history();
    }

private:
    const std::vector<Bar>& bars_;
    const char* chart_;
    Bar asked_{}, asked_in_run_{};
    Stamp own_open_ = 0;
    bool own_market_ = false;
    std::optional<source::PineRuntimeSecurityCursor> in_run_;
    std::size_t next_ = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false);
        register_security_eval(1, chart_, input_tf_, false);
    }
    void evaluate_security(int request, const Bar& bar, bool complete) override {
        if (request == 1) {
            own_open_ = bar.timestamp;
            own_market_ = session_ismarket_;
        } else if (complete) {
            asked_ = bar;
        }
    }
    void on_source_bar(const Bar&) override {
        if (!in_run_) in_run_.emplace(make_runtime_security_cursor("D", false, false, false));
        for (const auto given = runtime_security_frontier(); next_ < given && next_ < bars_.size(); ++next_) {
            const auto place = static_cast<std::uint64_t>(next_);
            in_run_->feed({bars_[next_], place, place + 1},
                          [&](const Bar& bar, bool complete) { if (complete) asked_in_run_ = bar; }, [] {});
        }
        const auto open = current_bar_.timestamp;
        const auto& hours = syminfo_.session;
        const auto begin = [&](const char* tf) {
            return pine_time(open, tf, "", "", session_timeframe(), zone, hours);
        };
        const auto end = [&](const char* tf) {
            return pine_time_close(open, tf, "", "", session_timeframe(), zone, hours);
        };
        const bool begins = !looks.empty() && tf_change(looks.back().open, open, "D", zone, hours);
        looks.push_back({open, begin("D"), end("D"), begin("2D"), end("2D"), begins,
                         bool(session_isfirstbar_), bool(session_ismarket_), asked_, asked_in_run_,
                         own_open_, own_market_});
    }
};

std::string hhmm(int minutes) { return std::to_string(10000 + minutes / 60 * 100 + minutes % 60).substr(1); }

bool check(const Row& row, bool live) {
    std::vector<Bar> bars;
    for (int day = 0; day < days; ++day)
        for (std::size_t place = 0; place < row.opens.size(); ++place) bars.push_back(bar_of(row, day, place));
    const auto count = static_cast<int>(bars.size());
    // The live run begins on the third day, with the bar in the break.
    const auto broken = std::find(row.opens.begin(), row.opens.end(), row.in_break) - row.opens.begin();
    const auto known = live ? static_cast<int>(2 * row.opens.size()) + static_cast<int>(broken) : count;
    Script script(row, bars);
    bool played = true;
    if (live) {
        played = script.stream_begin(bars.data(), known, row.chart, row.chart);
        for (int i = known; played && i < count; ++i)
            played = script.stream_push_bar(bars[static_cast<std::size_t>(i)]);
        played = played && script.stream_end(false);
    } else {
        script.run(bars.data(), count, row.chart, row.chart);
    }
    const std::string where = std::string(row.name) + (live ? ", live" : "");
    if (!played || !script.last_error().empty() || script.looks.size() != bars.size()) {
        std::cerr << "FAIL " << where << ": expected " << bars.size() << " bars of the chart, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }

    // After a comma a window is a session of its own (docs/pages/pine-to-native.md), and its first
    // bar has session.isfirstbar, too. So the flag tells the day only where the hours have none.
    const bool one_session = std::string(row.hours).find(',') == std::string::npos;
    bool ok = true;
    std::size_t i = 0;
    for (int day = 0; day < days; ++day) {
        const Look& first = script.looks[i];
        for (std::size_t place = 0; place < row.opens.size(); ++place, ++i) {
            const Look& got = script.looks[i];
            const auto place_name = where + ", day " + std::to_string(day) + ", " + hhmm(row.opens[place]) + ": ";
            const auto same = [&](const char* what, Stamp value, Stamp want) {
                if (value == want) return;
                std::cerr << "FAIL " << place_name << what << ", expected "
                          << (is_na(want) ? "na" : std::to_string(want)) << ", got "
                          << (is_na(value) ? "na" : std::to_string(value)) << '\n';
                ok = false;
            };
            const bool none = row.opens[place] == row.in_break && !row.trades;
            const auto unless_none = [&](Stamp value) { return none ? na<Stamp>() : value; };
            same("time of a day", got.day, unless_none(at(day, opening)));
            same("time_close of a day", got.day_end, unless_none(at(day, closing)));
            // Whichever two days are one period, all bars of a day lie in the same one.
            same("time of two days", got.pair, unless_none(first.pair));
            same("time_close of two days", got.pair_end, unless_none(first.pair_end));
            same("timeframe.change of a day", got.begins, day > 0 && place == 0);
            if (one_session) same("session.isfirstbar", got.first, place == 0);
            same("session.ismarket", got.market, !none);
            same("opening of the requested bar", got.own_open, got.open);
            same("session.ismarket in a request", got.own_market,
                 one_session || row.opens[place] != row.in_break);
        }
        if (is_na(first.pair) || is_na(first.pair_end)) {
            std::cerr << "FAIL " << where << ", day " << day << ": expected a period of two days, got none\n";
            ok = false;
        }
        if (day == 0) continue;
        // The day before, from the bars that belong to it.
        Bar want{};
        for (std::size_t place = 0; place < row.opens.size(); ++place) {
            if (row.opens[place] == row.in_break && !row.trades) continue;
            const Bar bar = bar_of(row, day - 1, place);
            if (want.volume == 0) want = bar;
            want.high = std::max(want.high, bar.high);
            want.low = std::min(want.low, bar.low);
            want.close = bar.close;
            if (place > 0) want.volume += bar.volume;
        }
        for (const bool in_run : {false, true}) {
            const Bar& got = in_run ? first.asked_in_run : first.asked;
            if (got.open == want.open && got.high == want.high && got.low == want.low && got.close == want.close
                && got.volume == want.volume) continue;
            std::cerr << "FAIL " << where << ", a request " << (in_run ? "made during" : "known before")
                      << " the run, read on day " << day << ": expected " << want.open << '/' << want.high << '/'
                      << want.low << '/' << want.close << " volume " << want.volume << ", got " << got.open << '/'
                      << got.high << '/' << got.low << '/' << got.close << " volume " << got.volume << '\n';
            ok = false;
        }
    }
    return ok;
}

// A chart of 60 minutes that the run joins from rows of 30, with or without a row in the first half
// of the hour that the break cuts. After a U the bar of 12:00 trades on behind the break. After a
// comma the count starts anew at 12:30, so a bar of 12:00 ends there and is not in market.
struct Joined {
    const char* name;
    const char* hours;
    bool in_break;           // a row opens at 12:00
    std::vector<int> opens;  // of the chart's bars
    int outside;             // the one that is not in market, 0 for none
};

class Market final : public source::PineStrategyHost {
public:
    std::vector<std::pair<Stamp, bool>> bars;

    explicit Market(const char* hours) {
        set_syminfo_type("stock");
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
    }
    void on_source_bar(const Bar& bar) override { bars.emplace_back(bar.timestamp, bool(session_ismarket_)); }
};

bool check(const Joined& row, bool live) {
    std::vector<Bar> rows;
    std::vector<std::pair<Stamp, bool>> want;
    for (int day = 0; day < days; ++day) {
        for (int open = opening; open < closing; open += 30)
            if (open < 690 || open >= 750 || (row.in_break && open == 720))
                rows.push_back({100, 100, 100, 100, 1, at(day, open)});
        for (const int open : row.opens) want.emplace_back(at(day, open), open != row.outside);
    }
    const auto count = static_cast<int>(rows.size()), known = live ? count / days : count;
    Market script(row.hours);
    bool played = true;
    if (live) {
        played = script.stream_begin(rows.data(), known, "30", "60");
        for (int i = known; played && i < count; ++i)
            played = script.stream_push_bar(rows[static_cast<std::size_t>(i)]);
        played = played && script.stream_end(false);
    } else {
        script.run(rows.data(), count, "30", "60");
    }
    if (played && script.last_error().empty() && script.bars == want) return true;
    std::cerr << "FAIL " << row.name << (live ? ", live" : "") << ": '" << script.last_error() << "'\n";
    for (std::size_t i = 0; i < std::max(want.size(), script.bars.size()); ++i) {
        const auto told = [&](const std::vector<std::pair<Stamp, bool>>& bars) {
            return i < bars.size() ? hhmm(static_cast<int>((bars[i].first - at(0, 0)) / minute % 1440))
                                         + (bars[i].second ? " in market" : " outside")
                                   : std::string("no bar");
        };
        if (told(want) != told(script.bars))
            std::cerr << "  bar " << i << ": expected " << told(want) << ", got " << told(script.bars) << '\n';
    }
    return false;
}
}  // namespace

int main() {
    const std::vector<int> hourly{540, 600, 660, 720, 780, 840};
    std::vector<int> quarters;
    for (int open = opening; open < closing; open += 15)
        if (open < 690 || open == 705 || open >= 750) quarters.push_back(open);
    // A comma starts the count of the hours anew, and the chart's own bars go on from 09:00 all
    // the same. After a U the count goes on over the break.
    const Row rows[]{
        {"60 minutes, a comma", "0900-1130,1230-1500", "60", hourly, 720, true, true},
        {"60 minutes, a U", "0900-1130U1230-1500", "60", hourly, 720, true, true},
        {"15 minutes, a bar that ends in the break", "0900-1130,1230-1500", "15", quarters, 705, false, false},
    };
    bool ok = true;
    for (const Row& row : rows) {
        ok &= check(row, false);
        if (row.by_bars) ok &= check(row, true);
    }
    constexpr char comma[] = "0900-1130,1230-1500", joins[] = "0900-1130U1230-1500";
    const Joined charts[]{
        {"joined, a comma", comma, false, {540, 600, 660, 750, 810, 870}, 0},
        {"joined, a comma and a row in the break", comma, true, {540, 600, 660, 720, 750, 810, 870}, 720},
        {"joined, a U", joins, false, hourly, 0},
        {"joined, a U and a row in the break", joins, true, hourly, 0},
    };
    for (const Joined& row : charts) {
        ok &= check(row, false);
        // A live run refuses a row where the hours have none.
        if (!row.in_break) ok &= check(row, true);
    }
    return ok ? 0 : 1;
}
