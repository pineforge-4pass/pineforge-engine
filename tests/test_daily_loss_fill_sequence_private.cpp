// SPDX-License-Identifier: Apache-2.0
//
// The same check as test_daily_loss_fill_sequence.cpp, with the entry size and
// the rows in tests/fixtures/daily_loss_fill_sequence/rows.tsv (private
// fixtures). The file is tab-separated: a header line and the entry size, then
// a header line and one line per row (name, W, V, finish). The prices, fees,
// cap and capital below are this test's own. A missing or malformed file fails
// the test.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#ifndef PINEFORGE_DAILY_LOSS_FILL_SEQUENCE_FIXTURE_DIR
#error "PINEFORGE_DAILY_LOSS_FILL_SEQUENCE_FIXTURE_DIR must name tests/fixtures/daily_loss_fill_sequence"
#endif

namespace {
using namespace pineforge;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::size_t kRowCount = 4;
constexpr const char* kEntryHeader = "entry_size";
constexpr const char* kRowsHeader = "name\tw\tv\tfinish";

enum class Finish { SameTick, NextTick, Cleanup };
struct Row {
    std::string name;
    int w, v;
    Finish finish;
};

std::vector<std::string> split(const std::string& line) {
    std::vector<std::string> cells;
    std::stringstream in(line);
    std::string cell;
    while (std::getline(in, cell, '\t')) cells.push_back(cell);
    if (!line.empty() && line.back() == '\t') cells.emplace_back();
    return cells;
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

bool finish_kind(const std::string& text, Finish& out) {
    if (text == "SameTick") out = Finish::SameTick;
    else if (text == "NextTick") out = Finish::NextTick;
    else if (text == "Cleanup") out = Finish::Cleanup;
    else return false;
    return true;
}

// Reads the fixture; on failure returns false with the reason in `error`.
bool load(const std::string& path, int& entry, std::vector<Row>& rows, std::string& error) {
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
        error = path + ": expected an entry header, the entry size, a row header and rows";
        return false;
    }
    if (lines[0] != kEntryHeader) {
        error = path + ":1: the entry header is not '" + kEntryHeader + "'";
        return false;
    }
    if (!whole(lines[1], entry) || entry <= 0) {
        error = path + ":2: the entry size must be a positive whole number";
        return false;
    }
    if (lines[2] != kRowsHeader) {
        error = path + ":3: the row header is not 'name<TAB>w<TAB>v<TAB>finish'";
        return false;
    }
    for (std::size_t i = 3; i < lines.size(); ++i) {
        if (lines[i].empty() && i + 1 == lines.size()) break;
        const auto cells = split(lines[i]);
        Row row{};
        if (cells.size() != 4 || cells[0].empty() || !whole(cells[1], row.w)
            || !whole(cells[2], row.v) || !finish_kind(cells[3], row.finish)
            || row.w <= 0 || row.v < 0 || row.w + row.v >= entry) {
            error = path + ":" + std::to_string(i + 1)
                    + ": a row needs a name, W > 0, V >= 0 with W + V below the entry"
                      " size, and a finish of SameTick, NextTick or Cleanup";
            return false;
        }
        row.name = cells[0];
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
    Strategy(Row plan, int side, bool on_close, int entry_units)
        : row(std::move(plan)), direction(side), send_bar(on_close ? 2 : 1),
          entry(entry_units) {
        source::PineStrategyConfig config;
        config.initial_capital = 10'000;
        config.process_orders_on_close = on_close;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = 2;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.25);
        set_syminfo_metadata("qty_step", 1);
        set_syminfo_pointvalue(1);
        set_pine_risk_max_intraday_loss(16, false);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("A", direction > 0, none, none, entry);
        if (pine_bar_index() == send_bar) {
            const auto cut = [&](const char* id, int units) {
                strategy_exit(id, "A", none, 100 - direction, none, none, none, 100, id, units, id);
            };
            cut("W", row.w);
            if (row.v) cut("V", row.v);
        }
        if (pine_bar_index() == 3) strategy_close("A", "cleanup");
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.request().comment == source::kIntradayLossComment)
            loss_phase = fill.cursor.point.path_phase;
    }

    Row row;
    int direction, send_bar, entry;
    NativePathPhase loss_phase = NativePathPhase::None;
};

bool check(const Row& row, int entry, int direction, bool on_close) {
    // The entry fees and a one-point move set the loss before the cuts;
    // each unit W or V cuts posts its fee on top.
    const double cut = 100 - direction;
    const double next = cut - direction * 0.25;
    const double cleanup = cut + direction * 0.25;
    const Bar bars[] = {
        {100, 100, 100, 100, 1, 60'000},
        {100, 100, 100, 100, 1, 120'000},
        {100, direction > 0 ? 100 : cut, direction > 0 ? cut : 100, cut, 1, 180'000},
        {cut, direction > 0 ? cut + 0.5 : next, direction > 0 ? next : cut - 0.5,
         cleanup, 1, 240'000},
        {cleanup, cleanup, cleanup, cleanup, 1, 300'000},
    };
    Strategy s(row, direction, on_close, entry);
    s.run(bars, 5, "1", "1");
    const auto label = [&]() -> std::ostream& {
        return std::cerr << row.name << (direction > 0 ? " long" : " short")
                         << (on_close ? " close" : " intrabar");
    };
    const std::size_t count = row.v ? 3 : 2;
    if (s.last_run_status() || !s.last_error().empty() || s.closed_trade_count() != count) {
        label() << " NOT COMPARED: expected status 0, no error and " << count << " closes, got "
                << s.last_run_status() << " '" << s.last_error() << "' and "
                << s.closed_trade_count() << '\n';
        return false;
    }
    const auto expect = [&](std::size_t i, int qty, const char* comment, int bar, double price) {
        const auto t = s.closed_trade(i);
        const bool forced = t.close_cause == execution::CloseCause::RiskLimit;
        if (t.entry_id == "A" && t.is_long == (direction > 0) && t.entry_price == 100
            && t.qty == qty && t.exit_comment == comment && t.exit_bar_index == bar
            && t.exit_price == price && forced == (t.exit_comment == source::kIntradayLossComment))
            return true;
        label() << " FAIL trade " << i << ": expected " << comment << ' ' << qty << " on bar "
                << bar << '@' << price << ", got " << t.exit_comment << ' ' << t.qty << " on bar "
                << t.exit_bar_index << '@' << t.exit_price << ", risk " << forced << '\n';
        return false;
    };
    bool ok = expect(0, row.w, "W", 2, cut);
    if (row.v) ok &= expect(1, row.v, "V", 2, cut);
    const int left = entry - row.w - row.v;
    if (row.finish == Finish::Cleanup) {
        ok &= expect(count - 1, left, "cleanup", on_close ? 3 : 4, cleanup);
        return ok;
    }
    const bool same = row.finish == Finish::SameTick;
    ok &= expect(count - 1, left, source::kIntradayLossComment,
                 same && !on_close ? 2 : 3, same ? cut : next);
    const auto extreme = direction > 0 ? NativePathPhase::Low : NativePathPhase::High;
    const auto phase = same && on_close ? NativePathPhase::Open : extreme;
    if (s.loss_phase != phase) {
        label() << " FAIL: expected loss phase " << static_cast<int>(phase)
                << ", got " << static_cast<int>(s.loss_phase) << '\n';
        return false;
    }
    return ok;
}
} // namespace

int main() {
    const std::string path =
        std::string(PINEFORGE_DAILY_LOSS_FILL_SEQUENCE_FIXTURE_DIR) + "/rows.tsv";
    int entry = 0;
    std::vector<Row> rows;
    std::string error;
    if (!load(path, entry, rows, error)) {
        std::cerr << "FAIL: private fixture: " << error << '\n';
        return 1;
    }
    bool ok = true;
    for (const auto& row : rows)
        for (int side : {1, -1})
            for (bool on_close : {false, true}) ok &= check(row, entry, side, on_close);
    return ok ? 0 : 1;
}
