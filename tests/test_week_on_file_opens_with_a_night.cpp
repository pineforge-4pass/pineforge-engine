#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// Where a night lies apart from its day, the night in front of a day off belongs to the next date that trades, as
// recorded on TradingView. So behind a Friday off Monday, and with it the week, opens on Thursday's evening. The
// exchange's file has the week from there on, and the week in front of it ends with Thursday's own day: "With lookahead
// off, a chart bar sees the last period that has ended by the chart bar's end" (docs/pages/mtf.md).
//
// The chart has a bar for each trading day, stamped where it opens, and the run was told of the days off. Its data can
// begin inside a week, as those of a new contract do. What a request shows of that one isn't compared. The weeks are
// stamped where they open or with their first date. Their first and last prices can be those of the days, or those of
// another seller, which tell nothing about the days that a week has.
//
// The hours name Monday by itself. They, the dates and the prices are made up: the k-th day opens at k and closes half
// a point above it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000, day = 24 * hour;
constexpr Stamp first_monday = native_calendar::native_civil_days(2030, 1, 7);
constexpr Stamp first_date = first_monday + 3;
constexpr Stamp last_date = native_calendar::native_civil_days(2030, 6, 28);
constexpr int days_off[]{20300118, 20300222, 20300419};  // each is a Friday

bool is_off(Stamp date) {
    const auto civil = native_calendar::native_civil_date(date);
    const auto number = civil.year * 10000 + civil.month * 100 + civil.day;
    return std::find(std::begin(days_off), std::end(days_off), number) != std::end(days_off);
}

struct Script final : source::PineStrategyHost {
    std::vector<double> reads;  // the week's close on each chart bar, 0 for none

    Script() {
        set_syminfo_type("futures");
        set_syminfo_timezone("Asia/Taipei");
        set_syminfo_session("1700F-0500,0900-1400:3456|1700F3-0500F2,0900-1400:2");
    }

private:
    double shown_ = 0;
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "W", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool whole) override {
        if (whole) shown_ = bar.close;
    }
    void on_source_bar(const Bar&) override { reads.push_back(shown_); }
};

struct Data {
    std::vector<Bar> days, weeks;
    std::vector<Stamp> first_dates;    // of the weeks, at midnight in UTC
    std::vector<std::size_t> week_of;  // of each day
};

Data made() {
    Data data;
    Stamp before = first_date - 1, held = -1;  // the trading day in front, and the last week
    for (Stamp date = first_date; date <= last_date; ++date) {
        if ((date - first_monday) % 7 > 4 || is_off(date)) continue;
        const auto opens = static_cast<double>(data.days.size() + 1);
        // It opens at 17:00, eight hours ahead of UTC, on the evening of the trading day in front.
        data.days.push_back({opens, opens + 0.5, opens, opens + 0.5, 1, before * day + 9 * hour});
        before = date;
        if (const auto week = (date - first_monday) / 7; week != held) {
            held = week;
            data.weeks.push_back(data.days.back());
            data.first_dates.push_back(date * day);
        } else {
            data.weeks.back().high = data.weeks.back().close = opens + 0.5;
            data.weeks.back().volume += 1;
        }
        data.week_of.push_back(data.weeks.size() - 1);
    }
    return data;
}

enum class Prices { own, other_openings, other_openings_and_closes };

bool check(const Data& data, bool by_date, Prices prices) {
    auto file = data.weeks;
    for (std::size_t i = 0; i < file.size(); ++i) {
        if (by_date) file[i].timestamp = data.first_dates[i];
        if (prices != Prices::own) file[i].open -= 0.25, file[i].low -= 0.25;
        if (prices == Prices::other_openings_and_closes) file[i].close -= 0.25;
    }
    const std::string name = std::string("weeks stamped ") + (by_date ? "with their first date" : "where they open")
        + (prices == Prices::own ? "" : prices == Prices::other_openings ? ", other openings"
                                                                         : ", other openings and closes") + ": ";
    Script script;
    bool given = script.set_native_security_feed("W", file.data(), static_cast<int>(file.size()));
    for (const int date : days_off) given = script.add_session_holiday(date) && given;
    script.run(data.days.data(), static_cast<int>(data.days.size()), "1D", "1D");
    if (!given || script.last_run_status() || !script.last_error().empty()
        || script.reads.size() != data.days.size()) {
        std::cerr << "NOT COMPARED " << name << script.reads.size() << " chart bars, error '" << script.last_error()
                  << "'\n";
        return false;
    }
    int wrong = 0;
    std::size_t over = 0;  // so many weeks
    for (std::size_t i = 0; i < data.days.size(); ++i) {
        if (i + 1 == data.days.size() || data.week_of[i + 1] != data.week_of[i]) over = data.week_of[i] + 1;
        if (over < 2) continue;
        const double right = file[over - 1].close;
        if (script.reads[i] == right || ++wrong > 2) continue;
        std::cerr << "FAIL " << name << "chart bar " << i + 1 << ": expected the week's close " << right << ", got "
                  << script.reads[i] << '\n';
    }
    if (wrong) std::cerr << "     " << wrong << " of " << script.reads.size() << " chart bars are wrong\n";
    return !wrong;
}
}  // namespace

int main() {
    const auto data = made();
    bool same = true;
    for (const bool by_date : {false, true})
        for (const auto prices : {Prices::own, Prices::other_openings, Prices::other_openings_and_closes})
            same = check(data, by_date, prices) && same;
    return same ? 0 : 1;
}
