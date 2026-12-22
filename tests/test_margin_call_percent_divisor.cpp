// SPDX-License-Identifier: Apache-2.0
// Recorded on TradingView with owned scripts: the missing money is not
// rounded. Divided by the declared percent it is, to ten digits. The size
// counts whole units in that amount. The numbers below are our own.
#include <pineforge/bar.hpp>
#include <pineforge/native_run_spec.hpp>
#include <pineforge/order_money.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace {
using namespace pineforge;

// One position opens at the entry price. The next bars stand at the mark.
struct Row {
    const char* name;
    bool buy;
    double percent, point_value, units, entry, mark, capital;
    double cut;
};

class Script final : public source::PineStrategyHost {
public:
    explicit Script(const Row& row) : buy_(row.buy) {
        attach_pine_execution_adapter();
        set_syminfo_type("futures");
        set_syminfo_pointvalue(row.point_value);
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
        source::PineStrategyConfig config;
        config.initial_capital = row.capital;
        config.default_qty_value = row.units;
        // The side without a position has a different margin.
        config.margin_long = row.buy ? row.percent : 100.0;
        config.margin_short = row.buy ? 100.0 : row.percent;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("held", buy_);
    }

private:
    bool buy_;
};

bool declared_percent(const Row& row) {
    const auto flat = [](double price, std::int64_t time) {
        return Bar{price, price, price, price, 1, time};
    };
    const std::array<Bar, 4> bars{{flat(row.entry, 900'000), flat(row.entry, 1'800'000),
                                   flat(row.mark, 2'700'000), flat(row.mark, 3'600'000)}};
    Script book(row);
    book.run(bars.data(), static_cast<int>(bars.size()));
    if (!book.last_error().empty() || book.trade_count() != 1) {
        std::printf("%s NOT COMPARED: expected one closed trade and no error; got %d, error '%s'\n",
                    row.name, book.trade_count(), book.last_error().c_str());
        return false;
    }
    const Trade call = book.get_trade(0);
    if (call.is_long != row.buy || call.exit_comment != "Margin call" || call.exit_price != row.mark) {
        std::printf("%s NOT COMPARED: expected a %s Margin call at %g; got %s '%s' at %.17g\n",
                    row.name, row.buy ? "long" : "short", row.mark, call.is_long ? "long" : "short",
                    call.exit_comment.c_str(), call.exit_price);
        return false;
    }
    const bool same = std::abs(call.qty - row.cut) < 1e-9;
    std::printf("%s %s: expected %g units, got %.17g\n", row.name, same ? "PASS" : "FAIL",
                row.cut, call.qty);
    return same;
}

// The money of the first row with its margin given as a fraction. The double
// 0.07 is above 7 / 100, but 136.50 / 0.07 still rounds to 1950, six times 325.
bool declared_fraction() {
    NativeMarginModel model;
    model.initial_long = model.initial_short = 0.07;
    model.maintenance_long = model.maintenance_short = 0.07;
    model.shortfall_multiple = 4;
    order_machine::Account account({1, 1}, margin_terms(model, order_machine::Terms{1042.25, 1}));
    account.booked({1, 41, 331, true, 0, 41, {}}, 0);
    const auto due = account.look(325, 0);
    const bool same = due.sent && due.steps == 24;
    std::printf("fraction %s: expected a call of 24 units, got %lld%s\n", same ? "PASS" : "FAIL",
                static_cast<long long>(due.steps), due.sent ? "" : " without a call");
    return same;
}
} // namespace

int main() {
    // Each comment gives the missing money, the value of the units it carries
    // at that margin, and how many units that is at price times point value.
    constexpr Row rows[] = {
        // 136.50 at 7 percent is 1950, six times 325.
        {"long 7 percent", true, 7, 1, 41, 331, 325, 1042.25, 24},
        // 246.75 at 7 percent is 3525, three times 1175.
        {"short 7 percent", false, 7, 5, 17, 232, 235, 1406.5, 12},
        // 343.20 at 5 percent is 6864, four times 1716.
        {"long 5 percent", true, 5, 2, 31, 869, 858, 2998.6, 16},
        // 86.85 at 5 percent is 1737, three times 579.
        {"short 5 percent", false, 5, 3, 14, 190, 193, 444.45, 12},
        // The double nearest 537.30 is below it. Rounding the quotient gives
        // 3582 all the same, twice 1791.
        {"long 15 percent", true, 15, 3, 12, 615, 597, 3334.5, 8},
        // Likewise 284.40 at 15 percent is 1896, four times 474.
        {"short 15 percent", false, 15, 2, 29, 231, 237, 2125.5, 16},
        // 288.40 at 35 percent is 824, eight times 103.
        {"long 35 percent", true, 35, 1, 53, 113, 103, 2152.25, 32},
        // 520.80 at 35 percent is 1488, four times 372.
        {"short 35 percent", false, 35, 4, 23, 88, 93, 2933.8, 16},
        // 56.875 at 7 percent is 812.50, two and a half times 325.
        {"between two units", true, 7, 1, 41, 331, 325, 1121.875, 8},
        // 570.4997 at 7 percent is 8149.995714. Five times 1630 is 8150, so
        // four fit. Ten digits are too fine to lift an amount this small.
        {"small account", true, 7, 10, 90, 171, 163, 16898.5003, 16},

        // With an equity near 100,000,000 the tenth digit is worth enough to
        // matter. In two rows rounding the missing money would move the count.
        // 2,399,999.9996 at 25 percent is 9,599,999.998. Forty times 240,000 is
        // 9,600,000, so 39 fit. Rounded first, 2,400,000 would buy forty.
        {"large long, exact difference", true, 25, 50, 1700, 4840, 4800, 103000000.0004, 156},
        // 12,153,164.0625 at 25 percent is 48,612,656.25, exactly 405 times
        // 120,031.25. Rounded first, 12,153,164.06 would buy 404.
        {"large short, exact difference", false, 25, 31.25, 3744, 3745, 3841, 111428085.9375, 1620},
        // In the last two rows the missing money has ten digits already, and
        // rounding the quotient moves the count.
        // 4,199,999.999 at 35 percent is 11,999,999.9971, which rounds to
        // 12,000,000, or 150 times 80,000. Without that round 149 fit.
        {"large long, rounded quotient", true, 35, 20, 3720, 4100, 4000, 107400000.001, 600},
        // 16,076,092.97 at 15 percent is 107,173,953.1333, which rounds to
        // 107,173,953.1. That is below 893 times 120,015.625, or
        // 107,173,953.125, so 892 fit. Without that round 893 would.
        {"large short, rounded quotient", false, 15, 15.625, 6432, 7520, 7681, 115895482.03, 3568},
    };
    bool ok = declared_fraction();
    for (const Row& row : rows) ok &= declared_percent(row);
    return ok ? 0 : 1;
}
