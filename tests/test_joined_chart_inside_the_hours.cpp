#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/selected_window.h>
#include <pineforge/selected_window_plan.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <iterator>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

// A script's chart of days, weeks or months that its run joins from shorter bars holds the trading in
// the hours alone, as a requested day does (docs/pages/mtf.md). So bars before the open, behind the
// close or in a break change nothing there. A run over a file with such bars has the chart bars, the
// requests, the trades and the report of a run over the same file without them: over history, live
// behind that history, and in a range, whose plan counts as the run does. A request of the chart's
// length shows these very bars, on that chart and on one within the day. With the word "extended"
// every bar counts. Only the number of input bars always tells of the whole file. On a date with other
// hours than the usual ones the chart also holds the bars inside these, and a requested day doesn't.
// Where the hours put a night in front of the day, the chart holds every bar of the file.
//
// TradingView's charts of days, two days, weeks and months do the same for a US share that trades early
// and late: over 641 days nothing that traded outside the hours moved their highs or lows.
//
// The files are drawn: the market, the length of the bars, which of them lie beside the hours, a clock
// change in two of the three seasons, and the days off. Such a day rests, or it trades all the same and
// counts for the next one, or it has hours of its own. The dates and the prices are made up. One market
// has the hours 0930-1600 and its bars on the full hour. Its bar of 09:00 opens before the hours, so it
// stays out, although it trades in them.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
using Rows = std::vector<std::vector<double>>;

constexpr Stamp minute = 60'000;

// Dates of 2026 in days since 1970, and the place of such a day in its week: Monday is 1.
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2026, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7) + 1; }
std::int32_t named(Stamp date) {
    const auto civil = native_calendar::native_civil_date(date);
    return static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
}

// A stretch of time, in minutes from midnight of a trading date.
struct Piece {
    int from, until;
    bool on_mondays = false;  // and on no other day
};

struct Market {
    const char *name, *zone, *hours;
    std::vector<int> widths;           // of its bars, in minutes
    std::vector<Piece> usual, beside;  // its trading, and where bars can come outside the hours
    Piece own;                         // the trading of a day with hours of its own,
    const char* own_hours;             // and these hours
    int ahead_of_utc = 0;              // in minutes; with 0 it is New York, which changes its clocks
    bool from_friday = false;          // Monday's evening is the one of Friday

    Stamp instant(Stamp date, int at) const {
        const Stamp local = date * 1440 + at, day = local / 1440;
        const int behind = ahead_of_utc ? -ahead_of_utc : day >= on(3, 8) && day < on(11, 1) ? 240 : 300;
        return (local + behind) * minute;
    }
};
const std::vector<Market> markets{
    {"a share", "America/New_York", "0930-1600", {15, 30}, {{570, 960}}, {{240, 570}, {960, 1200}},
     {570, 780}, "0930-1300"},
    {"a share with a break", "Asia/Shanghai", "0930-1130,1300-1500", {15, 30}, {{570, 690}, {780, 900}},
     {{510, 570}, {690, 780}, {900, 960}}, {570, 690}, "0930-1130", 480},
    // Up to 17:00 a Sunday lies inside these hours by the clock (a_saturday).
    {"a future from evening to evening", "America/New_York", "1800-1700:23456", {15, 30}, {{-360, 1020}},
     {{-420, -360, true}, {1020, 1080}}, {-360, 780}, "1800-1300"},
    {"a future with a night", "Asia/Taipei", "1500-0500,0845-1345", {15}, {{-540, 300}, {525, 825}},
     {{300, 525}, {825, 900}}, {-540, 300}, "1500-0500", 480, true},
    {"a share on the full hour", "America/New_York", "0930-1600", {60}, {{570, 960}}, {{240, 570}, {960, 1200}},
     {570, 780}, "0930-1300"},
};

enum Kind { Usual, Trades, OwnHours, Rests };

struct File {
    std::string name, chart;
    const Market* market = nullptr;
    int width = 0;
    std::vector<std::pair<Stamp, Kind>> off;    // the listed days off
    std::vector<std::pair<Stamp, Stamp>> days;  // all trading days, where the run is given them
    std::vector<Bar> inside, all;               // without and with the bars beside the hours
    std::size_t live = 0;                       // the first bar inside the hours that comes live
    bool whole = true;                          // none is missing there
    bool little_memory = false;                 // the long lists of its runs lie in work files
    bool announced = false;                     // the feed has said that it sends prints at its closes

    std::string input() const { return std::to_string(width); }
    Kind kind(Stamp date) const {
        for (const auto& [listed, what] : off)
            if (listed == date) return what;
        return Usual;
    }
};

// The prices and the volume follow from the time, so a bar is the same in both files. One beside the
// hours stands out.
Bar bar_at(Stamp at, bool counts) {
    const Stamp n = at / (15 * minute);
    const double from = counts ? 100 : 400;
    const double open = from + static_cast<double>(n * 31 % 97) / 4, close = from + static_cast<double>(n * 17 % 89) / 4;
    const double reach = static_cast<double>(n % 7) / 4;
    return {open, std::max(open, close) + reach, std::min(open, close) - reach, close,
            counts ? static_cast<double>(1 + n % 5) : 1e6, at};
}

File draw_file(unsigned number) {
    std::mt19937 random(number);
    const auto below = [&random](int n) { return static_cast<int>(random() % static_cast<unsigned>(n)); };
    static constexpr const char* charts[]{"D", "2D", "3D", "W", "M"};
    static constexpr Stamp seasons[]{on(2, 16), on(6, 1), on(10, 12)};  // Mondays

    File file;
    const Market& market = markets[number % markets.size()];
    file.market = &market;
    file.chart = charts[number / markets.size() % std::size(charts)];
    file.width = market.widths[static_cast<std::size_t>(below(static_cast<int>(market.widths.size())))];
    file.name = "file " + std::to_string(number) + ", " + market.name + ", bars of " + file.input()
        + " minutes, chart " + file.chart;
    const int season = below(3), later = below(3);
    const Stamp first = seasons[season] + later, last = first + 51;
    const bool given = below(4) == 0;  // the list of all trading days
    for (int more = below(3); more > 0; --more) {
        const Stamp date = first + 5 + below(40);
        const int place = weekday(date);
        if (place > 5 || file.kind(date) != Usual || (market.from_friday && (place == 1 || place == 5))) continue;
        file.off.emplace_back(date, given ? below(2) ? OwnHours : Rests : static_cast<Kind>(1 + below(3)));
    }

    const int sides = 1 + below(3);  // 1: before the trading of a date or in its break, 2: behind it
    const Stamp beside_from = first + 7 * below(3);  // no such bar comes before this date
    const bool gaps = below(2) == 0;
    const int close = market.usual.back().until;
    for (Stamp date = first; date <= last + 10; ++date) {
        if (weekday(date) > 5) continue;
        const Kind what = file.kind(date);
        std::vector<Piece> trading, beside;
        if (what == OwnHours) trading = {market.own};
        else if (what != Rests) trading = market.usual;
        for (const Piece& piece : market.beside) {
            // The list says when a day opens and closes. It names no break, so all between them counts.
            if (given && !trading.empty() && piece.from >= trading.front().until && piece.until <= trading.back().from)
                continue;
            beside.push_back(piece);
        }
        const auto midnight = [&](const Piece& piece) {
            return date - (market.from_friday && piece.from < 0 && weekday(date) == 1 ? 2 : 0);
        };
        if (given && !trading.empty())  // the list goes on behind the bars
            file.days.emplace_back(market.instant(midnight(trading.front()), trading.front().from),
                                   market.instant(date, trading.back().until));
        if (date > last) continue;

        const auto add = [&](Stamp at, bool counts) {
            file.all.push_back(bar_at(at, counts));
            if (counts) file.inside.push_back(file.all.back());
        };
        for (const Piece& piece : trading) {
            const int opens = piece.from + (piece.from % file.width ? file.width - piece.from % file.width : 0);
            for (int at = opens; at < piece.until; at += file.width) {
                if (gaps && at != opens && at + file.width < piece.until && below(6) == 0) file.whole = false;
                else add(market.instant(midnight(piece), at), true);
            }
        }
        // One bar alone at the close is the print there, which belongs to its day. Once a file has traded
        // outside the hours it has none.
        if (date < beside_from) {
            if (market.usual.front().from > 0 && what == Usual && below(3) == 0) add(market.instant(date, close), true);
            continue;
        }
        for (const Piece& piece : beside) {
            const bool behind = piece.from >= (trading.empty() ? close : trading.back().until);
            if ((piece.on_mondays && weekday(date) != 1) || !(sides & (behind ? 2 : 1)) || below(3) == 0) continue;
            // Late bars alone would make a trading date of a day that rests (an_evening).
            if (behind && what == Rests && market.usual.front().from > 0) continue;
            // The last one can reach into the hours.
            const int places = (piece.until - piece.from + file.width - 1) / file.width, from = below(places);
            int until = from + 1 + below(places - from);
            // The first late bar of a file could still be a print, so another one follows it.
            if (piece.from == (trading.empty() ? close : trading.back().until) && until == 1) until = 2;
            if (until > places) continue;
            for (int i = from; i < until; ++i) add(market.instant(date, piece.from + i * file.width), false);
        }
    }
    const auto earlier = [](const Bar& a, const Bar& b) { return a.timestamp < b.timestamp; };
    std::sort(file.inside.begin(), file.inside.end(), earlier);
    std::sort(file.all.begin(), file.all.end(), earlier);
    const auto middle = std::lower_bound(file.inside.begin(), file.inside.end(),
                                         Bar{0, 0, 0, 0, 0, market.instant(first + 30, 0)}, earlier);
    file.live = static_cast<std::size_t>(middle - file.inside.begin() + below(40));
    file.little_memory = below(3) == 0;
    return file;
}

std::vector<double> numbers(const Bar& bar) {
    return {static_cast<double>(bar.timestamp), bar.open, bar.high, bar.low, bar.close, bar.volume};
}

// Trades on its chart bars, unless it is told not to, and reads what its requests show there.
class Script final : public source::PineStrategyHost {
public:
    std::vector<Bar> bars, asked;  // of the chart, and the finished ones of the first request
    Rows read;                     // on each chart bar: the bar, when it ends, and the requests

    Script(const File& file, std::vector<std::string> timeframes, bool trades = true)
        : timeframes_(std::move(timeframes)), trades_(trades), shown_(timeframes_.size()) {
        source::PineStrategyConfig config;
        config.initial_capital = 10'000;
        config.commission_value = 0.05;
        configure_pine_strategy(config);
        set_syminfo_timezone(file.market->zone);
        set_syminfo_session(file.market->hours);
        for (const auto& [date, what] : file.off) {
            (void)add_session_holiday(named(date));
            if (what == OwnHours) (void)add_session_correction(named(date), file.market->own_hours);
        }
        if (!file.days.empty()) (void)set_symbol_calendar(file.days);
        if (file.announced) set_syminfo_metadata("closing_prints", 1);
        const pf_cache_policy_entry_v1 total{PF_CACHE_KIND_TOTAL_MEMORY, 0, 1 << 20};
        const pf_cache_policy_v1 policy{sizeof policy, 1, 1, &total, {}};
        if (file.little_memory) (void)strategy_set_cache_policy_v1(static_cast<BacktestEngine*>(this), &policy);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < timeframes_.size(); ++i)
            register_security_eval(static_cast<int>(i), timeframes_[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        shown_[static_cast<std::size_t>(id)] = bar;
        if (id != 0) return;
        if (asked.empty() || asked.back().timestamp != bar.timestamp) asked.emplace_back();
        asked.back() = bar;
    }
    void on_source_bar(const Bar& bar) override {
        bars.push_back(bar);
        if (!trades_) return;
        auto row = numbers(bar);
        row.push_back(static_cast<double>(time_close()));
        for (const Bar& shown : shown_)
            for (const double value : numbers(shown)) row.push_back(value);
        read.push_back(std::move(row));
        const bool rises = bar.close > bar.open;
        const char* const side = rises ? "up" : "down";
        if (bars.size() % 3 != 0) strategy_entry(side, rises);
        const double way = rises ? 2 : -2;
        strategy_exit("out", side, bar.close + way, bar.close - way);
    }

    const std::vector<std::string> timeframes_;
    const bool trades_;
    std::vector<Bar> shown_;
};

std::vector<std::string> requests(const File& file) {
    return file.chart == "M" ? std::vector<std::string>{"M"} : std::vector<std::string>{file.chart, "M"};
}

int closed_trades = 0;

// The trades, the curve and the sums of a report.
Rows reported(const Script& run) {
    ReportC report{};
    run.fill_report(&report);
    Rows rows;
    for (int i = 0; i < report.trades_len; ++i) {
        const TradeC& trade = report.trades[i];
        rows.push_back({static_cast<double>(trade.entry_time), static_cast<double>(trade.exit_time), trade.entry_price,
                        trade.exit_price, trade.pnl, trade.qty, trade.max_runup, trade.max_drawdown,
                        static_cast<double>(trade.entry_bar_index), static_cast<double>(trade.exit_bar_index)});
    }
    for (std::int64_t i = 0; i < report.equity_curve_len; ++i) {
        const auto& point = report.equity_curve[i];
        rows.push_back({static_cast<double>(point.time_ms), point.equity, point.open_profit});
    }
    const auto& equity = report.metrics.equity;
    rows.push_back({report.net_profit, static_cast<double>(report.script_bars_processed), equity.max_equity_drawdown,
                    equity.max_equity_runup, equity.buy_hold_return, equity.sharpe_monthly, equity.sortino_monthly,
                    equity.sharpe_bar, equity.sortino_bar, equity.cagr, equity.time_in_market_pct, equity.open_pl});
    closed_trades += report.total_trades;
    BacktestEngine::free_report(&report);
    return rows;
}

int complaints = 0;
std::ostream& complain(const char* word, const std::string& name) {
    static std::ostream nowhere(nullptr);
    return (++complaints > 20 ? nowhere : std::cerr) << word << ' ' << name << ": ";
}

bool same(const std::string& name, const char* what, const Rows& with, const Rows& without,
          const char* other = "without the bars beside the hours") {
    const auto alike = [](double a, double b) { return a == b || (std::isnan(a) && std::isnan(b)); };
    const auto tell = [](std::ostream& out, const Rows& rows, std::size_t i) {
        if (i >= rows.size()) out << " nothing";
        else for (const double value : rows[i]) out << ' ' << value;
    };
    for (std::size_t i = 0; i < std::max(with.size(), without.size()); ++i) {
        if (i < with.size() && i < without.size()
            && std::equal(with[i].begin(), with[i].end(), without[i].begin(), without[i].end(), alike)) continue;
        auto& out = complain("FAIL", name) << what << ' ' << i << " is";
        tell(out, with, i);
        out << ", and " << other;
        tell(out, without, i);
        out << '\n';
        return false;
    }
    return true;
}

bool ended(const std::string& name, const Script& run, bool taken = true) {
    if (taken && run.last_run_status() == 0 && run.last_error().empty() && !run.bars.empty()) return true;
    complain("NOT COMPARED", name) << "expected chart bars and no error, got " << run.bars.size() << ", '"
                                   << run.last_error() << "'\n";
    return false;
}

// The first bar of a chart can have begun before the file. A request leaves such a one out or shows it from
// the file's first day on, so it isn't compared. How many are there, none or one?
std::size_t begun_before(const File& file, const Bar& first) {
    return first.timestamp < file.inside.front().timestamp ? 1 : 0;
}

// The first request has the length of the chart and shows each chart bar when that one ends. The last one
// isn't over.
bool shows_itself(const std::string& name, const File& file, const Script& run) {
    Rows chart, requested;
    for (std::size_t i = begun_before(file, run.bars.front()); i + 1 < run.read.size(); ++i) {
        const auto& row = run.read[i];
        chart.emplace_back(row.begin(), row.begin() + 6);
        requested.emplace_back(row.begin() + 7, row.begin() + 13);
    }
    return same(name, "chart bar", chart, requested, "a request of its length shows");
}

bool same_runs(const std::string& name, const Script& with, const Script& without) {
    return ended(name + " with bars beside the hours", with) && ended(name + " without them", without)
        && same(name, "chart bar", with.read, without.read)
        && same(name, "line of the report", reported(with), reported(without));
}

// The report tells how many input bars the caller handed over, also those that the run has left out.
bool counts_inputs(const std::string& name, const Script& run, std::size_t handed_over) {
    ReportC report{};
    run.fill_report(&report);
    const auto told = report.input_bars_processed;
    BacktestEngine::free_report(&report);
    if (told == static_cast<std::int64_t>(handed_over)) return true;
    complain("FAIL", name) << "the report tells of " << told << " input bars, and " << handed_over
                           << " were handed over\n";
    return false;
}

bool over_history(const File& file) {
    Script with(file, requests(file)), without(file, requests(file));
    with.run(file.all.data(), static_cast<int>(file.all.size()), file.input(), file.chart);
    without.run(file.inside.data(), static_cast<int>(file.inside.size()), file.input(), file.chart);
    const auto name = file.name + ", over history";
    if (!same_runs(name, with, without) || !shows_itself(name, file, with)
        || !counts_inputs(name, with, file.all.size()) || !counts_inputs(name, without, file.inside.size()))
        return false;
    if (with.broker_state_hash() == without.broker_state_hash()) return true;
    complain("FAIL", name) << "the runs have other state numbers\n";
    return false;
}

std::size_t before(const std::vector<Bar>& rows, Stamp at) {
    return static_cast<std::size_t>(std::lower_bound(rows.begin(), rows.end(), at,
        [](const Bar& bar, Stamp ms) { return bar.timestamp < ms; }) - rows.begin());
}

// Live a whole bar beside the hours is refused, and a trade there only tells the time. One stamped at the
// close itself would be the print, so these come a minute later. Behind a file of bars on the full hour only
// trades can come: with the hours from 0930 on, a live bar opens at half past. The last of them goes on
// behind the close, and so does a trade in it.
bool live(const File& file, bool by_trades) {
    const Stamp from = file.inside[file.live].timestamp, end = file.all.back().timestamp + file.width * minute;
    const bool own_bars = file.width == 60;  // which the run makes of the trades, from half past to half past
    std::uint64_t states[2]{};
    const auto play = [&](const std::vector<Bar>& rows, Script& run, std::uint64_t& state) {
        bool taken = run.stream_begin(rows.data(), static_cast<int>(before(rows, from)), file.input(), file.chart);
        std::uint64_t trades = 0;
        for (auto i = before(rows, from); taken && i < rows.size(); ++i) {
            const Bar& bar = rows[i];
            const bool counts = bar.volume < 1e6;
            if (!by_trades && !counts) continue;
            const Stamp at = bar.timestamp + (counts ? 0 : minute);
            taken = by_trades ? run.stream_push_tick({at, ++trades, bar.close, bar.volume}) : run.stream_push_bar(bar);
            // One more in the second half of an hour inside the hours, so none of these bars is empty.
            if (taken && own_bars && counts)
                taken = run.stream_push_tick({bar.timestamp + 30 * minute, ++trades, bar.close, bar.volume});
        }
        taken = taken && (!by_trades || run.stream_advance_time(end));
        state = run.broker_state_hash();
        return taken && run.stream_end(false);
    };
    const auto name = file.name + (by_trades ? ", live by trades" : ", live by bars");
    Script with(file, requests(file)), without(file, requests(file));
    const auto came = file.inside.size() - before(file.inside, from);
    if (!ended(name + " with bars beside the hours", with, play(file.all, with, states[0]))
        || !ended(name + " without them", without, play(file.inside, without, states[1]))
        || !same_runs(name, with, without) || !shows_itself(name, file, with)) return false;
    if (!own_bars && (!counts_inputs(name, with, before(file.all, from) + came)
                      || !counts_inputs(name, without, file.inside.size()))) return false;
    if (by_trades || states[0] == states[1]) return true;
    complain("FAIL", name) << "the runs have other state numbers\n";
    return false;
}

// What the caller hands over for a range from `start` to `end` with `warmup` chart bars, and what the
// run does with it.
struct Range {
    pf_selected_plan_result_v1 plan{};
    bool counted = false;  // the run has the plan's numbers
};
Range play_range(const std::string& name, const File& file, const std::vector<Bar>& rows, Stamp start, Stamp end,
                 std::uint32_t warmup, Script& run) {
    const auto input = file.input();
    std::vector<pf_bar_t> wire;
    for (const Bar& row : rows) wire.push_back({row.open, row.high, row.low, row.close, row.volume, row.timestamp});
    const pf_selected_plan_request_v1 request{sizeof request, 1, start, end, rows.front().timestamp, warmup, 1,
                                              input.c_str(), file.chart.c_str(), "UTC", file.market->zone,
                                              file.market->hours};
    std::vector<std::int32_t> holidays;
    std::vector<pf_session_correction_v1> corrections;
    std::vector<std::int64_t> listed;
    for (const auto& [date, what] : file.off) {
        holidays.push_back(named(date));
        if (what == OwnHours) corrections.push_back({named(date), file.market->own_hours});
    }
    for (const auto& [open, close] : file.days) listed.insert(listed.end(), {open, close});
    const pf_selected_plan_days_v1 days{sizeof days, 1, "", holidays.data(), holidays.size(), corrections.data(),
                                        corrections.size(), listed.data(), listed.size() / 2, nullptr, 0};
    Range range;
    auto& plan = range.plan;
    plan.struct_size = sizeof plan;
    plan.version = 1;
    const int planned = pf_plan_selected_primary_with_days_v1(&request, &days, wire.data(), wire.size(), &plan);
    const pf_selected_window_config_v1 window{sizeof window, 1, start, end};
    if (planned || plan.status || strategy_set_selected_window_v1(static_cast<BacktestEngine*>(&run), &window)) {
        complain("NOT COMPARED", name) << "expected a plan, got " << planned << '/' << plan.status << ' '
                                       << plan.option << '\n';
        return range;
    }
    run.run(rows.data() + plan.trim_index, static_cast<int>(rows.size() - plan.trim_index), input, file.chart);
    pf_selected_window_counts_v1 counts{};
    counts.struct_size = sizeof counts;
    counts.version = 1;
    const int got = strategy_selected_window_counts_v1(static_cast<BacktestEngine*>(&run), &counts);
    if (!ended(name, run, got == 0)) return range;
    // The input bars are those of the caller's file from the start of the range on, whatever the chart holds.
    const auto inputs = rows.size() - before(rows, start);
    range.counted = counts.fed_input_bars == plan.fed_input_bars && counts.preroll_input_bars == plan.preroll_input_bars
        && counts.window_input_bars == plan.window_input_bars && counts.fed_script_bars == plan.fed_script_bars
        && counts.preroll_script_bars == plan.used_script_bars && counts.window_script_bars == plan.window_script_bars
        && plan.window_input_bars == inputs;
    if (!range.counted)
        complain("FAIL", name) << "planned " << plan.preroll_input_bars << " and " << plan.window_input_bars
            << " bars of the file, " << plan.used_script_bars << " and " << plan.window_script_bars
            << " chart bars, got " << counts.preroll_input_bars << " and " << counts.window_input_bars << ", "
            << counts.preroll_script_bars << " and " << counts.window_script_bars << ". The file has " << inputs
            << " from the start of the range on\n";
    range.counted = counts_inputs(name, run, plan.fed_input_bars) && range.counted;
    return range;
}

bool in_a_range(const File& file, unsigned number) {
    // It begins inside the second quarter of the trading and ends with the last bar.
    const auto rows = file.inside.size();
    const Stamp start = file.inside[rows / 4 + number * 7 % (rows / 4)].timestamp;
    const Stamp end = file.inside.back().timestamp + file.width * minute;
    const std::uint32_t warmup = number % 2 ? 3 : 1000;
    const auto name = file.name + ", in a range with " + std::to_string(warmup) + " bars before it";
    Script with(file, requests(file)), without(file, requests(file));
    const auto a = play_range(name + ", with bars beside the hours", file, file.all, start, end, warmup, with);
    const auto b = play_range(name + ", without them", file, file.inside, start, end, warmup, without);
    if (!a.counted || !b.counted || !same_runs(name, with, without)) return false;
    // The bars of the file count as they stand there. All else is as without the ones beside the hours.
    const auto told = [](const pf_selected_plan_result_v1& plan) {
        Rows rows_of{{static_cast<double>(plan.available_script_bars), static_cast<double>(plan.used_script_bars),
                      static_cast<double>(plan.window_script_bars), static_cast<double>(plan.trim_start_ms),
                      static_cast<double>(plan.preroll_first_bar_ms), static_cast<double>(plan.preroll_last_bar_ms),
                      static_cast<double>(plan.window_first_data_ms), static_cast<double>(plan.window_last_data_ms)}};
        return rows_of;
    };
    return same(name, "plan", told(a.plan), told(b.plan));
}

// The finished bars of a request on a chart within the day are the bars of a chart of their length, but for
// one that began before the file and for the last one, which isn't over.
bool as_a_request(const File& file) {
    const auto name = file.name + ", beside a request of its length";
    Script chart(file, {}, false), within(file, {file.chart}, false);
    chart.run(file.all.data(), static_cast<int>(file.all.size()), file.input(), file.chart);
    within.run(file.all.data(), static_cast<int>(file.all.size()), file.input(), file.input());
    if (!ended(name, chart) || !ended(name + ", on the chart within the day", within)) return false;
    Rows shown, requested;
    const auto first = begun_before(file, chart.bars.front());
    for (std::size_t i = first; i < chart.bars.size(); ++i) shown.push_back(numbers(chart.bars[i]));
    for (const Bar& bar : within.asked)
        if (first < chart.bars.size() && bar.timestamp >= chart.bars[first].timestamp) requested.push_back(numbers(bar));
    // One of the two can have the last bar already.
    auto& longer = shown.size() > requested.size() ? shown : requested;
    if (longer.size() == std::min(shown.size(), requested.size()) + 1) longer.pop_back();
    return same(name, "bar", shown, requested, "a request on the chart within the day has");
}

// One bar alone that is stamped at the close is the print there and stays in its day, as in a request
// (docs/pages/mtf.md). With others behind it, it is late trading, and so is every later one of this file.
// But if the feed has announced its prints, trading outside the hours doesn't matter. A live run waits
// for each print then, as a bar or as trades, which can come a little behind the close.
bool closing_prints(bool announced) {
    File file;
    file.market = &markets.front();  // 0930-1600
    file.chart = "D";
    file.width = 30;
    file.announced = announced;
    file.name = std::string("days with a print at the close") + (announced ? ", announced" : "");
    const Stamp monday = on(2, 2), thursday = monday + 3;  // it trades late, and early bars come behind it
    Rows expected;
    for (Stamp date = monday; date < monday + 12; ++date) {
        if (weekday(date) > 5) continue;
        const bool print = date < thursday || (announced && date > thursday);
        double volume = 0, close = 0;
        for (int at = date > thursday ? 480 : 570; at <= (date == thursday ? 1020 : 960); at += file.width) {
            const bool counts = at >= 570 && (at < 960 || (at == 960 && print));
            const Bar bar = bar_at(file.market->instant(date, at), counts);
            file.all.push_back(bar);
            if (!counts) continue;
            file.inside.push_back(bar);
            volume += bar.volume;
            close = bar.close;
        }
        expected.push_back({static_cast<double>(file.market->instant(date, 570)), close, volume});
    }
    const auto days = [&](const char* how, const Script& run, bool taken) {
        const auto name = file.name + how;
        Rows got;
        for (const Bar& bar : run.bars) got.push_back({static_cast<double>(bar.timestamp), bar.close, bar.volume});
        return ended(name, run, taken) && same(name, "day", got, expected, "expected");
    };
    Script history(file, {});
    history.run(file.all.data(), static_cast<int>(file.all.size()), file.input(), file.chart);
    bool ok = days(", over history", history, true);
    ok = as_a_request(file) && ok;
    if (!announced) return ok;
    for (const bool by_trades : {false, true}) {
        Script run(file, {});
        const Stamp from = file.market->instant(monday + 8, 570);
        bool taken = run.stream_begin(file.all.data(), static_cast<int>(before(file.all, from)), file.input(), file.chart);
        for (auto i = before(file.inside, from); taken && i < file.inside.size(); ++i) {
            const Bar& bar = file.inside[i];
            taken = by_trades ? run.stream_push_tick({bar.timestamp + minute, i + 1, bar.close, bar.volume})
                              : run.stream_push_bar(bar);
        }
        taken = taken && run.stream_advance_time(file.inside.back().timestamp + file.width * minute)
            && run.stream_end(false);
        ok = days(by_trades ? ", live by trades" : ", live by bars", run, taken) && ok;
    }
    return ok;
}

// Hours can go on for a moment behind their close: "Written as extended hours, 0845-1345E0845-1346, the minute
// belongs to the bar before it" (docs/pages/mtf.md). So a live trade in it is the last one of its day, on a
// chart of days, too. One behind it is late trading.
bool extended_close() {
    const Market market{"", "Asia/Taipei", "0845-1345E0845-1346", {1}, {{525, 825}}, {}, {}, "", 480};
    File file;
    file.market = &market;
    file.chart = "D";
    file.width = 1;
    file.name = "days that go on for a minute, live by trades";
    const Stamp monday = on(2, 2);
    Rows expected, got;
    for (Stamp date = monday; date < monday + 3; ++date) {
        double volume = 0, close = 0;
        // Monday comes before the live run, as bars of its hours.
        for (int at = 525; at <= (date == monday ? 824 : 826); ++at) {
            file.all.push_back(bar_at(market.instant(date, at), at < 826));
            if (at == 826) continue;
            volume += file.all.back().volume;
            close = file.all.back().close;
        }
        expected.push_back({static_cast<double>(market.instant(date, 525)), close, volume});
    }
    Script run(file, {});
    const auto known = before(file.all, market.instant(monday + 1, 0));
    bool taken = run.stream_begin(file.all.data(), static_cast<int>(known), file.input(), file.chart);
    for (auto i = known; taken && i < file.all.size(); ++i) {
        const Bar& bar = file.all[i];
        taken = run.stream_push_tick({bar.timestamp + 10'000, i + 1, bar.close, bar.volume});
    }
    taken = taken && run.stream_advance_time(market.instant(monday + 3, 525)) && run.stream_end(false);
    for (const Bar& bar : run.bars) got.push_back({static_cast<double>(bar.timestamp), bar.close, bar.volume});
    return ended(file.name, run, taken) && same(file.name, "day", got, expected, "expected");
}

// On a date that closes early the chart's bar also holds the bars up to the usual close, which a requested
// bar of whole hours reads. Those outside the usual hours stay out there, too.
bool early_close() {
    File file;
    file.market = &markets.front();  // 0930-1600, and 0930-1300 on such a date
    file.chart = "D";
    file.width = 30;
    file.name = "a date that closes early";
    const Stamp monday = on(2, 2);
    file.off.emplace_back(monday + 2, OwnHours);
    Rows expected, got;
    for (Stamp date = monday; date < monday + 5; ++date) {
        double volume = 0;
        for (int at = 480; at < 1080; at += file.width) {
            const bool counts = at >= 570 && at < 960;
            file.all.push_back(bar_at(file.market->instant(date, at), counts));
            if (counts) volume += file.all.back().volume;
        }
        expected.push_back({static_cast<double>(file.market->instant(date, 570)), volume});
    }
    Script run(file, {});
    run.run(file.all.data(), static_cast<int>(file.all.size()), file.input(), file.chart);
    for (const Bar& bar : run.bars) got.push_back({static_cast<double>(bar.timestamp), bar.volume});
    return ended(file.name, run) && same(file.name, "day", got, expected, "expected");
}

// The chart of days over history, or live by trades from `from` on. These come a minute behind the opening of
// their bar: one at a close itself is the print of its day.
bool shows_days(const File& file, const Rows& expected, std::optional<Stamp> from) {
    Script run(file, {});
    bool taken = true;
    if (from) {
        const auto known = before(file.all, *from);
        taken = run.stream_begin(file.all.data(), static_cast<int>(known), file.input(), file.chart);
        for (auto i = known; taken && i < file.all.size(); ++i) {
            const Bar& bar = file.all[i];
            taken = run.stream_push_tick({bar.timestamp + minute, i + 1, bar.close, bar.volume});
        }
        taken = taken && run.stream_advance_time(file.all.back().timestamp + file.width * minute)
            && run.stream_end(false);
    } else {
        run.run(file.all.data(), static_cast<int>(file.all.size()), file.input(), file.chart);
    }
    Rows got;
    for (const Bar& bar : run.bars) got.push_back({static_cast<double>(bar.timestamp), bar.close, bar.volume});
    const auto name = file.name + (from ? ", live by trades" : ", over history");
    return ended(name, run, taken) && same(name, "day", got, expected, "expected");
}

// "A date that trades behind its hours alone, such as the evening of a holiday, keeps these bars", also where
// the run lists it as a day off (docs/pages/mtf.md). TradingView's daily chart of an Indian share has a bar
// of its own for the evening of Diwali. The late bars of the dates around it stay out. But one bar inside the
// hours of a listed day off, and what trades on it "belongs to the next trading date" (docs/pages/timeframes.md),
// without its late bars.
enum Told { Nobody, DayOff, DayOffThatOpens };
constexpr const char* told_so[]{"", ", listed as a day off", ", listed as a day off, with a bar inside its hours"};
constexpr Stamp the_holiday = on(2, 6);  // a Friday

// The evening begins `from` minutes behind midnight: some time behind the close, or at the close itself.
File evening_file(Told told, int from, Rows* expected = nullptr) {
    File file;
    file.market = &markets.front();  // 0930-1600
    file.chart = "D";
    file.width = 30;
    file.name = "the evening of a holiday from " + std::to_string(from / 60) + ":00 on" + told_so[told];
    if (told != Nobody) file.off.emplace_back(the_holiday, told == DayOff ? Rests : Trades);
    double before_it = 0;  // the volume that the next date takes over
    for (const Stamp date : {the_holiday - 2, the_holiday - 1, the_holiday, the_holiday + 3}) {
        const bool holiday = date == the_holiday;
        double volume = std::exchange(before_it, 0), close = 0;
        const Stamp opens = volume ? the_holiday : date;
        for (int at = 570; at < 1140; at += file.width) {
            if (holiday && at < from && !(told == DayOffThatOpens && at == 930)) continue;
            const bool counts = at < 960 || (holiday && told != DayOffThatOpens);
            file.all.push_back(bar_at(file.market->instant(date, at), counts));
            if (!counts) continue;
            file.inside.push_back(file.all.back());
            volume += file.all.back().volume;
            close = file.all.back().close;
        }
        if (holiday && told == DayOffThatOpens) before_it = volume;
        else if (expected) expected->push_back({static_cast<double>(file.market->instant(opens, 570)), close, volume});
    }
    return file;
}

bool an_evening(Told told, int from) {
    Rows expected;
    const File file = evening_file(told, from, &expected);
    bool ok = shows_days(file, expected, std::nullopt);
    ok = shows_days(file, expected, file.market->instant(the_holiday, 570)) && ok;
    ok = over_history(file) && ok;
    return in_a_range(file, 0) && ok;
}

// The run after that one has the day off again, if nothing trades on it there: its week ends on Thursday.
bool listed_again() {
    File file = evening_file(DayOff, 1080);
    file.chart = "W";
    file.name = "a run without the evening, behind one with it";
    const Stamp from = file.market->instant(the_holiday, 0), until = file.market->instant(the_holiday + 1, 0);
    std::vector<Bar> rows;
    for (const Bar& bar : file.all)
        if (bar.timestamp < from || bar.timestamp >= until) rows.push_back(bar);
    Script again(file, {}), alone(file, {});
    again.run(file.all.data(), static_cast<int>(file.all.size()), file.input(), file.chart);
    if (!ended(file.name, again)) return false;
    again.bars.clear();
    again.read.clear();
    for (Script* run : {&again, &alone}) run->run(rows.data(), static_cast<int>(rows.size()), file.input(), file.chart);
    return ended(file.name, again) && ended(file.name, alone)
        && same(file.name, "chart bar", again.read, alone.read, "in a host of its own");
}

// The chart "goes by the clock on every date". A Saturday that the hours leave out and that trades all the same
// is a bar of its own on a chart of days, with what trades inside the hours (docs/pages/mtf.md).
bool a_saturday(bool by_trades) {
    File file;
    file.market = &markets[2];  // 1800-1700:23456
    file.chart = "D";
    file.width = 30;
    file.name = "a Saturday that trades";
    const Stamp thursday = on(2, 5), saturday = thursday + 2;
    Rows expected;
    for (Stamp date = thursday; date < thursday + 6; ++date) {
        if (date == saturday + 1) continue;
        double volume = 0, close = 0;
        for (int at = -360; at < 1080; at += file.width) {
            const bool counts = at < 1020;
            file.all.push_back(bar_at(file.market->instant(date, at), counts));
            if (!counts) continue;
            volume += file.all.back().volume;
            close = file.all.back().close;
        }
        expected.push_back({static_cast<double>(file.market->instant(date, -360)), close, volume});
    }
    return shows_days(file, expected, by_trades ? std::optional(file.market->instant(saturday, -360)) : std::nullopt);
}

// Each chart bar holds every bar of the file from its opening to the next one's.
bool extended(const File& file) {
    const auto name = file.name + ", extended";
    Script run(file, {});
    const bool set = run.set_syminfo_string("session_kind", "extended");
    run.run(file.all.data(), static_cast<int>(file.all.size()), file.input(), file.chart);
    if (!ended(name, run, set)) return false;
    Rows held, there;
    for (std::size_t i = 0; i + 1 < run.bars.size(); ++i) {
        double volume = 0;
        for (auto at = i ? before(file.all, run.bars[i].timestamp) : 0;
             at < before(file.all, run.bars[i + 1].timestamp); ++at) volume += file.all[at].volume;
        held.push_back({static_cast<double>(run.bars[i].timestamp), run.bars[i].volume});
        there.push_back({static_cast<double>(run.bars[i].timestamp), volume});
    }
    return same(name, "chart bar", held, there, "the bars of the file have");
}

// Hours with a night apart from the day: the chart holds every bar with either word.
bool holds_all(const File& file) {
    const auto name = file.name + ", which holds every bar";
    Rows bars[2];
    double volume = 0;
    for (const bool extended : {false, true}) {
        Script run(file, {}, false);
        const bool set = run.set_syminfo_string("session_kind", extended ? "extended" : "regular");
        run.run(file.all.data(), static_cast<int>(file.all.size()), file.input(), file.chart);
        if (!ended(name, run, set)) return false;
        for (const Bar& bar : run.bars) bars[extended].push_back(numbers(bar));
        for (const Bar& bar : run.bars) volume += extended ? 0 : bar.volume;
    }
    // Each bar beside the hours has a volume of a million.
    if (volume >= 1e6) return same(name, "chart bar", bars[0], bars[1], "with the word extended");
    complain("NOT COMPARED", name) << "expected bars beside the hours in it, got a volume of " << volume << '\n';
    return false;
}
}  // namespace

// Two files of each market and chart. Another number of files can be asked for.
int main(int argc, char** argv) {
    std::cerr.precision(15);
    bool single = closing_prints(false);
    single = closing_prints(true) && single;
    single = extended_close() && single;
    single = early_close() && single;
    for (const bool by_trades : {false, true}) single = a_saturday(by_trades) && single;
    for (const Told told : {Nobody, DayOff, DayOffThatOpens})
        for (const int from : {1080, 960}) single = an_evening(told, from) && single;
    single = listed_again() && single;
    const unsigned long files = argc > 1 ? std::strtoul(argv[1], nullptr, 10) : 50;
    unsigned wrong = 0;
    for (unsigned number = 0; number < files; ++number) {
        const File file = draw_file(number);
        bool ok = file.all.size() > file.inside.size();
        if (!ok) complain("NOT COMPARED", file.name) << "no bar lies beside the hours\n";
        if (file.market->from_friday) {
            wrong += !(holds_all(file) && ok);
            continue;
        }
        ok = over_history(file) && ok;
        ok = in_a_range(file, number) && ok;
        ok = as_a_request(file) && ok;
        // A live run takes no gap inside the hours.
        if (file.whole) ok = live(file, file.width == 60 || number / 20 % 2 == 0) && ok;
        if (number % markets.size() < 2 && file.days.empty() && file.chart.size() == 1) ok = extended(file) && ok;
        wrong += !ok;
    }
    if (closed_trades < 1000) {
        std::cerr << "NOT COMPARED: expected many closed trades, got " << closed_trades << '\n';
        return 1;
    }
    if (wrong) std::cerr << wrong << " of " << files << " files differ\n";
    return wrong || !single ? 1 : 0;
}
