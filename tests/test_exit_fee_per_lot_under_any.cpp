// A fee under the closing rule ANY is rounded once per lot.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();

struct Host final : source::PineStrategyHost {
    Host() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
        set_syminfo_pointvalue(1);
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.pyramiding = 2;
        config.close_entries_rule_any = true;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.3333333334;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
        case 0: strategy_entry("Z", true, none, none, 1); break;
        case 1: strategy_entry("A", true, none, none, 2); break;
        case 2: strategy_exit("global", "", 100, none); break;
        }
    }
};

// One unit at 100 pays 0.3333333334 and two pay 0.6666666668, each rounded
// alone. One charge for the three units would be 1.0000000002, 1 at ten
// significant digits, and its shares 0.3333333333 and 0.6666666667.
struct Row { const char* entry; double units, fee; };
constexpr Row expected[] = {{"Z", 1, 0.3333333334}, {"A", 2, 0.6666666668}};
} // namespace

int main() {
    Host host;
    constexpr auto start = 1736121600000LL;
    Bar bars[4];
    for (int i = 0; i < 4; ++i) bars[i] = {99, 99.25, 98.75, 99, 1, start + i * 60000};
    bars[3].high = 101;
    host.run(bars, 4, "1", "1");

    bool ok = host.last_error().empty() && host.trade_count() == 2;
    for (const Row& want : expected) {
        bool found = false;
        for (int i = 0; i < host.trade_count(); ++i) {
            const Trade sale = host.get_trade(i);
            found |= sale.entry_id == want.entry && sale.qty == want.units
                && sale.exit_price == 100 && sale.exit_commission == want.fee;
        }
        ok &= found;
    }
    if (!ok) {
        std::printf("expected Z 1 with fee 0.3333333334 and A 2 with fee 0.6666666668; "
                    "got %d sales (%s)\n", host.trade_count(), host.last_error().c_str());
        for (int i = 0; i < host.trade_count(); ++i) {
            const Trade sale = host.get_trade(i);
            std::printf("  %s %g at %g fee %.10f\n", sale.entry_id.c_str(), sale.qty,
                        sale.exit_price, sale.exit_commission);
        }
    }
    return ok ? 0 : 1;
}
