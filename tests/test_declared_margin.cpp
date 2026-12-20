#include "order_link_replay.hpp"

#include <iostream>

namespace {
using namespace pineforge;
using source::PineStrategyConfig;

struct Host final : source::PineStrategyHost {
    bool buy = true;

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("entry", buy);
    }

    void symbol(double percent) {
        set_syminfo_metadata("margin_long", percent);
        set_syminfo_metadata("margin_short", percent);
    }

    bool trade(const char* row, bool is_long, double expected) {
        buy = is_long;
        const Bar bars[] = {{100, 100, 100, 100, 1, 1736121600000LL},
                            {100, 100, 100, 100, 1, 1736121660000LL}};
        run(bars, 2);
        const auto& account = source::OrderLinkTest::active(link_).account;
        const double units = buy ? 10 : -10;
        if (!last_error().empty() || account.state().lots.size() != 1 ||
            account.signed_units() != units || account.average_price() != 100) {
            std::cerr << "NOT COMPARED " << row << ": expected one lot of " << units
                      << " at 100, got " << account.state().lots.size() << " lots, "
                      << account.signed_units() << " at " << account.average_price()
                      << ' ' << last_error() << '\n';
            return false;
        }
        const double actual = account.required(100);
        if (actual == expected) return true;
        std::cerr << "FAIL " << row << ": expected " << expected << ", got " << actual << '\n';
        return false;
    }
};
} // namespace

int main() {
    PineStrategyConfig omitted;
    omitted.default_qty_value = 10;
    auto full = omitted;
    full.margin_long = full.margin_short = 100.0;
    auto half = omitted;
    half.margin_long = 50.0;
    auto zero = omitted;
    zero.margin_long = zero.margin_short = 0.0;

    // At 100 per unit the same ten units require 1000, 500, 250 or nothing.
    bool ok = true;
    const auto check = [&](const char* row, const PineStrategyConfig& config, double expected) {
        Host host;
        host.configure_pine_strategy(config);
        host.symbol(25);
        ok &= host.trade(row, true, expected);
    };
    check("omitted", omitted, 250);
    check("declared 100", full, 1000);
    check("declared 50", half, 500);
    check("declared zero", zero, 0);

    Host plain;
    plain.configure_pine_strategy(omitted);
    ok &= plain.trade("no symbol margin", true, 1000);

    Host replay;
    auto long_only = omitted;
    long_only.margin_long = 100.0;
    replay.configure_pine_strategy(long_only);
    replay.symbol(25);
    ok &= replay.trade("long declared", true, 1000);
    ok &= replay.trade("short inherited", false, 250);

    auto short_only = omitted;
    short_only.margin_short = 100.0;
    replay.configure_pine_strategy(short_only);
    ok &= replay.trade("long inherited after redeclaration", true, 250);
    ok &= replay.trade("short declared after redeclaration", false, 1000);
    replay.symbol(50);
    ok &= replay.trade("updated symbol on omitted side", true, 500);
    ok &= replay.trade("updated symbol on declared side", false, 1000);
    return ok ? 0 : 1;
}
