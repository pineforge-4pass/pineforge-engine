// SPDX-License-Identifier: Apache-2.0
// A live run of a script is saved between two inputs, loaded into a new strategy and
// played on beside the run that never stopped. Behind every further input both have
// the same state number. At the end both save the same bytes and give the same report.
#include "../src/live_report.hpp"
#include "../src/save_engine.hpp"
#include "../src/source/save_order_link.hpp"
#include "../src/source/save_pine_host.hpp"
#include "saved_difference.hpp"
#include "saved_places.hpp"

#include <pineforge/checked_settings.hpp>
#include <pineforge/save/run.hpp>
#include <pineforge/save/strategy.hpp>
#include <pineforge/save/ta.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace pineforge {
inline namespace engine_script_run_v23 {
struct NativeExecutionConsumerProbe {
    // Whether a live row waits for one that can come behind the close.
    static bool row_waits(const NativeExecutionConsumer& run) { return run.late_rows_.held.has_value(); }
};
}  // namespace engine_script_run_v23
}  // namespace pineforge

namespace saved_test {
using namespace pineforge;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kHour = 3'600'000, kStart = 1'736'121'600'000; // 6 January 2025
constexpr std::int32_t kOffInSpring = 20250312, kOffInAutumn = 20251127; // days off, a Wednesday and a Thursday
constexpr std::int32_t kOffInWinter = 20250217;                          // and a Monday
constexpr std::int32_t kOffOnFriday = 20250314;                          // for a chart of weeks, or a Saturday

// Limited has the orders of Exits under strategy.risk. Huge has those of Market, and from bar 250
// on so many units that the book counts them in a larger one. Called sells short for all the money
// there is, so a higher price calls for more of it.
enum class Orders { None, Market, Exits, ByName, Limited, Huge, Called };
// When its market trades: always, or in a night and a day session, whose bars tell which
// trading day a night belongs to, or on the days of New York, which changes its clocks. With
// Saturdays its hours name no days, and only the bars tell that a Saturday is one. With
// DaysOff New York trades on its days off as well, each time for the day behind. With AllDays
// it does so, too, and the run is told by a list of all trading days. On a chart of weeks its day off
// is a Friday, so the day behind begins in the week before. With KnownDays the day off
// lies in the history, and the run knows it by its date as well. So its bars tell what the list
// tells, and no dates are counted. With NightAndSaturday a live Saturday trades behind its night, and
// its first bar ends the chart's day with that date. With NightAndPrints the day session goes on for a
// minute behind its close, and a row of its own comes there. The run joins it to the bar before it, and so
// must a load of the history. A live bar waits for it, also in the file. With EveningOff the day off in the
// history trades in the evening alone. So the run takes it for a trading day and out of its list, and so
// must a load. With OffBeforeSaturday a live day off trades in front of such a Saturday. It counts for that
// one, which only its bars show.
enum class Hours { Always, NightAndDay, NightAndSaturday, NightAndPrints, NewYork, Saturdays, DaysOff, AllDays,
                   KnownDays, EveningOff, OffBeforeSaturday };
constexpr bool with_a_night(Hours hours) {
    return hours == Hours::NightAndDay || hours == Hours::NightAndSaturday || hours == Hours::NightAndPrints;
}
constexpr bool in_new_york(Hours hours) { return hours != Hours::Always && !with_a_night(hours); }
SessionDates all_days(std::int32_t off);
constexpr int kMinutesOfADay = 24 * 60;

struct Game {
    const char* name;
    Orders orders;
    bool ticks;
    // With a number its live report is read behind every input, and the ratios are
    // worked out behind every so many of them.
    std::uint64_t ratios_every = 0;
    Hours hours = Hours::Always;
    // How long the bars are that its chart is put together from. Those of a day carry only their
    // dates: they are stamped at midnight in UTC.
    int minutes = 60;
    // Its script calculates behind every trade of a running bar, not only at the close.
    bool every_trade = false;
    // Days and weeks come as bars of their own, unless they are put together, too.
    std::string chart = "60";
    bool joined = chart == "60";
    // Its history has bars before the open. A chart of days leaves them out, and so must a load.
    bool early = false;

    bool from_days() const { return joined && minutes == kMinutesOfADay; }
    std::string input() const { return !joined ? chart : from_days() ? "1D" : std::to_string(minutes); }
    std::int32_t listed_off() const {
        return hours == Hours::KnownDays ? kOffInWinter : chart == "1W" ? kOffOnFriday : kOffInSpring;
    }
};

// An average, a few values that last, and orders where the price crosses the average.
class Script final : public source::PineStrategyHost {
public:
    explicit Script(const Game& game) : game(game), orders(game.orders) {
        source::PineStrategyConfig config;
        config.initial_capital = orders == Orders::Huge ? 1e14 : 10000;
        config.commission_value = 0.05;
        config.slippage = 1;
        config.pyramiding = 2;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        if (orders != Orders::Huge) set_syminfo_metadata("qty_step", 0.001);
        if (with_a_night(game.hours)) {
            set_syminfo_timezone("Asia/Taipei");
            set_syminfo_session(game.hours == Hours::NightAndPrints ? "1500-0500,0845-1345E0845-1346"
                                                                    : "1500-0500,0845-1345");
        } else if (game.hours == Hours::NewYork || game.hours == Hours::DaysOff || game.hours == Hours::EveningOff) {
            set_syminfo_timezone("America/New_York");
            set_syminfo_session("0930-1600:23456");
            for (const auto date : {kOffInSpring, kOffInAutumn}) add_session_holiday(date);
            if (game.hours == Hours::EveningOff) add_session_holiday(kOffInWinter);
        } else if (game.hours == Hours::AllDays || game.hours == Hours::KnownDays) {
            set_syminfo_timezone("America/New_York");
            set_syminfo_session("0930-1600:23456");
            set_symbol_calendar(all_days(game.listed_off()));
            if (game.hours == Hours::KnownDays) add_session_holiday(kOffInWinter);
        } else if (game.hours == Hours::Saturdays || game.hours == Hours::OffBeforeSaturday) {
            set_syminfo_timezone("America/New_York");
            set_syminfo_session("0930-1600");
            set_syminfo_string("type", "stock"); // the days with bars count
            if (game.hours == Hours::OffBeforeSaturday) add_session_holiday(kOffOnFriday);
        }
    }

    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &session = syminfo_.session;
        if (tf_change(before, bar.timestamp, "1D", zone, session)) ++days;
        day = pine_time(bar.timestamp, "D", "", "", game.chart, zone, session);
        if (game.chart == "60" || game.from_days())
            three_days = pine_time(bar.timestamp, "3D", "", "", game.chart, zone, session);
        before = bar.timestamp;
        const double mean = average.compute(bar.close);
        const bool over = bar.close > mean, crossed = over != above;
        above = over;
        highest = std::max(highest, bar.high);
        if (crossed) {
            ++crossings;
            side = over ? "up" : "down";
        }
        if (orders == Orders::Limited) declare_limits();
        if (orders == Orders::Market || orders == Orders::Huge) {
            const double units = orders == Orders::Huge && pine_bar_index() >= 250 ? 1e11 : 1;
            if (crossed && over) strategy_entry("long", true, none, none, units * (1 + crossings % 3), "in");
            if (crossed && !over) strategy_close("long", "out");
        } else if (orders == Orders::Exits || orders == Orders::Limited) {
            if (crossed) strategy_entry(side, over, none, over ? bar.high + 0.1 : bar.low - 0.1, 2);
            strategy_exit("half", "up", bar.close + 1, bar.close - 1, none, none, none, 50);
            strategy_exit("rest", "up", none, none, 80, 30);
            strategy_exit("back", "down", bar.close - 1.5, bar.close + 1);
        } else if (orders == Orders::ByName) {
            by_name(bar);
        } else if (orders == Orders::Called) {
            const double units = std::floor(0.99 * current_equity() / bar.close);
            if (crossed && !over) strategy_entry("short", false, none, none, units);
            if (crossed && over) strategy_close("short");
        }
    }

    // Some days end early, by their fills or by their loss. From bar 250 on a drawdown of a
    // cent is too much, which ends the trading for good.
    void declare_limits() {
        set_pine_risk_max_position_size(3);
        set_pine_risk_max_cons_loss_days(50);
        set_pine_risk_max_intraday_loss(3, false);
        set_pine_risk_max_intraday_filled_orders(4);
        set_pine_risk_max_drawdown(pine_bar_index() < 250 ? 5000 : 0.01, false);
    }
    // The limit that keeps every opening out now.
    std::optional<order_machine::Limits::Kind> stopped() const {
        return std::get<0>(save::tie_members(link_))->risk.stopped();
    }
    bool counts_in_a_larger_unit() const { return std::get<0>(save::tie_members(link_))->machine.grown(); }

    // Two lots under names of their own, a close of a part, a close that turns the
    // position round, and orders that wait until they are cancelled by their names.
    void by_name(const Bar& bar) {
        switch (pine_bar_index() % 12) {
        case 0: strategy_entry("first", true, none, none, 6); break;
        case 1: strategy_entry("second", true, none, none, 8); break;
        case 2: strategy_close("first", "a part", 2); break;
        case 3:
            strategy_order("low", true, 1, bar.close - 40);
            strategy_order("high", false, 2, bar.close + 40);
            break;
        case 4: strategy_close("first"); break;
        case 5: strategy_exit("guard", "second", bar.close + 40, none); break;
        case 6:
            // The first close waits, and without the exit the second one counts the
            // same units again: it opens a lot on the other side.
            strategy_close("second", {}, none, none, false, 1);
            strategy_cancel("guard");
            strategy_close("second", {}, none, none, false, 2);
            break;
        case 7: strategy_order("beside", false, 3); break;
        case 8: strategy_cancel("high"); break;
        case 9: strategy_close(open_trade_entry_id(0), "the turned one", none, none, false, 3); break;
        case 11:
            strategy_cancel("low");
            strategy_close_all();
            break;
        }
    }

    // The entry name of every open lot and the name of every waiting order.
    std::vector<std::string> names() const {
        std::vector<std::string> found;
        for (std::size_t i = 0; i < pyramid_entries_.size(); ++i)
            found.push_back("lot " + open_trade_entry_id(static_cast<int>(i)));
        for (const auto& order : source_pending_view()) found.push_back("order " + order.id);
        return found;
    }
    bool turned() const { return live_position_size() < 0; }
    int margin_calls() const {
        int calls = 0;
        for (int i = static_cast<int>(closed_trade_count()); i-- > 0;)
            calls += closed_trade_exit_comment(i) == "Margin call";
        return calls;
    }
    const source::OrderLink& link() const { return link_; }

    // A calculation on a running bar begins with the script as the bar before left it.
    void snapshot_script_state() override {
        save::Writer out;
        save::write_members(out, *this);
        aside = out.take();
    }
    void restore_script_state() override {
        save::Reader in(aside);
        save::read_members(in, *this);
    }
    void commit_script_state() override { snapshot_script_state(); }

    bool save_script_state(save::Writer& out) const override {
        save::write_members(out, *this);
        return true;
    }
    bool load_script_state(save::Reader& in) override {
        save::read_members(in, *this);
        snapshot_script_state();
        return true;
    }

    const Game game;
    const Orders orders;
    ta::EMA average{9};
    double highest = 0;
    int crossings = 0;
    bool above = false;
    std::string side = "none";
    // The last bar, the openings of its trading day and of its three days, and how many days
    // have begun.
    std::int64_t before = 0, day = 0, three_days = 0;
    int days = 0;
    std::string aside;
};

} // namespace saved_test

namespace pineforge::save {

PF_SAVED(saved_test::Script, average, highest, crossings, above, side, before, day, three_days, days);
PF_SAVED_NONE(saved_test::Script, "a setting", game, orders);
PF_SAVED_NOT(saved_test::Script, aside, "between two inputs it is the script as it stands");

} // namespace pineforge::save

// What the converter writes beside a script: whether it calculates at every tick.
extern "C" std::uint32_t strategy_capabilities_api_version() { return PF_CAPABILITIES_API_VERSION; }

extern "C" int strategy_capabilities_receipt(pf_strategy_t handle, char* json, std::size_t capacity,
                                             std::size_t* required, char* error, std::size_t size) {
    return pineforge::checked_settings::boundary(error, size, [&] {
        const auto* script = dynamic_cast<saved_test::Script*>(static_cast<pineforge::BacktestEngine*>(handle));
        const std::string every = script && script->game.every_trade ? "true" : "false";
        pineforge::checked_settings::receipt("{\"version\":1,\"declarations\":{\"calc_on_every_tick\":" + every
            + ",\"currency\":\"currency.NONE\"},\"unresolved\":[]}", json, capacity, required);
    });
}

namespace saved_test {

void require(bool ok, const std::string& what) {
    if (!ok) throw std::runtime_error(what);
}

template<class T>
std::string members(const char* name, const T& one, const T& other) {
    const auto a = save::tie_members(one), b = save::tie_members(other);
    const auto found = in_members(a, b, std::make_index_sequence<std::tuple_size_v<std::decay_t<decltype(a)>>>{});
    return found.empty() ? found : "\n    " + (name + found);
}
template<class Orders>
std::string difference_of_orders(const Orders& one, const Orders& other) {
    const order_machine::Machine &a = one.machine, &b = other.machine;
    const auto part = [](const char* name, const std::string& found) {
        return found.empty() ? found : "\n      " + (name + found);
    };
    return part("texts", difference(one.text_numbers, other.text_numbers))
        + part("letters", difference(one.borrowed, other.borrowed)) + part("book", difference(a.state(), b.state()))
        + part("machine", difference(a, b)) + members("orders", one, other);
}
// Which members of two runs save other bytes, by their places in the lines of their classes.
std::string difference_of_runs(const Script& one, const Script& other) {
    const NativeExecutionConsumer& a = NativeExecutionConsumer::bound(one);
    const NativeExecutionConsumer& b = NativeExecutionConsumer::bound(other);
    return members("driver", a, b) + members<BacktestEngine>("engine", one, other)
        + members<source::PineStrategyHost>("host", one, other)
        + difference_of_orders(*std::get<0>(save::tie_members(one.link())), *std::get<0>(save::tie_members(other.link())))
        + members("script", one, other);
}

using Input = std::function<bool(Script&)>;

std::vector<Bar> feed(int n) {
    std::mt19937 random(7);
    std::vector<Bar> bars;
    double price = 100;
    for (int i = 0; i < n; ++i) {
        Bar bar{price, price, price, price, 0, kStart + i * kHour};
        for (int k = 0; k < 4; ++k) {
            price = std::round(price * 100 + static_cast<int>(random() % 121) - 60) / 100;
            bar.high = std::max(bar.high, price);
            bar.low = std::min(bar.low, price);
        }
        bar.close = price;
        bar.volume = 4 + static_cast<int>(random() % 9);
        bars.push_back(bar);
    }
    return bars;
}
// The same prices on hourly bars. The night from 15:00 on belongs to the next
// trading day, also over a holiday. The first 200 bars end in the day session of 2 June.
// Its night was on 29 May, because the 30th is a holiday. The 7th of June, day 26, is a `saturday`.
std::vector<Bar> night_and_day(int n, bool saturday) {
    constexpr std::int64_t kFirst = 1'747'008'000'000 - 8 * kHour; // 12 May 2025 at the exchange
    std::vector<std::int64_t> times;
    int night = 0;
    for (const int day : {1, 2, 4, 7, 10, 11, 14, 15, 16, 17, 21, 22, 23, 24, 25, 26, 28, 29}) {
        if (day == 26 && !saturday) continue;
        for (int k = 0; k < 14; ++k) times.push_back(kFirst + (night * 24 + 15 + k) * kHour);
        for (int k = 0; k < 5; ++k) times.push_back(kFirst + (day * 24 + 8 + k) * kHour + 45 * kHour / 60);
        night = day;
    }
    auto bars = feed(n);
    for (int i = 0; i < n; ++i) bars[i].timestamp = times.at(i + 7);
    return bars;
}
// The day that has this number, counted from 1970.
constexpr std::int64_t day_of(int date) {
    return native_calendar::native_civil_days(date / 10000, date / 100 % 100, date % 100);
}
constexpr int weekday(std::int64_t day) { return static_cast<int>((day + 4) % 7); } // 0 is a Sunday

// 9:30 in New York on this day. Summer time begins on the second Sunday of March and ends on
// the first one of November.
std::int64_t opening(std::int64_t day) {
    const auto sunday = [](std::int64_t from) { return from + (7 - weekday(from)) % 7; }; // the first from there on
    bool summer = false;
    for (int year = 2021; year < 2028; ++year)
        summer = summer || (day >= sunday(day_of(year * 10000 + 308)) && day < sunday(day_of(year * 10000 + 1101)));
    return day * 24 * kHour + 19 * kHour / 2 + (summer ? 4 : 5) * kHour;
}
constexpr std::int64_t kDayInNewYork = 13 * kHour / 2; // from 9:30 to 16:00

// The trading days of New York from the first hour of the history on, for a quarter. The day `off`
// is one with the day behind it.
SessionDates all_days(std::int32_t off) {
    SessionDates::Values days;
    for (auto day = day_of(20250127); day < day_of(20250427); ++day) {
        if (weekday(day) == 0 || weekday(day) == 6) continue;
        const auto first = day;
        if (day == day_of(off)) day += weekday(day) == 5 ? 3 : 1;
        days.emplace_back(opening(first), opening(day) + kDayInNewYork);
    }
    return days;
}

// The same prices on Mondays to Fridays in New York, in bars of an hour, of a day or of a week.
// Behind the first 200 bars the clocks change, and one of the days off comes there, too.
std::vector<Bar> new_york(int n, const std::string& chart, Hours hours) {
    const bool saturdays = hours == Hours::Saturdays || hours == Hours::OffBeforeSaturday,
               rests = hours == Hours::NewYork || hours == Hours::EveningOff;
    auto bars = feed(n);
    std::size_t i = 0;
    for (auto day = day_of(chart == "60" ? 20250127 : chart == "1D" ? 20250106 : 20210104); i < bars.size(); ++day) {
        if (weekday(day) == 0 || (weekday(day) == 6 && !saturdays) || (chart == "1W" && weekday(day) != 1)) continue;
        if (rests && (day == day_of(kOffInSpring) || day == day_of(kOffInAutumn))) continue;
        const bool evening = hours == Hours::EveningOff && day == day_of(kOffInWinter);  // from 18:00 to 20:00
        const std::int64_t begins = opening(day) + (evening ? 17 * kHour / 2 : 0),
            last = begins + (chart != "60" ? 1 : evening ? 2 * kHour : kDayInNewYork);
        for (auto time = begins; time < last && i < bars.size(); time += kHour) bars[i++].timestamp = time;
    }
    return bars;
}
// When a bar ends. The last hour of a day in New York is half an hour long.
std::int64_t end_of(const Game& game, const Bar& bar) {
    const std::int64_t end = bar.timestamp + game.minutes * kHour / 60, day = bar.timestamp / (24 * kHour);
    if (!in_new_york(game.hours)) return end;
    const std::int64_t closes = opening(day) + kDayInNewYork;
    return game.joined ? std::min(end, closes) : game.chart == "1D" ? closes : closes + 4 * 24 * kHour;
}

// The same hours in bars of a quarter.
std::vector<Bar> quarters(const std::vector<Bar>& hours) {
    std::vector<Bar> bars;
    for (const auto& hour : hours) {
        const double prices[] = {hour.open, hour.high, hour.low, hour.close, hour.close};
        for (int k = 0; k < 4; ++k)
            bars.push_back({prices[k], std::max(prices[k], prices[k + 1]), std::min(prices[k], prices[k + 1]),
                            prices[k + 1], hour.volume / 4, hour.timestamp + k * kHour / 4});
    }
    return bars;
}

std::vector<Input> inputs_of(const Game& game, const std::vector<Bar>& bars) {
    std::vector<Input> inputs;
    std::uint64_t sequence = 0;
    // The script calculates here. The first one comes ahead of every trade.
    const auto calculate = [&](double price, std::int64_t time) {
        inputs.push_back([price, time](Script& run) { return run.stream_push_calculation(price, time); });
    };
    if (game.every_trade) calculate(bars.front().open, bars.front().timestamp);
    for (const auto& bar : bars) {
        const std::int64_t end = end_of(game, bar), length = end - bar.timestamp;
        const auto quiet = [end](Script& run) { return run.stream_advance_time(end); };
        if (!game.ticks) {
            inputs.push_back([bar](Script& run) { return run.stream_push_bar(bar); });
            if (inputs.size() % 5 == 0) inputs.push_back(quiet); // Nothing traded up to this time.
            continue;
        }
        const double prices[] = {bar.open, bar.high, bar.low, bar.close};
        for (int k = 0; k < 4; ++k) {
            const TradeTick tick{bar.timestamp + k * length / 4, ++sequence, prices[k], bar.volume / 4};
            inputs.push_back([tick](Script& run) { return run.stream_push_tick(tick); });
            if (game.every_trade) calculate(tick.price, tick.timestamp);
        }
        inputs.push_back(quiet);
    }
    return inputs;
}

void begin(Script& run, const std::vector<Bar>& history) {
    const bool begun = run.stream_begin(history.data(), static_cast<int>(history.size()),
                                        run.game.input(), run.game.chart);
    require(begun, "the run did not begin: " + run.last_error());
}
void take(Script& run, const Input& input, std::size_t place) {
    const bool taken = input(run);
    require(taken && run.last_error().empty(),
            "input " + std::to_string(place) + " was not taken: " + run.last_error());
}

// The live report of a run, or nothing. Its reader takes the points of the curve out of
// the run and keeps them in a file.
class LiveReport {
public:
    LiveReport(Script& run, const Game& game) : run_(run) {
        if (game.ratios_every) reader_ = std::make_unique<LiveReportAccumulator>(game.ratios_every, ".", &run);
    }
    void go_on_from(const LiveReportPlace& place) {
        if (reader_) reader_->go_on_from(place);
    }
    // What it shows behind this input.
    std::vector<double> read(std::size_t input) {
        if (!reader_) return {};
        const auto patch = reader_->update(run_, input);
        const auto& sums = patch.scalars.metrics;
        return {double(patch.trades.logical_length), double(patch.closed_trades), patch.marked_equity,
                double(patch.equity.logical_length), patch.scalars.net_profit, sums.equity.max_equity_drawdown,
                sums.equity.max_equity_runup, sums.equity.sharpe_monthly, sums.equity.sortino_monthly,
                sums.equity.sharpe_bar, sums.equity.sortino_bar, double(patch.ratios_as_of_input)};
    }
    const LiveReportAccumulator* reader() const { return reader_.get(); }

private:
    Script& run_;
    std::unique_ptr<LiveReportAccumulator> reader_;
};
bool same(const std::vector<double>& a, const std::vector<double>& b) {
    return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(double)) == 0);
}

// The blocks are so small that each kind of value is cut somewhere.
std::string saved(const Script& run, std::size_t place, const LiveReport& report) {
    save::FileWriter file({"this build", "these settings", place, run.stream_state_hash()}, {}, 61);
    if (report.reader()) save::save_run(run, file, *report.reader());
    else save::save_run(run, file);
    return file.finish();
}
// `place`: where the reader of the live report stood, for a run that had one.
std::uint64_t load(Script& run, const std::string& bytes, const std::vector<Bar>& history,
                   LiveReportPlace* place = nullptr) {
    save::FileReader file(bytes);
    file.require("this build", "these settings");
    save::load_run(run, history.data(), static_cast<int>(history.size()), run.game.input(), run.game.chart, file);
    if (place) *place = save::load_reader(file);
    file.done();
    return file.head().number;
}
// Why the run does not take this state, or nothing.
std::string refused(Script& run, const std::string& bytes, const std::vector<Bar>& history) {
    try {
        load(run, bytes, history);
    } catch (const save::Refused& reason) {
        return reason.what();
    }
    return {};
}

bool same(double a, double b) { return std::memcmp(&a, &b, sizeof a) == 0; }

struct Report {
    ReportC data{};
    explicit Report(Script& run) {
        const bool ended = run.stream_end(false);
        require(ended && run.last_error().empty(), "the run did not end: " + run.last_error());
        run.fill_report(&data);
    }
    Report(const Report&) = delete;
    Report& operator=(const Report&) = delete;
    ~Report() { BacktestEngine::free_report(&data); }
};

// The first thing that differs, or nothing.
std::string difference_of_reports(const ReportC& a, const ReportC& b) {
    if (a.total_trades != b.total_trades || a.trades_len != b.trades_len) return "the number of trades";
    if (!same(a.net_profit, b.net_profit)) return "the net profit";
    if (a.input_bars_processed != b.input_bars_processed || a.script_bars_processed != b.script_bars_processed)
        return "the number of bars";
    for (int i = 0; i < a.trades_len; ++i) {
        const TradeC &x = a.trades[i], &y = b.trades[i];
        const auto whole = [](const TradeC& t) {
            return std::tie(t.entry_time, t.exit_time, t.is_long, t.entry_bar_index, t.exit_bar_index, t.open_at_end);
        };
        if (whole(x) != whole(y) || !same(x.entry_price, y.entry_price) || !same(x.exit_price, y.exit_price)
            || !same(x.pnl, y.pnl) || !same(x.pnl_pct, y.pnl_pct) || !same(x.max_runup, y.max_runup)
            || !same(x.max_drawdown, y.max_drawdown) || !same(x.qty, y.qty) || !same(x.commission, y.commission)
            || !same(x.entry_commission, y.entry_commission))
            return "trade " + std::to_string(i);
    }
    if (a.equity_curve_len != b.equity_curve_len) return "the length of the curve";
    for (std::int64_t i = 0; i < a.equity_curve_len; ++i) {
        const auto &x = a.equity_curve[i], &y = b.equity_curve[i];
        if (x.time_ms != y.time_ms || !same(x.equity, y.equity) || !same(x.open_profit, y.open_profit))
            return "point " + std::to_string(i) + " of the curve";
    }
    return {};
}

// What the loaded runs really held.
struct Met {
    std::size_t loads = 0, positions = 0, waiting = 0, turned = 0, trades = 0, bytes = 0;
    std::size_t days_ended = 0, ended = 0; // by a limit of the day, and for good
    std::size_t grown = 0;                 // the book counted in a larger unit
    std::size_t held = 0;                  // a bar waited for the row behind the close
    int calls = 0;                         // for more money, while the run was live
};
// Whether the loaded runs held what a program is played for.
bool compared(Orders orders, const Met& met) {
    const bool traded = met.trades && met.positions && met.positions < met.loads;
    switch (orders) {
    case Orders::None: return true;
    case Orders::Market: return traded;
    case Orders::Exits: return traded && met.waiting;
    case Orders::ByName: return traded && met.waiting && met.turned;
    case Orders::Limited:
        return traded && met.waiting && met.days_ended && met.ended && met.days_ended + met.ended < met.loads;
    case Orders::Huge: return traded && met.grown && met.grown < met.loads;
    case Orders::Called: return traded && met.calls;
    }
    return false;
}

Met play(const Game& game) {
    constexpr int kHistory = 200;
    // In bars of the chart, as the history, or in hours that days are put together from.
    const bool closes = game.hours != Hours::Always;
    const int live = game.ticks && game.minutes < 60 ? 25 : game.every_trade || (game.ticks && closes) ? 50 : 100;
    auto chart = with_a_night(game.hours) ? night_and_day(kHistory + live, game.hours == Hours::NightAndSaturday)
        : in_new_york(game.hours)
            ? new_york(kHistory + live, game.from_days() ? "1D" : game.joined ? "60" : game.chart, game.hours)
        : feed(kHistory + live);
    if (game.from_days())
        for (Bar& bar : chart) bar.timestamp -= bar.timestamp % (24 * kHour);
    std::vector<Bar> history(chart.begin(), chart.begin() + kHistory), coming(chart.begin() + kHistory, chart.end());
    if (game.minutes < 60) {
        history = quarters(history);
        coming = quarters(coming);
    }
    if (game.early) {
        std::vector<Bar> inside;
        inside.swap(history);
        for (const Bar& bar : inside) {
            if (bar.timestamp == opening(bar.timestamp / (24 * kHour)))
                for (const int hours : {2, 1})
                    history.push_back({1000, 1000, 1000, 1000, 1000, bar.timestamp - hours * kHour});
            history.push_back(bar);
        }
    }
    for (auto* const rows : {&history, &coming}) {
        if (game.hours != Hours::NightAndPrints) continue;
        std::vector<Bar> without;
        without.swap(*rows);
        for (const Bar& bar : without) {
            rows->push_back(bar);
            // The last bar of a day session opens at 12:45, eight hours ahead of UTC.
            if ((bar.timestamp + 8 * kHour) % (24 * kHour) == 12 * kHour + 45 * kHour / 60)
                rows->push_back({bar.close, bar.close + 1, bar.close - 1, bar.close + 0.5, 10,
                                 bar.timestamp + kHour});
        }
    }
    const auto inputs = inputs_of(game, coming);
    // It is loaded behind every so many inputs, in turn at every place inside a bar. Mostly it is
    // played on for a while. Bytes are compared there, one input later and where it ends.
    constexpr std::size_t kWhile = 25;
    const std::size_t step = kThin * (inputs.size() > 400 ? 19 : inputs.size() > 200 ? 11 : 4);
    const auto bytes_compared = [&](std::size_t place) {
        return place % step < 2 || place % step == kWhile % step || place == inputs.size();
    };

    // The run that never stops. Saving must not touch it, so a second one is never saved.
    Script whole(game), untouched(game);
    begin(whole, history);
    begin(untouched, history);
    const int called = whole.margin_calls();
    if (game.hours == Hours::NightAndDay)
        require(whole.chart_day_partition_installed(), "NOT COMPARED: the days of the chart");
    const auto& driver = NativeExecutionConsumer::bound(whole);
    const bool listed_weeks = game.hours == Hours::AllDays && game.chart == "1W";
    require(driver.script_period_interval(history.back().timestamp).has_value()
                == (game.chart == "3D" || (game.hours == Hours::AllDays && !listed_weeks)),
            "NOT COMPARED: whether the dates of the chart are counted");
    require((driver.days_across_bars() != nullptr) == listed_weeks,
            "NOT COMPARED: whether a listed day begins in the week before");
    LiveReport whole_report(whole, game), untouched_report(untouched, game);
    std::vector<std::uint64_t> numbers{untouched.stream_state_hash()};
    std::vector<std::vector<double>> shown{untouched_report.read(0)};
    whole_report.read(0);
    std::vector<std::string> files{saved(whole, 0, whole_report)};
    std::vector<std::vector<std::string>> names{whole.names()};
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        take(whole, inputs[i], i);
        take(untouched, inputs[i], i);
        numbers.push_back(untouched.stream_state_hash());
        shown.push_back(untouched_report.read(i + 1));
        require(same(whole_report.read(i + 1), shown.back()),
                "saving changed the live report at input " + std::to_string(i));
        files.push_back(bytes_compared(i + 1) ? saved(whole, i + 1, whole_report) : "not saved here");
        names.push_back(whole.names());
        require(whole.stream_state_hash() == numbers.back(), "saving changed the run at input " + std::to_string(i));
    }
    const Report report(whole);

    Met met;
    met.trades = whole.closed_trade_count();
    met.calls = whole.margin_calls() - called;
    met.bytes = files.back().size();
    for (std::size_t stop = 0; stop <= inputs.size(); stop += step) {
        const auto wrong = [&](const char* what, std::size_t place, const Script& run) {
            // A third run that did not stop shows where the loaded one differs.
            Script other(game);
            begin(other, history);
            LiveReport other_report(other, game);
            other_report.read(0);
            for (std::size_t i = 0; i < place; ++i) {
                take(other, inputs[i], i);
                other_report.read(i + 1);
            }
            throw std::runtime_error("saved behind input " + std::to_string(stop) + ", " + what + " behind input "
                                     + std::to_string(place) + difference_of_runs(other, run));
        };
        // Every tenth is played to the end. For the others the same bytes after a while
        // are enough: they are the same state, and the same inputs follow.
        const std::size_t end = met.loads % 10 ? std::min(inputs.size(), stop + kWhile) : inputs.size();
        Script run(game);
        LiveReportPlace place;
        const auto number = load(run, files[stop], history, game.ratios_every ? &place : nullptr);
        LiveReport live_report(run, game);
        live_report.go_on_from(place);
        ++met.loads;
        met.positions += run.live_position_size() != 0;
        met.waiting += run.pending_order_count() != 0;
        met.turned += run.turned();
        if (const auto limit = run.stopped())
            ++(*limit == order_machine::Limits::Kind::Drawdown ? met.ended : met.days_ended);
        met.grown += run.counts_in_a_larger_unit();
        met.held += NativeExecutionConsumerProbe::row_waits(NativeExecutionConsumer::bound(run));
        if (run.stream_state_hash() != number || number != numbers[stop]) wrong("another state number", stop, run);
        if (run.names() != names[stop]) wrong("other names of lots or orders", stop, run);
        if (!same(live_report.read(stop), shown[stop])) wrong("another live report", stop, run);
        if (saved(run, stop, live_report) != files[stop]) wrong("other bytes", stop, run);
        for (std::size_t i = stop; i < end; ++i) {
            take(run, inputs[i], i);
            if (run.stream_state_hash() != numbers[i + 1]) wrong("another state number", i + 1, run);
            // A close and a cancel by name have met the same lots and orders.
            if (run.names() != names[i + 1]) wrong("other names of lots or orders", i + 1, run);
            if (!same(live_report.read(i + 1), shown[i + 1])) wrong("another live report", i + 1, run);
            if (i == stop && saved(run, i + 1, live_report) != files[i + 1]) wrong("other bytes", i + 1, run);
        }
        if (saved(run, end, live_report) != files[end]) wrong("other bytes", end, run);
        if (end < inputs.size()) continue;
        const Report other(run);
        const auto differs = difference_of_reports(report.data, other.data);
        require(differs.empty(), "saved behind input " + std::to_string(stop) + ", the report differs: " + differs);
    }
    require(kThin > 1 || (met.held != 0) == (game.hours == Hours::NightAndPrints),
            "NOT COMPARED: a bar that waits for the row behind the close");
    return met;
}

// Runs that can't be saved. Nothing is written of them, and each is told its own reason,
// first the one that no other setting and no other order can change.
//
// A script that does not tell what it keeps.
class Silent final : public source::PineStrategyHost {
public:
    Silent() {
        configure_pine_strategy(source::PineStrategyConfig());
        set_syminfo_mintick(0.01);
    }
    void on_source_bar(const Bar&) override {}
};
// An order far below the price.
bool sends_an_order(NativeStrategyHost& host) {
    native_order::Request request;
    request.intent = native_order::Transact{1};
    request.trigger = native_order::Limit{1};
    return host.submit(request).status == native_order::SubmitStatus::Accepted;
}
// A program, and it has an order that waits.
class Program final : public NativeStrategyHost {
public:
    Program() {
        NativeRunSpec spec;
        spec.identity = {"a program", 1};
        spec.input_tf = spec.script_tf = "60";
        spec.tickerid = "TEST:PROGRAM";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.initial_capital = 10000;
        spec.point_value = spec.account_fx = 1;
        spec.price_tick = 0.01;
        require(configure_native(spec).status == NativeSetupStatus::Applied, "the program was not set up");
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (!waits) waits = sends_an_order(*this);
    }
    bool waits = false;
};
// A script whose host sends such an order by itself, beside the script's calls.
class Beside final : public source::PineStrategyHost {
public:
    Beside() {
        configure_pine_strategy(source::PineStrategyConfig());
        set_syminfo_mintick(0.01);
    }
    void on_source_bar(const Bar&) override {
        if (!waits) waits = sends_an_order(*this);
    }
    bool save_script_state(save::Writer&) const override { return true; }
    bool waits = false;
};
void refused_at_once(BacktestEngine& run, const std::string& expected) {
    const auto bars = feed(10);
    const bool begins = run.stream_begin(bars.data(), 10, "60", "60");
    require(begins, "the run did not begin: " + run.last_error());
    std::size_t written = 0;
    save::FileWriter file({"this build", "these settings", 0, run.stream_state_hash()},
                          [&written](std::uint64_t, std::string_view bytes) {
                              written += bytes.size();
                              return std::string();
                          });
    const std::size_t begun = written;
    std::string reason;
    try {
        save::save_run(run, file);
    } catch (const save::Refused& refused) {
        reason = refused.what();
    }
    require(reason == expected, "another reason: " + reason);
    require(written == begun, "a part was written of a run that can't be saved");
}

} // namespace saved_test

int main() {
    using namespace saved_test;
    int failures = 0;
    const auto refusal = [&failures](const char* name, const std::function<void()>& work) {
        try {
            work();
            std::cout << "PASS " << name << '\n';
        } catch (const std::exception& error) {
            ++failures;
            std::cerr << "FAIL " << name << ": " << error.what() << '\n';
        }
    };
    refusal("a script that tells nothing", [] {
        Silent run;
        refused_at_once(run, "the script does not tell what it keeps");
    });
    refusal("a program with an order", [] {
        Program run;
        refused_at_once(run, "only the run of a script is saved, and this is a program");
        require(run.waits, "NOT COMPARED: it has no order");
    });
    refusal("a script with an order that its host has sent", [] {
        Beside run;
        refused_at_once(run, "a program with orders of its own is not saved yet");
        require(run.waits, "NOT COMPARED: it has no order");
    });
    refusal("a run that has heard of one more day off since it was saved", [] {
        const Game game{"", Orders::None, false, 0, Hours::NewYork};
        const auto history = new_york(200, game.chart, game.hours);
        Script run(game), later(game);
        begin(run, history);
        later.add_session_holiday(20250704);
        const auto reason = refused(later, saved(run, 0, LiveReport(run, game)), history);
        require(reason == "the run has other settings or other listed days than when it was saved",
                "another reason: " + reason);
    });
    // The state number behind a load has the driver as it was at the last calculation, out of the file.
    // So the load asks the driver itself. Here only that one knows of another limit for arrays.
    refusal("a run whose driver stands otherwise than when it was saved", [] {
        const Game game{"", Orders::None, false};
        const auto history = feed(200);
        const std::int64_t fewer = 1000;
        Script run(game);
        begin(run, history);
        pf_array_elements_limit_set_checked(&fewer, nullptr, 0);
        Script later(game);
        pf_array_elements_limit_set_checked(nullptr, nullptr, 0);
        const auto reason = refused(later, saved(run, 0, LiveReport(run, game)), history);
        require(reason == "the loaded run does not stand where the saved one stood", "another reason: " + reason);
    });
    // Where a script calculates at every trade, a mark comes ahead of the first one. An order from the
    // last bar of the history trades at the very time of that mark, and the run is saved between the two.
    refusal("an order that trades at the time of the mark ahead of it", [] {
        const Game game{"", Orders::ByName, true, 0, Hours::Always, 60, true};
        const auto bars = feed(202);
        const std::vector<Bar> history(bars.begin(), bars.begin() + 200), coming(bars.begin() + 200, bars.end());
        const auto inputs = inputs_of(game, coming);
        Script whole(game), run(game);
        begin(whole, history);
        take(whole, inputs[0], 0);
        load(run, saved(whole, 1, LiveReport(whole, game)), history);
        const double before = whole.live_position_size();
        for (std::size_t i = 1; i < inputs.size(); ++i) {
            take(whole, inputs[i], i);
            take(run, inputs[i], i);
            require(i > 1 || whole.live_position_size() != before, "NOT COMPARED: the first trade fills no order");
            require(run.stream_state_hash() == whole.stream_state_hash(),
                    "another state number behind input " + std::to_string(i + 1));
        }
    });
    // "Lots and orders by name": a partial strategy.close, a reversal by a close, the entry
    // id of every open lot and the id of every waiting order after the load, and then a
    // strategy.close and a strategy.cancel by these ids.
    for (const auto& game : {Game{"no order", Orders::None, false}, Game{"market orders", Orders::Market, false},
                             Game{"stops and limits", Orders::Exits, false},
                             Game{"lots and orders by name", Orders::ByName, false},
                             Game{"no order, ticks", Orders::None, true},
                             Game{"market orders, ticks", Orders::Market, true},
                             Game{"stops and limits, ticks", Orders::Exits, true},
                             Game{"lots and orders by name, ticks", Orders::ByName, true},
                             Game{"stops and limits under strategy.risk", Orders::Limited, false},
                             Game{"stops and limits under strategy.risk, ticks", Orders::Limited, true},
                             Game{"market orders of a hundred billion units", Orders::Huge, false},
                             Game{"margin calls", Orders::Called, false},
                             Game{"margin calls, ticks", Orders::Called, true},
                             Game{"stops and limits, the curve in a file", Orders::Exits, false, 1},
                             Game{"market orders, the curve in a file, ratios at every 7th", Orders::Market, false, 7},
                             Game{"stops and limits, quarters on an hourly chart", Orders::Exits, false, 0,
                                  Hours::Always, 15},
                             Game{"stops and limits, ticks into quarters", Orders::Exits, true, 0, Hours::Always, 15},
                             Game{"stops and limits, calculated behind every trade", Orders::Exits, true, 0,
                                  Hours::Always, 60, true},
                             Game{"stops and limits, a night and a day session", Orders::Exits, false, 0,
                                  Hours::NightAndDay},
                             Game{"stops and limits, a night and a day session, ticks", Orders::Exits, true, 0,
                                  Hours::NightAndDay},
                             Game{"stops and limits, a night and a day session from quarters", Orders::Exits, false, 0,
                                  Hours::NightAndDay, 15},
                             Game{"no order, days from hours, a Saturday behind a night", Orders::None, false, 0,
                                  Hours::NightAndSaturday, 60, false, "1D", true},
                             Game{"stops and limits, a night and a day session with prices behind its close",
                                  Orders::Exits, false, 0, Hours::NightAndPrints},
                             Game{"stops and limits, hours in New York, ticks", Orders::Exits, true, 0, Hours::NewYork},
                             Game{"no order, hours in New York on Saturdays, too", Orders::None, false, 0,
                                  Hours::Saturdays},
                             Game{"lots and orders by name, days in New York", Orders::ByName, false, 0,
                                  Hours::NewYork, 60, false, "1D"},
                             Game{"lots and orders by name, days in New York, ticks", Orders::ByName, true, 0,
                                  Hours::NewYork, 60, false, "1D"},
                             Game{"lots and orders by name, weeks in New York", Orders::ByName, false, 0,
                                  Hours::NewYork, 60, false, "1W"},
                             // A live day off trades: one daily bar holds it and the day behind.
                             Game{"no order, days in New York from hours, days off trade", Orders::None, false, 0,
                                  Hours::DaysOff, 60, false, "1D", true},
                             Game{"no order, days in New York from hours, all days are listed", Orders::None, false, 0,
                                  Hours::AllDays, 60, false, "1D", true},
                             Game{"no order, weeks in New York from hours, all days are listed", Orders::None, false,
                                  0, Hours::AllDays, 60, false, "1W", true},
                             // Here only the start of the load counts dates, because it has one bar.
                             Game{"no order, days in New York from hours, the bars tell them, too", Orders::None,
                                  false, 0, Hours::KnownDays, 60, false, "1D", true},
                             Game{"no order, days in New York from hours, early bars in the history", Orders::None,
                                  false, 0, Hours::NewYork, 60, false, "1D", true, true},
                             Game{"no order, days in New York from hours, the evening of a day off in the history",
                                  Orders::None, false, 0, Hours::EveningOff, 60, false, "1D", true},
                             Game{"no order, days in New York from hours, a live day off and a Saturday behind it",
                                  Orders::None, false, 0, Hours::OffBeforeSaturday, 60, false, "1D", true},
                             // The run reads such a day at its opening, and so does the load with the history.
                             Game{"no order, weeks in New York from days", Orders::None, false, 0, Hours::NewYork,
                                  kMinutesOfADay, false, "1W", true},
                             Game{"no order, three days in New York from days", Orders::None, false, 0, Hours::NewYork,
                                  kMinutesOfADay, false, "3D", true},
                             // The dates that trade are counted for the chart: by the hours and the
                             // days off, or by the days with bars, of which live ones bring more.
                             Game{"no order, three days in New York from hours", Orders::None, false, 0,
                                  Hours::NewYork, 60, false, "3D", true},
                             Game{"no order, three days in New York from hours, ticks", Orders::None, true, 0,
                                  Hours::NewYork, 60, false, "3D", true},
                             Game{"no order, three days in New York from hours on Saturdays, too", Orders::None,
                                  false, 0, Hours::Saturdays, 60, false, "3D", true}}) {
        try {
            const auto met = play(game);
            const bool good = kThin > 1 || compared(game.orders, met);
            if (!good) ++failures;
            std::cout << (good ? "PASS " : "NOT COMPARED ") << game.name << ": loaded " << met.loads
                      << " times, " << met.positions << " with a position (" << met.turned << " short), " << met.waiting
                      << " with orders, " << met.days_ended << " on a day that had ended early, " << met.ended
                      << " behind the last trade, " << met.grown << " with a larger unit; " << met.trades << " trades, "
                      << met.calls << " live margin calls; the last file has " << met.bytes << " bytes\n";
        } catch (const std::exception& error) {
            ++failures;
            std::cerr << "FAIL " << game.name << ": " << error.what() << '\n';
        }
    }
    return failures;
}
