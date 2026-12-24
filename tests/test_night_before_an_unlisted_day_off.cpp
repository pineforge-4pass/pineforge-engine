#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// With hours such as 1500-0500,0845-1345 a trading day opens in the night in front of it, on the trading
// date before its own. So the night before a day off counts for the next date that trades, in the week and
// in the month of that date. That was recorded on TradingView for requests and for timeframe.change (the
// test of a night leg's trading day). Where the run lists no day off, its rows show it: no day part comes
// behind that night. A chart of days, weeks or months that is joined from shorter rows has the same bars
// then as one that lists the days off, by their dates or by a list of all trading days, and as a request of
// its own timeframe. So it is over history, at every tick of it, and live behind such a history. A list of
// all trading days has the last word: a day on it whose day part is missing in the file keeps its night.
// The bars of another symbol keep to the same chart bars: each one has those that close inside it, the
// last one before that night included, and none of a later one.
// The dates and the prices are made up: a row trades at its number, and its volume is 1.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
// The clock of the market is eight hours ahead of UTC.
constexpr Stamp local(Stamp date, int minutes) { return ((date * 24 - 8) * 60 + minutes) * minute; }
constexpr int night_opens = 15 * 60, night_rows = 14;
constexpr int day_opens = 8 * 60 + 45, day_rows = 5, day_closes = 13 * 60 + 45;

// 1 April is a Monday. 31 May is a Friday, so that the last day, week and month are over.
constexpr Stamp first = on(4, 1), last = on(5, 31);

struct Case {
    const char* name;
    std::vector<Stamp> off;
};

struct Tape {
    std::vector<Bar> rows, bars;       // of the input, and those that the chart has to show
    std::vector<Stamp> closes;         // of these bars, each the end of its last day part
    std::vector<SessionDates::value_type> days;  // all trading days, two weeks more than the rows have
    std::size_t behind = 0;            // the row behind the last night that a day off follows
};

// The first date of the chart's bar that holds a date.
Stamp bar_of(const std::string& chart, Stamp date) {
    if (chart == "1W") return date - (date + 3) % 7;
    if (chart == "1D") return date;
    const auto civil = native_calendar::native_civil_date(date);
    return native_calendar::native_civil_days(civil.year, civil.month, 1);
}

Tape tape_of(const Case& c, const std::string& chart) {
    Tape tape;
    Stamp before = first - 3, held = 0;
    for (Stamp date = first; date <= last + 14; ++date) {
        if ((date + 3) % 7 > 4 || std::count(c.off.begin(), c.off.end(), date)) continue;
        tape.days.emplace_back(local(before, night_opens), local(date, day_closes));
        const auto part = [&](Stamp opens, int rows) {
            for (int row = 0; row < rows; ++row) {
                const double price = static_cast<double>(tape.rows.size() + 1);
                tape.rows.push_back({price, price, price, price, 1, opens + row * 60 * minute});
                if (tape.bars.empty() || bar_of(chart, date) != held) {
                    tape.bars.push_back(tape.rows.back());
                    tape.closes.push_back(local(date, day_closes));
                    held = bar_of(chart, date);
                    continue;
                }
                tape.bars.back().high = tape.bars.back().close = price;
                tape.bars.back().volume += 1;
                tape.closes.back() = local(date, day_closes);
            }
        };
        if (date <= last) {
            part(local(before, night_opens), night_rows);
            const bool day_off_between = std::any_of(c.off.begin(), c.off.end(),
                [&](Stamp off) { return before < off && off < date; });
            part(local(date, day_opens), 1);
            if (day_off_between || c.off.empty()) tape.behind = tape.rows.size();
            part(local(date, day_opens + 60), day_rows - 1);
        }
        before = date;
    }
    return tape;
}

enum class Way { all_rows, every_tick, live };

struct Setup {
    std::string name, chart;
    const char* hours;
    std::vector<Stamp> off;                      // the dates that the run lists as days off,
    std::vector<SessionDates::value_type> days;  // or its list of all trading days
    Way way;
};

// What the run knows of its market.
bool tell(source::PineStrategyHost& host, const Setup& setup) {
    host.set_syminfo_timezone("Etc/GMT-8");
    host.set_syminfo_session(setup.hours);
    host.set_syminfo_type("futures");
    bool taken = setup.days.empty() || host.set_symbol_calendar(setup.days);
    for (const Stamp date : setup.off) {
        const auto civil = native_calendar::native_civil_date(date);
        const auto number = civil.year * 10000 + civil.month * 100 + civil.day;
        taken = host.add_session_holiday(static_cast<std::int32_t>(number)) && taken;
    }
    return taken;
}

// The chart's bars, and at each of them the last whole one of a request of the same timeframe.
struct Chart final : source::PineStrategyHost {
    std::vector<Bar> seen, requested;
    std::vector<int> last_index;
    bool taken = true;

    explicit Chart(const Setup& setup) : timeframe_(setup.chart), ticks_(setup.way == Way::every_tick) {
        if (ticks_) {
            source::PineStrategyConfig config{};
            config.calc_on_every_history_tick = true;
            config.varip_storage = source::PineVaripStorage::OutsideStore;
            config.src_series_active = true;
            configure_pine_strategy(config);
        }
        taken = tell(*this, setup);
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
            last_index.pop_back();
        }
        seen.push_back(bar);
        requested.push_back(ticks_ ? bar : whole_);
        last_index.push_back(pine_last_bar_index());
    }

    const std::string timeframe_;
    const bool ticks_;
    Bar whole_{};
};

std::string text(const Bar& bar) {
    std::string out = std::to_string(bar.timestamp);
    for (const double value : {bar.open, bar.high, bar.low, bar.close, bar.volume})
        out += ' ' + std::to_string(static_cast<int>(value));
    return out;
}

// Over history, or live from the row behind the last such night on.
bool check(const Setup& setup, const Tape& tape) {
    const auto& [rows, bars, closes, days, behind] = tape;
    const bool live = setup.way == Way::live;
    Chart chart(setup);
    bool taken = chart.taken;
    if (live) {
        taken = taken && chart.stream_begin(rows.data(), static_cast<int>(behind), "60", setup.chart);
        for (auto i = behind; taken && i < rows.size(); ++i) taken = chart.stream_push_bar(rows[i]);
        taken = taken && chart.stream_end(false);
    } else if (taken) {
        chart.run(rows.data(), static_cast<int>(rows.size()), "60", setup.chart);
    }
    if (!taken || chart.last_run_status() != 0 || !chart.last_error().empty()) {
        std::cerr << "NOT COMPARED " << setup.name << ": expected a run without an error, got '" << chart.last_error()
                  << "'\n";
        return false;
    }
    // Only a run over history knows its last bar beforehand.
    const int index = static_cast<int>(bars.size()) - 1;
    for (std::size_t i = 0; i < std::max(chart.seen.size(), bars.size()); ++i) {
        const bool there = i < chart.seen.size();
        const auto want = i < bars.size() ? text(bars[i]) : "none";
        const auto got = there ? text(chart.seen[i]) : "none";
        const auto asked = there ? text(chart.requested[i]) : "none";
        const int known = there && !live ? chart.last_index[i] : index;
        if (got == want && asked == want && known == index) continue;
        std::cerr << "FAIL " << setup.name << ", bar " << i << ": expected " << want << " and the last bar " << index
                  << ", got " << got << ", requested " << asked << ", the last bar " << known << '\n';
        return false;
    }
    return true;
}

// A symbol that trades round the clock, with bars of two hours: as an array of those inside each
// chart bar, and without lookahead the last one that the chart bar's close has reached.
constexpr Stamp two_hours = 120 * minute;
const std::string round_the_clock = "TEST:CLOCK";

struct Beside final : source::PineStrategyHost {
    std::vector<std::vector<Stamp>> arrays;  // by chart bar, as openings
    std::vector<Stamp> values;
    bool taken = true;

    explicit Beside(const Setup& setup) {
        std::vector<Bar> bars;
        std::vector<Stamp> ends;
        for (Stamp at = on(3, 1) * 1440 * minute; at < on(6, 20) * 1440 * minute; at += two_hours) {
            bars.push_back({1, 1, 1, 1, 1, at});
            ends.push_back(at + two_hours);
        }
        taken = tell(*this, setup) && set_symbol_facts(round_the_clock, "timezone", "UTC")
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

bool check_beside(const Setup& setup, const Tape& tape) {
    Beside chart(setup);
    if (chart.taken) chart.run(tape.rows.data(), static_cast<int>(tape.rows.size()), "60", setup.chart);
    if (!chart.taken || chart.last_run_status() != 0 || !chart.last_error().empty()
        || chart.arrays.size() != tape.bars.size()) {
        std::cerr << "NOT COMPARED " << setup.name << ", beside another symbol: expected " << tape.bars.size()
                  << " chart bars and no error, got " << chart.arrays.size() << " and '" << chart.last_error()
                  << "'\n";
        return false;
    }
    // The first bar begins with the data.
    for (std::size_t i = 1; i < tape.bars.size(); ++i) {
        const auto opens = tape.bars[i].timestamp;
        std::vector<Stamp> want;
        for (auto at = opens / two_hours * two_hours; at + two_hours <= tape.closes[i]; at += two_hours)
            want.push_back(at);
        const auto& got = chart.arrays[i];
        if (got == want && chart.values[i] == want.back()) continue;
        std::cerr << "FAIL " << setup.name << ", beside another symbol, bar " << i << " from " << opens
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
        {"no day off", {}},
        {"a Thursday off", {on(4, 11)}},
        {"a Friday off, whose week ends before that night", {on(4, 12)}},
        {"a Monday off behind Friday's night", {on(4, 15)}},
        {"two days off", {on(4, 11), on(4, 12)}},
        {"two weeks that end so", {on(4, 12), on(4, 19)}},
        {"the last day of a month off", {on(4, 30)}},
    };
    bool ok = true;
    for (const char* hours : {"1500-0500,0845-1345:23456", "1500-0500,0845-1345"})
        for (const auto& c : cases)
            for (const std::string chart : {"1D", "1W", "1M"}) {
                const auto tape = tape_of(c, chart);
                const auto name = std::string(c.name) + ", chart " + chart + ", " + hours;
                const std::vector<Setup> histories{
                    {name + ", nobody lists it", chart, hours, {}, {}, Way::all_rows},
                    {name + ", listed by its date", chart, hours, c.off, {}, Way::all_rows},
                    {name + ", all trading days", chart, hours, {}, tape.days, Way::all_rows}};
                for (const auto& setup : histories) {
                    ok &= check(setup, tape);
                    ok &= check_beside(setup, tape);
                }
                ok &= check({name + ", at every tick", chart, hours, {}, {}, Way::every_tick}, tape);
                ok &= check({name + ", live behind it", chart, hours, {}, {}, Way::live}, tape);
            }

    // Thursday, 11 April, is on the list, but the file has only its night.
    auto tape = tape_of({"", {}}, "1D");
    const auto gone = [](const Bar& row) {
        return local(on(4, 11), day_opens) <= row.timestamp && row.timestamp < local(on(4, 12), day_opens);
    };
    tape.rows.erase(std::remove_if(tape.rows.begin(), tape.rows.end(), gone), tape.rows.end());
    const auto day = std::find_if(tape.bars.begin(), tape.bars.end(),
        [](const Bar& bar) { return bar.timestamp == local(on(4, 10), night_opens); });
    // The night alone, and behind it the day part of Friday in a bar that opens by the hours.
    const double opens = day->open, friday = day->close + night_rows + 1;
    *day = {opens, opens + night_rows - 1, opens, opens + night_rows - 1, night_rows, day->timestamp};
    day[1] = {friday, friday + day_rows - 1, friday, friday + day_rows - 1, day_rows, day[1].timestamp};
    ok &= check({"a night whose own day is on the list of all trading days", "1D", "1500-0500,0845-1345:23456", {},
                 tape.days, Way::all_rows}, tape);
    return ok ? 0 : 1;
}
