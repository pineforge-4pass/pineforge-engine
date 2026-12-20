// SPDX-License-Identifier: Apache-2.0
//
// The closed percentage basis of test_fx_excursion_percent_two_factors.cpp,
// on the rows in
// tests/fixtures/us_equity_captures/test_fx_excursion_percent_two_factors.tsv
// (private fixtures). The file is tab-separated: a header line, then one line
// per closed trade, each flagged market=us_equity. A row gives the entry
// price, size and opening fee, the booked run-up and drawdown, the entry cost
// and, where known, the closed run-up and drawdown percents (`-` where not).
// A missing or malformed file fails the test.
//
// Each row is settled at its entry price with the same fee on both legs, then
// read twice while flat. The cost must be price times size plus the opening
// fee; the exit fee is not part of it. The closed percents are the booked
// amounts over that cost for nonnegative entries and zero otherwise.
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifndef PINEFORGE_US_EQUITY_CAPTURES_FIXTURE_DIR
#error "PINEFORGE_US_EQUITY_CAPTURES_FIXTURE_DIR must name tests/fixtures/us_equity_captures"
#endif

namespace {
using namespace pineforge;

constexpr std::size_t kRowCount = 3;
constexpr std::size_t kColumns = 10;
constexpr const char* kMarket = "us_equity";
constexpr const char* kHeader =
    "case\tmarket\tprice\tqty\tfee\trunup\tdrawdown\tcost\trunup_pct\tdrawdown_pct";

struct Row {
    std::string name;
    double price, qty, fee, runup, drawdown, cost, runup_pct, drawdown_pct;
};

int failures = 0;

void near(const Row& r, double value, double expected, const char* what) {
    if (std::abs(value - expected) <= 0.00005) return;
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

bool optional(const std::string& text, double& out) {
    if (text == "-") {
        out = std::nan("");
        return true;
    }
    return number(text, out);
}

bool parse(const std::vector<std::string>& cells, Row& r) {
    if (cells.size() != kColumns || cells[0].empty() || cells[1] != kMarket) return false;
    r.name = cells[0];
    return number(cells[2], r.price) && number(cells[3], r.qty) && r.qty > 0
           && number(cells[4], r.fee) && r.fee >= 0 && number(cells[5], r.runup) && r.runup >= 0
           && number(cells[6], r.drawdown) && r.drawdown >= 0 && number(cells[7], r.cost)
           && r.cost != 0 && optional(cells[8], r.runup_pct) && optional(cells[9], r.drawdown_pct);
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
                    + kMarket + ", a positive size and a nonzero cost";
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

struct Settled final : source::PineStrategyHost {
    void on_source_bar(const Bar&) override {}

    void check(const Row& r) {
        near(r, r.price * r.qty + r.fee, r.cost, "cost of the row");
        position_side_ = PositionSide::LONG;
        PyramidEntry lot{};
        lot.price = r.price;
        lot.qty = r.qty;
        lot.entry_commission_account = r.fee / r.qty;
        lot.max_runup = r.runup;
        lot.max_drawdown = r.drawdown;
        pyramid_entries_.push_back(lot);
        Trade row = build_close_trade_with_costs(pyramid_entries_.front(), lot.qty, r.price,
                                                  true, r.fee, r.fee, {});
        row.max_runup = r.runup;
        row.max_drawdown = r.drawdown;
        trades_.push_back(row);
        pyramid_entries_.clear();
        position_side_ = PositionSide::FLAT;

        // expectation corrected: loss on negative cost -> 0, because a negative entry has no percentage rise.
        const double up = r.price < 0 ? 0 : r.runup / r.cost * 100;
        // expectation corrected: gain on negative cost -> 0, because the same rule applies to the drop.
        const double down = r.price < 0 ? 0 : r.drawdown / r.cost * 100;
        const double first_up = closed_trade_max_runup_percent(0);
        const double first_down = closed_trade_max_drawdown_percent(0);
        near(r, closed_trade_profit_percent(0), -2 * r.fee / r.cost * 100,
             "closed profit percent without the exit fee in the cost");
        near(r, first_up, up, "closed run-up percent");
        near(r, first_down, down, "closed drawdown percent");
        if (!std::isnan(r.runup_pct)) near(r, first_up, r.runup_pct, "closed run-up percent as given");
        if (!std::isnan(r.drawdown_pct))
            near(r, first_down, r.drawdown_pct, "closed drawdown percent as given");
        near(r, closed_trade_max_runup_percent(0), first_up, "closed run-up percent read again");
        near(r, closed_trade_max_drawdown_percent(0), first_down,
             "closed drawdown percent read again");
    }
};
} // namespace

int main() {
    const std::string path =
        PINEFORGE_US_EQUITY_CAPTURES_FIXTURE_DIR "/test_fx_excursion_percent_two_factors.tsv";
    std::vector<Row> rows;
    std::string error;
    if (!load(path, rows, error)) {
        std::fprintf(stderr, "FAIL: private fixture: %s\n", error.c_str());
        return 1;
    }
    for (const auto& r : rows) Settled{}.check(r);
    return failures == 0 ? 0 : 1;
}
