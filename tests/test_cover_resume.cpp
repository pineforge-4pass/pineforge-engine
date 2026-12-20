// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr int boundary = 4;
constexpr int length = 18;
using Hashes = std::vector<std::uint64_t>;

void require(bool ok, const std::string& reason) {
    if (!ok) throw std::runtime_error(reason);
}

void size(const char* field, std::int64_t actual, std::int64_t expected) {
    if (actual != expected)
        throw std::runtime_error(std::string("NOT COMPARED ") + field + " "
                                 + std::to_string(actual) + "/" + std::to_string(expected));
}

std::vector<Bar> feed() {
    std::vector<Bar> bars;
    for (int i = 0; i < length; ++i)
        bars.push_back({61, 62, 60, 61, 1, (i + 1) * 60'000LL});
    bars[5].low = 57;
    bars[7].high = 69;
    bars[10].open = bars[10].high = 63;
    bars[12].open = bars[12].high = 65;
    bars[15].open = bars[15].low = 58;
    return bars;
}

struct Script final : source::PineStrategyHost {
    explicit Script(bool recalculate, std::vector<std::string> names)
        : absent(std::move(names)) {
        source::PineStrategyConfig config;
        config.calc_on_order_fills = recalculate;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "paper:bobbin");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
        set_broker_state_hash_recording(true);
    }

    std::vector<std::string> absent;
    std::vector<double> positions;
    std::vector<int> calculations;

    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        calculations.push_back(i);
        if (static_cast<int>(positions.size()) == i) positions.push_back(live_position_size());
        if (i == 0) {
            for (const auto& id : absent) {
                strategy_exit("guard" + id, id, 62, 60);
            }
        }
        if (i == boundary) strategy_entry("thread3", true, 59, none, 2);
        if (i >= boundary && i <= 8)
            strategy_exit("half", "thread3", i < 6 ? 73 : 67, 49, none, none, none, 50);
        if (i == 9) strategy_close("thread3");
        if (i == 11) strategy_entry("thread14", false, none, none, 1);
        if (i == 14) strategy_close("thread14");
        const auto held = native_open_lots(bar.close);
        if (i == 5 || i == 7 || i == 12) {
            size("lots after fill", held.size(), 1);
            const auto& lot = held.front();
            require(lot.signed_units == live_position_size(), "lot and position disagree");
            if (i == 12)
                require(lot.entry_label == "thread14" && lot.entry_bar_index == 12
                        && lot.entry_price == 65, "wrong short lot");
            else
                require(lot.entry_label == "thread3" && lot.entry_bar_index == 5
                        && lot.entry_price == 59, "wrong long lot");
        }
    }
};

struct Report {
    ReportC data{};
    ~Report() { BacktestEngine::free_report(&data); }
};

Hashes play(Script& script, const std::vector<Bar>& bars, Report& report) {
    const int n = static_cast<int>(bars.size());
    script.run(bars.data(), n, "1", "1");
    require(!script.last_run_status() && script.last_error().empty(),
            "NOT COMPARED status " + std::to_string(script.last_run_status())
            + "/0, error '" + script.last_error() + "'/''");
    size("observed bars", script.positions.size(), n);
    size("pending orders", script.pending_order_count(), 0);
    size("remaining lots", script.native_open_lots(bars.back().close).size(), 0);
    require(script.live_position_size() == 0, "position did not finish flat");
    script.fill_report(&report.data);
    const auto& data = report.data;
    size("script bars", data.script_bars_processed, n);
    size("broker hashes", data.broker_state_hash_len, n);
    require(data.broker_state_hash, "NOT COMPARED broker hashes missing/required");
    require(data.broker_state_hash[n - 1] == script.broker_state_hash(),
            "last broker hash differs from the report");
    return {data.broker_state_hash, data.broker_state_hash + n};
}

struct Checkpoint {
    std::vector<Bar> prefix;
    std::vector<std::string> names;
    Hashes hashes;
};

Checkpoint save(const std::vector<Bar>& bars, const std::vector<std::string>& names, bool recalculate) {
    Checkpoint point{{bars.begin(), bars.begin() + boundary}, names, {}};
    Script first(recalculate, names);
    Report report;
    point.hashes = play(first, point.prefix, report);
    size("absent names", first.absent.size(), 17);
    size("checkpoint trades", report.data.trades_len, 0);
    require(first.positions == std::vector<double>(boundary, 0), "checkpoint was not flat throughout");
    return point;
}

auto fields(const TradeC& t) {
    return std::tie(t.entry_time, t.exit_time, t.entry_price, t.exit_price, t.pnl, t.pnl_pct,
                    t.is_long, t.max_runup, t.max_drawdown, t.qty, t.commission,
                    t.entry_bar_index, t.exit_bar_index, t.open_at_end);
}

void expected_trade(const Script& s, const ReportC& report, int index, bool buy,
                    const std::string& entry, int open, double from,
                    const std::string& exit, int close, double to) {
    const auto trade = s.closed_trade(index);
    const auto& row = report.trades[index];
    require(trade.entry_id == entry && trade.exit_id == exit && !trade.open_at_end
            && trade.is_long == buy && trade.qty == 1 && trade.entry_bar_index == open
            && trade.exit_bar_index == close && trade.entry_price == from && trade.exit_price == to,
            "expected " + entry + " to " + exit + ", got " + trade.entry_id + " to " + trade.exit_id);
    require(row.entry_time == (open + 1) * 60'000LL && row.exit_time == (close + 1) * 60'000LL
            && row.entry_bar_index == open && row.exit_bar_index == close && row.qty == 1
            && row.entry_price == from && row.exit_price == to && row.is_long == buy && !row.open_at_end
            && row.commission == 0 && row.pnl == (buy ? to - from : from - to),
            "wrong reported sale for " + entry);
}

void check_result(const Script& s, const ReportC& report, const std::vector<int>& extra) {
    size("closed trades", s.closed_trade_count(), 3);
    size("total trades", report.total_trades, 3);
    size("report trades", report.trades_len, 3);
    size("equity points", report.equity_curve_len, length);
    require(report.trades && report.equity_curve, "NOT COMPARED report data missing/required");
    expected_trade(s, report, 0, true, "thread3", 5, 59, "half", 7, 67);
    // strategy.close("thread3") closed the second half.
    expected_trade(s, report, 1, true, "thread3", 5, 59, "Close entry(s) order thread3", 10, 63);
    // Rule 5: the trade shows the close target, just as for thread3.
    expected_trade(s, report, 2, false, "thread14", 12, 65, "Close entry(s) order thread14", 15, 58);
    require(report.net_profit == 19, "net profit " + std::to_string(report.net_profit) + "/19");
    require(s.positions == std::vector<double>{0, 0, 0, 0, 0, 2, 2, 1, 1, 1, 0, 0, -1, -1, -1, 0, 0, 0},
            "wrong position after a fill");
    std::vector<int> calls = extra;
    for (int i = 0; i < length; ++i) calls.push_back(i);
    std::sort(calls.begin(), calls.end());
    size("calculations", s.calculations.size(), calls.size());
    require(s.calculations == calls, "wrong calculation bars");
}

void resumed_run_control(bool recalculate, const std::vector<int>& extra) {
    const auto bars = feed();
    std::vector<std::string> names;
    for (int i = 0; i < 17; ++i) names.push_back("thread" + std::to_string(i));
    Script uninterrupted(recalculate, names);
    Report a;
    const auto expected = play(uninterrupted, bars, a);
    check_result(uninterrupted, a.data, extra);

    // A public restart rebuilds the broker by replaying the saved input.
    // Check the entire saved prefix, including the last point before entry.
    const auto checkpoint = save(bars, names, recalculate);
    auto replay = checkpoint.prefix;
    replay.insert(replay.end(), bars.begin() + boundary, bars.end());
    Script resumed(recalculate, checkpoint.names);
    Report b;
    const auto actual = play(resumed, replay, b);
    check_result(resumed, b.data, extra);
    require(std::equal(checkpoint.hashes.begin(), checkpoint.hashes.end(), actual.begin()),
            "checkpoint broker hashes differ from the replay");
    for (int i = 0; i < length; ++i) {
        require(actual[i] == expected[i], "broker hash at bar " + std::to_string(i)
                + ": " + std::to_string(actual[i]) + "/" + std::to_string(expected[i]));
        const auto& x = a.data.equity_curve[i];
        const auto& y = b.data.equity_curve[i];
        require(x.time_ms == y.time_ms && x.equity == y.equity && x.open_profit == y.open_profit,
                "equity differs at bar " + std::to_string(i));
    }
    for (int i = 0; i < a.data.trades_len; ++i)
        require(fields(a.data.trades[i]) == fields(b.data.trades[i]),
                "reported trade differs at " + std::to_string(i));
    require(uninterrupted.broker_state_hash() == resumed.broker_state_hash(), "final broker hash differs");
}

bool check(const char* label, bool recalculate, const std::vector<int>& extra) {
    try {
        resumed_run_control(recalculate, extra);
        std::cout << "PASS " << label << '\n';
        return true;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << label << ": " << error.what() << '\n';
        return false;
    }
}
} // namespace

int main() {
    bool ok = check("resume at closes", false, {});
    ok &= check("resume with fill calculations", true, {5, 7, 10, 12, 15});
    return ok ? 0 : 1;
}
