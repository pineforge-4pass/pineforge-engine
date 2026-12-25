#include <pineforge/native_calendar.hpp>
#include <pineforge/selected_window_plan.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Where the hours put a night ahead of the day, as in 1500-0500,0845-1345, a market can trade on a
// Saturday to make up for a day off. A chart of days, weeks or months that is joined from shorter rows
// has the same bars then as a requested day, week or month (docs/pages/mtf.md): Friday's evening and
// the Saturday's day part are one day, its week and its month hold it, and the next bar opens behind
// it, with the evening that trades for the next day or, where none does, as the hours have it. So it is
// where the run is told: by the list of all trading days or by hours of its own for the date. These are
// the usual text, with or without days. Where nobody tells of the Saturday, it goes on into Monday's bar.
// Recorded on TradingView, one daily bar runs from Friday's evening over the Saturday to Monday's close,
// and the new week and the new month open with it. With Monday off it is a day of its own again, and with
// Friday off that bar opens on Thursday's evening, both also where only the rows show the day off. It is the
// same over history, at every tick of it, and live. Only a live week or month is over on Friday, unless
// the run was told that it goes on. The bars of another symbol keep to the same chart bars. A week and a
// month joined from the market's daily bars hold the dates of these bars, stamped at the opening of each
// day or at midnight, over history and in a live run that was told. The exchange's own daily file beside the run
// can hold a bar for the Saturday. "On hours that name no days a chart that the run joins follows such a bar, too"
// (docs/pages/mtf.md), and this is a day of its own then. Where the Monday behind it is the last date of
// the month, that month is still one bar and holds both, and the plan of a chosen range counts it once. The dates
// and the prices are made up: a row trades at its number, and its volume is 1. So are the Saturday's rows by day:
// within the day TradingView has no bar there, and Monday's date is the only one that fits those on both sides.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
// The clock of the market is eight hours ahead of UTC.
constexpr Stamp local(Stamp date, int minutes) { return ((date * 24 - 8) * 60 + minutes) * minute; }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7) + 1; }  // Monday is 1

// 1 July is a Monday. 31 August is a Saturday and ends its month.
constexpr Stamp first = on(7, 1);

struct Case {
    const char* name;
    std::vector<Stamp> saturdays;  // the ones that trade
    Stamp last;                    // the last date of the file
    bool evening = false;          // the market trades on their evening, too, for the next date
    std::vector<Stamp> off{};      // days off
    bool listed = true;            // the run lists them
};

struct Hours {
    const char* text;
    int evening, night_end, opens, closes;  // in minutes of the date on which each part opens
};
constexpr Hours markets[]{{"1500-0500,0845-1345", 900, 1740, 525, 825}, {"1700-0100,0900-1500", 1020, 1500, 540, 900}};

enum Told { Nothing, OwnHours, OwnHoursAndDays, AllDays, OnFile };
constexpr const char* words[]{"nobody says so", "hours of its own", "hours of its own on any day",
                              "all trading days listed", "a bar on the exchange's own daily file"};
enum Way { AllRows, EveryTick, Live };
constexpr const char* ways[]{"", ", at every tick", ", live"};
enum Input { Hourly, DaysAtTheOpening, DaysAtMidnight };
constexpr const char* inputs[]{"", ", from days stamped at the opening", ", from days stamped at midnight"};

struct Setup {
    const Case& weekend;
    const Hours& hours;
    bool named;  // the hours name their days
    Told told;
    std::string chart;
    Way way;
    Input input = Hourly;
    std::size_t later = 0;  // a live run begins with so many rows more

    std::string session() const { return std::string(hours.text) + (named ? ":23456" : ""); }
    std::string name() const {
        return std::string(weekend.name) + ", chart " + chart + inputs[input] + ", " + session() + ", " + words[told]
            + ways[way] + (later ? ", begun " + std::to_string(later) + " rows later" : "");
    }
    // Then the Saturday's rows count for the Monday behind it.
    // expectation corrected: on hours that name no days a bar of its own -> Monday's bar, with a Monday that trades,
    // because one daily bar over both dates is recorded, and the new week and the new month open with it.
    bool goes_on() const {
        if (told != Nothing) return false;
        return std::count(weekend.off.begin(), weekend.off.end(), weekend.saturdays.front() + 2) == 0
            || (weekend.listed && way == Live && chart != "1D");
    }
};

struct Tape {
    std::vector<Bar> rows, bars;       // of the input, and those that the chart has to show
    std::vector<Stamp> opens, closes;  // of these bars, by the trading of their first and last day
    std::vector<bool> behind;          // and whether each comes right behind a Saturday
    std::vector<SessionDates::value_type> days;  // all trading days, a week more than the rows have
    std::size_t known = 0;             // the rows with which a live run begins
};

// The first date of the chart's bar that holds a date.
Stamp bar_of(const std::string& chart, Stamp date) {
    if (chart == "1W") return date - (weekday(date) - 1);
    if (chart == "1D") return date;
    const auto civil = native_calendar::native_civil_date(date);
    return native_calendar::native_civil_days(civil.year, civil.month, 1);
}

Tape tape_of(const Setup& setup) {
    const auto& weekend = setup.weekend;
    const auto& hours = setup.hours;
    const auto last = weekend.last;
    const auto trades = [&](Stamp date) {
        return std::count(weekend.saturdays.begin(), weekend.saturdays.end(), date) != 0; };
    const auto is_off = [&](Stamp date) { return std::count(weekend.off.begin(), weekend.off.end(), date) != 0; };
    // The live run begins with the day before the first Saturday's own.
    Stamp live_from = weekend.saturdays.front() - 1;
    while (is_off(live_from)) --live_from;
    Tape tape;
    std::vector<Bar> daily;
    Stamp before = first - 3, held = -1;
    for (Stamp date = first; date <= last + 7; ++date) {
        if ((weekday(date) > 5 && !trades(date)) || is_off(date)) continue;
        const bool night = !trades(before) || weekend.evening;
        const auto opens = night ? local(before, hours.evening) : local(date, hours.opens);
        tape.days.emplace_back(opens, local(date, hours.closes));
        if (date <= last) {
            const auto begins = tape.rows.size();
            if (date == live_from) tape.known = setup.input == Hourly ? begins : daily.size();
            const auto counts = setup.goes_on() && trades(date) ? date + 2 : date;
            // A day without a night begins with its day part. The list says so to a chart of shorter rows, the
            // hours have an evening before it. Midnight doesn't show an evening beside a Saturday either. If this
            // one has hours of its own, the next day opens on its evening, but with a day off in between on that one's
            // (docs/pages/timeframes.md).
            // expectation corrected: the evening of the day before -> the Saturday's, because the page says so now.
            // expectation corrected: with the Monday off the Saturday's evening -> the Monday's, because no bar shows
            // the night in front of the day off, as recorded on TradingView.
            const bool at_midnight = setup.input == DaysAtMidnight, behind = trades(before);
            const bool shown = night ? !at_midnight || setup.told == AllDays || !behind
                                     : setup.input == Hourly && setup.told == AllDays;
            const bool own = (setup.told == OwnHours || setup.told == OwnHoursAndDays) && !is_off(date - 1);
            const auto label = shown ? opens : local(at_midnight && behind && own ? before : date - 1, hours.evening);
            const auto part = [&](Stamp from, int minutes) {
                for (int at = 0; at < minutes; at += 60) {
                    const double price = static_cast<double>(tape.rows.size() + 1);
                    tape.rows.push_back({price, price, price, price, 1, from + at * minute});
                    if (tape.bars.empty() || bar_of(setup.chart, counts) != held) {
                        held = bar_of(setup.chart, counts);
                        tape.bars.push_back(tape.rows.back());
                        tape.bars.back().timestamp = label;
                        tape.opens.push_back(opens);
                        tape.closes.push_back(0);
                        tape.behind.push_back(trades(before) && !setup.goes_on());
                    } else {
                        tape.bars.back().high = tape.bars.back().close = price;
                        tape.bars.back().volume += 1;
                    }
                }
                tape.closes.back() = local(date, hours.closes);
            };
            if (night) part(opens, hours.night_end - hours.evening);
            part(local(date, hours.opens), hours.closes - hours.opens);
            const auto low = static_cast<double>(begins + 1), high = static_cast<double>(tape.rows.size());
            daily.push_back({low, high, low, high, high - low + 1,
                             setup.input == DaysAtMidnight ? local(date, 0) : opens});
            if (date == last) {
                // The bar that goes on behind the file isn't calculated.
                Stamp next = counts + 1;
                while (weekday(next) > 5) ++next;
                const bool part_of_a_day = counts != date && setup.chart == "1D";
                if (part_of_a_day || bar_of(setup.chart, next) == held) {
                    tape.bars.pop_back();
                    tape.opens.pop_back();
                    tape.closes.pop_back();
                }
            }
        }
        before = date;
    }
    if (setup.input != Hourly) tape.rows = std::move(daily);
    return tape;
}

std::int32_t number(Stamp date) {
    const auto civil = native_calendar::native_civil_date(date);
    return static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
}

// What the run knows of its market.
bool tell(source::PineStrategyHost& host, const Setup& setup, const Tape& tape) {
    host.set_syminfo_timezone("Etc/GMT-8");
    host.set_syminfo_session(setup.session());
    host.set_syminfo_type("futures");
    if (setup.told == AllDays) return host.set_symbol_calendar(tape.days);
    if (setup.told == OnFile)
        return host.set_native_security_feed("D", tape.rows.data(), static_cast<int>(tape.rows.size()));
    bool taken = true;
    if (setup.weekend.listed)
        for (const auto date : setup.weekend.off) taken = host.add_session_holiday(number(date)) && taken;
    const auto own = std::string(setup.hours.text) + (setup.told == OwnHoursAndDays ? ":1234567" : "");
    if (setup.told != Nothing)
        for (const auto date : setup.weekend.saturdays)
            taken = host.add_session_correction(number(date), own.c_str()) && taken;
    return taken;
}

// The chart's bars, and at each of them the last whole one of a request of the same timeframe: of one
// that is known before the run, and of one that is made during it.
struct Chart final : source::PineStrategyHost {
    std::vector<Bar> seen, requested, made;
    std::vector<int> last_index;
    bool taken = true;

    Chart(const Setup& setup, const Tape& tape)
        : rows_(tape.rows), timeframe_(setup.chart), ticks_(setup.way == EveryTick) {
        if (ticks_) {
            source::PineStrategyConfig config{};
            config.calc_on_every_history_tick = true;
            config.varip_storage = source::PineVaripStorage::OutsideStore;
            config.src_series_active = true;
            configure_pine_strategy(config);
        }
        runtime_contexts().enable_history();
        taken = tell(*this, setup, tape);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!ticks_) register_security_eval(0, timeframe_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) whole_ = bar;
    }
    void on_source_bar(const Bar& bar) override {
        // At every tick the same bar comes again, the last time as it closes.
        if (ticks_ && !seen.empty() && seen.back().timestamp == bar.timestamp) {
            seen.pop_back();
            requested.pop_back();
            made.pop_back();
            last_index.pop_back();
        }
        // The volume tells the rows of this bar. The run has them as it reads them, a daily one of midnight
        // with the opening of its day.
        for (double left = ticks_ ? 0 : bar.volume; left > 0 && fed_ < rows_.size(); left -= rows_[fed_++].volume) {
            if (!cursor_) cursor_.emplace(make_runtime_security_cursor(timeframe_, false, false, false));
            cursor_->feed({runtime_contexts().row(fed_).value(), fed_, fed_ + 1},
                          [&](const Bar& value, bool complete) { if (complete) whole_made_ = value; }, [] {});
        }
        seen.push_back(bar);
        requested.push_back(ticks_ ? bar : whole_);
        made.push_back(ticks_ ? bar : whole_made_);
        last_index.push_back(pine_last_bar_index());
    }

    const std::vector<Bar>& rows_;
    const std::string timeframe_;
    const bool ticks_;
    Bar whole_{}, whole_made_{};
    std::uint64_t fed_ = 0;
    std::optional<source::PineRuntimeSecurityCursor> cursor_;
};

std::string text(const Bar& bar) {
    const auto minutes = bar.timestamp / minute + 8 * 60;
    const auto date = native_calendar::native_civil_date(minutes / 1440);
    std::string out = std::to_string(date.month) + '-' + std::to_string(date.day) + ' '
        + std::to_string(10000 + minutes % 1440 / 60 * 100 + minutes % 60).substr(1) + ':';
    for (const double value : {bar.open, bar.high, bar.low, bar.close, bar.volume})
        out += ' ' + std::to_string(static_cast<int>(value));
    return out;
}

bool check(const Setup& setup) {
    const auto tape = tape_of(setup);
    const auto& rows = tape.rows;
    const auto& bars = tape.bars;
    const bool live = setup.way == Live, hourly = setup.input == Hourly;
    const std::string input = hourly ? "60" : "1D";
    Chart chart(setup, tape);
    bool taken = chart.taken;
    if (live) {
        const auto known = tape.known + setup.later;
        taken = taken && chart.stream_begin(rows.data(), static_cast<int>(known), input, setup.chart);
        // No list tells a live run of hours that a day off has no rows. The feed says so. A daily bar comes when
        // it is over, and the list of all trading days or the day off itself tells what is missing.
        for (auto i = known; taken && i < rows.size(); ++i)
            taken = (!hourly || chart.stream_advance_time(rows[i].timestamp)) && chart.stream_push_bar(rows[i]);
        taken = taken && chart.stream_end(false);
    } else if (taken) {
        chart.run(rows.data(), static_cast<int>(rows.size()), input, setup.chart);
    }
    if (!taken || chart.last_run_status() != 0 || !chart.last_error().empty()) {
        std::cerr << "NOT COMPARED " << setup.name() << ": expected a run without an error, got '"
                  << chart.last_error() << "'\n";
        return false;
    }
    // Only a run over history knows its last bar beforehand. Where nobody tells a live run of the Saturday,
    // the chart's day shows it to a request, and a week or a month asks for nothing here.
    const int index = static_cast<int>(bars.size()) - 1;
    const bool asks = !live || setup.told != Nothing || setup.chart == "1D";
    for (std::size_t i = 0; i < std::max(chart.seen.size(), bars.size()); ++i) {
        const bool there = i < chart.seen.size();
        const auto want = i < bars.size() ? text(bars[i]) : "none";
        // A live request puts its bar together itself. By the list it opens with its first day, where a chart of
        // rows of days has the evening in front of that one, also if it doesn't trade.
        auto whole = want;
        if (live && setup.told == AllDays && i < bars.size()) {
            auto bar = bars[i];
            bar.timestamp = tape.opens[i];
            whole = text(bar);
        }
        const auto got = there ? text(chart.seen[i]) : "none";
        const auto asked = there && asks ? text(chart.requested[i]) : whole;
        const auto made = there && asks ? text(chart.made[i]) : whole;
        const int known = there && !live ? chart.last_index[i] : index;
        if (got == want && asked == whole && made == whole && known == index) continue;
        std::cerr << "FAIL " << setup.name() << ", bar " << i << ": expected " << want << ", requested " << whole
                  << " and the last bar " << index << ", got " << got << ", requested " << asked
                  << ", during the run " << made << ", the last bar " << known << '\n';
        return false;
    }
    return true;
}

// The exchange's own daily file has the same bars as the run, one for the Saturday among them. A chart bar is told by
// the first and the last of its days.
bool check_file(const Setup& setup) {
    const auto tape = tape_of(setup);
    Chart chart(setup, tape);
    if (chart.taken) chart.run(tape.rows.data(), static_cast<int>(tape.rows.size()), "1D", setup.chart);
    const auto days_of = [](const std::vector<Bar>& bars) {
        std::string out;
        for (const Bar& bar : bars)
            out += ' ' + std::to_string(static_cast<int>(bar.open)) + '-' + std::to_string(static_cast<int>(bar.close));
        return out;
    };
    const auto want = days_of(tape.bars), got = days_of(chart.seen);
    if (chart.taken && chart.last_run_status() == 0 && chart.last_error().empty() && got == want) return true;
    std::cerr << "FAIL " << setup.name() << ": expected the bars" << want << ", got" << got << " and '"
              << chart.last_error() << "'\n";
    return false;
}

// The plan of a range that holds all of these rows counts the same chart bars. Nobody tells it of the Saturday, but it
// hears of the days off that the run lists.
bool check_plan(const Setup& setup) {
    const auto tape = tape_of(setup);
    const auto& rows = tape.rows;
    const SessionDates none_listed;
    SymInfo symbol;
    symbol.timezone = "Etc/GMT-8";
    symbol.session = setup.session();
    if (setup.weekend.listed)
        for (const auto date : setup.weekend.off) symbol.session_holidays.push_back(number(date));
    SelectedPlanRequest request{};
    request.start_ms = request.fed_start_ms = rows.front().timestamp;
    request.end_ms = rows.back().timestamp + 7 * 1440 * minute;
    request.input_tf = setup.input == Hourly ? "60" : "1D";
    request.script_tf = setup.chart;
    request.engine_timezone = symbol.timezone;
    request.session = symbol.session;
    request.hours_alone = true;  // as the run of a script takes its rows
    const auto plan = plan_selected_primary_with_days(rows.data(), rows.size(), request, {symbol, none_listed, {}});
    if (plan.status == SelectedPlanStatus::Ok && plan.supplied_script_bars == tape.bars.size()) return true;
    std::cerr << "FAIL " << setup.name() << ", the plan of a range: expected " << tape.bars.size()
              << " chart bars, got " << plan.supplied_script_bars << ", status " << static_cast<int>(plan.status)
              << " '" << plan.option << "'\n";
    return false;
}

// A symbol that trades round the clock, with bars of two hours: as an array of those inside each
// chart bar, and without lookahead the last one that the chart bar's close has reached.
constexpr Stamp two_hours = 120 * minute;
const std::string round_the_clock = "TEST:CLOCK";

struct Beside final : source::PineStrategyHost {
    std::vector<std::vector<Stamp>> arrays;  // by chart bar, as openings
    std::vector<Stamp> values;
    bool taken = true;

    Beside(const Setup& setup, const Tape& tape) {
        std::vector<Bar> bars;
        std::vector<Stamp> ends;
        for (Stamp at = on(6, 1) * 1440 * minute; at < on(10, 20) * 1440 * minute; at += two_hours) {
            bars.push_back({1, 1, 1, 1, 1, at});
            ends.push_back(at + two_hours);
        }
        taken = tell(*this, setup, tape) && set_symbol_facts(round_the_clock, "timezone", "UTC")
            && set_symbol_facts(round_the_clock, "session", "24x7")
            && set_symbol_feed(round_the_clock, "120", bars.data(), ends.data(), static_cast<int>(bars.size()));
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_lower_tf_eval(0, round_the_clock, "120", input_tf_);
        register_security_eval(1, round_the_clock, "120", input_tf_, false, false, false);
    }
    void clear_security(int id) override {
        if (id == 0) inside_.clear();
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        if (id == 1) {
            value_ = bar.timestamp;
            return;
        }
        if (security_lower_tf_sub_bar_index(id) == 0) inside_.clear();
        inside_.push_back(bar.timestamp);
    }
    void on_source_bar(const Bar&) override {
        arrays.push_back(inside_);
        values.push_back(value_);
    }

    std::vector<Stamp> inside_;
    Stamp value_ = 0;
};

bool check_beside(const Setup& setup) {
    const auto tape = tape_of(setup);
    Beside chart(setup, tape);
    if (chart.taken) chart.run(tape.rows.data(), static_cast<int>(tape.rows.size()), "60", setup.chart);
    if (!chart.taken || chart.last_run_status() != 0 || !chart.last_error().empty()
        || chart.arrays.size() != tape.bars.size()) {
        std::cerr << "NOT COMPARED " << setup.name() << ", beside another symbol: expected " << tape.bars.size()
                  << " chart bars and no error, got " << chart.arrays.size() << " and '" << chart.last_error()
                  << "'\n";
        return false;
    }
    // The first bar begins with the data. Between a Saturday and the next opening no chart bar trades, and
    // the array of the bar behind it isn't compared.
    for (std::size_t i = 1; i < tape.bars.size(); ++i) {
        const auto opens = tape.bars[i].timestamp;
        std::vector<Stamp> want;
        for (auto at = opens / two_hours * two_hours; at + two_hours <= tape.closes[i]; at += two_hours)
            want.push_back(at);
        const auto& got = tape.behind[i] ? want : chart.arrays[i];
        if (got == want && chart.values[i] == want.back()) continue;
        std::cerr << "FAIL " << setup.name() << ", beside another symbol, bar " << i << " of " << text(tape.bars[i])
                  << ": expected " << want.size() << " bars from " << want.front() << " to " << want.back()
                  << ", got " << got.size() << " from " << (got.empty() ? 0 : got.front()) << " to "
                  << (got.empty() ? 0 : got.back()) << " and the value of " << chart.values[i] << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    const std::vector<Case> cases{
        {"a Saturday", {on(7, 13)}, on(8, 30)},
        {"a Saturday whose evening trades, too", {on(7, 13)}, on(8, 30), true},
        {"two Saturdays in a row", {on(7, 13), on(7, 20)}, on(8, 30)},
        {"a Saturday whose evening counts for Tuesday, Monday being off", {on(7, 13)}, on(8, 30), true, {on(7, 15)}},
        {"a Saturday that ends its month", {on(8, 31)}, on(9, 27)},
        {"a Saturday, and the Monday behind it ends the month", {on(9, 28)}, on(10, 11)},
        {"a file that ends with a Saturday", {on(8, 31)}, on(8, 31)},
        {"a Saturday behind two days off", {on(7, 13)}, on(8, 30), false, {on(7, 11), on(7, 12)}},
    };
    bool ok = true;
    for (const auto& weekend : cases)
        for (const auto& hours : markets)
            for (const bool named : {false, true})
                for (const Told told : {Nothing, OwnHours, OwnHoursAndDays, AllDays})
                    for (const std::string chart : {"1D", "1W", "1M"}) {
                        // Both texts are read alike, so one market is enough for the longer one.
                        if (told == OwnHoursAndDays && &hours != markets) continue;
                        // Only the list gives the night in front of two days off to the Saturday for sure.
                        if (weekend.off.size() > 1 && told != AllDays) continue;
                        // Monday is off, and hours that name their days give it the Saturday.
                        if (!weekend.off.empty() && named && told == Nothing) continue;
                        ok &= check({weekend, hours, named, told, chart, AllRows});
                        ok &= check({weekend, hours, named, told, chart, EveryTick});
                        // A stream takes a weekend's bars where the hours name no days.
                        if (!named) ok &= check({weekend, hours, named, told, chart, Live});
                        if (chart != "1M") ok &= check_beside({weekend, hours, named, told, chart, AllRows});
                        if (chart == "1D") continue;
                        for (const Input input : {DaysAtTheOpening, DaysAtMidnight}) {
                            // Saturday's and Monday's bar both begin on Friday's evening. The last one alone
                            // doesn't show whose it is.
                            const bool alone = weekend.saturdays.back() == weekend.last;
                            ok &= check({weekend, hours, named, told, chart, AllRows, input});
                            if (told == Nothing && !alone && weekend.off.empty()) {
                                ok &= check_plan({weekend, hours, named, told, chart, AllRows, input});
                                if (!named) ok &= check_file({weekend, hours, named, OnFile, chart, AllRows, input});
                            }
                            if (told == Nothing || named) continue;
                            // The first live row is that of the day before the Saturday, its own or the next one.
                            for (const std::size_t later : {0, 1, 2})
                                if (later == 0 || !alone)
                                    ok &= check({weekend, hours, named, told, chart, Live, input, later});
                        }
                    }
    // The rows show these days off, once all of them are there.
    const std::vector<Case> unlisted{
        {"a Saturday, Monday being off and nobody saying so", {on(7, 13)}, on(8, 30), false, {on(7, 15)}, false},
        {"a Saturday whose evening counts for Tuesday, Monday being off and nobody saying so", {on(7, 13)}, on(8, 30),
         true, {on(7, 15)}, false},
        {"a Saturday, Friday being off and nobody saying so", {on(7, 13)}, on(8, 30), true, {on(7, 12)}, false},
    };
    for (const auto& weekend : unlisted)
        for (const auto& hours : markets)
            for (const bool named : {false, true})
                for (const std::string chart : {"1D", "1W", "1M"}) {
                    ok &= check({weekend, hours, named, Nothing, chart, AllRows});
                    ok &= check({weekend, hours, named, Nothing, chart, EveryTick});
                    if (chart != "1M") ok &= check_beside({weekend, hours, named, Nothing, chart, AllRows});
                }
    // The run is told of the days off beside a Saturday, but not that this one trades. Its rows show that. So it is a
    // day of its own, also with Friday off, and with the whole week behind it off it ends its own week. The evening
    // behind it is the first one of the next date that trades, and that date is one bar with it.
    const std::vector<Case> beside_days_off{
        {"a Saturday between a Friday and a Monday off", {on(7, 13)}, on(8, 30), true, {on(7, 12), on(7, 15)}},
        {"a Saturday in front of a week off", {on(7, 13)}, on(8, 30), true,
         {on(7, 15), on(7, 16), on(7, 17), on(7, 18), on(7, 19)}},
    };
    for (const auto& weekend : beside_days_off)
        for (const auto& hours : markets)
            for (const bool named : {false, true})
                for (const std::string chart : {"1D", "1W"}) {
                    ok &= check({weekend, hours, named, Nothing, chart, AllRows});
                    ok &= check({weekend, hours, named, Nothing, chart, EveryTick});
                    ok &= check_beside({weekend, hours, named, Nothing, chart, AllRows});
                    ok &= check_plan({weekend, hours, named, Nothing, chart, AllRows});
                }
    return ok ? 0 : 1;
}
