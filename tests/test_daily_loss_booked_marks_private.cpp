// SPDX-License-Identifier: Apache-2.0
//
// The same check as test_daily_loss_booked_marks.cpp, on the rows in
// tests/fixtures/daily_loss_booked_marks/rows.tsv (private fixtures). The file
// is tab-separated: a header line and one settings line (capital, tick,
// point value, qty step), then a header line and one line per row. A missing
// or malformed file fails the test.
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

#ifndef PINEFORGE_DAILY_LOSS_BOOKED_MARKS_FIXTURE_DIR
#error "PINEFORGE_DAILY_LOSS_BOOKED_MARKS_FIXTURE_DIR must name tests/fixtures/daily_loss_booked_marks"
#endif

namespace {
using namespace pineforge;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::size_t kRowCount = 17;
constexpr const char* kSettingsHeader = "capital\ttick\tpoint_value\tqty_step";
constexpr const char* kRowsHeader =
    "units\tentry_ticks\topen\tfirst\tsecond\tclose\tcap\tfee_per_unit\texit_ticks";

struct Settings {
    double capital, tick, point_value, qty_step;
};

struct Row {
    int units, entry_ticks;
    double open, first, second, close;
    double cap, fee_per_unit;
    int exit_ticks;
};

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

bool whole(const std::string& text, int& out) {
    if (text.empty()) return false;
    char* end = nullptr;
    errno = 0;
    const long value = std::strtol(text.c_str(), &end, 10);
    if (errno != 0 || end != text.c_str() + text.size()) return false;
    if (value < std::numeric_limits<int>::min() || value > std::numeric_limits<int>::max())
        return false;
    out = static_cast<int>(value);
    return true;
}

// Reads the fixture; on failure returns false with the reason in `error`.
bool load(const std::string& path, Settings& settings, std::vector<Row>& rows,
          std::string& error) {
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
    if (lines.size() < 4) {
        error = path + ": expected a settings header, a settings line, a row header and rows";
        return false;
    }
    if (lines[0] != kSettingsHeader) {
        error = path + ":1: the settings header is not '" + kSettingsHeader + "'";
        return false;
    }
    const auto head = split(lines[1]);
    if (head.size() != 4 || !number(head[0], settings.capital)
        || !number(head[1], settings.tick) || !number(head[2], settings.point_value)
        || !number(head[3], settings.qty_step) || settings.capital <= 0
        || settings.tick <= 0 || settings.point_value <= 0 || settings.qty_step <= 0) {
        error = path + ":2: the settings line needs four positive numbers";
        return false;
    }
    if (lines[2] != kRowsHeader) {
        error = path + ":3: the row header is not '" + kRowsHeader + "'";
        return false;
    }
    for (std::size_t i = 3; i < lines.size(); ++i) {
        if (lines[i].empty() && i + 1 == lines.size()) break;
        const auto cells = split(lines[i]);
        Row row{};
        if (cells.size() != 9 || !whole(cells[0], row.units)
            || !whole(cells[1], row.entry_ticks) || !number(cells[2], row.open)
            || !number(cells[3], row.first) || !number(cells[4], row.second)
            || !number(cells[5], row.close) || !number(cells[6], row.cap)
            || !number(cells[7], row.fee_per_unit) || !whole(cells[8], row.exit_ticks)
            || row.units == 0 || row.cap <= 0 || row.fee_per_unit < 0) {
            error = path + ":" + std::to_string(i + 1)
                    + ": a row needs nine fields: units, entry ticks, open, first,"
                      " second, close, cap, fee per unit and exit ticks";
            return false;
        }
        rows.push_back(row);
    }
    if (rows.size() != kRowCount) {
        error = path + ": expected " + std::to_string(kRowCount) + " rows, read "
                + std::to_string(rows.size());
        return false;
    }
    return true;
}

struct Strategy final : source::PineStrategyHost {
    Strategy(const Row& row, const Settings& settings) : units(row.units) {
        source::PineStrategyConfig config;
        config.initial_capital = settings.capital;
        config.process_orders_on_close = true;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = row.fee_per_unit;
        configure_pine_strategy(config);
        set_syminfo_mintick(settings.tick);
        set_syminfo_metadata("qty_step", settings.qty_step);
        set_syminfo_pointvalue(settings.point_value);
        set_pine_risk_max_intraday_loss(row.cap, false);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("A", units > 0, none, none, std::abs(units));
        else strategy_close("A", "cleanup");
    }

    int units;
};

bool check(const Row& row, const Settings& settings) {
    const double tick = settings.tick;
    const double entry = row.entry_ticks * tick;
    const Bar bars[] = {
        {entry, entry, entry, entry, 1, 900'000},
        {row.open, std::max(row.first, row.second), std::min(row.first, row.second),
         row.close, 1, 1'800'000},
    };
    Strategy s(row, settings);
    s.run(bars, 2, "15", "15");
    if (s.last_run_status() != 0 || !s.last_error().empty() || s.closed_trade_count() != 1) {
        std::cerr << row.units << " at " << entry << " NOT COMPARED: expected status 0, no error"
                  << " and one close, got " << s.last_run_status() << " '" << s.last_error()
                  << "' and " << s.closed_trade_count() << '\n';
        return false;
    }
    const auto trade = s.closed_trade(0);
    const double units = trade.is_long ? trade.qty : -trade.qty;
    if (trade.entry_bar_index != 0 || trade.entry_price != entry || units != row.units) {
        std::cerr << "NOT COMPARED: expected " << row.units << " on bar 0 at " << entry
                  << ", got " << units << " on bar " << trade.entry_bar_index
                  << " at " << trade.entry_price << '\n';
        return false;
    }
    if (trade.exit_bar_index != 1 || trade.exit_price != row.exit_ticks * tick
        || trade.exit_comment != source::kIntradayLossComment
        || trade.close_cause != execution::CloseCause::RiskLimit) {
        std::cerr << units << " at " << entry << " FAIL: expected daily loss on bar 1 at "
                  << row.exit_ticks * tick << ", got " << trade.exit_comment << " on bar "
                  << trade.exit_bar_index << " at " << trade.exit_price << '\n';
        return false;
    }
    return true;
}
} // namespace

int main() {
    std::cerr << std::setprecision(17);
    const std::string path =
        std::string(PINEFORGE_DAILY_LOSS_BOOKED_MARKS_FIXTURE_DIR) + "/rows.tsv";
    Settings settings{};
    std::vector<Row> rows;
    std::string error;
    if (!load(path, settings, rows, error)) {
        std::cerr << "FAIL: private fixture: " << error << '\n';
        return 1;
    }
    bool ok = true;
    for (const auto& row : rows) ok &= check(row, settings);
    return ok ? 0 : 1;
}
