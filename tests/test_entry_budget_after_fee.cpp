// SPDX-License-Identifier: Apache-2.0
#include "order_link_replay.hpp"

namespace {
using namespace order_link_replay;
using pineforge::CommissionType;

struct LimitEntry final : FillPlayer {
    using FillPlayer::FillPlayer;
    double quote = omitted;

    void calculation(std::size_t i, const Bar& bar) override {
        FillPlayer::calculation(i, bar);
        if (i == 0) quote = default_entry_qty(bar.close);
    }
};

struct Case {
    const char* name;
    CommissionType kind;
    double fee, equity, step, units;
};

bool check(const Case& row, bool buy) {
    Program p;
    p.config.initial_capital = row.equity;
    p.config.default_qty_type = static_cast<int>(pineforge::QtyType::PERCENT_OF_EQUITY);
    p.config.default_qty_value = 100;
    p.config.commission_type = static_cast<int>(row.kind);
    p.config.commission_value = row.fee;
    p.config.margin_long = p.config.margin_short = 0;
    p.config.process_orders_on_close = false;
    p.price_tick = 0.10;
    p.quantity_step = row.step;
    p.bars = {point(0.10, interval), point(0.10, 2 * interval)};
    Call entry{Kind::Entry, "limit", "A", {}, buy};
    entry.limit = 0.10;
    p.script = {{entry}, {}};

    const char* side = buy ? " long" : " short";
    try {
        LimitEntry host(p);
        host.play();
        const bool quoted = host.quote == row.units;
        if (!quoted)
            std::cerr << "FAIL " << row.name << side << ": expected quote " << row.units
                      << ", got " << host.quote << '\n';
        const auto fills = host.fills();
        const std::size_t count = row.units == 0 ? 0 : 1;
        if (fills.size() != count) {
            std::cerr << "NOT COMPARED " << row.name << side << ": expected " << count
                      << " fills, got " << fills.size() << '\n';
            return false;
        }
        if (!count) return quoted;
        const double signed_units = buy ? row.units : -row.units;
        const auto& fill = fills.front();
        if (fill.bar == 1 && fill.ticks == 1 && fill.units == signed_units) return quoted;
        std::cerr << "FAIL " << row.name << side << ": expected " << signed_units
                  << " units at one tick on bar 1, got " << describe(fill) << '\n';
    } catch (const std::exception& error) {
        std::cerr << "NOT COMPARED " << row.name << side << ": expected two bars, got "
                  << error.what() << '\n';
    }
    return false;
}
} // namespace

int main() {
    const Case rows[] = {
        // Round the money left after the fee: r(1 - 0.90) / 0.10 = 1.
        // Without rounding, 0.09999999999999998 buys 0 whole or 999 thousandth steps.
        {"whole", CommissionType::CASH_PER_ORDER, 0.90, 1, 1, 1},
        {"thousandths", CommissionType::CASH_PER_ORDER, 0.90, 1, 0.001, 1},
        // A percentage raises the price: 1 / r(0.10 * 1.25) = 8.
        {"percentage", CommissionType::PERCENT, 25, 1, 1, 8},
        // r(0.99 - 0.90) / 0.10 = 0.9, below one step. With no fee, 1 / 0.10 = 10.
        {"cent short", CommissionType::CASH_PER_ORDER, 0.90, 0.99, 1, 0},
        {"free", CommissionType::CASH_PER_ORDER, 0, 1, 1, 10},
    };
    bool ok = true;
    for (const auto& row : rows)
        for (bool buy : {true, false}) ok &= check(row, buy);
    return ok ? 0 : 1;
}
