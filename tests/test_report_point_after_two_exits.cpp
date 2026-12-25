// docs/pages/report-schema.md, "Equity curve": "A converted script's shows equity
// right after the bar's last fill at that fill's price, or at the close if there
// was no fill." Recorded on TradingView too.
// A program's point is at the bar's close: docs/pages/native-engine.md,
// "Reporting for native hosts", "The equity of that look is the initial capital,
// the closed trades' net profit and the open profit at the bar's close".
// Here two limits fill in one bar and one unit of three stays open.
#include <pineforge/native_host.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t start = 1704067200000, minute = 60000;

// Three units from 100. One limit ends a unit 4 points on, another 6 points on.
struct Script final : source::PineStrategyHost {
    const double side;

    explicit Script(double direction) : side(direction) {
        source::PineStrategyConfig config;
        config.initial_capital = 1000;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("in", side > 0, none, none, 3);
        if (pine_bar_index() == 1) {
            strategy_exit("near", "in", 100 + 4 * side, none, none, none, none, none, "", 1);
            strategy_exit("far", "in", 100 + 6 * side, none, none, none, none, none, "", 1);
        }
    }
};

struct Native final : NativeStrategyHost {
    const double side;

    explicit Native(double direction) : side(direction) {
        NativeRunSpec spec;
        spec.identity = {"two-exits", 1};
        spec.input_tf = spec.script_tf = "1";
        spec.tickerid = "TEST:EXITS";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.initial_capital = 1000;
        spec.point_value = spec.price_tick = spec.account_fx = 1;
        spec.report_policy = NativeReportPolicy::KernelRecorded;
        (void)configure_native(spec);
    }

    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        using namespace native_order;
        const auto index = context.coordinate.interval_index;
        if (index == 0) (void)submit({Transact{3 * side}, "in", ""});
        if (index == 1) {
            (void)submit({Transact{-side}, "near", "", Limit{100 + 4 * side}});
            (void)submit({Transact{-side}, "far", "", Limit{100 + 6 * side}});
        }
    }
};

struct Point {
    double equity, open;
};

bool check(const char* name, const char* kind, BacktestEngine& host, const Bar* bars,
           Point fills, Point quiet) {
    host.run(bars, 4, "1", "1");
    ReportC report{};
    host.fill_report(&report);
    bool ok = host.last_error().empty() && report.equity_curve_len == 4;
    if (!ok) {
        std::printf("%s, %s: expected 4 points, got %lld (%s)\n", name, kind,
                    static_cast<long long>(report.equity_curve_len), host.last_error().c_str());
    } else {
        const auto& at_fill = report.equity_curve[2];
        const auto& at_close = report.equity_curve[3];
        ok = at_fill.equity == fills.equity && at_fill.open_profit == fills.open
            && at_close.equity == quiet.equity && at_close.open_profit == quiet.open;
        if (!ok)
            std::printf("%s, %s: expected %g with %g open, then %g with %g open; "
                        "got %g with %g, then %g with %g\n",
                        name, kind, fills.equity, fills.open, quiet.equity, quiet.open,
                        at_fill.equity, at_fill.open_profit, at_close.equity,
                        at_close.open_profit);
    }
    BacktestEngine::free_report(&report);
    return ok;
}

// Both units leave in the third bar. The fourth has no fill.
bool row(const char* name, double side, const Bar& exits, const Bar& after, Point fills,
         Point close, Point quiet) {
    const Bar bars[] = {{100, 100, 100, 100, 1, start},
                        {100, 100, 100, 100, 1, start + minute}, exits, after};
    Script script(side);
    Native native(side);
    const bool pine = check(name, "script", script, bars, fills, quiet);
    const bool kernel = check(name, "native", native, bars, close, quiet);
    return pine && kernel;
}
} // namespace

int main() {
    constexpr auto third = start + 2 * minute, fourth = third + minute;

    // Sold at 104 and 106: 4 + 6 = 10 booked. The unit left is 106 - 100 = 6 up:
    // 1000 + 10 + 6 = 1016. At 104 it would be 4 up.
    // A program's point is at the close of 103, 3 up: 1000 + 10 + 3 = 1013.
    // The next bar closes at 105: 1010 + 5 = 1015.
    const bool bought = row("long", 1, {100, 107, 99, 103, 1, third},
                            {103, 106, 102, 105, 1, fourth}, {1016, 6}, {1013, 3}, {1015, 5});

    // Bought back at 96 and 94: 4 + 6 = 10 booked. The unit left is 100 - 94 = 6 up:
    // 1000 + 10 + 6 = 1016. At 96 it would be 4 up.
    // A program's point is at the close of 97, 3 up: 1000 + 10 + 3 = 1013.
    // The next bar closes at 95: 1010 + 5 = 1015.
    const bool sold = row("short", -1, {100, 101, 93, 97, 1, third},
                          {97, 98, 94, 95, 1, fourth}, {1016, 6}, {1013, 3}, {1015, 5});

    // The bar opens at 107, past both limits, and one round sells both units there:
    // 7 + 7 = 14 booked. The unit left is 107 - 100 = 7 up: 1000 + 14 + 7 = 1021.
    // After only one of the two sales 14 would be open.
    // A program's point is at the close of 103, 3 up: 1000 + 14 + 3 = 1017.
    // The next bar closes at 105: 1014 + 5 = 1019.
    const bool bought_open = row("long, both at the open", 1, {107, 108, 102, 103, 1, third},
                                 {103, 106, 102, 105, 1, fourth}, {1021, 7}, {1017, 3}, {1019, 5});

    // The bar opens at 93 and one round buys both units back there: 7 + 7 = 14 booked.
    // The unit left is 100 - 93 = 7 up: 1000 + 14 + 7 = 1021. After only one of the
    // two 14 would be open.
    // A program's point is at the close of 97, 3 up: 1000 + 14 + 3 = 1017.
    // The next bar closes at 95: 1014 + 5 = 1019.
    const bool sold_open = row("short, both at the open", -1, {93, 98, 92, 97, 1, third},
                               {97, 98, 94, 95, 1, fourth}, {1021, 7}, {1017, 3}, {1019, 5});

    return bought && sold && bought_open && sold_open ? 0 : 1;
}
