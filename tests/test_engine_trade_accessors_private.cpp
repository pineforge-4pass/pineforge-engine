// SPDX-License-Identifier: Apache-2.0
//
// The open profit percent check of test_engine_trade_accessors.cpp, on the row
// in tests/fixtures/us_equity_captures/test_engine_trade_accessors.tsv
// (private fixtures). The file is tab-separated: a header line, then one line
// per open trade, flagged market=us_equity: entry price (a whole number of
// 0.01 ticks), size, fee per order and the entry cost. A missing or malformed
// file fails the test.
//
// A strategy enters the row's size on bar 0 at a fixed size and a fee per
// order; the entry fills at bar 1's open, and every bar is flat at the entry
// price. On bar 1 the open commission is the fee. The open profit is minus two
// fees, the one paid at the entry and the one of closing now, as recorded on
// TradingView. The open profit percent is that profit over the row's cost,
// which must be the entry price times the size plus the opening fee.
#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

#ifndef PINEFORGE_US_EQUITY_CAPTURES_FIXTURE_DIR
#error "PINEFORGE_US_EQUITY_CAPTURES_FIXTURE_DIR must name tests/fixtures/us_equity_captures"
#endif

namespace {
using namespace pineforge;

constexpr std::size_t kRowCount = 1;
constexpr std::size_t kColumns = 6;
constexpr double kTick = 0.01;
constexpr const char* kMarket = "us_equity";
constexpr const char* kHeader = "case\tmarket\tprice\tqty\tfee\tcost";

struct Row {
    std::string name;
    double price, qty, fee, cost;
};

int failures = 0;

void near(const Row& r, double value, double expected, const char* what) {
    if (std::fabs(value - expected) <= 1e-6) return;
    ++failures;
    std::fprintf(stderr, "FAIL %s %s: expected %.10g, got %.10g\n", r.name.c_str(), what,
                 expected, value);
}

std::vector<std::string> split(const std::string& line) {
    std::vector<std::string> cells;
    std::stringstream in(line);
    std::string cell;
    while (std::getline(in, cell, '\t')) cells.push_back(cell);
    if (!line.empty() && line.back() == '\t') cells.emplace_back();
    return cells;
}

bool number(const std::string& text, double& out) {
    if (text.empty()) return false;
    char* end = nullptr;
    errno = 0;
    out = std::strtod(text.c_str(), &end);
    return errno == 0 && end == text.c_str() + text.size() && std::isfinite(out);
}

bool parse(const std::vector<std::string>& cells, Row& r) {
    if (cells.size() != kColumns || cells[0].empty() || cells[1] != kMarket) return false;
    r.name = cells[0];
    return number(cells[2], r.price) && r.price > 0
           && std::fabs(r.price / kTick - std::round(r.price / kTick)) < 1e-6
           && number(cells[3], r.qty) && r.qty > 0 && number(cells[4], r.fee) && r.fee >= 0
           && number(cells[5], r.cost) && r.cost > 0;
}

// Reads the fixture; on failure returns false with the reason in `error`.
bool load(const std::string& path, std::vector<Row>& rows, std::string& error) {
    std::ifstream in(path);
    if (!in) {
        error = "cannot open " + path;
        return false;
    }
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
    }
    if (lines.empty() || lines[0] != kHeader) {
        error = path + ":1: the header is not '" + kHeader + "'";
        return false;
    }
    for (std::size_t i = 1; i < lines.size(); ++i) {
        if (lines[i].empty() && i + 1 == lines.size()) break;
        Row r{};
        if (!parse(split(lines[i]), r)) {
            error = path + ":" + std::to_string(i + 1) + ": a row needs "
                    + std::to_string(kColumns) + " fields as named by the header, market "
                    + kMarket + ", a positive price on the 0.01 grid, size and cost";
            return false;
        }
        rows.push_back(r);
    }
    if (rows.size() != kRowCount) {
        error = path + ": expected " + std::to_string(kRowCount) + " rows, read "
                + std::to_string(rows.size());
        return false;
    }
    return true;
}

class Probe : public source::PineStrategyHost {
public:
    explicit Probe(const Row& row) : row_(row) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = row.qty;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = row.fee;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(kTick);
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("L", true, std::numeric_limits<double>::quiet_NaN(),
                           std::numeric_limits<double>::quiet_NaN(), row_.qty);
        }
        if (bar_index_ == 1) {
            open_count = static_cast<int>(pyramid_entries_.size());
            profit = open_trade_profit(0);
            percent = open_trade_profit_percent(0);
            commission = open_trade_commission(0);
        }
    }

    int open_count = 0;
    double profit = na<double>(), percent = na<double>(), commission = na<double>();

private:
    const Row& row_;
};

void check(const Row& r) {
    near(r, r.price * r.qty + r.fee, r.cost, "cost of the row");
    Probe probe(r);
    Bar bars[3] = {
        {r.price, r.price, r.price, r.price, 1000, 60'000},
        {r.price, r.price, r.price, r.price, 1000, 120'000},
        {r.price, r.price, r.price, r.price, 1000, 180'000},
    };
    probe.run(bars, 3);
    if (probe.open_count != 1) {
        ++failures;
        std::fprintf(stderr, "FAIL %s: expected one open trade on bar 1, got %d\n",
                     r.name.c_str(), probe.open_count);
        return;
    }
    near(r, probe.commission, r.fee, "open commission");
    // expectation corrected: one fee -> two fees, because the closing fee is taken off too.
    near(r, probe.profit, -2 * r.fee, "open profit");
    near(r, probe.percent, -2 * r.fee / r.cost * 100.0, "open profit percent");
}
} // namespace

int main() {
    const std::string path =
        PINEFORGE_US_EQUITY_CAPTURES_FIXTURE_DIR "/test_engine_trade_accessors.tsv";
    std::vector<Row> rows;
    std::string error;
    if (!load(path, rows, error)) {
        std::fprintf(stderr, "FAIL: private fixture: %s\n", error.c_str());
        return 1;
    }
    for (const auto& r : rows) check(r);
    return failures == 0 ? 0 : 1;
}
