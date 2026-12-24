#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

// The midnight of another place can lie between two sessions of a market, as 14:00 does beside 1500-0500,0845-1345. The
// exchange's weeks that are cut there begin on a Monday's evening and end with the day part of the next Monday, and its
// months do so with the first of each month. "Weeks and months that open and close with the days on file are cut as
// these days are, also where each stamp of theirs lies between two sessions" (docs/pages/mtf.md), and each bar of such
// a file "lasts from its stamp to the next one, and no hours and no list end it sooner" (the same page). So without
// lookahead a request shows the last bar whose last price has come, and with lookahead the one that holds the opening
// of the chart bar. In March the other place puts its clock forward. From then on it cuts at 13:00, in the last hour
// of the chart, and the weeks stay the same ones. The data end with a Friday that is the last trading day of its month,
// too: "The last week or month of a file that is cut also ends with its own last session, such as Friday's, if the data
// end there" (the same page). So the last hour shows both.
//
// The dates and the prices are made up. No two rows close at one price.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// The zone lies eight hours ahead of UTC. Date 0 is Monday, 1 January 2029. The rows begin with its evening, which
// counts for Tuesday, and end on Friday, 30 March. The night of a Monday is that of the Friday before.
constexpr const char *zone = "Etc/GMT-8", *hours = "1500-0500,0845-1345:23456";
constexpr Stamp first_date = native_calendar::native_civil_days(2029, 1, 1);
constexpr int last_date = 88, february = 31, march = 59, april = 90, clock_change = 70;
constexpr Stamp at(int date, int minutes) {
    return ((first_date + date) * 1440 + minutes - 480) * Stamp{60'000};
}
constexpr Stamp cut(int date) { return at(date, date < clock_change ? 840 : 780); }

constexpr const char* files[]{"D", "W", "M"};
constexpr std::size_t units = std::size(files), looks = 4 * units;

struct Period {
    std::size_t first, last;  // its rows
};

struct Data {
    std::vector<Bar> rows, bars[units];
    std::vector<Period> periods[units];
    SessionDates listed;

    Data() {
        const auto trade = [&](int date, int opens, int closes) {
            for (int minutes = opens; minutes < closes; minutes += 60) {
                const auto number = 1 + static_cast<double>(rows.size());
                rows.push_back({number, number + 0.5, number, number + 0.5, 1, at(date, minutes)});
            }
        };
        for (int date = 1; date <= last_date; ++date) {
            if (date % 7 >= 5) continue;
            const int evening = date - (date % 7 == 0 ? 3 : 1);
            trade(evening, 900, 1740);
            trade(date, 525, 825);
            listed.emplace_back(at(evening, 900), at(date, 825));
        }
        for (std::size_t unit = 0; unit < units; ++unit) {
            std::size_t row = 0;
            for (int from = 0, next = 0; row < rows.size(); from = next) {
                next = unit == 0 ? from + 1 : unit == 1 ? from + 7 : from < february ? february
                    : from < march ? march : april;
                const auto first = row;
                while (row < rows.size() && rows[row].timestamp < cut(next)) ++row;
                if (row == first) continue;
                const Bar &opens = rows[first], &closes = rows[row - 1];
                bars[unit].push_back({opens.open, closes.high, opens.low, closes.close,
                                      static_cast<double>(row - first), cut(from)});
                periods[unit].push_back({first, row - 1});
            }
        }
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
            register_security_eval(static_cast<int>(id), std::string(files[id / 2]), input_tf_, id % 2 != 0, false);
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
                cursor.emplace(make_runtime_security_cursor(std::string(files[id / 2]), ahead, false, false, false));
            cursor->feed({bar, number, number + 1}, [&](const Bar& got, bool complete) {
                if (complete || ahead) now_[2 * units + id] = got.close;
            }, [] {});
        }
        shown.push_back(now_);
    }
};

bool check(const Data& data, bool with_list) {
    const std::string name = with_list ? "with the list of all trading days" : "without a list";
    Script script;
    script.set_syminfo_type("futures");
    script.set_syminfo_timezone(zone);
    script.set_syminfo_session(hours);
    script.configure_pine_strategy(source::PineStrategyConfig{});
    bool taken = !with_list || script.set_symbol_calendar(data.listed);
    for (std::size_t unit = 0; unit < units; ++unit)
        taken = script.set_native_security_feed(files[unit], data.bars[unit].data(),
                                                static_cast<int>(data.bars[unit].size())) && taken;
    if (taken) script.run(data.rows.data(), static_cast<int>(data.rows.size()), "60", "60");
    if (!taken || !script.last_error().empty() || script.shown.size() != data.rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected a run to the end, got '" << script.last_error()
                  << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t look = 0; look < looks; ++look) {
        const std::size_t id = look % (2 * units), unit = id / 2;
        if (unit == 0) continue;  // the days only show the cut
        const bool ahead = id % 2 != 0;
        const auto& periods = data.periods[unit];
        std::size_t held = 0, wrong = 0, first_wrong = 0;
        double right_there = 0;
        for (std::size_t row = 0; row < data.rows.size(); ++row) {
            while (periods[held].last < row) ++held;
            const auto sees = held + (ahead || periods[held].last == row);
            const double right = sees ? data.rows[periods[sees - 1].last].close : 0;
            if (script.shown[row][look] == right || wrong++) continue;
            first_wrong = row;
            right_there = right;
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "FAIL [" << name << "], \"" << files[unit] << "\" " << (ahead ? "with" : "without")
                  << " lookahead, " << (look < 2 * units ? "written" : "made") << ": wrong on " << wrong << " of "
                  << data.rows.size() << " rows, first on row " << first_wrong + 1 << ": expected " << right_there
                  << ", got " << script.shown[first_wrong][look] << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    const Data data;
    bool ok = true;
    for (const bool with_list : {true, false}) ok = check(data, with_list) && ok;
    return ok ? 0 : 1;
}
