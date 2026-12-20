// SPDX-License-Identifier: Apache-2.0
//
// The same check as test_entry_fee_reserve.cpp, on the entries in
// tests/fixtures/entry_fee_reserve/rows.tsv (private fixtures). The file is
// tab-separated: a header line and one settings line (tick, qty step), then a
// header line and one line per entry. An entry's bars are four whole tick
// counts per bar (open, high, low, close) for two bars, separated by spaces;
// each budget and cost is a whole number of millionths. A missing or
// malformed file fails the test.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

#ifndef PINEFORGE_ENTRY_FEE_RESERVE_FIXTURE_DIR
#error "PINEFORGE_ENTRY_FEE_RESERVE_FIXTURE_DIR must name tests/fixtures/entry_fee_reserve"
#endif

namespace {
using namespace pineforge;

constexpr std::size_t kRowCount = 3;
constexpr std::size_t kColumns = 15;
constexpr const char* kSettingsHeader = "tick\tqty_step";
constexpr const char* kRowsHeader =
    "id\tbuy\tcapital\tpercent\tmargin_long\tmargin_short\tslippage\tcommission_type"
    "\tfee\tbars\tfill_ticks\tshare_budget\tshare_cost\tcash_budget\tcash_cost";

struct Settings {
    double tick, step;
};

struct Entry {
    std::string id;
    bool buy;
    double capital, percent;
    int long_margin, short_margin, slippage;
    CommissionType commission;
    double fee;
    Bar bars[2];
    int fill_ticks;
    std::int64_t share_steps, cash_steps;
};

// Divide the budget by the cost of one step. Both amounts are in
// millionths, so integer division gives the whole step count.
std::int64_t steps(std::int64_t budget, std::int64_t cost_per_unit, double step) {
    return budget * static_cast<std::int64_t>(std::llround(1 / step)) / cost_per_unit;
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

bool whole(const std::string& text, long long& out) {
    if (text.empty()) return false;
    char* end = nullptr;
    errno = 0;
    out = std::strtoll(text.c_str(), &end, 10);
    return errno == 0 && end == text.c_str() + text.size();
}

bool whole(const std::string& text, int& out) {
    long long value = 0;
    if (!whole(text, value) || value < std::numeric_limits<int>::min()
        || value > std::numeric_limits<int>::max())
        return false;
    out = static_cast<int>(value);
    return true;
}

bool flag(const std::string& text, bool& out) {
    if (text == "1") out = true;
    else if (text == "0") out = false;
    else return false;
    return true;
}

bool commission(const std::string& text, CommissionType& out) {
    if (text == "percent") out = CommissionType::PERCENT;
    else if (text == "cash_per_contract") out = CommissionType::CASH_PER_CONTRACT;
    else if (text == "cash_per_order") out = CommissionType::CASH_PER_ORDER;
    else return false;
    return true;
}

// Exactly two bars of four whole tick counts, separated by single spaces.
bool bars(const std::string& text, double tick, Bar (&out)[2]) {
    std::vector<int> counts;
    std::size_t start = 0;
    while (true) {
        const auto space = text.find(' ', start);
        int count = 0;
        if (!whole(text.substr(start, space - start), count)) return false;
        counts.push_back(count);
        if (space == std::string::npos) break;
        start = space + 1;
    }
    if (counts.size() != 8) return false;
    for (int i = 0; i < 2; ++i) {
        const int* c = &counts[4 * i];
        out[i] = {c[0] * tick, c[1] * tick, c[2] * tick, c[3] * tick, 1, 60000 * (i + 1)};
    }
    return true;
}

bool entry(const std::vector<std::string>& cells, const Settings& settings, Entry& e) {
    long long share_budget = 0, share_cost = 0, cash_budget = 0, cash_cost = 0;
    if (cells.size() != kColumns || cells[0].empty()) return false;
    e.id = cells[0];
    if (!(flag(cells[1], e.buy) && number(cells[2], e.capital) && e.capital > 0
          && number(cells[3], e.percent) && e.percent > 0
          && whole(cells[4], e.long_margin) && e.long_margin >= 0
          && whole(cells[5], e.short_margin) && e.short_margin >= 0
          && whole(cells[6], e.slippage) && e.slippage >= 0
          && commission(cells[7], e.commission) && number(cells[8], e.fee) && e.fee >= 0
          && bars(cells[9], settings.tick, e.bars) && whole(cells[10], e.fill_ticks)
          && whole(cells[11], share_budget) && share_budget > 0
          && whole(cells[12], share_cost) && share_cost > 0
          && whole(cells[13], cash_budget) && cash_budget > 0
          && whole(cells[14], cash_cost) && cash_cost > 0))
        return false;
    e.share_steps = steps(share_budget, share_cost, settings.step);
    e.cash_steps = steps(cash_budget, cash_cost, settings.step);
    return true;
}

// Reads the fixture; on failure returns false with the reason in `error`.
bool load(const std::string& path, Settings& settings, std::vector<Entry>& entries,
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
    if (head.size() != 2 || !number(head[0], settings.tick) || !number(head[1], settings.step)
        || settings.tick <= 0 || settings.step <= 0
        || std::abs(1 / settings.step - std::llround(1 / settings.step)) > 1e-9) {
        error = path + ":2: the settings line needs a positive tick and a qty step of 1/n";
        return false;
    }
    if (lines[2] != kRowsHeader) {
        error = path + ":3: the row header is not '" + kRowsHeader + "'";
        return false;
    }
    for (std::size_t i = 3; i < lines.size(); ++i) {
        if (lines[i].empty() && i + 1 == lines.size()) break;
        Entry e{};
        if (!entry(split(lines[i]), settings, e)) {
            error = path + ":" + std::to_string(i + 1) + ": a row needs "
                    + std::to_string(kColumns) + " fields as named by the row header";
            return false;
        }
        entries.push_back(e);
    }
    if (entries.size() != kRowCount) {
        error = path + ": expected " + std::to_string(kRowCount) + " rows, read "
                + std::to_string(entries.size());
        return false;
    }
    return true;
}

class Host final : public source::PineStrategyHost {
public:
    Host(const Entry& entry, const Settings& settings, QtyType kind, double size)
        : entry_(entry) {
        source::PineStrategyConfig config;
        config.initial_capital = entry.capital;
        config.default_qty_type = static_cast<int>(kind);
        config.default_qty_value = size;
        config.margin_long = entry.long_margin;
        config.margin_short = entry.short_margin;
        config.slippage = entry.slippage;
        config.commission_type = static_cast<int>(entry.commission);
        config.commission_value = entry.fee;
        configure_pine_strategy(config);
        set_syminfo_mintick(settings.tick);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", settings.step);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry(entry_.id, entry_.buy);
    }

private:
    const Entry& entry_;
};

bool check(const Entry& entry, const Settings& settings, QtyType kind, double size,
           std::int64_t expected_steps) {
    Host host(entry, settings, kind, size);
    host.run(entry.bars, 2, "1", "1");
    if (host.last_run_status() || !host.last_error().empty() ||
        host.script_bars_processed() != 2) {
        std::cerr << "NOT COMPARED: fee " << entry.fee << " size " << size
                  << " status " << host.last_run_status() << "/0 error '" << host.last_error()
                  << "'/'' bars " << host.script_bars_processed() << "/2\n";
        return false;
    }
    const auto lots = host.native_open_lots(entry.bars[1].close);
    if (lots.size() != 1) {
        std::cerr << "NOT COMPARED: fee " << entry.fee << " size " << size
                  << " open lots " << lots.size() << "/1\n";
        return false;
    }
    const auto& lot = lots.front();
    const double units = order_action::step_units(entry.buy ? expected_steps : -expected_steps, settings.step);
    const double price = entry.fill_ticks * settings.tick;
    if (lot.entry_price == price && lot.signed_units == units) return true;
    std::cerr << "FAIL: fee " << entry.fee << " size " << size << " expected "
              << units << '@' << price << ", got " << lot.signed_units << '@' << lot.entry_price << '\n';
    return false;
}
} // namespace

int main() {
    std::cerr << std::setprecision(17);
    const std::string path =
        std::string(PINEFORGE_ENTRY_FEE_RESERVE_FIXTURE_DIR) + "/rows.tsv";
    Settings settings{};
    std::vector<Entry> entries;
    std::string error;
    if (!load(path, settings, entries, error)) {
        std::cerr << "FAIL: private fixture: " << error << '\n';
        return 1;
    }
    bool ok = true;
    for (const auto& entry : entries) {
        ok &= check(entry, settings, QtyType::PERCENT_OF_EQUITY, entry.percent, entry.share_steps);
        // Derived controls: give the gross budget as cash, then its units
        // directly. Neither default reserves an opening commission.
        ok &= check(entry, settings, QtyType::CASH, entry.capital * entry.percent / 100,
                    entry.cash_steps);
        ok &= check(entry, settings, QtyType::FIXED, entry.cash_steps * settings.step,
                    entry.cash_steps);
    }
    return ok ? 0 : 1;
}
