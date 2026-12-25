// SPDX-License-Identifier: Apache-2.0
// The report of a converted script shows a trade that closed at a price of exactly 0 with no
// profit, long or short. In its figures such a trade counts, but neither as a winner nor as a loser,
// and what it has made is left out. TradingView's report does the same (recorded; the prices here
// are made up). What the script reads and the money of the account keep it.
// Beside a replay file the rows show it, too: whoever reads that file adds them up to that money.
// A live run that was saved and loaded shows its trades like one that never stopped.
//
// Red before: the report showed what the two trades have made, -18 and 10.
#include <pineforge/save/run.hpp>
#include <pineforge/save/strategy.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/trade_text_source.hpp>

#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace {
using namespace pineforge;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

int failures = 0;

void expect(const std::string& run, const std::string& what, double got, double expected) {
    if (got == expected) return;
    std::cerr << "FAIL " << run << ", " << what << ": expected " << expected << ", got " << got << '\n';
    ++failures;
}
void require(bool met, const std::string& what) {
    if (!met) throw std::runtime_error(what + "; NOT COMPARED");
}

// An order trades at the next price. Each one is for two units and pays 1 for each of them.
struct Script final : source::PineStrategyHost {
    // What the script reads at the last price, while its last two units are held.
    struct Read {
        double first = none, first_percent = none, second = none, won = none, lost = none, net = none;
        int winners = -1, losers = -1;
    } read;

    Script() {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 1000;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = 1;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }
    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) strategy_entry("A", true, none, none, 2);
        if (bar == 1) strategy_close("A");
        if (bar == 2) strategy_entry("B", false, none, none, 2);
        if (bar == 3) strategy_close("B");
        if (bar == 4) strategy_entry("C", true, none, none, 2);
        if (bar == 5) strategy_close("C");
        if (bar == 6) strategy_entry("D", true, none, none, 2);
        if (bar == 7) strategy_close("D");
        if (bar == 8) strategy_entry("E", true, none, none, 2);
        if (bar == 10)
            read = {closed_trade_profit(0), closed_trade_profit_percent(0), closed_trade_profit(1), gross_profit(),
                    gross_loss(), net_profit(), won_trades(), lost_trades()};
    }
    // It keeps nothing of its own.
    bool save_script_state(save::Writer&) const override { return true; }
    bool load_script_state(save::Reader&) override { return true; }
};

std::vector<Bar> chart() {
    std::vector<Bar> bars;
    // A: 7 to 0, B: 7 to 0 (short), C: 3 to 6, D: 3 to 2, E: bought at 2 and held.
    for (const double price : {7, 7, 0, 7, 0, 3, 6, 3, 2, 2, 2})
        bars.push_back({price, price, price, price, 1,
                        1'736'121'600'000 + static_cast<std::int64_t>(bars.size()) * 60'000});
    return bars;
}

// The figures of one group of trades, worked out by hand.
struct Group {
    int trades, winners, losers;
    double won, lost, net;
};
void compare(const std::string& run, const std::string& name, const pf_trade_stats_t& got, const Group& expected) {
    expect(run, name + ": trades", got.num_trades, expected.trades);
    expect(run, name + ": winners", got.num_wins, expected.winners);
    expect(run, name + ": losers", got.num_losses, expected.losers);
    expect(run, name + ": even trades", got.num_even, expected.trades - expected.winners - expected.losers);
    expect(run, name + ": gross profit", got.gross_profit, expected.won);
    expect(run, name + ": gross loss", got.gross_loss, expected.lost);
    expect(run, name + ": net profit", got.net_profit, expected.net);
}

// `made`: the rows show what every trade has made.
void look_at(const std::string& name, Script& run, bool made) {
    require(run.last_error().empty() && run.closed_trade_count() == 4,
            name + ": " + std::to_string(run.closed_trade_count()) + " closed trades. " + run.last_error());
    struct Report {
        ReportC data{};
        ~Report() { BacktestEngine::free_report(&data); }
    } report;
    run.fill_report(&report.data);
    const auto& data = report.data;
    require(data.trades_len == 5 && data.trades[4].open_at_end, name + ": the report has other rows");

    // Costs with the entry fee: 16, 16, 8, 8. A loses 14 and B wins 14, less 4 of fees each.
    const double profit[] = {made ? -18. : 0., made ? 10. : 0., 2, -6};
    const double percent[] = {made ? -112.5 : 0., made ? 62.5 : 0., 25, -75};
    const report::EngineReportTradeSourceV1 rows(run);
    for (std::size_t i = 0; i < std::size(profit); ++i) {
        const std::string trade = "trade " + std::to_string(i + 1);
        expect(name, trade + ", profit", data.trades[i].pnl, profit[i]);
        expect(name, trade + ", percent", data.trades[i].pnl_pct, percent[i]);
        expect(name, trade + ", profit from the row reader", rows.at(i).value.pnl, profit[i]);
        expect(name, trade + ", percent from the row reader", rows.at(i).value.pnl_pct, percent[i]);
    }

    // The two units held have paid 2, which stand among the losses.
    const auto& all = data.metrics.all;
    compare(name, "all", all, made ? Group{4, 2, 2, 12, 26, -14} : Group{4, 1, 1, 2, 8, -6});
    compare(name, "long", data.metrics.longs, made ? Group{3, 1, 2, 2, 26, -24} : Group{3, 1, 1, 2, 8, -6});
    compare(name, "short", data.metrics.shorts, made ? Group{1, 1, 0, 10, 0, 10} : Group{1, 0, 0, 0, 0, 0});
    expect(name, "average trade", all.avg_trade, made ? -3.5 : -1.5);
    expect(name, "average percent", all.avg_trade_pct, made ? -25 : -12.5);
    expect(name, "average loss", all.avg_loss, made ? 13 : 8);
    expect(name, "largest loss", all.largest_loss, made ? 18 : 6);
    expect(name, "share of winners", all.percent_profitable, made ? 50 : 25);
    expect(name, "fees paid", all.commission_paid, 18);

    // The money of the account, and what the script reads.
    expect(name, "net profit of the account", data.net_profit, -14);
    expect(name, "strategy.closedtrades.profit(0)", run.read.first, -18);
    expect(name, "strategy.closedtrades.profit_percent(0)", run.read.first_percent, -112.5);
    expect(name, "strategy.closedtrades.profit(1)", run.read.second, 10);
    expect(name, "strategy.grossprofit", run.read.won, 12);
    expect(name, "strategy.grossloss", run.read.lost, 26);
    expect(name, "strategy.netprofit", run.read.net, -14);
    expect(name, "strategy.wintrades", run.read.winners, 2);
    expect(name, "strategy.losstrades", run.read.losers, 2);
}

void play(const std::string& name, bool replay) {
    struct Folder {
        std::string name = "close-at-zero-XXXXXX";
        Folder() { require(::mkdtemp(name.data()) != nullptr, "no folder for the replay file"); }
        ~Folder() {
            std::error_code ignored;
            std::filesystem::remove_all(name, ignored);
        }
    } folder;
    Script run;
    if (replay)
        require(run.set_report_replay_v1((folder.name + "/replay.ndjson").c_str(), "close-at-zero") == 0,
                "the replay file was refused");
    const auto bars = chart();
    run.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    look_at(name, run, replay);
}

// Saved behind the first four prices, when A has closed at 0 and B is held.
void save_and_load() {
    const auto bars = chart();
    constexpr int begun = 4;
    Script stayed, loaded;
    require(stayed.stream_begin(bars.data(), begun, "1", "1"), "the live run did not begin: " + stayed.last_error());
    save::FileWriter file({"this build", "these settings", 0, 0});
    save::save_run(stayed, file);
    const std::string bytes = file.finish();
    save::FileReader state(bytes);
    save::load_run(loaded, bars.data(), begun, "1", "1", state);
    state.done();
    for (auto* run : {&stayed, &loaded}) {
        const std::string name = run == &stayed ? "a live run" : "a live run that was saved and loaded";
        for (std::size_t i = begun; i < bars.size(); ++i)
            require(run->stream_push_bar(bars[i]), name + ": a price was refused: " + run->last_error());
        require(run->stream_end(false), name + " did not end: " + run->last_error());
        look_at(name, *run, false);
    }
}
}  // namespace

int main() {
    for (const auto& part : {+[] { play("a run", false); }, +[] { play("a run with a replay file", true); },
                             +[] { save_and_load(); }}) {
        try {
            part();
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << error.what() << '\n';
            ++failures;
        }
    }
    return failures ? 1 : 0;
}
