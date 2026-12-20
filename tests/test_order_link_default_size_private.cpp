// SPDX-License-Identifier: Apache-2.0
//
// The same check as test_order_link_default_size.cpp, on the cases in
// tests/fixtures/order_link_default_size/rows.tsv (private fixtures). The
// file is tab-separated: a header line, then one line per case. A case
// gives its account, capital, entry and expected fill; the bars are four
// whole tick counts per bar (open, high, low, close), separated by spaces.
// A case with an earlier fill names that first call in the setup columns;
// '-' marks an empty field. A missing or malformed file fails the test.
#include "order_link_replay.hpp"

#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

#ifndef PINEFORGE_ORDER_LINK_DEFAULT_SIZE_FIXTURE_DIR
#error "PINEFORGE_ORDER_LINK_DEFAULT_SIZE_FIXTURE_DIR must name tests/fixtures/order_link_default_size"
#endif

namespace {
using namespace order_link_replay;
using pineforge::CommissionType;
using pineforge::QtyType;

constexpr std::size_t kRowCount = 7;
constexpr std::size_t kColumns = 26;
constexpr const char* kHeader =
    "name\tqty_type\tsize\tpyramiding\tmargin_long\tmargin_short\tslippage"
    "\tcommission_type\tfee\ttick\tqty_step\tpoint_value\tcapital\tid\tbuy"
    "\tequity\tunits\tfill_ticks\tsetup\tsetup_name\tsetup_id\tsetup_buy"
    "\tsetup_qty\tbefore\tafter\tbars";

struct Account {
    QtyType type;
    double size;
    int pyramiding, long_margin, short_margin, slippage;
    CommissionType commission;
    double fee, tick, step, point;
};

struct Ticks { int open, high, low, close; };

struct Case {
    std::string name;
    Account account;
    double capital;
    std::vector<Ticks> bars; // through the fill bar; the preceding close sends the entry
    std::string id;
    bool buy;
    double equity, units, fill_ticks;
    Calls setup{}; // first close, only when there was an earlier fill
    double before = 0, after = 0;
};

std::vector<std::string> cells_of(const std::string& line) {
    std::vector<std::string> cells;
    std::stringstream in(line);
    std::string cell;
    while (std::getline(in, cell, '\t')) cells.push_back(cell);
    if (!line.empty() && line.back() == '\t') cells.emplace_back();
    return cells;
}

bool read_number(const std::string& text, double& out) {
    if (text.empty()) return false;
    char* end = nullptr;
    errno = 0;
    out = std::strtod(text.c_str(), &end);
    return errno == 0 && end == text.c_str() + text.size() && std::isfinite(out);
}

bool read_whole(const std::string& text, int& out) {
    if (text.empty()) return false;
    char* end = nullptr;
    errno = 0;
    const long parsed = std::strtol(text.c_str(), &end, 10);
    if (errno != 0 || end != text.c_str() + text.size()) return false;
    if (parsed < std::numeric_limits<int>::min() || parsed > std::numeric_limits<int>::max())
        return false;
    out = static_cast<int>(parsed);
    return true;
}

bool read_flag(const std::string& text, bool& out) {
    if (text == "1") out = true;
    else if (text == "0") out = false;
    else return false;
    return true;
}

bool read_qty_type(const std::string& text, QtyType& out) {
    if (text == "cash") out = QtyType::CASH;
    else if (text == "percent_of_equity") out = QtyType::PERCENT_OF_EQUITY;
    else if (text == "fixed") out = QtyType::FIXED;
    else return false;
    return true;
}

bool read_commission(const std::string& text, CommissionType& out) {
    if (text == "percent") out = CommissionType::PERCENT;
    else if (text == "cash_per_contract") out = CommissionType::CASH_PER_CONTRACT;
    else if (text == "cash_per_order") out = CommissionType::CASH_PER_ORDER;
    else return false;
    return true;
}

// At least two bars, four whole tick counts each, separated by single spaces.
bool read_bars(const std::string& text, std::vector<Ticks>& out) {
    std::vector<int> counts;
    std::size_t start = 0;
    while (true) {
        const auto space = text.find(' ', start);
        int count = 0;
        if (!read_whole(text.substr(start, space - start), count)) return false;
        counts.push_back(count);
        if (space == std::string::npos) break;
        start = space + 1;
    }
    if (counts.size() < 8 || counts.size() % 4 != 0) return false;
    for (std::size_t i = 0; i < counts.size(); i += 4)
        out.push_back({counts[i], counts[i + 1], counts[i + 2], counts[i + 3]});
    return true;
}

// "none" leaves the four setup fields empty ('-'). An entry may omit its
// quantity; an order names one.
bool read_setup(const std::vector<std::string>& cells, Calls& out) {
    const auto& kind = cells[18];
    if (kind == "none")
        return cells[19] == "-" && cells[20] == "-" && cells[21] == "-" && cells[22] == "-";
    if (kind != "entry" && kind != "order") return false;
    if (cells[19].empty() || cells[19] == "-" || cells[20].empty() || cells[20] == "-")
        return false;
    bool buy = false;
    if (!read_flag(cells[21], buy)) return false;
    double qty = omitted;
    if (cells[22] != "-" && (!read_number(cells[22], qty) || !(qty > 0))) return false;
    if (kind == "order" && std::isnan(qty)) return false;
    Call call{kind == "entry" ? Kind::Entry : Kind::Order, cells[19], cells[20]};
    call.buy = buy;
    call.qty = qty;
    out.push_back(call);
    return true;
}

bool read_case(const std::vector<std::string>& cells, Case& c) {
    if (cells.size() != kColumns || cells[0].empty() || cells[13].empty()) return false;
    auto& a = c.account;
    c.name = cells[0];
    c.id = cells[13];
    return read_qty_type(cells[1], a.type) && read_number(cells[2], a.size) && a.size > 0
        && read_whole(cells[3], a.pyramiding) && a.pyramiding >= 1
        && read_whole(cells[4], a.long_margin) && a.long_margin >= 0
        && read_whole(cells[5], a.short_margin) && a.short_margin >= 0
        && read_whole(cells[6], a.slippage) && a.slippage >= 0
        && read_commission(cells[7], a.commission) && read_number(cells[8], a.fee) && a.fee >= 0
        && read_number(cells[9], a.tick) && a.tick > 0
        && read_number(cells[10], a.step) && a.step > 0
        && read_number(cells[11], a.point) && a.point > 0
        && read_number(cells[12], c.capital) && c.capital > 0
        && read_flag(cells[14], c.buy)
        && read_number(cells[15], c.equity)
        && read_number(cells[16], c.units) && c.units != 0
        && read_number(cells[17], c.fill_ticks)
        && read_setup(cells, c.setup)
        && read_number(cells[23], c.before) && read_number(cells[24], c.after)
        && read_bars(cells[25], c.bars);
}

// Reads the fixture; on failure returns false with the reason in `error`.
bool load(const std::string& path, std::vector<Case>& cases, std::string& error) {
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
    if (lines.size() < 2) {
        error = path + ": expected a header and cases";
        return false;
    }
    if (lines[0] != kHeader) {
        error = path + ":1: the header is not '" + kHeader + "'";
        return false;
    }
    for (std::size_t i = 1; i < lines.size(); ++i) {
        if (lines[i].empty() && i + 1 == lines.size()) break;
        Case c{};
        if (!read_case(cells_of(lines[i]), c)) {
            error = path + ":" + std::to_string(i + 1) + ": a case needs "
                    + std::to_string(kColumns) + " fields as named by the header";
            return false;
        }
        cases.push_back(std::move(c));
    }
    if (cases.size() != kRowCount) {
        error = path + ": expected " + std::to_string(kRowCount) + " cases, read "
                + std::to_string(cases.size());
        return false;
    }
    return true;
}

Program program_for(const Case& r) {
    Program p;
    const auto& a = r.account;
    p.config.initial_capital = r.capital;
    p.config.default_qty_type = static_cast<int>(a.type);
    p.config.default_qty_value = a.size;
    p.config.pyramiding = a.pyramiding;
    p.config.margin_long = a.long_margin;
    p.config.margin_short = a.short_margin;
    p.config.slippage = a.slippage;
    p.config.commission_type = static_cast<int>(a.commission);
    p.config.commission_value = a.fee;
    p.config.process_orders_on_close = false;
    p.price_tick = a.tick;
    p.quantity_step = a.step;
    p.point_value = a.point;
    std::int64_t time = 1'735'689'600'000LL;
    for (const auto& b : r.bars) {
        p.bars.push_back({b.open * a.tick, b.high * a.tick, b.low * a.tick, b.close * a.tick, 1, time});
        time += interval;
    }
    p.script.resize(p.bars.size());
    p.script.front() = r.setup;
    return p;
}

class Host final : public FillPlayer {
    const Case& row_;

    void calculation(std::size_t i, const Bar& bar) override {
        FillPlayer::calculation(i, bar);
        if (i + 2 != program().bars.size()) return;
        before = signed_position_size();
        equity = current_equity() + open_profit(bar.close);
        strategy_entry(row_.id, row_.buy);
    }

public:
    Host(const Program& p, const Case& r) : FillPlayer(p), row_(r) {}
    double before = omitted, equity = omitted;
};

bool check(const Case& r) {
    try {
        const auto p = program_for(r);
        Host host(p, r);
        host.play();
        const auto fills = host.fills();
        if (!(std::abs(host.before - r.before) < 1e-9 && std::abs(host.equity - r.equity) < 1e-7)) {
            std::cerr << "NOT COMPARED " << r.name << ": position/equity at call expected "
                      << r.before << '/' << r.equity << ", got " << host.before << '/' << host.equity << '\n';
            return false;
        }
        if (fills.size() != r.setup.size() + 1) {
            std::cerr << "NOT COMPARED " << r.name << ": expected " << r.setup.size() + 1
                      << " fills, got " << fills.size() << '\n';
            return false;
        }
        const auto& fill = fills.back();
        const int bar = static_cast<int>(p.bars.size()) - 1;
        const double position = r.setup.empty() ? r.units : r.after;
        if (fill.bar == bar && std::abs(fill.ticks - r.fill_ticks) < 1e-7 &&
            std::abs(fill.units - r.units) < 1e-9 &&
            std::abs(host.live_position_size() - position) < 1e-9) return true;
        std::cerr << "FAIL " << r.name << ": expected bar " << bar << ", " << r.units
                  << '@' << r.fill_ticks << ", position " << position << "; got "
                  << describe(fill) << ", position " << host.live_position_size() << '\n';
    } catch (const std::exception& error) {
        std::cerr << "NOT COMPARED " << r.name << ": " << error.what() << '\n';
    }
    return false;
}
} // namespace

int main() {
    std::cerr << std::setprecision(17);
    const std::string path =
        std::string(PINEFORGE_ORDER_LINK_DEFAULT_SIZE_FIXTURE_DIR) + "/rows.tsv";
    std::vector<Case> cases;
    std::string error;
    if (!load(path, cases, error)) {
        std::cerr << "FAIL: private fixture: " << error << '\n';
        return 1;
    }
    bool ok = true;
    for (const auto& c : cases) ok &= check(c);
    return ok ? 0 : 1;
}
