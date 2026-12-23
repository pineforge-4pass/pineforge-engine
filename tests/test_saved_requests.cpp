// SPDX-License-Identifier: Apache-2.0
// A live run with requests of the chart's own symbol is saved between two inputs, loaded
// into a new strategy and played on beside the run that never stopped. Behind every
// further input both have the same state number. At the end both save the same bytes and
// give the same report. Requests that can't be saved are refused with the reason.
#include "saved_difference.hpp"

#include <pineforge/save/run.hpp>
#include <pineforge/save/strategy.hpp>
#include <pineforge/save/ta.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <functional>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace saved_test {
using namespace pineforge;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kMinute = 60'000, kDay = 1440 * kMinute;
constexpr std::int64_t kStart = 1'736'121'600'000; // Monday, 6 January 2025

// A request as a script writes it.
struct Request {
    const char* timeframe;
    bool array = false; // request.security_lower_tf
    bool lookahead = false, gaps = false, heikinashi = false;
    double last_bars = 0; // calc_bars_count
    bool unknown = false; // of a symbol that isn't there, which the script ignores
    bool made = false;    // while the run goes: inside another one, or its timeframe changes
    bool finer = false;   // of finer bars than those that come in: na, or an empty array
};
constexpr char kUnknown[] = "TEST:GONE";

enum class Hours {
    Always,
    Listed, // a share with trading hours, a short day and a holiday
    Nights, // a day and a night session: the bars tell which trading day a night belongs to
};

// The chart has 60 minutes.
struct Game {
    const char* name;
    std::vector<Request> requests;
    int history = 150, live = 80; // in bars that come in
    std::int64_t minutes = 60;    // of a bar that comes in
    bool ticks = false;
    Hours hours = Hours::Always;
};

// What the script keeps for a request: an average of the requested closes and its value
// at the last whole bar, or the rows of an array.
struct Answer {
    ta::EMA average{3};
    double value = none, whole = none;
    std::vector<double> rows;
    int calculated = 0, emptied = 0;
};

class Script final : public source::PineStrategyHost {
public:
    explicit Script(const Game& game) : requests(game.requests), answers(game.requests.size()) {
        source::PineStrategyConfig config;
        config.commission_value = 0.05;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_metadata("qty_step", 0.001);
        for (const auto& one : requests)
            if (one.unknown) set_symbol_facts(kUnknown, "valid", "false");
        if (game.hours == Hours::Listed) {
            set_syminfo_type("stock");
            set_syminfo_timezone("America/New_York");
            set_syminfo_session("0930-1600");
            add_session_correction(20250115, "0930-1300");
            add_session_holiday(20250120);
        }
        if (game.hours == Hours::Nights) {
            set_syminfo_timezone("Asia/Taipei");
            set_syminfo_session("1500-0500,0845-1345");
        }
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int id = 0; id < static_cast<int>(requests.size()); ++id) {
            const auto& one = requests[id];
            if (one.made) runtime_contexts().enable_history();
            else if (one.unknown) register_security_eval(id, kUnknown, one.timeframe, input_tf_, false, false, true);
            else if (one.array) register_security_lower_tf_eval(id, one.timeframe, input_tf_);
            else register_security_eval(id, one.timeframe, input_tf_, one.lookahead, one.gaps, one.heikinashi);
            if (one.last_bars) limit_security_bars(id, one.last_bars);
        }
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        auto& answer = answers[id];
        ++answer.calculated;
        if (requests[id].array) {
            if (security_lower_tf_sub_bar_index(id) == 0) answer.rows.clear();
            answer.rows.push_back(bar.close);
            return;
        }
        answer.value = security_series_slot_is_new(id) ? answer.average.compute(bar.close)
                                                       : answer.average.recompute(bar.close);
        if (complete) answer.whole = answer.value;
    }
    void clear_security(int id) override {
        answers[id].value = none;
        answers[id].rows.clear();
        ++answers[id].emptied;
    }

    // Trades where the price crosses the mean of all that the requests answer.
    void on_source_bar(const Bar& bar) override {
        double sum = 0;
        int count = 0;
        const auto add = [&](double value) {
            if (std::isnan(value)) return;
            sum += value;
            ++count;
        };
        for (const auto& answer : answers) {
            add(answer.value);
            for (const double row : answer.rows) add(row);
        }
        total += sum;
        const bool over = count && bar.close > sum / count;
        if (over && !above) strategy_entry("long", true);
        if (!over && above) strategy_close("long");
        above = over;
    }

    bool save_script_state(save::Writer& out) const override {
        save::write_members(out, *this);
        return true;
    }
    bool load_script_state(save::Reader& in) override {
        save::read_members(in, *this);
        return true;
    }

    const std::vector<Request> requests;
    std::vector<Answer> answers;
    double total = 0;
    bool above = false;
};

} // namespace saved_test

namespace pineforge::save {

PF_SAVED(saved_test::Answer, average, value, whole, rows, calculated, emptied);
PF_SAVED(saved_test::Script, answers, total, above);
PF_SAVED_NOT(saved_test::Script, requests, "a setting");

} // namespace pineforge::save

namespace saved_test {

void require(bool ok, const std::string& what) {
    if (!ok) throw std::runtime_error(what);
}

using Input = std::function<bool(Script&)>;

std::vector<std::int64_t> times_of(const Game& game) {
    std::vector<std::int64_t> times;
    const auto n = static_cast<std::size_t>(game.history + game.live);
    for (int day = 0; times.size() < n; ++day) {
        const auto trade = [&](int from, int until) {
            for (std::int64_t minute = from; minute < until && times.size() < n; minute += game.minutes)
                times.push_back(kStart + day * kDay + minute * kMinute);
        };
        if (game.hours == Hours::Always) trade(0, 1440);
        else if (day % 7 > 4) continue;
        // From 9:30 in New York to 16:00, to 13:00 on the 15th and not at all on the 20th.
        else if (game.hours == Hours::Listed) trade(870, day == 14 ? 870 : day == 9 ? 1080 : 1260);
        // From 8:45 in Taipei to 13:45 and from 15:00 to 5:00, which is the next day of trading.
        else {
            trade(45, 345);
            trade(420, 1260);
        }
    }
    return times;
}

std::vector<Bar> feed(const Game& game) {
    std::mt19937 random(7);
    std::vector<Bar> bars;
    double price = 100;
    for (const auto time : times_of(game)) {
        Bar bar{price, price, price, price, 0, time};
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

std::vector<Input> inputs_of(const Game& game, const std::vector<Bar>& bars) {
    std::vector<Input> inputs;
    std::uint64_t sequence = 0;
    const std::int64_t length = game.minutes * kMinute;
    for (const auto& bar : bars) {
        if (!game.ticks) {
            inputs.push_back([bar](Script& run) { return run.stream_push_bar(bar); });
            continue;
        }
        const double prices[] = {bar.open, bar.high, bar.low, bar.close};
        for (int k = 0; k < 4; ++k) {
            const TradeTick tick{bar.timestamp + k * length / 4, ++sequence, prices[k], bar.volume / 4};
            inputs.push_back([tick](Script& run) { return run.stream_push_tick(tick); });
        }
        const std::int64_t end = bar.timestamp + length;
        inputs.push_back([end](Script& run) { return run.stream_advance_time(end); });
    }
    return inputs;
}

void begin(Script& run, const Game& game, const std::vector<Bar>& history) {
    const bool begun = run.stream_begin(history.data(), static_cast<int>(history.size()),
                                        std::to_string(game.minutes), "60");
    require(begun, "the run did not begin: " + run.last_error());
}
void take(Script& run, const Input& input, std::size_t place) {
    const bool taken = input(run) && run.last_error().empty();
    require(taken, "input " + std::to_string(place) + " was not taken: " + run.last_error());
}

// Without the state number, which is compared by itself. The small blocks cut each kind
// of value somewhere.
std::string saved(const Script& run, std::size_t place) {
    save::FileWriter file({"this build", "these settings", place, 0}, {}, 61);
    save::save_run(run, file);
    return file.finish();
}
void load(Script& run, const Game& game, const std::string& bytes, const std::vector<Bar>& history) {
    save::FileReader file(bytes);
    save::load_run(run, history.data(), static_cast<int>(history.size()), std::to_string(game.minutes), "60", file);
    file.done();
}

// The first byte of two files that differs, and the part of the state that it lies in.
std::string difference_of_files(const std::string& one, const std::string& other) {
    if (one == other) return "\n    both save the same bytes";
    std::size_t at = 0, begin = 0;
    while (at < std::min(one.size(), other.size()) && one[at] == other[at]) ++at;
    std::string part = "head";
    for (const char* name : {"curve", "driver", "engine", "host", "script"}) {
        const auto found = one.rfind(name, at);
        if (found == std::string::npos || found < begin) continue;
        begin = found;
        part = name;
    }
    return "\n    " + std::to_string(at - begin) + " bytes behind the name of the part " + part + "\n    "
        + around(one, at) + "\n    " + around(other, at);
}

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

bool same(double a, double b) { return std::memcmp(&a, &b, sizeof a) == 0; }

// The first thing that differs, or nothing.
std::string difference_of_reports(const ReportC& a, const ReportC& b) {
    if (a.trades_len != b.trades_len || !same(a.net_profit, b.net_profit)) return "the number of trades or the profit";
    for (int i = 0; i < a.trades_len; ++i) {
        const TradeC &x = a.trades[i], &y = b.trades[i];
        if (x.entry_time != y.entry_time || x.exit_time != y.exit_time || !same(x.entry_price, y.entry_price)
            || !same(x.exit_price, y.exit_price) || !same(x.pnl, y.pnl) || !same(x.max_runup, y.max_runup))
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

std::string play(const Game& game) {
    const auto bars = feed(game);
    const std::vector<Bar> history(bars.begin(), bars.begin() + game.history);
    const auto inputs = inputs_of(game, {bars.begin() + game.history, bars.end()});

    // The run that never stops. Saving must not touch it, so a second one is never saved.
    Script whole(game), untouched(game);
    begin(whole, game, history);
    begin(untouched, game, history);
    require(whole.chart_day_partition_installed() == (game.hours == Hours::Nights), "NOT COMPARED: the days of the chart");
    const auto at_first = whole.answers;
    std::vector<std::uint64_t> numbers{untouched.stream_state_hash()};
    std::vector<std::string> files{saved(whole, 0)};
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        take(whole, inputs[i], i);
        take(untouched, inputs[i], i);
        numbers.push_back(untouched.stream_state_hash());
        files.push_back(saved(whole, i + 1));
        require(whole.stream_state_hash() == numbers.back(), "saving changed the run at input " + std::to_string(i));
    }
    for (std::size_t i = 0; i < at_first.size(); ++i) {
        const int live = whole.answers[i].calculated - at_first[i].calculated;
        require((live > 0) != (game.requests[i].unknown || game.requests[i].finer),
                "request " + std::to_string(i) + " was calculated live " + std::to_string(live) + " times");
    }
    const Report report(whole);
    require(whole.closed_trade_count() > 1, "the run has no trades");

    std::size_t loads = 0;
    for (std::size_t stop = 0; stop <= inputs.size(); stop += game.ticks ? 3 : 1) {
        const auto wrong = [&](const char* what, std::size_t place, const Script& run) {
            throw std::runtime_error("saved behind input " + std::to_string(stop) + ", " + what + " behind input "
                                     + std::to_string(place) + difference_of_files(files[place], saved(run, place)));
        };
        // Every tenth is played to the end. For the others the same bytes after a while are
        // enough: they are the same state, and the same inputs follow.
        const std::size_t end = loads++ % 10 ? std::min(inputs.size(), stop + 25) : inputs.size();
        Script run(game);
        load(run, game, files[stop], history);
        if (saved(run, stop) != files[stop]) wrong("other bytes", stop, run);
        if (run.stream_state_hash() != numbers[stop]) wrong("another state number", stop, run);
        for (std::size_t i = stop; i < end; ++i) {
            take(run, inputs[i], i);
            if (run.stream_state_hash() != numbers[i + 1]) wrong("another state number", i + 1, run);
            if (i == stop && saved(run, i + 1) != files[i + 1]) wrong("other bytes", i + 1, run);
        }
        if (saved(run, end) != files[end]) wrong("other bytes", end, run);
        if (end < inputs.size()) continue;
        const Report other(run);
        const auto differs = difference_of_reports(report.data, other.data);
        require(differs.empty(), "saved behind input " + std::to_string(stop) + ", the report differs: " + differs);
    }
    return "loaded " + std::to_string(loads) + " times, " + std::to_string(whole.closed_trade_count())
        + " trades, the last file has " + std::to_string(files.back().size()) + " bytes";
}

std::string refused(const Game& game, bool finer_feed, const std::string& reason) {
    const auto bars = feed(game);
    Script run(game);
    if (finer_feed) {
        Game finer = game;
        finer.minutes = 15;
        finer.history *= 4;
        finer.live *= 4;
        const auto rows = feed(finer);
        require(run.set_aux_security_feed(rows.data(), static_cast<int>(rows.size()), "15"), run.last_error());
    }
    begin(run, game, bars);
    try {
        saved(run, 0);
    } catch (const save::Refused& found) {
        require(found.what() == reason, std::string("refused with the reason: ") + found.what());
        return "refused";
    }
    throw std::runtime_error("the run was saved");
}

} // namespace saved_test

int main() {
    using namespace saved_test;
    int failures = 0;
    const auto run = [&failures](const std::string& name, const std::function<std::string()>& work) {
        try {
            const auto found = work();
            std::cout << "PASS " << name << ": " << found << '\n';
        } catch (const std::exception& error) {
            ++failures;
            std::cerr << "FAIL " << name << ": " << error.what() << '\n';
        }
    };

    std::vector<Request> of_hours(15);
    for (auto& one : of_hours) one.timeframe = "240";
    of_hours[1].lookahead = true;
    of_hours[2].gaps = true;
    of_hours[3].heikinashi = true;
    of_hours[4].last_bars = 20;
    of_hours[5].timeframe = "D";
    of_hours[6].timeframe = "2D";
    of_hours[7].timeframe = "W";
    of_hours[8].timeframe = "90";
    of_hours[9].timeframe = "D";
    of_hours[9].lookahead = true;
    of_hours[10].timeframe = "15";
    of_hours[10].array = of_hours[10].finer = true;
    of_hours[11].timeframe = ""; // the chart's own
    of_hours[12].timeframe = "60";
    of_hours[12].heikinashi = true;
    of_hours[13].lookahead = of_hours[13].gaps = true;
    of_hours[14].timeframe = "90"; // it can end inside a bar of the chart
    of_hours[14].lookahead = true;
    of_hours.push_back({"60", true});

    // Four bars that come in make one bar of the chart, so a run also stops inside it.
    auto of_quarters = of_hours;
    of_quarters[10].finer = false;
    of_quarters[4].last_bars = 5;
    of_quarters[7].timeframe = "30";
    of_quarters[8].timeframe = "30";
    of_quarters[8].lookahead = true;
    of_quarters.push_back({"30", true});
    of_quarters.push_back({"30", false, false, true});

    Request unknown{"240"}, made{"240"};
    unknown.unknown = true;
    made.made = true;

    // In each of them the days and the week that are asked for end while the run is live.
    for (const auto& game : {Game{"bars of the chart", of_hours},
                             Game{"four bars for one of the chart", of_quarters, 200, 120, 15},
                             Game{"trades", of_hours, 150, 40, 60, true},
                             Game{"trades, four bars for one of the chart", of_quarters, 270, 40, 15, true},
                             Game{"trading hours and listed days", of_hours, 45, 60, 60, false, Hours::Listed},
                             Game{"a day and a night session", of_hours, 150, 80, 60, false, Hours::Nights},
                             Game{"a symbol that isn't there", {unknown, Request{"240"}}}})
        run(game.name, [&game] { return play(game); });

    run("a request inside another one, or one that changes", [&] {
        return refused({"", {made}}, false,
                       "a run with a request inside another one, or with requests that change their symbol or "
                       "timeframe, is not saved yet");
    });
    run("a feed of finer bars", [&] {
        return refused({"", {Request{"240"}}}, true, "a run with a feed of finer bars is not saved yet");
    });
    return failures;
}
