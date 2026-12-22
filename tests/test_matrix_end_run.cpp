// SPDX-License-Identifier: Apache-2.0
// A script whose matrix grows past 100,000 cells ends its run with the code of
// that stop. The trades up to there are reported as at the end of a map.
#include <pineforge/map.hpp>
#include <pineforge/map_capacity.hpp>
#include <pineforge/matrix.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
// The matrix is full after this many rows, and the map after this many pairs.
constexpr int kFull = 100;

// Every bar adds one row of 1,000 cells, or one pair, before it trades.
struct Script final : source::PineStrategyHost {
    const bool grows_matrix;
    NumericMatrix cells;
    PineMap<int, int> pairs;
    int bar = 0;

    explicit Script(bool matrix) : grows_matrix(matrix) {
        source::PineStrategyConfig config;
        config.initial_capital = 1e6;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
    }
    void on_source_bar(const Bar&) override {
        if (grows_matrix) {
            if (bar == 0) cells = NumericMatrix::new_(0, 1000);
            cells.add_row(bar, std::vector<double>(1000, 1.0));
        } else {
            if (bar == 0) pairs = PineMap<int, int>::new_();
            (void)pairs.put(bar, bar);
        }
        // Five trades that close, and one that is still open at the end.
        if (bar % 20 == 0 || bar == 95) strategy_entry("L", true, none, none, 1);
        if (bar % 20 == 10) strategy_close_all();
        ++bar;
    }
};

struct Outcome {
    int status = 0, bars = 0, closed = 0;
    std::string code, args, text;
    std::vector<TradeC> trades;
    double net_profit = 0;
};

std::string words(const char* text) { return text ? text : "(null)"; }

Outcome ended(bool matrix) {
    std::vector<Bar> bars;
    for (int i = 0; i < kFull + 20; ++i)
        bars.push_back({100.0 + i, 101.0 + i, 99.0 + i, 100.0 + i, 1,
                        1704067200000LL + static_cast<std::int64_t>(i) * 60000});
    detail::ListLimits limits;
    limits.map.chosen = kFull;
    const detail::ListLimitsScope in_force(limits);
    Script host(matrix);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");

    BacktestEngine* handle = &host;
    Outcome end;
    end.status = strategy_last_run_status(handle);
    end.bars = host.bar;
    end.code = words(strategy_get_last_error_code(handle));
    end.args = words(strategy_get_last_error_args(handle));
    end.text = words(strategy_get_last_error(handle));
    ReportC report{};
    host.fill_report(&report);
    for (int i = 0; i < report.trades_len; ++i) {
        end.trades.push_back(report.trades[i]);
        end.closed += !report.trades[i].open_at_end;
    }
    end.net_profit = report.net_profit;
    BacktestEngine::free_report(&report);
    return end;
}

bool same(const TradeC& a, const TradeC& b) {
    return a.entry_time == b.entry_time && a.exit_time == b.exit_time
        && a.entry_price == b.entry_price && a.exit_price == b.exit_price && a.qty == b.qty
        && a.pnl == b.pnl && a.is_long == b.is_long && a.open_at_end == b.open_at_end;
}

std::string shown(const Outcome& end) {
    return "status " + std::to_string(end.status) + ", " + std::to_string(end.bars)
        + " bars, " + std::to_string(end.closed) + " closed of "
        + std::to_string(end.trades.size()) + " trades, net profit "
        + std::to_string(end.net_profit) + ", " + end.code + ' ' + end.args + ' ' + end.text;
}
} // namespace

int main() try {
    const auto map = ended(false), matrix = ended(true);
    // Each of the five trades buys at one open and sells ten bars later.
    if (map.status != 1 || map.bars != kFull || map.code != "pine_map_capacity_exceeded"
        || map.closed != 5 || map.net_profit != 50) {
        std::cerr << "NOT COMPARED: the map's run: " << shown(map) << '\n';
        return 1;
    }
    bool ok = matrix.status == 1 && matrix.bars == kFull && matrix.code == "pine_runtime_limit"
        && matrix.args == R"({"limit":"matrix_elements","max":100000})"
        && matrix.text == "Matrix is too large. Maximum size of the matrix is 100000 elements."
        && matrix.net_profit == map.net_profit && matrix.trades.size() == map.trades.size();
    for (std::size_t i = 0; ok && i < map.trades.size(); ++i)
        ok = same(matrix.trades[i], map.trades[i]);
    if (ok) return 0;
    std::cerr << "FAIL the matrix's run: " << shown(matrix) << "\n  the map's run: " << shown(map)
              << '\n';
    return 1;
} catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
}
