#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A market can trade on a weekend for its Monday. Monday then has an entry of its own in the hours, and the entry's
// first piece names Saturday by F2: "`F` and a number after a time count the days before the trading date"
// (docs/pages/timeframes.md). So Monday's day opens on Saturday, and Friday's lasts until Friday's own close. Up to
// there a request shows Thursday's day, and last week's week, for "with lookahead off, a chart bar sees the last period
// that has ended by the chart bar's end" (docs/pages/mtf.md). This holds with and without the exchange's own daily
// bars, and a chart of days or weeks that the run joins from hours has the same days.
//
// The other pieces of such an entry count their own days, also where it begins with Friday's evening. An entry of one
// piece gives what it gave, and so does a night that names no day: it opens on the trading date before.
//
// The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr char zone[] = "Asia/Dubai";  // four hours ahead of UTC, all year
constexpr Stamp minute = 60'000;

// Monday trades on Saturday and on Sunday from 10:00 to 18:00, too.
constexpr char weekend[] = "0700-2200:3456|1000F2-1800F2,1000F1-1800F1,0700-2200:2";
// Here each date has the evening before, and Monday has Friday's.
constexpr char evenings[] =
    "1900F-2300F,0700-1830:3456|1900F3-2300F3,1000F2-1900F2,1000F1-1900F1,0700-1830:2";
// Here Monday itself opens later in the day than its weekend.
constexpr char later[] = "0700-2200:3456|1000F2-1800F2,1000F1-1800F1,1100-2200:2";
// The first hours again, from Monday the 15th on.
constexpr char from_a_date[] =
    "0900-1700:23456#20290115/0700-2200:3456|1000F2-1800F2,1000F1-1800F1,0700-2200:2";
constexpr char one_piece[] = "1600-1600:3456|1600F3-1600:2";
constexpr char plain_night[] = "1900-0200,0900-1500:3456|1900-0200,0900-1500:2";

// A date is a day of January 2029, whose first one is a Monday, and the clock reads such as 1830.
struct At {
    int date, clock;
};
constexpr Stamp before_january = native_calendar::native_civil_days(2028, 12, 31);
constexpr Stamp stamp(At at) {
    return ((before_january + at.date) * 1440 + at.clock / 100 * 60 + at.clock % 100 - 4 * 60) * minute;
}
constexpr int weekday(int date) { return (date + 6) % 7; }  // 0 is a Monday

std::string when(Stamp time) {
    if (time < stamp({1, 0})) return std::to_string(time);
    constexpr const char* names[]{"Mo", "Tu", "We", "Th", "Fr", "Sa", "Su"};
    const auto minutes = (time - stamp({0, 0})) / minute;
    const int date = static_cast<int>(minutes / 1440);
    const auto two = [](Stamp number) { return std::to_string(100 + number).substr(1); };
    return std::string(names[weekday(date)]) + ' ' + std::to_string(date) + ' ' + two(minutes / 60 % 24) + ':'
        + two(minutes % 60);
}

struct Row {
    const char *name, *hours;
    At at;
    bool trades;
    int date;          // the trading date at that time
    At opens, closes;  // its day
};

constexpr Row rows[]{
    {"Friday at noon", weekend, {12, 1200}, true, 12, {12, 700}, {12, 2200}},
    {"Friday's last hour", weekend, {12, 2130}, true, 12, {12, 700}, {12, 2200}},
    {"Saturday at noon", weekend, {13, 1200}, true, 15, {13, 1000}, {15, 2200}},
    {"Saturday's evening", weekend, {13, 2000}, false, 15, {13, 1000}, {15, 2200}},
    {"Sunday at noon", weekend, {14, 1200}, true, 15, {13, 1000}, {15, 2200}},
    {"Monday at noon", weekend, {15, 1200}, true, 15, {13, 1000}, {15, 2200}},
    {"Tuesday at noon", weekend, {16, 1200}, true, 16, {16, 700}, {16, 2200}},
    {"Friday's evening, for Monday", evenings, {12, 2000}, true, 15, {12, 1900}, {15, 1830}},
    {"Saturday behind that evening", evenings, {13, 1200}, true, 15, {12, 1900}, {15, 1830}},
    {"Sunday behind that evening", evenings, {14, 1200}, true, 15, {12, 1900}, {15, 1830}},
    {"Monday's pause before its own evening", evenings, {15, 1845}, false, 15, {12, 1900}, {15, 1830}},
    {"Monday's evening, for Tuesday", evenings, {15, 2000}, true, 16, {15, 1900}, {16, 1830}},
    {"a Monday that opens later than its weekend", later, {15, 1200}, true, 15, {13, 1000}, {15, 2200}},
    {"the Friday before the hours change", from_a_date, {12, 1200}, true, 12, {12, 900}, {12, 1700}},
    {"the weekend before the date of the change", from_a_date, {13, 1200}, true, 15, {13, 1000}, {15, 2200}},
    // These gave the same before.
    {"one piece, Friday", one_piece, {12, 1200}, true, 12, {11, 1600}, {12, 1600}},
    {"one piece, Monday", one_piece, {15, 1200}, true, 15, {12, 1600}, {15, 1600}},
    {"a night without a day of its own, Friday", plain_night, {12, 1200}, true, 12, {11, 1900}, {12, 1500}},
    {"a night without a day of its own, Monday", plain_night, {15, 1200}, true, 15, {12, 1900}, {15, 1500}},
};

bool check(const Row& row) {
    const auto time = stamp(row.at);
    const auto calendar = native_calendar::parse_session(row.hours, zone);
    const auto day = native_calendar::parse_timeframe("1D");
    const auto bar = calendar && day ? native_calendar::interval_containing(*calendar, *day, time) : std::nullopt;
    if (!bar) {
        std::cerr << "NOT COMPARED " << row.name << ": the calendar found no day\n";
        return false;
    }
    bool ok = true;
    const auto same = [&](const char* what, const std::string& got, const std::string& want) {
        if (got == want) return;
        std::cerr << "FAIL " << row.name << ", " << what << ": expected " << want << ", got " << got << '\n';
        ok = false;
    };
    const auto opens = when(stamp(row.opens)), closes = when(stamp(row.closes));
    const auto yes = [](bool answer) { return std::string(answer ? "yes" : "no"); };
    const auto ordinal = native_calendar::session_day_ordinal(*calendar, time).value_or(-1);
    same("trades", yes(native_calendar::in_session(*calendar, time)), yes(row.trades));
    same("trading date", std::to_string(ordinal - before_january), std::to_string(row.date));
    same("opening", when(bar->open_ms), opens);
    same("close", when(bar->last_traded_close_ms), closes);
    // The same questions, as a script asks them.
    same("trades, script", yes(session_trades_at(row.hours, zone, time)), yes(row.trades));
    same("opening, script", when(session_period_open_ms(time, zone, row.hours, CalendarPeriod::DAY)), opens);
    same("close, script", when(session_period_last_traded_close_ms(time, zone, row.hours, CalendarPeriod::DAY)),
         closes);
    return ok;
}

// Four weeks of the first hours in bars of one hour, whose price is their number, and the exchange's own daily bars.
struct Period {
    std::size_t first, last;  // of the hours
};
struct Market {
    std::vector<Bar> hours, on_file;
    std::vector<Period> days, weeks;

    Market() {
        for (int date = 8; date <= 33; ++date) {
            if (weekday(date) > 4) continue;
            const auto first = hours.size();
            if (weekday(date) == 0)
                for (const int ahead : {2, 1}) trade(date - ahead, 1000, 1700);
            trade(date, 700, 2100);
            const auto last = hours.size() - 1;
            days.push_back({first, last});
            if (weekday(date) == 0) weeks.push_back({first, last});
            else weeks.back().last = last;
            const double open = hours[first].open, close = hours[last].close;
            on_file.push_back({open, close, open, close, 1'000'000, hours[first].timestamp});
        }
    }
    void trade(int date, int from, int through) {
        for (int clock = from; clock <= through; clock += 100) {
            const auto price = static_cast<double>(hours.size() + 1);
            hours.push_back({price, price, price, price, 1, stamp({date, clock})});
        }
    }
};

class Script final : public source::PineStrategyHost {
public:
    struct Read {
        Bar bar;
        double day, week;  // the closes that the requests show
    };
    std::vector<Read> reads;
    std::vector<Bar> days;  // the bars of "D", each once it is over

    explicit Script(bool asks) : asks_(asks) {
        set_syminfo_type("futures");
        set_syminfo_timezone(zone);
        set_syminfo_session(weekend);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!asks_) return;
        register_security_eval(0, "D", input_tf_, false, false);
        register_security_eval(1, "W", input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        if (id == 0) days.push_back(bar);
        (id == 0 ? day_ : week_) = bar.close;
    }
    void on_source_bar(const Bar& bar) override { reads.push_back({bar, day_, week_}); }

    const bool asks_;
    double day_ = 0, week_ = 0;
};

bool compared(const Script& script, bool taken, const std::string& name, std::size_t bars) {
    if (taken && script.last_error().empty() && script.reads.size() == bars) return true;
    std::cerr << "FAIL " << name << ": expected " << bars << " chart bars without an error, got "
              << script.reads.size() << " and '" << script.last_error() << "'\n";
    return false;
}

// Made from the chart, a day has the rows of all its dates, and the hours name each date of a weekend.
bool whole_days(const Market& market, Script& script) {
    bool ok = script.days.size() == market.days.size();
    if (!ok)
        std::cerr << "FAIL days made from the chart: expected " << market.days.size() << ", got " << script.days.size()
                  << '\n';
    for (std::size_t i = 0; ok && i < script.days.size(); ++i) {
        const auto text = [&](const Bar& bar) {
            const auto number = [](double value) { return std::to_string(static_cast<int>(value)); };
            return when(bar.timestamp) + ", open " + number(bar.open) + ", high " + number(bar.high) + ", low "
                + number(bar.low) + ", close " + number(bar.close) + ", volume " + number(bar.volume);
        };
        const Bar &first = market.hours[market.days[i].first], &last = market.hours[market.days[i].last];
        const auto want = text({first.open, last.close, first.open, last.close, last.close - first.open + 1,
                                first.timestamp});
        const auto got = text(script.days[i]);
        if (got == want) continue;
        std::cerr << "FAIL day " << i + 1 << " made from the chart: expected " << want << ", got " << got << '\n';
        ok = false;
    }
    const std::string warnings =
        strategy_get_run_warnings(static_cast<pf_strategy_t>(static_cast<BacktestEngine*>(&script)));
    if (warnings.find("bars_on_unnamed_day") == std::string::npos) return ok;
    std::cerr << "FAIL the run takes a date of the weekend for one that the hours don't name: " << warnings << '\n';
    return false;
}

// `D` and `W` without lookahead on the chart of hours.
bool requested(const Market& market, bool on_file) {
    Script script(true);
    const bool taken = !on_file || script.set_native_security_feed("D", market.on_file.data(),
                                                                   static_cast<int>(market.on_file.size()));
    if (taken) script.run(market.hours.data(), static_cast<int>(market.hours.size()), "60", "60");
    const std::string name = on_file ? "requests beside the exchange's daily bars" : "requests made from the chart";
    if (!compared(script, taken, name, market.hours.size())) return false;

    bool ok = true;
    const auto shows = [&](const char* asked, const std::vector<Period>& periods, double Script::Read::*shown) {
        std::string words;
        std::size_t ended = 0, wrong = 0;
        double want = 0;
        for (std::size_t bar = 0; bar < market.hours.size(); ++bar) {
            if (ended < periods.size() && periods[ended].last == bar) want = market.hours[periods[ended++].last].close;
            const double got = script.reads[bar].*shown;
            if (got == want) continue;
            if (++wrong <= 4)
                words += "\n    " + when(market.hours[bar].timestamp) + ", bar " + std::to_string(bar + 1)
                    + ": expected the close of bar " + std::to_string(static_cast<int>(want)) + ", got that of bar "
                    + std::to_string(static_cast<int>(got));
        }
        if (!wrong) return;
        std::cerr << "FAIL " << name << ", " << asked << ": " << wrong << " of " << market.hours.size() << " bars"
                  << words << '\n';
        ok = false;
    };
    shows("D", market.days, &Script::Read::day);
    shows("W", market.weeks, &Script::Read::week);
    return (on_file || whole_days(market, script)) && ok;
}

// A chart of days or weeks that the run joins from the hours.
bool joined(const Market& market, const char* chart, const std::vector<Period>& periods) {
    Script script(false);
    script.run(market.hours.data(), static_cast<int>(market.hours.size()), "60", chart);
    const auto name = std::string("a chart of ") + chart + " joined from hours";
    if (!compared(script, true, name, periods.size())) return false;
    for (std::size_t i = 0; i < periods.size(); ++i) {
        const auto [first, last] = periods[i];
        const auto& bar = script.reads[i].bar;
        const auto& opens = market.hours[first];
        const auto text = [&](Stamp time, double close, double volume) {
            return "bar " + std::to_string(i + 1) + " from " + when(time) + " to the close of bar "
                + std::to_string(static_cast<int>(close)) + " over " + std::to_string(static_cast<int>(volume))
                + " hours";
        };
        const auto want = text(opens.timestamp, market.hours[last].close, static_cast<double>(last - first + 1));
        const auto got = text(bar.timestamp, bar.close, bar.volume);
        if (got == want) continue;
        std::cerr << "FAIL " << name << ": expected " << want << ", got " << got << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) ok = check(row) && ok;
    const Market market;
    for (const bool on_file : {false, true}) ok = requested(market, on_file) && ok;
    ok = joined(market, "1D", market.days) && ok;
    ok = joined(market, "1W", market.weeks) && ok;
    return ok ? 0 : 1;
}
