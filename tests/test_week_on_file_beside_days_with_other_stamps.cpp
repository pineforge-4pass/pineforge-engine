#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

// The exchange's own days, weeks and months can come from files that stamp them differently, or whose days are stamped
// behind the opening of their session. On hours without a close such a day lasts from its stamp to the next one, and
// what trades ahead of it is of the day before. A week or a month that is stamped there belongs to its own dates all
// the same: "With lookahead off, a chart bar sees the last period that has ended by the chart bar's end. With lookahead
// on, it sees the period that holds the chart bar's start" (docs/pages/mtf.md). Which dates these are says the list of
// all trading days. The same goes for a day that the daily file lacks, and for a day off whose trading the list joins
// with the next day. The first day behind a time without trading has all of its session. So a week, which opens behind
// a weekend here, is right on every bar. A month can change with its own stamp or with that of its first day, and until
// then the one before it stays. No bar shows a later price than that.
//
// The dates and the prices are made up. No two rows close at one price.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// The zone lies five hours behind UTC. Date 0 is Monday, 1 January 2029. Monday the 15th is off. The list has its short
// session, if there is one, in the day of Tuesday.
constexpr const char *zone = "Etc/GMT+5", *hours = "1700-1700";
constexpr Stamp first_date = native_calendar::native_civil_days(2029, 1, 1);
constexpr int dates = 75, off = 14, february = 31, march = 59;
constexpr Stamp at(int date, int minutes) {
    return ((first_date + date) * 1440 + minutes + 300) * Stamp{60'000};
}

struct Case {
    const char* name;
    bool late_days;    // the days are stamped at 01:00 of their dates, else at their first row
    bool late_others;  // so are the weeks and the months
    bool trades_off;   // the Monday off has a session until 13:00
    bool lacks_dates = false;  // the daily file has no bar for a Monday and none for the first of a month
};

constexpr const char* requested[]{"D", "W", "M"};
constexpr std::size_t units = std::size(requested), looks = 4 * units;

struct Period {
    std::size_t first, last;  // its rows
    Stamp shows_from;         // at the latest: with its own stamp and with the first of its days on file
};

struct Data {
    std::vector<Bar> rows, files[units];
    std::vector<Period> periods[units];
    SessionDates listed;

    explicit Data(const Case& c) {
        std::vector<int> date_of;
        for (int date = 0; date < dates; ++date) {
            if (date % 7 >= 5 || (date == off && !c.trades_off)) continue;
            for (int minutes = -420; minutes < (date == off ? 780 : 1020); minutes += 60) {
                const auto number = 1 + static_cast<double>(rows.size());
                rows.push_back({number, number + 0.5, number, number + 0.5, 1, at(date, minutes)});
                date_of.push_back(date == off ? off + 1 : date);
            }
            if (date != off) listed.emplace_back(at(date == off + 1 ? off : date, -420), at(date, 1020));
        }
        for (std::size_t unit = 0; unit < units; ++unit) {
            int held = -1;
            for (std::size_t row = 0; row < rows.size(); ++row) {
                const int date = date_of[row];
                const int first = unit == 0 ? date : unit == 1 ? date - date % 7
                    : date < february ? 0 : date < march ? february : march;
                if (first != held) {
                    held = first;
                    periods[unit].push_back({row, row, 0});
                    files[unit].push_back(rows[row]);
                    if (unit ? c.late_others : c.late_days) files[unit].back().timestamp = at(first, 60);
                }
                periods[unit].back().last = row;
                Bar& bar = files[unit].back();
                bar.high = bar.close = rows[row].close;
                bar.volume = static_cast<double>(row - periods[unit].back().first + 1);
            }
        }
        for (std::size_t unit = 0; unit < units; ++unit)
            for (auto& period : periods[unit]) period.shows_from = shown_from(c, period, date_of);
        if (!c.lacks_dates) return;
        for (const int date : {21, february}) {
            auto& days = files[0];
            for (auto day = days.begin(); day != days.end(); ++day)
                if (day->timestamp == at(date, -420)) {
                    days.erase(day);
                    break;
                }
        }
    }

private:
    Stamp shown_from(const Case& c, const Period& period, const std::vector<int>& date_of) const {
        const auto opens = rows[period.first].timestamp;
        const int date = date_of[period.first];
        if (c.lacks_dates && (date == 21 || date == february)) return at(date + 1, -420);
        const bool behind_a_rest = period.first == 0 || opens - rows[period.first - 1].timestamp > 60 * 60'000;
        return (c.late_days || c.late_others) && !behind_a_rest ? at(date, 60) : opens;
    }
};

struct Script final : source::PineStrategyHost {
    std::vector<std::vector<double>> shown;  // by row: for each unit without lookahead and with it, written, then made

private:
    std::vector<double> now_ = std::vector<double>(looks);
    std::optional<source::PineRuntimeSecurityCursor> made_[2 * units];

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t id = 0; id < 2 * units; ++id)
            register_security_eval(static_cast<int>(id), std::string(requested[id / 2]), input_tf_, id % 2 != 0,
                                   false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id % 2 != 0) now_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        const auto number = static_cast<std::uint64_t>(shown.size());
        for (std::size_t id = 0; id < 2 * units; ++id) {
            const bool ahead = id % 2 != 0;
            auto& cursor = made_[id];
            if (!cursor)
                cursor.emplace(make_runtime_security_cursor(std::string(requested[id / 2]), ahead, false, false,
                                                            false));
            cursor->feed({bar, number, number + 1}, [&](const Bar& got, bool complete) {
                if (complete || ahead) now_[2 * units + id] = got.close;
            }, [] {});
        }
        shown.push_back(now_);
    }
};

// What the week or the month `n`, counted from 1, closes at. Nothing before the first one.
double close_of(const Data& data, std::size_t unit, std::size_t n) {
    return n ? data.rows[data.periods[unit][n - 1].last].close : 0;
}

bool check(const Case& c) {
    const Data data(c);
    Script script;
    script.set_syminfo_timezone(zone);
    script.set_syminfo_session(hours);
    script.configure_pine_strategy(source::PineStrategyConfig{});
    bool taken = script.set_symbol_calendar(data.listed);
    for (std::size_t unit = 0; unit < units; ++unit)
        taken = script.set_native_security_feed(requested[unit], data.files[unit].data(),
                                                static_cast<int>(data.files[unit].size())) && taken;
    if (taken) script.run(data.rows.data(), static_cast<int>(data.rows.size()), "60", "60");
    if (!taken || !script.last_error().empty() || script.shown.size() != data.rows.size()) {
        std::cerr << "NOT COMPARED [" << c.name << "]: expected a run to the end, got '" << script.last_error()
                  << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t look = 2; look < looks; ++look) {
        const std::size_t id = look % (2 * units), unit = id / 2;
        if (unit == 0) continue;  // the days themselves last from their stamps on
        const bool ahead = id % 2 != 0;
        const auto& periods = data.periods[unit];
        std::size_t held = 0, wrong = 0, first_wrong = 0;
        double right_there = 0;
        // The last period ends with the data.
        for (std::size_t row = 0; row < periods.back().first; ++row) {
            while (periods[held].last < row) ++held;
            const bool over = !ahead && periods[held].last == row;
            const auto sees = held + (ahead || over);
            const double right = close_of(data, unit, sees), got = script.shown[row][look];
            const auto& changes = periods[held + over];
            const bool can_wait = (over ? data.rows[changes.first] : data.rows[row]).timestamp < changes.shows_from;
            if (got == right || (can_wait && sees && got == close_of(data, unit, sees - 1))) continue;
            if (!wrong++) first_wrong = row, right_there = right;
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "FAIL [" << c.name << "], \"" << requested[unit] << "\" " << (ahead ? "with" : "without")
                  << " lookahead, " << (look < 2 * units ? "written" : "made") << ": wrong on " << wrong << " of "
                  << periods.back().first << " rows, first on row " << first_wrong + 1 << ": expected " << right_there
                  << ", got " << script.shown[first_wrong][look] << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Case& c : {Case{"all behind their openings", true, true, true},
                          Case{"days behind their openings", true, false, true},
                          Case{"weeks and months behind their openings", false, true, false},
                          Case{"two days without a bar", false, false, true, true}})
        ok = check(c) && ok;
    return ok ? 0 : 1;
}
