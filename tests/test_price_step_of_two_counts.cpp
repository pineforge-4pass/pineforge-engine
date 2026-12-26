// SPDX-License-Identifier: Apache-2.0
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <exception>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// TradingView's manual, "Chart information": syminfo.mintick = syminfo.minmove / syminfo.pricescale. A symbol's record
// can have these two counts and no mintick. Its script reads their step then, the one that its orders are filled by,
// and not the 0.01 of a symbol that nobody has described. All prices are made up. Each expected value is reckoned by
// hand from that one line.

namespace {
using namespace pineforge;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
int failures = 0;

void expect(const std::string& what, double got, double wanted, double beside = 0) {
    if (std::isnan(wanted) ? std::isnan(got) : std::abs(got - wanted) <= beside) return;
    ++failures;
    std::cerr << std::setprecision(17) << "FAIL " << what << ": expected " << wanted << ", got " << got << '\n';
}

// The numbers of a record as a file has them. An empty text stands for one that isn't there.
struct Record {
    std::string pricescale, minmove, mintick;
};

struct Script final : source::PineStrategyHost {
    std::function<void(Script&, int, const Bar&)> calls;
    bool asks = false;                        // for the bars of another symbol
    double on_chart = none, of_other = none;  // syminfo.mintick at the last bar of each

    explicit Script(const Record& record) {
        source::PineStrategyConfig config;
        config.initial_capital = 10'000;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 10;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_pointvalue(1);
        set_syminfo_string("currency", "USD");
        set_syminfo_metadata("qty_step", 0.01);
        name(record);
    }
    void name(const Record& record) {
        if (!record.pricescale.empty()) set_syminfo_metadata("pricescale", std::stod(record.pricescale));
        if (!record.minmove.empty()) set_syminfo_metadata("minmove", std::stod(record.minmove));
        if (!record.mintick.empty()) set_syminfo_mintick(std::stod(record.mintick));
    }
    // It has the chart's bars.
    void ask_for_another(const Record& record, const std::vector<Bar>& bars) {
        asks = true;
        std::vector<std::int64_t> closes;
        for (const auto& bar : bars) closes.push_back(bar.timestamp + 60'000);
        bool taken = set_symbol_feed("TEST:OTHER", "1", bars.data(), closes.data(), static_cast<int>(bars.size()));
        using Fact = std::pair<const char*, std::string>;
        for (const auto& [field, text] : {Fact{"pricescale", record.pricescale}, Fact{"minmove", record.minmove},
                                          Fact{"mintick", record.mintick}})
            if (!text.empty()) taken = set_symbol_facts("TEST:OTHER", field, text) && taken;
        if (!taken) throw std::runtime_error("the other symbol is refused: " + last_error());
    }

    void configure_security_evaluators() override {
        if (asks) register_security_eval(0, "TEST:OTHER", "1", "1", false, false, false);
    }
    void evaluate_security(int, const Bar&, bool) override { of_other = syminfo_mintick_; }
    void on_source_bar(const Bar& bar) override {
        on_chart = syminfo_mintick_;
        if (calls) calls(*this, pine_bar_index(), bar);
    }

    using PineStrategyHost::current_equity;
    using PineStrategyHost::default_entry_qty;
    using PineStrategyHost::open_profit;
    using PineStrategyHost::round_to_mintick;
};

struct Prices {
    double open, high, low, close;
};

std::vector<Bar> minutes(const std::vector<Prices>& all) {
    std::vector<Bar> bars;
    for (const auto& [open, high, low, close] : all)
        bars.push_back({open, high, low, close, 1, 1'893'456'000'000 + 60'000 * std::int64_t(bars.size())});
    return bars;
}

std::vector<Bar> flat(double price) { return minutes(std::vector<Prices>(3, {price, price, price, price})); }

void play(Script& script, const std::vector<Bar>& bars) {
    script.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    if (script.last_run_status() != 0 || !script.last_error().empty())
        throw std::runtime_error("NOT COMPARED, the run ends with " + script.last_error());
}

void what_a_script_reads() {
    const struct {
        const char* what;
        Record record;
        double chart, other;
    } rows[] = {
        {"100 and 5", {"100", "5", ""}, 0.05, 0.05},
        {"100000 and 1", {"100000", "1", ""}, 0.00001, 0.00001},
        {"100 and 1", {"100", "1", ""}, 0.01, 0.01},
        // The number itself goes first.
        {"0.25", {"", "", "0.25"}, 0.25, 0.25},
        {"100 and 5 beside 0.25", {"100", "5", "0.25"}, 0.25, 0.25},
        // One count tells no step, nor does a part of one.
        {"100 alone", {"100", "", ""}, 0.01, none},
        {"5 alone", {"", "5", ""}, 0.01, none},
        {"100 and a half", {"100", "0.5", ""}, 0.01, none},
        {"nothing", {}, 0.01, none},
    };
    const auto bars = flat(100);
    for (const auto& row : rows) {
        Script chart(row.record);
        play(chart, bars);
        expect(row.what + std::string(", on the chart"), chart.on_chart, row.chart);
        Script request({"", "", "0.5"});
        request.ask_for_another(row.record, bars);
        play(request, bars);
        expect(row.what + std::string(", of another symbol"), request.of_other, row.other);
        expect(row.what + std::string(", on the chart beside it"), request.on_chart, 0.5);
    }

    // A program that hands run() the whole record of its symbol names the step in it.
    Script whole({"100", "5", ""});
    SymInfo symbol;
    symbol.mintick = 0.5;
    whole.run(bars.data(), 3, "1", "1", InputsMap{}, symbol);
    expect("100 and 5 beside a whole record", whole.last_error().empty() ? whole.on_chart : none, 0.5);
}

// Each run goes by what its handle was told last.
void one_run_after_another() {
    Script script({"100", "5", ""});
    const auto bars = flat(100);
    play(script, bars);
    expect("100 and 5 at first", script.on_chart, 0.05);
    script.name({"100000", "1", ""});
    play(script, bars);
    expect("100000 and 1 behind them", script.on_chart, 0.00001);
    script.name({"", "", "0.25"});
    play(script, bars);
    expect("0.25 behind both", script.on_chart, 0.25);
}

void a_stop_ten_steps_away() {
    const struct {
        const char* what;
        Record record;
        double close, stop;
    } rows[] = {{"100 and 5", {"100", "5", ""}, 100, 99.5}, {"100000 and 1", {"100000", "1", ""}, 1.08435, 1.08425}};
    for (const auto& [what, record, close, stop] : rows) {
        Script script(record);
        script.calls = [](Script& s, int bar, const Bar& now) {
            if (bar != 0) return;
            s.strategy_entry("L", true, none, none, 1);
            s.strategy_exit("X", "L", none, now.close - 10 * s.on_chart);
        };
        // The second bar stays two steps above the stop, the third one goes two steps below it.
        const double two = (close - stop) / 5, above = stop + two, below = stop - two;
        play(script, minutes({{close, close, close, close}, {close, close, above, above},
                              {above, above, below, below}}));
        const std::string name = std::string("the stop with ") + what;
        expect(name + ", trades", script.closed_trade_count(), 1);
        if (script.closed_trade_count() != 1) continue;
        const auto trade = script.get_trade(0);
        expect(name + ", its price", trade.exit_price, stop, 1e-12);
        expect(name + ", its bar", trade.exit_bar_index, 2);
    }
}

// Ten percent of 10000 are 1000, and 1000 / 1.08435 = 922.211...: 922.21 in steps of 0.01.
void a_share_of_the_equity() {
    Script script({"100000", "1", ""});
    double asked = none;
    script.calls = [&](Script& s, int bar, const Bar& now) {
        if (bar != 0) return;
        asked = s.default_entry_qty(now.close);
        s.strategy_entry("L", true);
    };
    play(script, flat(1.08435));
    expect("strategy.default_entry_qty()", asked, 922.21, 1e-9);
    expect("the size of the first trade", script.live_position_size(), 922.21, 1e-9);
}

// 1000 units, bought at 1.08 on the second bar and held at a close of 1.08435 on the third, have won 4.35.
void an_open_position() {
    Script script({"100000", "1", ""});
    double profit = none, equity = none, rounded = none;
    script.calls = [&](Script& s, int bar, const Bar& now) {
        if (bar == 0) s.strategy_entry("L", true, none, none, 1000);
        if (bar != 2) return;
        profit = s.open_profit(now.close);
        equity = s.current_equity() + profit;
        rounded = s.round_to_mintick(1.084354);
    };
    constexpr double from = 1.08, to = 1.08435;
    play(script, minutes({{from, from, from, from}, {from, from, from, from}, {from, to, from, to}, {to, to, to, to}}));
    expect("strategy.openprofit", profit, 4.35, 1e-9);
    expect("strategy.equity", equity, 10'004.35, 1e-9);
    expect("math.round_to_mintick()", rounded, 1.08435, 1e-12);
    ReportC report{};
    script.fill_report(&report);
    expect("the report's equity", report.equity_curve_len > 2 ? report.equity_curve[2].equity : none, 10'004.35, 1e-9);
    BacktestEngine::free_report(&report);
}

// With its mintick told beside the two counts the same run comes to the same state, in every part of it.
void the_same_run() {
    for (const auto& [counts, mintick] : {std::pair{Record{"100000", "1", ""}, "0.00001"},
                                          std::pair{Record{"100", "5", ""}, "0.05"}}) {
        std::uint64_t states[2];
        for (const bool told : {false, true}) {
            Script script({counts.pricescale, counts.minmove, told ? mintick : ""});
            script.calls = [](Script& s, int bar, const Bar& now) {
                if (bar == 0) s.strategy_entry("L", true);
                s.strategy_exit("X", "L", none, now.close - 10 * s.on_chart);
            };
            play(script, minutes({{1.1, 1.1, 1.1, 1.1}, {1.1, 1.13427, 1.1, 1.13427}, {1.13427, 1.2, 1.13427, 1.2}}));
            states[told] = script.broker_state_hash();
        }
        if (states[0] == states[1]) continue;
        ++failures;
        std::cerr << "FAIL the state of a run with " << counts.pricescale << " and " << counts.minmove
                  << " isn't that of the same one with " << mintick << " beside them\n";
    }
}

// A live run reads it on its history and on what comes after, and nobody is told that the step is missing.
void live() {
    Script script({"100", "5", ""});
    const auto bars = flat(100);
    const bool begun = script.stream_begin(bars.data(), 2, "1", "1");
    expect("a live run, its history", script.on_chart, 0.05);
    script.on_chart = none;
    const bool went_on = begun && script.stream_push_bar(bars[2]);
    expect("a live run, its first live bar", script.on_chart, 0.05);
    const bool ended = went_on && script.stream_end();
    const std::string warnings = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
    if (ended && script.last_error().empty() && warnings == "[]") return;
    ++failures;
    std::cerr << "FAIL the live run: error '" << script.last_error() << "', warnings " << warnings << '\n';
}
} // namespace

int main() {
    for (const auto scene : {what_a_script_reads, one_run_after_another, a_stop_ten_steps_away, a_share_of_the_equity,
                             an_open_position, the_same_run, live}) {
        try {
            scene();
        } catch (const std::exception& error) {
            ++failures;
            std::cerr << "FAIL " << error.what() << '\n';
        }
    }
    return failures ? 1 : 0;
}
