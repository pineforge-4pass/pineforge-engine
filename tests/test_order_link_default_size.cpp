// SPDX-License-Identifier: Apache-2.0
// Market entries with the quantity left to the default size.
#include "order_link_replay.hpp"

namespace {
using namespace order_link_replay;
using pineforge::CommissionType;
using pineforge::QtyType;

struct Account {
    QtyType type;
    double size;
    int pyramiding, long_margin, short_margin, slippage;
    CommissionType commission;
    double fee, tick, step, point;
};

// The three cash accounts share one budget. A cash budget reserves no
// per-contract fee: the units are the budget over price times point value.
constexpr double cash = 1'200'000;
constexpr Account cash_fine{QtyType::CASH, cash, 2, 50, 90, 0,
                            CommissionType::CASH_PER_CONTRACT, 0.4, 0.05, 0.001, 2};
constexpr Account cash_coarse{QtyType::CASH, cash, 2, 50, 90, 0,
                              CommissionType::CASH_PER_CONTRACT, 0.7, 0.5, 1, 0.002};
constexpr Account cash_whole{QtyType::CASH, cash, 2, 50, 90, 0,
                             CommissionType::CASH_PER_CONTRACT, 0.004, 0.0007, 1, 0.75};

// A share of equity takes off a fee per order before rounding the budget.
// A fee per unit is added to the price times point value.
constexpr Account whole_equity{QtyType::PERCENT_OF_EQUITY, 100, 2, 100, 100, 0,
                               CommissionType::PERCENT, 0, 0.05, 0.001, 2};
constexpr Account reversal{QtyType::PERCENT_OF_EQUITY, 97, 1, 100, 100, 3,
                           CommissionType::CASH_PER_CONTRACT, 0.3, 0.05, 0.001, 2};
constexpr Account added{QtyType::PERCENT_OF_EQUITY, 98, 3, 30, 60, 3,
                        CommissionType::CASH_PER_ORDER, 1.75, 0.02, 1, 0.002};

struct Ticks { int open, high, low, close; };

struct Case {
    const char* name;
    Account account;
    double capital;
    std::vector<Ticks> bars; // through the fill bar; the preceding close sends the entry
    const char* id;
    bool buy;
    double equity, units, fill_ticks;
    Calls setup{}; // first close, only when there was an earlier fill
    double before = 0, after = 0;
};

const Case cases[] = {
    // 6 / ((3 * 0.1) * 10) is just below two: 3 * 0.1 is
    // 0.30000000000000004, so one unit costs 3.0000000000000004.
    // Open one tick lower so either size could fill.
    {"price before point value",
     {QtyType::PERCENT_OF_EQUITY, 100, 1, 100, 100, 0, CommissionType::PERCENT, 0, 0.1, 1, 10},
     6, {{3,3,3,3}, {2,2,2,2}},
     "A", true, 6, 1, 2},
    // 1200000 / (25040.15 * 2) = 23.9615..., cut to 23.961.
    {"cash fine step", cash_fine, 1050000,
     {{500791,500812,500774,500803}, {500804,500829,500786,500817}},
     "B", true, 1050000, 23.961, 500804},
    // 1200000 / (58416.5 * 0.002) = 10271.07..., cut to 10271 whole units.
    {"cash coarse step", cash_coarse, 975310.25,
     {{116828,116840,116822,116833}, {116833,116839,116817,116821}},
     "C", true, 975310.25, 10271, 116833},
    // 1200000 / (85.4329 * 0.75) = 18728.15..., cut to 18728. The fill bar
    // opens a tick lower.
    {"cash whole units", cash_whole, 1020404.68,
     {{122058,122071,122033,122047}, {122046,122052,122019,122040}},
     "C", true, 1020404.68, 18728, 122046},
    // 876543.211 (ten digits) / (3243.50 * 2) = 135.1230..., cut to 135.123.
    {"whole equity", whole_equity, 876543.2109876543,
     {{64800,64950,64760,64870}, {64869,64900,64700,64750}},
     "B", true, 876543.2109876543, 135.123, 64869},
    // P fills 43.625 units at 7011.80 (three ticks above the open); by the
    // call it has paid 13.0875 and is 1.50 per unit lower, so equity is
    // 612345.678 - 13.0875 - 130.875 = 612201.7155. 97% of it is 593835.664
    // to ten digits; the sale uses 7010.15 * 2 + 0.30 = 14020.6 per unit:
    // 42.3545..., cut to 42.354. The sale also closes P.
    {"reversal", reversal, 612345.678,
     {{140213,140251,140197,140233}, {140233,140276,140184,140206},
      {140206,140229,140168,140187}},
     "D", false, 612201.7155, -85.979, 140203,
     {{Kind::Order, "setup", "P", {}, true, 43.625}}, 43.625, -42.354},
    // B: (708987.6444 - 1.75) / (4208.80 * 0.002) = 84226.6..., cut to 84226.
    // It fills at 4208.80 and is 9.80 per unit lower by the call:
    // 723456.78 - 1.75 - 1650.8296 = 721804.2004. C: (707368.1164 - 1.75)
    // / (4199.06 * 0.002) = 84229.1..., cut to 84229.
    {"added entry", added, 723456.78,
     {{210391,210452,210377,210437}, {210437,210470,209921,209950},
      {209950,209998,209931,209977}},
     "C", true, 721804.2004, 84229, 209953,
     {{Kind::Entry, "setup", "B", {}, true}}, 84226, 168455},
};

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

// A share of the equity: "x to ten significant digits, half up, but never coarser than one whole unit of money".
// An amount of cash counts as it is written, with all of its digits.
// Both: divided by "price × point value, then cut down to whole steps by its decimal digits".
bool tiny_budget(const char* name, QtyType type, double size, double units) {
    const Case r{name,
        {type, size, 1, 100, 100, 0, CommissionType::PERCENT, 0, 1, 1, 1e-300},
        1, {{1,1,1,1}, {1,1,1,1}}, "A", true, 1, units, 1};
    const auto p = program_for(r);
    Host host(p, r);
    host.play();
    const auto fills = host.fills();
    if (fills.size() != 1) {
        std::cerr << "NOT COMPARED " << name << ": expected 1 fill, got " << fills.size() << '\n';
        return false;
    }
    if (fills.front().units == r.units && fills.front().ticks == r.fill_ticks) return true;
    std::cerr << "FAIL " << name << ": expected " << units << " units at 1, got "
              << describe(fills.front()) << '\n';
    return false;
}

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

struct LiveSize final : Player {
    using Player::Player;
    bool buy = true;
    double cash_quote = omitted, fixed_quote = omitted, after_cash = omitted;

    void calculation(std::size_t i, const Bar& bar) override {
        auto& declaration = fixture_configuration();
        if (i == 0) {
            declaration.default_qty_type = static_cast<int>(QtyType::CASH);
            declaration.default_qty_value = 9;
            cash_quote = default_entry_qty(bar.close);
            strategy_entry("cash", buy);
        } else if (i == 1) {
            after_cash = live_position_size();
            declaration.default_qty_type = static_cast<int>(QtyType::FIXED);
            declaration.default_qty_value = 3;
            fixed_quote = default_entry_qty(bar.close);
            strategy_entry("fixed", buy);
        }
    }
};

bool live_size(bool buy) {
    Program p;
    p.config.default_qty_type = static_cast<int>(QtyType::FIXED);
    p.config.default_qty_value = 2;
    p.price_tick = p.quantity_step = 1;
    constexpr std::int64_t start = 1'735'689'600'000LL;
    p.bars = {point(10, start), point(10, start + interval), point(10, start + 2 * interval)};
    p.script.resize(p.bars.size());
    LiveSize host(p);
    host.buy = buy;
    host.play();
    // Nine in cash cannot buy a whole unit at ten. Three fixed units can fill.
    if (host.cash_quote == 0 && host.after_cash == 0 && host.fixed_quote == 3 &&
        host.live_position_size() == (buy ? 3 : -3)) return true;
    std::cerr << "FAIL live size " << (buy ? "buy" : "sell") << ": quotes "
              << host.cash_quote << ", " << host.fixed_quote << "; positions "
              << host.after_cash << ", " << host.live_position_size() << '\n';
    return false;
}

// Each invented example sends an unsized entry at the quoted price.
// Compare both answers with an independent whole-step count.
struct QuotedEntry final : FillPlayer {
    using FillPlayer::FillPlayer;
    double quote = omitted;

    void calculation(std::size_t i, const Bar& bar) override {
        FillPlayer::calculation(i, bar);
        if (i == 0) {
            quote = default_entry_qty(bar.close);
            strategy_entry("entry", true);
        }
    }
};

bool converted_size(const char* name, double money, double price, double point,
                    double rate, CommissionType kind, double fee, std::int64_t steps) {
    Program p;
    p.config.initial_capital = money;
    p.config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
    p.config.default_qty_value = 100;
    p.config.commission_type = static_cast<int>(kind);
    p.config.commission_value = fee;
    p.config.margin_long = p.config.margin_short = 0;
    p.config.process_orders_on_close = false;
    p.point_value = point;
    p.price_tick = price;
    p.quantity_step = 0.000001;
    constexpr std::int64_t start = 1'735'689'600'000LL;
    p.bars = {{price, price, price, price, 1, start},
              {price, price, price, price, 1, start + interval}};
    p.script.resize(p.bars.size());
    try {
        QuotedEntry host(p);
        if (!host.set_account_currency_fx_series(&start, &rate, 1)) {
            std::cerr << "NOT COMPARED " << name << ": expected rate " << rate
                      << ", got no installed rate\n";
            return false;
        }
        host.play();
        const auto fills = host.fills();
        if (fills.size() != 1) {
            std::cerr << "NOT COMPARED " << name << ": expected one fill, got " << fills.size() << '\n';
            return false;
        }
        const double expected = steps / 1'000'000.0;
        if (host.quote == expected && fills.front().units == expected) return true;
        std::cerr << "FAIL " << name << ": expected " << steps << " steps, got quote "
                  << host.quote << " and fill " << fills.front().units << '\n';
    } catch (const std::exception& error) {
        std::cerr << "NOT COMPARED " << name << ": expected quote and fill, got " << error.what() << '\n';
    }
    return false;
}
} // namespace

int main() {
    std::cerr << std::setprecision(17);
    // expectation corrected: 2 -> 1 for cash, because an amount of cash isn't rounded
    // (recorded on TradingView on 22 December 2026). The same money as a share of an
    // equity of 1 is rounded to 2e-300 and buys two.
    bool ok = tiny_budget("cash as it is written", QtyType::CASH, 1.99999999996e-300, 1);
    ok &= tiny_budget("rounded share of the equity", QtyType::PERCENT_OF_EQUITY, 1.99999999996e-298, 2);
    for (bool buy : {true, false}) ok &= live_size(buy);
    for (const auto& r : cases) ok &= check(r);
    // 60.00000004 / r(10.000000006 * 5 * 1.2) = 60.00000004 / 60.00000004 = 1.
    // Cutting the price first gives 10.00000001 * 5 * 1.2 = 60.00000006;
    // cutting the fee-inclusive price first gives 12.00000001 * 5 = 60.00000005.
    // Either leaves only 999999 steps for the quote and the order.
    ok &= converted_size("point before fee", 60.00000004, 10.000000006, 5, 1,
                         CommissionType::PERCENT, 20, 1'000'000);
    // V = 40 * 1.00000000015 = 40.000000006. 64.00000001 / r(V * 1.6) = 1.
    // r(40.00000001 * 1.6) = 64.00000002; 64.00000001 / 64.00000002 gives 999999 steps.
    ok &= converted_size("rate before fee", 64.00000001, 40, 1, 1.00000000015,
                         CommissionType::PERCENT, 60, 1'000'000);
    // 500 / (8 * 3 * 2 + 2) = 10. Scaling the fee by 3 gives 500 / 54 = 9259259 steps;
    // scaling it by 2 gives 500 / 52 = 9615384 steps.
    ok &= converted_size("contract fee", 500, 8, 3, 2, CommissionType::CASH_PER_CONTRACT, 2, 10'000'000);
    // (260 - 10) / (20 * 1.25) = 10. Converting the order fee gives (260 - 12.5) / 25 = 9.9.
    ok &= converted_size("order fee", 260, 20, 1, 1.25, CommissionType::CASH_PER_ORDER, 10, 10'000'000);
    // 40 / (40 * 1.0000000001) = 40 / 40.000000004, just below one.
    // Cutting V gives 40 / 40 = 1, or 1000000 steps instead of 999999.
    ok &= converted_size("no fee", 40, 40, 1, 1.0000000001, CommissionType::PERCENT, 0, 999'999);
    return ok ? 0 : 1;
}
