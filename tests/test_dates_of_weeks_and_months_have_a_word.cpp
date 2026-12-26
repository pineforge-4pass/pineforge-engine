#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <string>
#include <vector>

// "Date a week or a month by its first day" (docs/pages/mtf.md). Many files date a week by its Friday or by the Sunday
// behind it, and a month by its last day. The run reads such a date as the first day all the same, and the request shows
// each bar about a week or a month late. "Where the prices of the chart's bars show that the bars of a file hold other
// weeks or months than those that begin at their dates, or where most dates are no first days, the run says so". It does
// on a chart of days and on one of an hour, with the prices of another seller, and beside too few weeks for the prices.
// A file that is dated by first days has no such word, nor have weeks that begin on another weekday and bear its date.
//
// The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
namespace nc = native_calendar;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, whole_day = 1440 * minute;
constexpr Stamp on(int year, int month, int day) { return nc::native_civil_days(year, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>(((date + 3) % 7 + 7) % 7); }  // Monday is 0

struct Market {
    const char *name, *zone, *hours, *type;
    int ahead;           // of UTC, in minutes
    int day, from, to;   // the date on which a trading day opens, counted from its own, and minutes of that date
    int week = 0;        // the weekday of its first trading day, and how many there are up to its last one
    int days = 5;
};
const Market markets[]{{"a share", "Etc/GMT+5", "0930-1600", "stock", -300, 0, 570, 960},
                       {"a future that opens in the evening", "Etc/GMT+6", "1700-1600", "futures", -360, -1, 1020, 2400}};
constexpr Stamp off[]{on(2030, 2, 18), on(2030, 4, 1)};  // two Mondays without trading

struct Group {
    std::size_t begin, end;  // its rows
    Stamp first, last;       // its trading dates
    Stamp from, until;       // by the calendar
};
struct Tape {
    std::vector<Bar> rows, daily;
    std::vector<Group> days, periods;
};

Bar joined(const std::vector<Bar>& rows, std::size_t begin, std::size_t end) {
    Bar bar = rows[begin];
    for (auto row = begin + 1; row < end; ++row) {
        bar.high = std::max(bar.high, rows[row].high);
        bar.low = std::min(bar.low, rows[row].low);
        bar.close = rows[row].close;
        bar.volume += rows[row].volume;
    }
    return bar;
}

// Weeks begin on the weekday `cut`.
Tape tape_of(const Market& market, bool months, Stamp first, Stamp last, int cut = 0) {
    Tape tape;
    std::uint64_t seed = 20290101;
    const auto dice = [&seed] {  // from -1 to 1
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<double>(seed >> 40) / static_cast<double>(1 << 23) - 1;
    };
    double price = 200;
    for (Stamp date = first; date <= last; ++date) {
        if ((weekday(date) - market.week + 7) % 7 >= market.days
            || (market.days < 7 && std::count(std::begin(off), std::end(off), date))) continue;
        const auto begin = tape.rows.size();
        for (int at = market.from; at < market.to; at += 60) {
            const double open = price + dice() * 0.1;
            price = std::max(20.0, open + dice());
            tape.rows.push_back({open, std::max(open, price) + 0.2, std::min(open, price) - 0.2, price, 100 + 50 * dice(),
                                 ((date + market.day) * 1440 + at - market.ahead) * minute});
        }
        const auto civil = nc::native_civil_date(date);
        const int year = static_cast<int>(civil.year), month = civil.month;
        const Stamp from = months ? on(year, month, 1) : date - (weekday(date) - cut + 7) % 7;
        const Stamp behind = !months ? from + 7 : month == 12 ? on(year + 1, 1, 1) : on(year, month + 1, 1);
        if (tape.periods.empty() || tape.periods.back().from != from)
            tape.periods.push_back({begin, begin, date, date, from, behind - 1});
        tape.periods.back().last = date;
        tape.periods.back().end = tape.rows.size();
        tape.days.push_back({begin, tape.rows.size(), date, date, date, date});
        tape.daily.push_back(joined(tape.rows, begin, tape.rows.size()));
    }
    return tape;
}

struct Script final : source::PineStrategyHost {
    std::string asked;
    std::vector<double> looks;

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, asked, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) now_ = bar.close;
    }
    void on_source_bar(const Bar&) override { looks.push_back(now_); }
    double now_ = 0;
};

enum Kind { first_day, first_trading_date, last_trading_date, last_day, opening_date, behind_close, ahead_of_opening };
constexpr const char* kinds[]{"first days",        "first trading dates", "last trading dates",      "last days",
                              "dates of openings", "half an hour behind the close", "half an hour ahead of the opening"};

struct Answer {
    int late = 0, early = 0;
    std::string words;  // what the run says of the file's dates
    bool played = false;
};
Answer play(const Market& market, const Tape& tape, bool months, Kind kind, bool other_seller, bool of_days) {
    std::vector<Bar> file;
    std::map<double, int> place_of;  // which one closes at a price
    std::uint64_t seed = 7;
    const auto tick = [&seed] {
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<double>(seed >> 40) / static_cast<double>(1 << 24) * 0.1;
    };
    for (const auto& period : tape.periods) {
        const Stamp dates[]{period.from, period.first, period.last, period.until, period.first + market.day};
        // The last row of an hour can end behind the close.
        const Stamp stamp = kind == behind_close ? tape.rows[period.end - 1].timestamp + 60 * minute
            : kind == ahead_of_opening           ? tape.rows[period.begin].timestamp - 30 * minute
                                                 : dates[kind] * whole_day;
        Bar bar = joined(tape.rows, period.begin, period.end);
        if (other_seller) {
            for (double* const one : {&bar.open, &bar.high, &bar.low, &bar.close}) *one *= 1.03;
            bar.open += tick();
            bar.close += tick();
        }
        bar.timestamp = stamp;
        place_of[bar.close] = static_cast<int>(file.size());
        file.push_back(bar);
    }
    Script script;
    script.asked = months ? "1M" : "1W";
    script.set_syminfo_type(market.type);
    script.set_syminfo_timezone(market.zone);
    script.set_syminfo_session(market.hours);
    const auto& chart = of_days ? tape.daily : tape.rows;
    const char* const timeframe = of_days ? "1D" : "60";
    Answer out;
    if (!script.set_native_security_feed(script.asked, file.data(), static_cast<int>(file.size()))) return out;
    script.run(chart.data(), static_cast<int>(chart.size()), timeframe, timeframe);
    out.played = script.last_error().empty() && script.looks.size() == chart.size();
    std::size_t over = 0;
    // The last chart bar isn't asked: the data can end inside a week or a month, and this one isn't over there.
    for (std::size_t bar = 0; out.played && bar + 1 < chart.size(); ++bar) {
        while (over < tape.periods.size() && tape.periods[over].end <= (of_days ? tape.days[bar].end : bar + 1)) ++over;
        const auto shown = place_of.find(script.looks[bar]);
        const int right = static_cast<int>(over) - 1, got = shown == place_of.end() ? -1 : shown->second;
        out.late += got < right;
        out.early += got > right;
    }
    const std::string said = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
    const auto code = said.find("bars_carry_dates_alone");
    if (code != said.npos) out.words = said.substr(said.rfind("\"args\"", code), code - said.rfind("\"args\"", code));
    return out;
}

bool has(const Answer& its, const std::string& text) { return its.words.find(text) != its.words.npos; }

bool check_kinds() {
    bool ok = true;
    for (const auto& market : markets)
        for (const bool months : {false, true}) {
            const auto tape = tape_of(market, months, months ? on(2028, 7, 1) : on(2030, 1, 7), on(2030, 6, 30));
            for (const Kind kind : {first_day, first_trading_date, last_trading_date, last_day})
                for (const bool other_seller : {false, true})
                    for (const bool of_days : {false, true}) {
                        const auto its = play(market, tape, months, kind, other_seller, of_days);
                        const std::string unit = months ? "month" : "week";
                        const bool rightly = kind <= first_trading_date;
                        const bool fine = rightly ? its.words.empty()
                                                  : its.late && !its.early && has(its, "hold another " + unit)
                                                        && has(its, "Date each " + unit + " by its first day");
                        if (its.played && fine) continue;
                        std::cerr << "FAIL [" << market.name << ", " << unit << "s dated by " << kinds[kind]
                                  << (other_seller ? ", another seller" : "") << ", a chart of "
                                  << (of_days ? "days" : "an hour") << "] " << (its.played ? "" : "NOT PLAYED ")
                                  << its.late << " late, " << its.early << " early, the run says '" << its.words << "'\n";
                        ok = false;
                    }
        }
    return ok;
}

// Seven weeks are too few for the prices, and these say nothing. The dates alone show that they aren't first days.
bool check_few_weeks() {
    const auto tape = tape_of(markets[0], false, on(2030, 1, 7), on(2030, 2, 22));
    const auto late = play(markets[0], tape, false, last_trading_date, false, true);
    const auto right = play(markets[0], tape, false, first_day, false, true);
    if (late.played && right.played && has(late, "don't tell which week each one holds") && has(late, "2030-01-11")
        && right.words.empty()) return true;
    std::cerr << "FAIL [seven weeks] dated by Fridays the run says '" << late.words << "', by first days '" << right.words
              << "'\n";
    return false;
}

void tell(const Market& market, bool months, Kind kind, bool other_seller, bool of_days, const Answer& its) {
    std::cerr << "FAIL [" << market.name << (months ? ", months, " : ", weeks, ") << kinds[kind]
              << (other_seller ? ", another seller" : "") << ", a chart of " << (of_days ? "days" : "an hour") << "] "
              << (its.played ? "" : "NOT PLAYED ") << its.late << " late, " << its.early << " early, the run says '"
              << its.words << "'\n";
}

// Files that the run reads rightly, although by the calendar most of their dates are no first days: nine weeks of a
// market that trades from Sunday to Thursday, dated by their Sundays, and seven of a future by the Sundays on which it
// opens, both too few for an answer. Weeks that are stamped on a Sunday ahead of the opening. And round the clock weeks
// and months that are dated by their last days: beside rows of an hour with the same prices the run takes these dates
// for ends. Beside days or another seller's prices it doesn't, and each bar comes late. It says nothing of either.
bool check_right_files() {
    const Market from_sunday{"from Sunday to Thursday", "Etc/GMT-3", "1000-1500:12345", "stock", 180, 0, 600, 900, 6};
    const Market all_day{"round the clock", "UTC", "24x7", "crypto", 0, 0, 0, 1440, 0, 7};
    bool ok = true;
    const auto check = [&](const Market& market, bool months, Kind kind, Stamp first, Stamp last) {
        const auto tape = tape_of(market, months, first, last, market.week);
        for (const bool other_seller : {false, true})
            for (const bool of_days : {false, true}) {
                const auto its = play(market, tape, months, kind, other_seller, of_days);
                const bool can_be_late = market.days == 7 && (other_seller || of_days);
                if (its.played && (!its.late || can_be_late) && !its.early && its.words.empty()) continue;
                tell(market, months, kind, other_seller, of_days, its);
                ok = false;
            }
    };
    check(from_sunday, false, first_day, on(2030, 1, 6), on(2030, 3, 11));
    check(markets[1], false, opening_date, on(2030, 1, 7), on(2030, 2, 22));
    check(markets[1], false, ahead_of_opening, on(2030, 1, 7), on(2030, 6, 28));
    check(all_day, false, last_day, on(2030, 1, 7), on(2030, 6, 30));
    check(all_day, true, last_day, on(2028, 7, 1), on(2030, 6, 30));
    return ok;
}

// A share's last bar of an hour ends half an hour behind the close. A week or a month that is stamped there has a time,
// but one outside the hours, and the run begins it with the next day.
bool check_stamps_behind_closes() {
    bool ok = true;
    for (const bool months : {false, true}) {
        const auto tape = tape_of(markets[0], months, months ? on(2028, 7, 1) : on(2030, 1, 7), on(2030, 6, 30));
        for (const bool of_days : {false, true}) {
            const auto its = play(markets[0], tape, months, behind_close, false, of_days);
            if (its.played && its.late && !its.early && has(its, "are stamped outside the trading hours")) continue;
            tell(markets[0], months, behind_close, false, of_days, its);
            ok = false;
        }
    }
    return ok;
}

// A share's weeks from Wednesday to Tuesday, as where a download began on a Wednesday, each with its own first date.
bool check_weeks_cut_elsewhere() {
    const auto tape = tape_of(markets[0], false, on(2029, 11, 1), on(2030, 6, 30), 2);
    const auto its = play(markets[0], tape, false, first_trading_date, false, false);
    if (its.played && its.words.empty() && !its.early) return true;
    std::cerr << "FAIL [weeks from Wednesday to Tuesday] " << its.early << " early, the run says '" << its.words << "'\n";
    return false;
}
}  // namespace

int main() {
    bool ok = check_kinds();
    ok &= check_few_weeks();
    ok &= check_right_files();
    ok &= check_stamps_behind_closes();
    ok &= check_weeks_cut_elsewhere();
    return ok ? 0 : 1;
}
