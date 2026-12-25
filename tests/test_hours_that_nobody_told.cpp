#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Of the hours `24x7` docs/pages/mtf.md says: "If you never give the chart's hours, the run takes these
// (`symbol_facts_by_default`). Each day of the chart then goes on to midnight in the run's time zone, UTC if you never
// gave one, and shows the other symbol up to there, hours behind the close of your market. On a chart of single days
// the run warns once (`other_symbol_beside_daily_bars`) where the files show both: your market is shut at night and at
// weekends, and the other symbol trades through that midnight." Where it warns, every chart bar shows a price from
// behind the close, and with the hours told none does. Everywhere else it is silent: its words would be wrong there, or
// the files don't show it. All dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// The chart's market trades on weekdays from 09:30 to 16:00, five hours behind UTC. All times here are in UTC, in
// minutes from midnight. Day 0 is Monday, 1 January 2029.
constexpr const char *zone = "Etc/GMT+5", *market_hours = "0930-1600";
constexpr int opens = 870, closes = 1260, whole_day = 1440;
constexpr Stamp first_date = native_calendar::native_civil_days(2029, 1, 1);
constexpr Stamp at(int day, int minutes) { return ((first_date + day) * whole_day + minutes) * 60'000; }
constexpr bool weekend(int day) { return (day % 7 + 7) % 7 > 4; }
constexpr int day_of(std::size_t bar) { return static_cast<int>(bar / 5 * 7 + bar % 5); }  // of weekdays alone

enum class Told { nothing, zone, hours, round_the_clock, day_off, all_days };
enum class Way { written, ahead, array, made, unread };  // how the script reads the other symbol
enum class Market { never_closes, open_all_week, one_hour_shut, like_chart };

struct Row {
    // The chart's file.
    int weeks = 6;
    int stamp = opens;           // of a day
    int length = 0;              // of its rows, or 0 for days
    int until = closes;          // where these rows stop on a day
    double gap = 2;              // between a close and the next opening, beside a day's range of 8
    bool flat = false;           // the days have no range
    bool first_weekend = false;  // it is on file
    bool wednesdays = true;
    bool own_weeks = false;      // the exchange's weeks beside it show that each day ends at its stamp
    std::string chart = "1D";
    Told told = Told::nothing;
    // The other symbol's file, and the script.
    std::string timeframe = "60";
    Market market = Market::never_closes;
    bool its_hours_told = false;
    Way way = Way::written;
    bool fills_at_the_close = false;
    bool second_run = false;  // of the same script, behind one that warns
};

const std::string other = "TEST:OTHER";

struct Script final : source::PineStrategyHost {
    const Row& row;
    double price = 0;
    std::vector<double> shown;  // of the other symbol, by chart bar

    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [](const Bar&, bool) {}, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    explicit Script(const Row& played) : row(played) {
        source::PineStrategyConfig config;
        config.process_orders_on_close = row.fills_at_the_close;
        configure_pine_strategy(config);
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (row.way == Way::array) register_security_lower_tf_eval(1, other, row.timeframe, input_tf_);
        if (row.way == Way::written || row.way == Way::ahead)
            register_security_eval(1, other, row.timeframe, input_tf_, row.way == Way::ahead, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) price = bar.close;
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar&) override {
        if (row.way == Way::made) {
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({1, row.timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(other, row.timeframe, false, false, false));
            });
            service.advance(handle, runtime_security_frontier());
        }
        shown.push_back(price);
    }
};

int count(const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); }

std::vector<Bar> chart_of(const Row& row) {
    std::vector<Bar> bars;
    double price = 1000;
    for (int day = 0; day < 7 * row.weeks; ++day) {
        if ((weekend(day) && !(row.first_weekend && day < 7)) || (day % 7 == 2 && !row.wednesdays)) continue;
        price += row.gap;
        const double reach = row.flat ? 0 : 4;
        if (row.length == 0)
            bars.push_back({price, price + reach, price - reach, price, 1, at(day, row.stamp)});
        else
            for (int from = opens; from < row.until; from += row.length)
                bars.push_back({price, price, price, price, 1, at(day, from)});
    }
    return bars;
}

// Each week has the stamp of the last close in front of it, a Friday's. By its prices it begins with the Monday, so the
// Friday ends at that stamp.
std::vector<Bar> weeks_of(const std::vector<Bar>& days) {
    std::vector<Bar> bars;
    for (std::size_t first = 0; first + 4 < days.size(); first += 5) {
        const Bar &monday = days[first], &friday = days[first + 4];
        bars.push_back({monday.open, friday.high, monday.low, friday.close, 5, at(day_of(first) - 3, closes)});
    }
    return bars;
}

// The other symbol's bars have their numbers for prices, and each ends its length behind its stamp, as in a file that
// gives no closes.
struct File {
    std::vector<Bar> bars;
    std::vector<Stamp> ends;
};
File file_of(const Row& row) {
    const int length = row.timeframe == "1D" ? whole_day : std::stoi(row.timeframe);
    const bool within_hours = row.market == Market::like_chart && length < whole_day;
    const auto trades = [&](int day, int from) {
        if (row.market == Market::never_closes) return true;
        if (row.market == Market::one_hour_shut && from >= 1320) return from >= 1380 && !weekend(day + 1);
        return !weekend(day) && (!within_hours || (opens <= from && from < closes));
    };
    File file;
    for (int day = -14; day < 7 * row.weeks + 7; ++day)
        for (int from = within_hours ? opens % length : 0; from < whole_day; from += length) {
            if (!trades(day, from)) continue;
            const auto number = static_cast<double>(file.bars.size() + 1);
            file.bars.push_back({number, number, number, number, 1, at(day, from)});
            file.ends.push_back(at(day, from + length));
        }
    return file;
}

// What the run tells about hours that nobody gave. With hours it can still say that daily bars don't show a short day.
std::string told_by(Script& script) {
    std::string out;
    const auto told = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(&script)));
    for (const auto& warning : told.items) {
        if (warning.at("code").text() != "other_symbol_beside_daily_bars") continue;
        const auto& args = warning.at("args");
        const auto hint = args.at("hint").text();
        if (hint.rfind("The chart's bars don't show days on which its market closed early.", 0) == 0) continue;
        out += hint + " | " + args.at("session").text() + " | " + args.at("symbol").text();
    }
    return out;
}

std::string early_up_to_midnight(const std::string& in_zone, bool fills_there) {
    return "Nobody told the run the hours of the chart's market, so each daily bar goes on to midnight in " + in_zone
        + " and shows the other symbol up to there. If your market's day ends earlier, the script sees prices from"
          " after its close. Give the market's hours in session and its time zone in timezone."
        + (fills_there ? " An order of this script can fill in that same bar, so a trade of such a day may have used a"
                         " later price." : "")
        + " | 24x7 | TEST:OTHER";
}

enum class Early { on_each_bar, never, not_asked };  // whether the script sees a price from behind the close

bool check(const std::string& name, const Row& row, const std::string& expected, Early early) {
    const auto bars = chart_of(row);
    const auto file = file_of(row);
    const std::string input = row.length ? std::to_string(row.length) : "1D";
    Script script(row);
    bool taken = script.set_syminfo_string("tickerid", "TEST:CHART")
        && script.set_symbol_feed(other, row.timeframe, file.bars.data(), file.ends.data(), count(file.bars));
    if (row.told == Told::zone || row.told == Told::hours) script.set_syminfo_timezone(zone);
    if (row.told == Told::hours) script.set_syminfo_session(market_hours);
    if (row.told == Told::round_the_clock) script.set_syminfo_session("24x7");
    if (row.told == Told::day_off) taken = taken && script.add_session_holiday(20290601);
    if (row.told == Told::all_days) {
        SessionDates listed;
        for (int day = 0; day < 7 * row.weeks; ++day)
            if (!weekend(day)) listed.emplace_back(at(day, opens), at(day, closes));
        taken = taken && script.set_symbol_calendar(std::move(listed));
    }
    if (row.its_hours_told) {
        const bool alike = row.market == Market::like_chart;
        taken = taken && script.set_symbol_facts(other, "timezone", alike ? zone : "UTC")
            && script.set_symbol_facts(other, "session", alike ? market_hours : "24x7");
    }
    if (row.own_weeks) {
        const auto weeks = weeks_of(bars);
        taken = taken && script.set_native_security_feed("1W", weeks.data(), count(weeks));
    }
    if (row.second_run) {
        const auto first = chart_of(Row{});
        script.run(first.data(), count(first), "1D", "1D");
        taken = taken && script.last_error().empty() && !told_by(script).empty();
        script.shown.clear();
    }
    if (taken) script.run(bars.data(), count(bars), input, row.chart);
    if (!taken || !script.last_error().empty() || script.shown.empty()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected a run to its end, got " << script.shown.size()
                  << " chart bars and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const auto got = told_by(script);
    if (got != expected) {
        std::cerr << "FAIL [" << name << "]: expected " << (expected.empty() ? "nothing" : expected) << ", got "
                  << (got.empty() ? "nothing" : got) << '\n';
        ok = false;
    }
    if (early == Early::not_asked) return ok;
    std::size_t found = 0;
    for (std::size_t bar = 0; bar < script.shown.size(); ++bar) {
        const auto close = at(day_of(bar), closes);
        std::size_t over = 0;  // so many bars of the other symbol have ended by then
        while (over < file.ends.size() && file.ends[over] <= close) ++over;
        found += script.shown[bar] > static_cast<double>(over);
    }
    const auto wanted = early == Early::never ? 0 : script.shown.size();
    if (found == wanted) return ok;
    std::cerr << "FAIL [" << name << "]: expected a price from behind the close on " << wanted << " of "
              << script.shown.size() << " chart bars, got it on " << found << '\n';
    return false;
}
}  // namespace

int main() {
    struct Case {
        const char* name;
        std::function<void(Row&)> change;
        const char* in_zone;  // whose midnight the run names, or null where it has to be silent
    };
    const std::vector<Case> cases{
        // Every chart bar shows the other symbol from behind the close.
        {"days at their openings", [](Row&) {}, "UTC"},
        {"days at their dates", [](Row& row) { row.stamp = 0; }, "UTC"},
        {"days at their closes", [](Row& row) { row.stamp = closes; }, "UTC"},
        {"the zone is told", [](Row& row) { row.told = Told::zone; }, zone},
        {"days at their dates, the zone is told", [](Row& row) { row.stamp = 0; row.told = Told::zone; }, zone},
        {"five weeks", [](Row& row) { row.weeks = 5; }, "UTC"},
        {"joined from half hours", [](Row& row) { row.length = 30; }, "UTC"},
        {"one day off is told", [](Row& row) { row.told = Told::day_off; }, "UTC"},
        {"four hours of the other symbol", [](Row& row) { row.timeframe = "240"; }, "UTC"},
        {"days of the other symbol", [](Row& row) { row.timeframe = "1D"; }, "UTC"},
        {"its hours are told", [](Row& row) { row.its_hours_told = true; }, "UTC"},
        {"it is shut for an hour a day and at weekends", [](Row& row) { row.market = Market::one_hour_shut; }, "UTC"},
        {"an array", [](Row& row) { row.way = Way::array; }, "UTC"},
        {"a request made while the script runs", [](Row& row) { row.way = Way::made; }, "UTC"},
        {"orders fill at the close", [](Row& row) { row.fills_at_the_close = true; }, "UTC"},
        // The chart's file doesn't show a market that is shut at night.
        {"a weekend is on file", [](Row& row) { row.first_weekend = true; }, nullptr},
        {"each day opens at the last close", [](Row& row) { row.gap = 0; }, nullptr},
        {"the same in the second run of a script", [](Row& row) { row.gap = 0; row.second_run = true; }, nullptr},
        {"days without a range", [](Row& row) { row.flat = true; }, nullptr},
        {"one weekday in five is missing", [](Row& row) { row.wednesdays = false; }, nullptr},
        {"four weeks", [](Row& row) { row.weeks = 4; }, nullptr},
        {"joined from half hours up to 23:30", [](Row& row) { row.length = 30; row.until = 1410; }, nullptr},
        // Its bars end in time, or nobody can say that they don't.
        {"round the clock is told", [](Row& row) { row.told = Told::round_the_clock; }, nullptr},
        {"all trading days are told", [](Row& row) { row.told = Told::all_days; }, nullptr},
        {"days that end at their stamps", [](Row& row) { row.stamp = closes; row.own_weeks = true; }, nullptr},
        {"a chart of weeks", [](Row& row) { row.chart = "1W"; }, nullptr},
        {"a chart of half hours", [](Row& row) { row.length = 30; row.chart = "30"; }, nullptr},
        // The other symbol shows nothing from behind the close.
        {"it is not read", [](Row& row) { row.way = Way::unread; }, nullptr},
        {"with lookahead", [](Row& row) { row.way = Way::ahead; }, nullptr},
        {"it trades like the chart", [](Row& row) { row.market = Market::like_chart; }, nullptr},
        {"its days", [](Row& row) { row.market = Market::like_chart; row.timeframe = "1D"; }, nullptr},
        {"its days, and its hours are told", [](Row& row) {
            row.market = Market::like_chart;
            row.timeframe = "1D";
            row.its_hours_told = true;
        }, nullptr},
        // A bar of four hours can end long behind the last trade in it.
        {"its bars of four hours leave the weekends out", [](Row& row) {
            row.market = Market::open_all_week;
            row.timeframe = "240";
        }, nullptr},
    };
    bool ok = true;
    for (const auto& one : cases) {
        Row row;
        one.change(row);
        const std::string name = one.name;
        if (!one.in_zone) {
            ok &= check(name, row, "", row.own_weeks ? Early::never : Early::not_asked);
            continue;
        }
        const bool asked = row.way == Way::written;
        ok &= check(name, row, early_up_to_midnight(one.in_zone, row.fills_at_the_close),
                    asked ? Early::on_each_bar : Early::not_asked);
        row.told = Told::hours;
        ok &= check(name + ", with the hours told", row, "", asked ? Early::never : Early::not_asked);
    }
    return ok ? 0 : 1;
}
