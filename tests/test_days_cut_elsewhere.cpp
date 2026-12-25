#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>

#include "../runner/json.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The exchange's own days, weeks or months can come from a file that another place's midnight cuts, inside a trading
// date of the market. Each bar then goes on in the next date, and the run reads it so (internal::periods_on_file). Or
// the file has the right days, and only their dates are written by that place's clock, so each stamp lies on the date
// before. The run dates a bar by the hours of its own market and would show such a one before its last price was there.
// If a request reads that file, the run says so once: `days_cut_elsewhere` (docs/pages/report-schema.md). Beside
// shorter rows the opening price and the volume tell which rows a bar holds (internal::file_cut), without volumes all
// four prices of three bars, or a high or a low that only the rows behind the next opening reach, and so it is with one
// volume for every bar. Stamps at an opening, at midnight, on the evening before or where the regular hours open
// say nothing. Nor does the odd stamp of a day that the usual hours don't know: a Monday that opens on the evening
// behind a Saturday, or a date with an opening of its own. The dates, the prices and the volumes are made up. The
// market's zone lies five hours behind UTC and the other place eight hours ahead of it, so its midnight is 11:00 here.

namespace {
using namespace pineforge;
using internal::FileCut;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day = 1440 * minute;
constexpr const char* zone = "Etc/GMT+5";
constexpr Stamp first_date = native_calendar::native_civil_days(2029, 1, 1);  // a Monday
constexpr Stamp last_date = native_calendar::native_civil_days(2029, 3, 9);   // a Friday
constexpr Stamp early_date = native_calendar::native_civil_days(2029, 1, 17);  // a Wednesday
constexpr Stamp saturday = native_calendar::native_civil_days(2029, 1, 20);

constexpr Stamp here(Stamp date, int minutes) { return (date * 1440 + minutes + 300) * minute; }
constexpr Stamp there(Stamp date) { return (date * 1440 - 480) * minute; }  // the midnight with which it begins

struct Market {
    const char* hours;
    int opens, closes;  // in minutes from the midnight of a date, before it for the evening ahead
    bool weekends;
    int day_part = 0;  // where it opens behind a night apart, which begins on the evening of the trading date before
};
constexpr Market share{"0930-1600", 570, 960, false}, night{"1800-1700", -360, 1020, false};
constexpr Market no_gap{"1700-1700", -420, 1020, false}, always{"24x7", 0, 1440, true};
constexpr Market early{"0400-2000", 240, 1200, false};
constexpr Market night_apart{"1500-0500,0900-1400:23456", -540, 840, false, 540};

enum class File {
    openings,        // the market's days, stamped where they open
    midnights,       // the same, stamped with their dates
    evenings,        // the same, stamped at 18:00 on the day before
    regular,         // the rows from 09:30 to 16:00 alone, stamped at 09:30
    cut_there,       // days of the other place, stamped where they begin
    ended_there,     // the same, stamped where they end
    dated_there,     // the market's days, stamped with their dates by the other place's clock
};
enum class Reads { written, made, nothing };  // how the script asks for days, weeks and months
// Days that the usual hours don't know: a Saturday, a date that opens at 15:00 on the evening before without a word to
// the run, or two such dates in a row that it is told of. They end at 14:00, and so does the day in front of them.
enum class Odd { none, extra_saturday, early_date, two_told_dates };

struct Case {
    Market market = share;
    File file = File::cut_there;
    char unit = 'D';
    int without_first = 0, without_last = 0;  // so many bars are missing in the file
    bool volumes = true, auction = false, listed = false;
    const char* chart = "30";
    Reads reads = Reads::written;
    Odd odd = Odd::none;
    bool thin_ends = false;  // the last date of each month has only its last row
    bool one_volume = false;  // every bar on file has the same
    bool open_alike = false;  // the last date of each month opens at the first price of the next one
};

// The first date of the day, the week or the month that holds a date.
Stamp first_of(char unit, Stamp date) {
    if (unit == 'W') return date - (date + 3) % 7;
    if (unit == 'D') return date;
    const auto on = native_calendar::native_civil_date(date);
    return native_calendar::native_civil_days(on.year, on.month, 1);
}

struct Data {
    std::vector<Bar> rows, file;
    SessionDates listed;
    SessionCorrections told;  // hours of single dates

    explicit Data(const Case& c) {
        const bool by_there = c.file == File::cut_there || c.file == File::ended_there;
        if (c.odd == Odd::two_told_dates) told = {{20290117, "1500-1400"}, {20290118, "1500-1400"}};
        std::optional<Stamp> held;      // the first date of the last bar on file
        Stamp before = first_date - 3;  // the trading date before
        for (Stamp date = first_date; date <= last_date; ++date) {
            const bool extra = c.odd == Odd::extra_saturday && date == saturday;
            if (!c.market.weekends && (date + 3) % 7 >= 5 && !extra) continue;
            if (c.listed) listed.emplace_back(here(date, c.market.opens), here(date, c.market.closes));
            const auto times = openings(c, std::exchange(before, date), date);
            const bool alike = c.open_alike && first_of('M', date + 1) > date;
            for (const Stamp opens : times) {
                const auto number = static_cast<double>(rows.size());
                const double volume = c.volumes ? 1 + static_cast<double>(rows.size() % 5) : 0;
                rows.push_back({number + 0.25, number + 2, number, number + 1, volume, opens});
                if (alike && opens == times.front())
                    rows.back().open = rows.back().high = number + static_cast<double>(times.size()) + 0.25;
                if (c.file == File::regular && (opens < here(date, 570) || opens >= here(date, 960))) continue;
                const Bar& row = rows.back();
                const auto first = first_of(c.unit, by_there ? (row.timestamp + 480 * minute) / day : date);
                if (held != first) {
                    held = first;
                    file.push_back(row);
                    file.back().timestamp = stamp(c, first, date, row.timestamp);
                    continue;
                }
                Bar& bar = file.back();
                bar.high = std::max(bar.high, row.high);
                bar.low = std::min(bar.low, row.low);
                bar.close = row.close;
                bar.volume += row.volume;
            }
        }
        for (Bar& bar : file) {
            if (!c.auction) break;
            bar.close += 1.5;
            bar.high = std::max(bar.high, bar.close);
        }
        if (c.one_volume)
            for (Bar& bar : file) bar.volume = 1;
        file.erase(file.end() - c.without_last, file.end());
        file.erase(file.begin(), file.begin() + c.without_first);
    }

private:
    // Where the rows of a date open. Each lasts half an hour.
    static std::vector<Stamp> openings(const Case& c, Stamp before, Stamp date) {
        std::vector<Stamp> out;
        const auto add = [&out](Stamp on, int from, int until) {
            for (int at = from; at < until; at += 30) out.push_back(here(on, at));
        };
        const auto opens_early = [&c](Stamp on) {
            return (on == early_date && (c.odd == Odd::early_date || c.odd == Odd::two_told_dates))
                || (on == early_date + 1 && c.odd == Odd::two_told_dates);
        };
        if (c.market.day_part) {
            add(before, c.market.opens + 1440, 1440 + 300);
            add(date, c.market.day_part, c.market.closes);
        } else if (c.thin_ends && first_of('M', date + 1) > date) {
            add(date, c.market.closes - 30, c.market.closes);
        } else {
            const bool ends_early = opens_early(date) || opens_early(date + 1);
            add(date, opens_early(date) ? -540 : c.market.opens, ends_early ? 840 : c.market.closes);
        }
        return out;
    }
    static Stamp stamp(const Case& c, Stamp first, Stamp date, Stamp opens) {
        switch (c.file) {
            case File::midnights: return here(date, 0);
            case File::evenings: return here(date - 1, 1080);
            case File::cut_there:
            case File::dated_there: return there(first);
            case File::ended_there: return there(first + 1);  // of a day
            default: return opens;
        }
    }
};

struct Script final : source::PineStrategyHost {
    const Case& played;
    int calculated = 0;

    explicit Script(const Case& c) : played(c) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_timezone(zone);
        set_syminfo_session(c.market.hours);
    }

private:
    std::optional<source::PineRuntimeSecurityCursor> cursor;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        int number = 0;
        if (played.reads == Reads::written)
            for (const char* timeframe : {"D", "W", "M"})
                register_security_eval(number++, std::string(timeframe), input_tf_, false, false);
        else
            register_security_eval(number, std::string("240"), input_tf_, false, false);
    }
    void evaluate_security(int, const Bar&, bool) override {}
    void on_source_bar(const Bar& bar) override {
        const auto number = static_cast<std::uint64_t>(calculated++);
        if (played.reads != Reads::made) return;
        if (!cursor)
            cursor.emplace(make_runtime_security_cursor(std::string(1, played.unit), false, false, false, false));
        cursor->feed({bar, number, number + 1}, [](const Bar&, bool) {}, [] {});
    }
};

const char* name_of(FileCut cut) {
    return cut == FileCut::none ? "none" : cut == FileCut::at_stamps ? "at_stamps"
        : cut == FileCut::at_ends ? "at_ends" : "next_date";
}

// What the run says about the file, else nothing.
std::string told_by(Script& script) {
    const auto told = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(&script)));
    std::string out;
    for (const auto& warning : told.items)
        if (warning.at("code").text() == "days_cut_elsewhere") out += warning.dump();
    return out;
}

std::string words_for(const Case& c) {
    const bool days = c.unit == 'D', weeks = c.unit == 'W';
    const std::string name = days ? "day" : weeks ? "week" : "month";
    const int opens = (c.market.opens + 1440) % 1440;
    char time[48];
    std::snprintf(time, sizeof time, "%02d:%02d", opens / 60, opens % 60);
    return R"({"args":{"cut_at":"16:00 UTC","hint":"These results can't be trusted. The exchange's file of )" + name
        + "s stamps each " + name + " at 16:00 UTC, on the date before it. So the script could see prices up to "
        + (days ? "24 hours" : weeks ? "7 days" : "a month") + " too early. Leave the file out, and the run makes days,"
          " weeks and months of the chart's own bars. Or stamp each " + name + " where "
        + (days ? "the hours open" : "its first day opens") + ", at " + time + " in " + zone + R"(.","session":")"
        + c.market.hours + R"(","timeframe":")" + c.unit + R"("},"code":"days_cut_elsewhere"})";
}

bool check(const char* name, const Case& c, FileCut cut, bool warned) {
    const Data data(c);
    const auto unit = calendar_period_for(std::string(1, c.unit));
    SymInfo symbol;
    symbol.timezone = zone;
    symbol.session = c.market.hours;
    symbol.session_corrections = data.told;
    const auto got = [&] {
        const internal::TradingCalendarScope lists(nullptr, nullptr, &symbol);
        Stamp inside = 0;
        return internal::file_cut(data.file, unit, data.rows.data(), data.rows.size(), zone, c.market.hours,
                                  data.listed, inside);
    }();
    bool ok = got == cut;
    if (!ok) std::cerr << "FAIL [" << name << "]: expected " << name_of(cut) << ", got " << name_of(got) << '\n';

    Script script(c);
    const auto count = [](const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); };
    bool taken = (!c.listed || script.set_symbol_calendar(data.listed))
        && script.set_native_security_feed(std::string(1, c.unit), data.file.data(), count(data.file));
    for (const auto& [date, hours] : data.told) taken = taken && script.add_session_correction(date, hours.c_str());
    if (taken) script.run(data.rows.data(), count(data.rows), "30", c.chart);
    if (!taken || !script.last_error().empty() || script.calculated == 0) {
        std::cerr << "NOT COMPARED [" << name << "]: expected a run to its end, got " << script.calculated
                  << " calculations and '" << script.last_error() << "'\n";
        return false;
    }
    const auto said = told_by(script), expected = warned ? words_for(c) : std::string();
    if (said == expected) return ok;
    std::cerr << "FAIL [" << name << "]: expected " << (warned ? expected : "nothing") << ", got "
              << (said.empty() ? "nothing" : said) << '\n';
    return false;
}
}  // namespace

int main() {
    struct Row {
        const char* name;
        Case played;
        FileCut cut;
        bool warned;
    };
    const auto of = [](const Market& market, File file, char unit = 'D') {
        Case c;
        c.market = market;
        c.file = file;
        c.unit = unit;
        return c;
    };
    const auto with = [](Case c, const auto& change) {
        change(c);
        return c;
    };
    const std::vector<Row> rows{
        // "Each of its bars lasts from its stamp to the next one" (docs/pages/mtf.md), so none comes before its last
        // price was there. That holds between two dates with a close and without one, beside a list of all trading days
        // and where the chart goes on behind the file.
        // Expectation corrected in each of these rows that a request reads: the warning -> nothing, because the hours
        // or the list no longer end such a bar.
        {"a share", of(share, File::cut_there), FileCut::at_stamps, false},
        {"a night and a day", of(night, File::cut_there), FileCut::at_stamps, false},
        {"early and late trading", of(early, File::cut_there), FileCut::at_stamps, false},
        {"a share, its last price from an auction",
         with(of(share, File::cut_there), [](Case& c) { c.auction = true; }), FileCut::at_stamps, false},
        {"a share without volumes",
         with(of(share, File::cut_there), [](Case& c) { c.volumes = false; }), FileCut::at_stamps, false},
        {"a share without volumes, its last price from an auction",
         with(of(share, File::cut_there), [](Case& c) { c.volumes = false, c.auction = true; }), FileCut::at_stamps,
         false},
        {"a night and a day with one volume, the last price from an auction",
         with(of(night, File::cut_there), [](Case& c) { c.one_volume = c.auction = true; }), FileCut::at_stamps,
         false},
        {"no close and one volume, the last price from an auction",
         with(of(no_gap, File::cut_there), [](Case& c) { c.one_volume = c.auction = true; }), FileCut::at_stamps,
         false},
        {"a share, a chart of days",
         with(of(share, File::cut_there), [](Case& c) { c.chart = "1D"; }), FileCut::at_stamps, false},
        {"a share, asked for during the run",
         with(of(share, File::cut_there), [](Case& c) { c.reads = Reads::made; }), FileCut::at_stamps, false},
        {"a share, no request reads the file",
         with(of(share, File::cut_there), [](Case& c) { c.reads = Reads::nothing; }), FileCut::at_stamps, false},
        // February begins there on the last of January here. One bar without a volume proves nothing.
        {"months of a share",
         with(of(share, File::cut_there, 'M'), [](Case& c) { c.without_first = 1; }), FileCut::at_stamps, false},
        {"months of a share without volumes", with(of(share, File::cut_there, 'M'), [](Case& c) {
            c.volumes = false;
            c.without_first = 1;
        }), FileCut::none, false},
        // It has more bars on Sundays than on Fridays, as days that are stamped on the evening before have.
        {"a share, the file ends on a Tuesday",
         with(of(share, File::cut_there), [](Case& c) { c.without_last = 3; }), FileCut::at_stamps, false},
        {"no close", of(no_gap, File::cut_there), FileCut::at_stamps, false},
        {"no close, the days are listed",
         with(of(no_gap, File::cut_there), [](Case& c) { c.listed = true; }), FileCut::at_stamps, false},
        {"no close, the chart goes on behind the file",
         with(of(no_gap, File::cut_there), [](Case& c) { c.without_last = 6; }), FileCut::at_stamps, false},
        {"round the clock", of(always, File::cut_there), FileCut::at_stamps, false},
        {"round the clock, the days are listed",
         with(of(always, File::cut_there), [](Case& c) { c.listed = true; }), FileCut::at_stamps, false},
        {"weeks round the clock, the days are listed",
         with(of(always, File::cut_there, 'W'), [](Case& c) { c.listed = true; }), FileCut::at_stamps, false},
        {"weeks round the clock, the chart goes on behind the file",
         with(of(always, File::cut_there, 'W'), [](Case& c) { c.without_last = 2; }), FileCut::at_stamps, false},
        {"months round the clock, the days are listed",
         with(of(always, File::cut_there, 'M'), [](Case& c) { c.listed = true; }), FileCut::at_stamps, false},
        // The right days with the other place's dates. Bars on Sundays tell the run that they are Mondays'.
        {"a share's days with other dates", of(share, File::dated_there), FileCut::next_date, false},
        {"a night's days with other dates", of(night, File::dated_there), FileCut::next_date, false},
        // Expectation corrected in this row: the warning -> nothing, because two prices tell the run now that each of
        // the two bars counts for the next month.
        {"a share's months with other dates",
         with(of(share, File::dated_there, 'M'), [](Case& c) { c.without_first = 1; }), FileCut::next_date, false},
        // Where both dates open at one price, only the volumes tell it, and the run warns.
        {"a share's months with other dates, the last date of each opens like the next month",
         with(of(share, File::dated_there, 'M'), [](Case& c) {
             c.without_first = 1;
             c.open_alike = true;
         }), FileCut::next_date, true},
        // Expectation corrected in these two rows: the warning -> nothing, because the run reads such bars by the dates
        // that their first prices tell.
        {"days round the clock with other dates", of(always, File::dated_there), FileCut::next_date, false},
        {"weeks round the clock with other dates", of(always, File::dated_there, 'W'), FileCut::next_date, false},
        {"stamped on the evening before", of(early, File::evenings), FileCut::next_date, false},
        // A bar that is stamped where it ends comes later, not earlier.
        {"stamped where they end", of(share, File::ended_there), FileCut::at_ends, false},
        // The stamp of a month lies on the last date of the one before. That date can have no row ahead of the stamp.
        {"months round the clock, the last date of each has only its last row",
         with(of(always, File::cut_there, 'M'), [](Case& c) {
             c.thin_ends = true;
             c.reads = Reads::nothing;
         }), FileCut::at_stamps, false},
        // Ordinary files.
        {"a share at its openings", of(share, File::openings), FileCut::none, false},
        {"a share at midnight", of(share, File::midnights), FileCut::none, false},
        {"a night at its openings", of(night, File::openings), FileCut::none, false},
        {"a night at midnight", of(night, File::midnights), FileCut::none, false},
        {"no close, at midnight", of(no_gap, File::midnights), FileCut::none, false},
        {"round the clock at midnight", of(always, File::midnights, 'W'), FileCut::none, false},
        {"the regular hours beside early and late trading", of(early, File::regular), FileCut::none, false},
        {"weeks of the regular hours", of(early, File::regular, 'W'), FileCut::none, false},
        {"the regular hours without volumes, the last price from an auction",
         with(of(early, File::regular), [](Case& c) { c.volumes = false, c.auction = true; }), FileCut::none, false},
        // One of their stamps, or two, lies inside a date of the usual hours, and the file is cut nowhere else.
        {"a Monday behind a Saturday that trades",
         with(of(night_apart, File::openings), [](Case& c) { c.odd = Odd::extra_saturday; }), FileCut::none, false},
        {"a date that opens early",
         with(of(night, File::openings), [](Case& c) { c.odd = Odd::early_date; }), FileCut::none, false},
        {"two dates that open early, as the run is told",
         with(of(night, File::openings), [](Case& c) { c.odd = Odd::two_told_dates; }), FileCut::none, false},
    };
    bool ok = true;
    for (const Row& row : rows) ok &= check(row.name, row.played, row.cut, row.warned);
    return ok ? 0 : 1;
}
