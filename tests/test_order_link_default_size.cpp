// SPDX-License-Identifier: Apache-2.0
// Market entries from the money recordings, with the quantity left to the host.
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

// The table expands defaults into units. Recover the common cash budget
// independently of the tested fills: order_link_margin.inc:423 has 93750
// at 1600 ticks and :427 has 100000 at 1500 ticks, both with tick 0.01.
constexpr double cash = 100'000 * (1500 * 0.01);
constexpr Account bnr1{QtyType::CASH, cash, 2, 60, 100, 0,
                       CommissionType::CASH_PER_CONTRACT, 0.5, 0.01, 0.0001, 1};
constexpr Account bnr3{QtyType::CASH, cash, 2, 60, 100, 0,
                       CommissionType::CASH_PER_CONTRACT, 0.62, 0.25, 1, 5};
constexpr Account bor4{QtyType::CASH, cash, 2, 60, 100, 0,
                       CommissionType::CASH_PER_CONTRACT, 0.005, 0.01, 1, 1};

// Other calls pin the whole percentages to the recorded step:
// order_link_margin.inc:6 (298.0811 at 3356.89), :719 (295.7086 at
// 3347.39 plus 0.5 per unit), :246 (9610 at 38.07 plus 2.5 per order).
constexpr Account bmc1{QtyType::PERCENT_OF_EQUITY, 100, 3, 100, 100, 0,
                       CommissionType::PERCENT, 0, 0.01, 0.0001, 1};
constexpr Account bnp1{QtyType::PERCENT_OF_EQUITY, 99, 1, 100, 100, 1,
                       CommissionType::CASH_PER_CONTRACT, 0.5, 0.01, 0.0001, 1};
constexpr Account bnq2{QtyType::PERCENT_OF_EQUITY, 100, 4, 40, 70, 2,
                       CommissionType::CASH_PER_ORDER, 2.5, 0.01, 1, 1};

struct Ticks { int open, high, low, close; };

struct Recording {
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

const Recording recordings[] = {
    // Recorded on TradingView: 839420 / ((41971 * 0.1) * 100) is just
    // below two. Open one tick lower so either size could fill.
    {"price before point value",
     {QtyType::PERCENT_OF_EQUITY, 100, 1, 100, 100, 0, CommissionType::PERCENT, 0, 0.1, 1, 100},
     839420, {{41971,41971,41971,41971}, {41970,41970,41970,41970}},
     "A", true, 839420, 1, 41970},
    // order_link_margin.inc:258, bnr1 n=0, 0.0
    {"bnr1 0", bnr1, 1000000,
     {{333658,334847,333476,334740}, {334741,335300,334599,334862}},
     "B", true, 1000000, 448.1089, 334741},
    // order_link_margin.inc:292, bnr3 n=15, 0.0
    {"bnr3 15", bnr3, 991969.45,
     {{23745,23754,23744,23745}, {23745,23747,23721,23722}},
     "C", true, 991969.45, 50, 23745},
    // order_link_margin.inc:429, bor4 n=13, 6.13. Flat through close 6.
    {"bor4 13", bor4, 1010732.2400000007,
     {{1524,1525,1521,1523}, {1522,1522,1519,1522}},
     "C", true, 1010732.2400000007, 98489, 1522},
    // order_link_margin.inc:18, bmc1 n=194, 0.0
    {"bmc1 194", bmc1, 909133.5591349994,
     {{324636,325389,323640,324767}, {324766,324966,323600,323954}},
     "B", true, 909133.5591349994, 279.934, 324766},
    // order_link_margin.inc:178, bnp1 n=1, 5.10. The sale also closes P.
    {"bnp1 1", bnp1, 999043.199288,
     {{334961,335949,334917,335689}, {335689,336802,335456,336181},
      {336181,336300,335758,335905}, {335905,335905,335086,335395},
      {335396,335641,335124,335506}, {335506,335607,335023,335434},
      {335435,335577,334720,334816}},
     "D", false, 998141.7575600002, -589.1373, 335434,
     {{Kind::Order, "0.0", "P", {}, true, 294.5888}}, 294.5888, -294.5485},
    // order_link_margin.inc:245, bnq2 n=88, 1.1. B loses one tick plus its fee.
    {"bnq2 88", bnq2, 812607.7599999984,
     {{3224,3236,3220,3220}, {3220,3225,3218,3221}, {3221,3231,3221,3228}},
     "C", true, 812353.0599999984, 25204, 3223,
     {{Kind::Entry, "0.0", "B", {}, true}}, 25220, 50424},
};

Program program_for(const Recording& r) {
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
    const Recording& row_;

    void calculation(std::size_t i, const Bar& bar) override {
        FillPlayer::calculation(i, bar);
        if (i + 2 != program().bars.size()) return;
        before = signed_position_size();
        equity = current_equity() + open_profit(bar.close);
        strategy_entry(row_.id, row_.buy);
    }

public:
    Host(const Program& p, const Recording& r) : FillPlayer(p), row_(r) {}
    double before = omitted, equity = omitted;
};

// "x to ten significant digits, half up, but never coarser than one whole unit of money"
// "r(money) divided by price × point value, then cut down to whole steps by its decimal digits"
bool rounded_cash_order() {
    const Recording r{"rounded cash",
        {QtyType::CASH, 1.99999999996e-300, 1, 100, 100, 0, CommissionType::PERCENT, 0, 1, 1, 1e-300},
        1, {{1,1,1,1}, {1,1,1,1}}, "A", true, 1, 2, 1};
    const auto p = program_for(r);
    Host host(p, r);
    host.play();
    const auto fills = host.fills();
    if (fills.size() != 1) {
        std::cerr << "NOT COMPARED rounded cash: expected 1 fill, got " << fills.size() << '\n';
        return false;
    }
    if (fills.front().units == r.units && fills.front().ticks == r.fill_ticks) return true;
    std::cerr << "FAIL rounded cash: expected 2 units at 1, got " << describe(fills.front()) << '\n';
    return false;
}

bool check(const Recording& r) {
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
    bool ok = rounded_cash_order();
    for (const auto& r : recordings) ok &= check(r);
    // Derived from rule 18b; no TradingView reading of these numbers
    // 60.00000004 / r(10.000000006 * 5 * 1.2) = 60.00000004 / 60.00000004 = 1.
    // Cutting the price first gives 10.00000001 * 5 * 1.2 = 60.00000006;
    // cutting the fee-inclusive price first gives 12.00000001 * 5 = 60.00000005.
    // Either leaves only 999999 steps for the quote and the order.
    ok &= converted_size("point before fee", 60.00000004, 10.000000006, 5, 1,
                         CommissionType::PERCENT, 20, 1'000'000);
    // Derived from rule 18b; no TradingView reading of these numbers
    // V = 40 * 1.00000000015 = 40.000000006. 64.00000001 / r(V * 1.6) = 1.
    // r(40.00000001 * 1.6) = 64.00000002; 64.00000001 / 64.00000002 gives 999999 steps.
    ok &= converted_size("rate before fee", 64.00000001, 40, 1, 1.00000000015,
                         CommissionType::PERCENT, 60, 1'000'000);
    // Derived from rule 18b; no TradingView reading of these numbers
    // 500 / (8 * 3 * 2 + 2) = 10. Scaling the fee by 3 gives 500 / 54 = 9259259 steps;
    // scaling it by 2 gives 500 / 52 = 9615384 steps.
    ok &= converted_size("contract fee", 500, 8, 3, 2, CommissionType::CASH_PER_CONTRACT, 2, 10'000'000);
    // Derived from rule 18b; no TradingView reading of these numbers
    // (260 - 10) / (20 * 1.25) = 10. Converting the ticket gives (260 - 12.5) / 25 = 9.9.
    ok &= converted_size("order fee", 260, 20, 1, 1.25, CommissionType::CASH_PER_ORDER, 10, 10'000'000);
    // Derived from rule 18b; no TradingView reading of these numbers
    // 40 / (40 * 1.0000000001) = 40 / 40.000000004, just below one.
    // Cutting V gives 40 / 40 = 1, or 1000000 steps instead of 999999.
    ok &= converted_size("no fee", 40, 40, 1, 1.0000000001, CommissionType::PERCENT, 0, 999'999);
    return ok ? 0 : 1;
}
