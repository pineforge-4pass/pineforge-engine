#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/selected_window.h>
#include <pineforge/selected_window_plan.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A chart of several days, of weeks or of months that a run puts together from daily bars holds
// the bars of its own dates, also where their stamps carry only a date. That is midnight at the
// exchange, or midnight in UTC, which is still the evening before in New York. So the chart's
// bars, the requests of its script and its trades are the same as on daily bars stamped at the
// opening of their day: over history, live and over a chosen range. The plan of that range counts
// the bars as the run over it does. A stamp a while behind the opening of its day opens the same
// weeks and months, also on a listed day off that trades. Hours with a night in front of the day "put
// the night of a Monday on Friday's evening. If the market trades it on Sunday's evening instead", the
// list of all trading days says so, and Monday's bar opens there (docs/pages/timeframes.md): it is in
// Monday's week and month, whatever its stamp. A Tuesday on the list can hold the trading of a Monday
// off, and its bar opens on Sunday's evening then. A C host names the days of this list one by one
// (docs/pages/live-surface.md), and the run is the same. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2028, month, day); }

// The 3rd of January and the 3rd of July are Mondays. Two weeks count from the year's first Monday, so
// one such period begins on each of them. This Monday lies two weeks ahead of the first of the two.
constexpr Stamp monday = on(1, 3) - 14;
// The first four are periods of the calendar. The other two count the days that trade.
constexpr const char* charts[]{"1W", "2W", "1M", "3M", "2D", "3D"};
constexpr std::size_t calendar_charts = 4;

// The first date of the period that holds `date`, and that of the next one.
std::array<Stamp, 2> period(std::size_t chart, Stamp date) {
    if (chart < 2) {
        const Stamp length = chart == 0 ? 7 : 14, first = date - (date - monday) % length;
        return {first, first + length};
    }
    const int month = static_cast<int>(native_calendar::native_civil_date(date).month);
    if (chart == 2) return {on(month, 1), on(month + 1, 1)};
    const int first = month - (month - 1) % 3;
    return {on(first, 1), on(first + 3, 1)};
}

// The daily bars of a market in New York, from a date to the end of its quarter.
struct Market {
    const char* name;
    const char* hours;         // none where nobody has told them: such a market never closes
    int opens;                 // in minutes from midnight of the trading date
    bool weekends;             // whether Saturdays and Sundays have bars
    Stamp from;
    std::array<Stamp, 2> off;  // the days off that the run lists
    bool off_trades = false;   // whether these have bars all the same
    int closes = 0;            // of a market whose trading days are all listed for the run, else none
    Stamp last = on(9, 30), middle = on(8, 9);  // the last date, and the one with which a live run and a range begin
    Stamp held = 0;            // a Monday off that isn't on that list. The Tuesday behind it holds its trading
};
constexpr Market markets[]{
    {"a day market", "0930-1600", 570, false, on(7, 3), {}},
    {"a day market with a Friday and a Monday off", "0930-1600", 570, false, on(7, 3), {on(8, 25), on(9, 4)}},
    // A Tuesday begins August, and a Monday a week and two weeks.
    {"a day market that trades on two days off", "0930-1600", 570, false, on(7, 3), {on(8, 1), on(8, 14)}, true},
    {"a market that opens on the evening before", "1800-1700:23456", -360, false, on(7, 3), {}},
    {"hours not told, no bars on weekends", nullptr, 0, false, on(7, 3), {}},
    {"hours not told, bars on every day", nullptr, 0, true, on(7, 1), {}},
    // Midnight UTC is 19:00 in New York in winter and 20:00 from the 12th of March on. So in one part of
    // this quarter the first of the two opens then, and in the other part the second one does.
    {"a market whose Monday opens on Sunday at 19:00", "1900-0745,0830-1320:23456", -300, false, on(1, 3), {},
     false, 800, on(3, 31), on(2, 9), on(2, 14)},
    {"a market whose Monday opens on Sunday at 20:00", "2000-0745,0830-1320:23456", -240, false, on(1, 3), {},
     false, 800, on(3, 31), on(2, 9), on(3, 13)},
};

constexpr bool weekday(Stamp date) { return (date - monday) % 7 < 5; }

// Whether the market can trade on that date, as far as the run knows.
bool trades(const Market& market, Stamp date) {
    return !market.hours || (weekday(date) && date != market.held
                             && (market.off_trades || (date != market.off[0] && date != market.off[1])));
}

int number(Stamp off) {
    const auto date = native_calendar::native_civil_date(off);
    return static_cast<int>(date.year * 10000 + date.month * 100 + date.day);
}

enum Stamped { AtTheOpening, AtMidnight, AtMidnightUtc, HalfAnHourLate };
constexpr const char* stamp_names[]{"stamped at the opening", "stamped at midnight", "stamped at midnight UTC",
                                    "stamped half an hour behind the opening"};
enum Way { History, Live, Range };
constexpr const char* way_names[]{"over history", "live", "over a range"};

// New York is five hours behind UTC, and four hours from the 12th of March to the 4th of November.
constexpr Stamp local(Stamp date, int minutes) {
    const bool summer = on(3, 12) <= date && date < on(11, 5);
    return (date * 1440 + (summer ? 240 : 300) + minutes) * minute;
}

// Where the bar of a date opens.
Stamp opening(const Market& market, Stamp date) {
    return local(market.held && date == market.held + 1 ? market.held : date, market.opens);
}

Stamp stamp(const Market& market, Stamped stamped, Stamp date) {
    if (stamped == AtMidnightUtc) return date * 1440 * minute;
    if (stamped == AtMidnight) return local(date, 0);
    return opening(market, date) + (stamped == HalfAnHourLate ? 30 * minute : 0);
}

std::vector<Stamp> dates_of(const Market& market) {
    std::vector<Stamp> dates;
    for (auto date = market.from; date <= market.last; ++date)
        if ((market.weekends || weekday(date)) && trades(market, date)) dates.push_back(date);
    return dates;
}

// The list of all trading days, from the week before the first bar to two weeks behind the last one.
std::vector<SessionDates::value_type> list_of(const Market& market) {
    std::vector<SessionDates::value_type> days;
    for (auto date = market.from - 7; market.closes && date <= market.last + 14; ++date)
        if (weekday(date) && date != market.held)
            days.emplace_back(opening(market, date), local(date, market.closes));
    return days;
}

// Row n from 1 on opens and closes at n, so a chart bar tells which rows it holds.
std::vector<Bar> rows_of(const Market& market, Stamped stamped) {
    std::vector<Bar> rows;
    for (const auto date : dates_of(market)) {
        const double price = static_cast<double>(rows.size() + 1);
        rows.push_back({price, price + 0.5, price - 0.5, price, 1, stamp(market, stamped, date)});
    }
    return rows;
}

// What a chart bar of the script reads: its own values, then the time and the close of each request.
// Every timeframe is requested without lookahead and with it, before the run and again during it.
constexpr const char* values[]{"time", "time_close", "open", "high", "low", "close", "volume"};
constexpr const char* requested[]{"W", "M", "3M"};
constexpr std::size_t own_values = 7, requests = 6;
using Reads = std::array<double, own_values + 4 * requests>;
constexpr bool ahead(std::size_t request) { return request % 2 != 0; }

std::string value_name(std::size_t at) {
    if (at < own_values) return values[at];
    at -= own_values;
    const auto request = at / 2 % requests;
    return std::string("the ") + (at % 2 ? "close" : "time") + " of the request \"" + requested[request / 2] + '"'
        + (ahead(request) ? ", lookahead" : "") + (at / 2 < requests ? "" : ", made during the run");
}

class Script final : public source::PineStrategyHost {
public:
    std::vector<Reads> reads;
    bool told = true;  // whether the run has taken the list

    Script(const Market& market, bool one_by_one) {
        set_syminfo_timezone("America/New_York");
        if (market.hours) set_syminfo_session(market.hours);
        for (const Stamp off : market.off)
            if (off) add_session_holiday(number(off));
        const auto days = list_of(market);
        if (one_by_one && !days.empty()) {
            set_syminfo_metadata("symbol_calendar_days", static_cast<double>(days.size()));
            for (std::size_t i = 0; i < days.size(); ++i) {
                const auto day = std::to_string(i);
                set_syminfo_metadata("symbol_calendar_open:" + day, static_cast<double>(days[i].first));
                set_syminfo_metadata("symbol_calendar_close:" + day, static_cast<double>(days[i].second));
            }
        } else if (!days.empty()) {
            told = set_symbol_calendar(days);
        }
        runtime_contexts().enable_history();  // for the requests made during the run
    }

    // The two times, the two prices and the quantity of each trade.
    std::vector<std::array<double, 5>> trades() const {
        std::vector<std::array<double, 5>> list;
        for (int i = 0; i < trade_count(); ++i) {
            const auto trade = get_trade(i);
            list.push_back({static_cast<double>(trade.entry_time), static_cast<double>(trade.exit_time),
                            trade.entry_price, trade.exit_price, trade.qty});
        }
        return list;
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests; ++i)
            register_security_eval(static_cast<int>(i), requested[i / 2], input_tf_, ahead(i), false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        show(static_cast<std::size_t>(id), bar, complete);
    }
    void on_source_bar(const Bar& bar) override {
        if (during_.empty()) {
            during_.reserve(requests);
            for (std::size_t i = 0; i < requests; ++i)
                during_.push_back(make_runtime_security_cursor(requested[i / 2], ahead(i), false, false));
        }
        // As in a compiled script, its own requests take the rows that the run keeps for them, up
        // to the end of the chart bar. The run has read these rows by their dates.
        for (const auto end = runtime_security_frontier(); fed_ < end; ++fed_) {
            const auto row = runtime_contexts().row(fed_).value();
            for (std::size_t i = 0; i < requests; ++i)
                during_[i].feed({row, fed_, fed_ + 1},
                                [&](const Bar& value, bool complete) { show(requests + i, value, complete); }, [] {});
        }
        const std::array<double, own_values> own{static_cast<double>(bar.timestamp),
            static_cast<double>(time_close()), bar.open, bar.high, bar.low, bar.close, bar.volume};
        std::copy(own.begin(), own.end(), now_.begin());
        reads.push_back(now_);
        // In and out on every bar.
        if (live_position_size() > 0) strategy_close("A");
        else strategy_entry("A", true);
    }
    void show(std::size_t at, const Bar& bar, bool complete) {
        if (!complete && !ahead(at % requests)) return;
        now_[own_values + 2 * at] = static_cast<double>(bar.timestamp);
        now_[own_values + 2 * at + 1] = bar.close;
    }

    std::uint64_t fed_ = 0;
    std::vector<source::PineRuntimeSecurityCursor> during_;
    Reads now_{};
};

struct Played {
    std::string name;
    std::vector<Reads> reads;
    std::vector<std::array<double, 5>> trades;
    std::string error;  // why the run can't be compared
};

// The range goes from midnight of the middle date to the end of the file, with up to two chart
// bars before it. Its caller hands the rows over that the plan keeps, and the run has to count
// what the plan says. Bars that count the days that trade are played without a plan. The run is told the
// list of all trading days whole, as by a C++ host, or its days `one_by_one`, as by a C host.
Played play(const Market& market, Stamped stamped, std::size_t chart, Way way, bool one_by_one = false) {
    auto rows = rows_of(market, stamped);
    Played played{std::string(market.name) + ", daily bars " + stamp_names[stamped] + ", a chart of "
                  + charts[chart] + ", " + way_names[way] + (one_by_one ? ", its days told one by one" : ""),
                  {}, {}, {}};
    const pf_selected_window_config_v1 range{sizeof range, 1, local(market.middle, 0), local(market.last + 1, 0)};
    SelectedPrimaryPlan plan;
    const bool planned = way == Range && chart < calendar_charts;
    if (planned) {
        SymInfo symbol;
        symbol.timezone = "America/New_York";
        symbol.session = market.hours ? market.hours : "24x7";
        for (const Stamp off : market.off)
            if (off) symbol.session_holidays.push_back(number(off));
        const SessionDates listed = list_of(market);
        const SelectedPlanRequest request{range.start_ms, range.end_ms, rows.front().timestamp, 2, "1D",
                                          charts[chart], "", symbol.timezone, symbol.session, true, true};
        plan = plan_selected_primary_with_days(rows.data(), rows.size(), request, {symbol, listed, {}});
        if (plan.status != SelectedPlanStatus::Ok) {
            played.error = "the plan refuses the rows, option '" + plan.option + "'";
            return played;
        }
        rows.erase(rows.begin(), rows.begin() + static_cast<std::ptrdiff_t>(plan.trim_index));
        if (plan.fed_first_data_ms != rows.front().timestamp) played.error = "the plan names another first row";
    }

    Script script(market, one_by_one);
    const auto handle = static_cast<pf_strategy_t>(&script);
    bool ok = script.told;
    if (way == Live) {
        // It begins inside a week, two weeks, a month and a quarter.
        const auto dates = dates_of(market);
        const auto known = static_cast<std::size_t>(std::lower_bound(dates.begin(), dates.end(), market.middle)
                                                    - dates.begin());
        ok = ok && script.stream_begin(rows.data(), static_cast<int>(known), "1D", charts[chart]);
        for (auto row = known; ok && row < rows.size(); ++row) ok = script.stream_push_bar(rows[row]);
        ok = ok && script.stream_end(false);
    } else {
        if (way == Range) ok = strategy_set_selected_window_v1(handle, &range) == 0 && ok;
        if (ok) script.run(rows.data(), static_cast<int>(rows.size()), "1D", charts[chart]);
    }
    if (!ok || script.last_run_status() != 0 || !script.last_error().empty())
        played.error = "stopped behind " + std::to_string(script.reads.size()) + " chart bars, '"
            + script.last_error() + "'";
    played.reads = script.reads;
    played.trades = script.trades();
    if (!planned || !played.error.empty()) return played;

    pf_selected_window_counts_v1 counts{};
    counts.struct_size = sizeof counts;
    counts.version = 1;
    if (strategy_selected_window_counts_v1(handle, &counts) != 0) {
        played.error = "the run gives no counts";
    } else if (counts.fed_input_bars != plan.fed_input_bars || counts.preroll_input_bars != plan.preroll_input_bars
               || counts.window_input_bars != plan.window_input_bars
               || counts.preroll_script_bars != plan.used_script_bars
               || counts.window_script_bars != plan.window_script_bars) {
        played.error = "the run counts " + std::to_string(counts.preroll_input_bars) + " and "
            + std::to_string(counts.window_input_bars) + " rows and " + std::to_string(counts.preroll_script_bars)
            + " and " + std::to_string(counts.window_script_bars) + " chart bars before and in the range, its plan "
            + std::to_string(plan.preroll_input_bars) + " and " + std::to_string(plan.window_input_bars) + " and "
            + std::to_string(plan.used_script_bars) + " and " + std::to_string(plan.window_script_bars);
    }
    return played;
}

bool compared(const Played& played) {
    if (played.error.empty()) return true;
    std::cerr << "NOT COMPARED " << played.name << ": " << played.error << '\n';
    return false;
}

// A chart bar shows the opening of the first date in it that can trade. The last one is calculated
// only when it is over: no later date in it can trade. A request without lookahead shows the newest of
// its weeks, months or quarters that is over with the chart bar, and none "that began before your data"
// (docs/pages/upgrading-2.0.md). The data begin where the first chart bar opens.
bool holds_its_dates(const Market& market, std::size_t chart, const Played& played) {
    const auto dates = dates_of(market);
    const auto over = [&](std::size_t unit, std::size_t row) {
        auto later = row + 1 < dates.size() ? dates[row + 1] : dates[row] + 1;
        while (!trades(market, later)) ++later;
        return later >= period(unit, dates[row])[1];
    };
    // The first date that can trade in the period of a row.
    const auto begins = [&](std::size_t unit, std::size_t row) {
        auto date = period(unit, dates[row])[0];
        while (!trades(market, date)) ++date;
        return date;
    };
    std::vector<std::array<double, 3>> want;  // the time and the numbers of the first and the last row
    std::size_t first = 0;
    for (std::size_t row = 0; row < dates.size(); ++row) {
        if (!over(chart, row)) continue;
        want.push_back({static_cast<double>(opening(market, begins(chart, row))), static_cast<double>(first + 1),
                        static_cast<double>(row + 1)});
        first = row + 1;
    }
    bool ok = played.reads.size() == want.size();
    if (!ok) std::cerr << "FAIL " << played.name << ": expected " << want.size() << " chart bars, got "
                       << played.reads.size() << '\n';
    for (std::size_t bar = 0; bar < std::min(want.size(), played.reads.size()); ++bar) {
        const auto& got = played.reads[bar];
        if (got[0] == want[bar][0] && got[2] == want[bar][1] && got[5] == want[bar][2]) continue;
        std::cerr << "FAIL " << played.name << ", chart bar " << bar + 1 << ": expected the rows " << want[bar][1]
                  << " to " << want[bar][2] << " and the time " << static_cast<Stamp>(want[bar][0]) << ", got "
                  << got[2] << " to " << got[5] << " and " << static_cast<Stamp>(got[0]) << '\n';
        ok = false;
        break;
    }
    constexpr std::size_t units[]{0, 2, 3};  // of the requested timeframes, among the charts
    const auto data_from = period(chart, dates.front())[0];
    for (std::size_t request = 0; request < 2 * requests; ++request) {
        if (ahead(request)) continue;
        const auto unit = units[request % requests / 2];
        for (std::size_t bar = 0; bar < std::min(want.size(), played.reads.size()); ++bar) {
            auto last = static_cast<std::size_t>(want[bar][2]);  // the number of the last row in the period, or 0
            while (last && !(over(unit, last - 1) && begins(unit, last - 1) >= data_from)) --last;
            const auto at = own_values + 2 * request + 1;
            if (played.reads[bar][at] == static_cast<double>(last)) continue;
            std::cerr << "FAIL " << played.name << ", chart bar " << bar + 1 << ": " << value_name(at)
                      << ", expected the row " << last << ", got " << played.reads[bar][at] << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}

// `played` against the same run over rows stamped at the opening.
bool same(const Played& played, const Played& opening) {
    bool ok = played.reads.size() == opening.reads.size();
    if (!ok) std::cerr << "FAIL " << played.name << ": expected " << opening.reads.size() << " chart bars, got "
                       << played.reads.size() << '\n';
    const auto bars = std::min(played.reads.size(), opening.reads.size());
    for (std::size_t bar = 0; bar < bars; ++bar) {
        const auto [got, want] = std::mismatch(played.reads[bar].begin(), played.reads[bar].end(),
                                               opening.reads[bar].begin());
        if (got == played.reads[bar].end()) continue;
        std::cerr << "FAIL " << played.name << ", chart bar " << bar + 1 << ": "
                  << value_name(static_cast<std::size_t>(got - played.reads[bar].begin())) << ", expected "
                  << std::to_string(*want) << ", got " << std::to_string(*got) << '\n';
        ok = false;
        break;
    }
    if (played.trades == opening.trades) return ok;
    std::cerr << "FAIL " << played.name << ": the " << played.trades.size() << " trades are not the "
              << opening.trades.size() << " of the bars stamped at the opening\n";
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (std::size_t chart = 0; chart < std::size(charts); ++chart)
            for (const Way way : {History, Live, Range}) {
                // A live run wants a bar of every day on which its market can trade.
                if (way == Live && !market.hours && !market.weekends) continue;
                const auto opening = play(market, AtTheOpening, chart, way);
                if (!compared(opening)) {
                    ok = false;
                    continue;
                }
                if (way == History && chart < calendar_charts) {
                    ok &= holds_its_dates(market, chart, opening);
                    const auto late = play(market, HalfAnHourLate, chart, way);
                    ok &= compared(late) && holds_its_dates(market, chart, late);
                }
                for (const Stamped stamped : {AtMidnight, AtMidnightUtc}) {
                    if (stamped == AtMidnight && market.opens == 0) continue;  // it is the opening
                    for (const bool one_by_one : {false, true}) {
                        if (one_by_one && !market.closes) continue;  // it has no list
                        const auto played = play(market, stamped, chart, way, one_by_one);
                        ok &= compared(played) && same(played, opening);
                    }
                }
            }
    return ok ? 0 : 1;
}
