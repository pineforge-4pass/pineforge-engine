// D6 rows 15/16/18. Written first; each G row pins code/args from
// MAP.md, never from an executed output. Uses the existing module C ABI
// wrapper over scripted PineStrategyHost callbacks, not a copied run loop.
#include <pineforge/native_module.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
constexpr double na = std::numeric_limits<double>::quiet_NaN();
int checks = 0;
int failures = 0;
const char* row = "";
void check(bool ok, const char* expression, int line) {
    ++checks;
    if (!ok) {
        ++failures;
        std::fprintf(stderr, "FAIL [%s] line %d: %s\n", row, line, expression);
    }
}
#define CHECK(expression) check((expression), #expression, __LINE__)
bool same_bits(double a, double b) { return std::memcmp(&a, &b, sizeof(a)) == 0; }
std::string text(const char* value) { return value ? value : "<null>"; }

enum class Shape {
    Profit, Loss, Trail, PendingProfit, PendingLoss, Absolute,
    Placeholder, NoExit, FilledCounter, Drawdown, Intraday, Preclose, InfiniteConfigured
};

class SourceProbe : public source::PineStrategyHost {
public:
    Shape shape = Shape::Profit;
    double operand = 0x1p1023;
    double capital = 0x1p1023;
    bool short_side = false;
    int calls = 0;
    int waiting = 0, working = 0;
    bool saw_entry_fill = false;

    void observe_exit(bool before_fill) {
        int entries = 0;
        link_.standing_orders([&](const source::OrderLink::StandingOrder& order) {
            if (order.id == "E" && order.family == source::PineOrderFamily::Entry) {
                CHECK(!order.buy && order.units == 1.0);
                ++entries;
            }
            if (order.id != "X") return true;
            CHECK(order.from_entry == "E" && same_bits(order.profit_ticks, operand));
            if (before_fill) {
                CHECK(std::isnan(order.limit) && std::isnan(order.units));
                ++waiting;
            } else {
                CHECK(order.buy && order.units == 1.0);
                // derived from the rule; the old value had no TradingView reading
                // 12a. expectation corrected: 0 or 1 -> -100, because the short opened at 100.
                CHECK(same_bits(order.limit, -100.0));
                ++working;
            }
            return true;
        });
        if (before_fill) {
            CHECK(entries == 1);
        } else {
            CHECK(entries == 0 && live_position_size() == -1.0);
            saw_entry_fill = true;
        }
    }

    void setup(Shape chosen, double ticks, double initial, bool is_short = false,
               bool calc_on_fills = false) {
        shape = chosen;
        operand = ticks;
        capital = initial;
        short_side = is_short;
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 0.0;
        config.margin_long = config.margin_short = 0.0;
        config.pyramiding = 1;
        config.calc_on_order_fills = calc_on_fills;
        configure_pine_strategy(config);
        syminfo_mintick_ = 1.0;
        fixture_retain_all_events();
    }
    void on_source_bar(const Bar&) override {
        const int index = calls++;
        if (shape == Shape::Drawdown) {
            if (index == 0) set_pine_risk_max_drawdown(operand, true);
            return;
        }
        if (shape == Shape::InfiniteConfigured) {
            // Test-only injection bypasses the S setter: configured infinity
            // must not be counted as engine-derived at the threshold use.
            if (index == 0) adapter_.set_risk_max_drawdown(operand, true);
            return;
        }
        if (index == 0) {
            if (shape == Shape::FilledCounter)
                set_pine_risk_max_intraday_filled_orders(std::numeric_limits<int>::max());
            strategy_entry("E", !short_side, na, na, 1.0);
            if (shape == Shape::PendingProfit || shape == Shape::PendingLoss) {
                // Explicit qty deliberately makes this definition unanchorable
                // (anchorable_relative_exit); exercise fill-point arithmetic,
                // not the level that a program's child gets at the fill.
                strategy_exit("X", "E", na, na, na, na, na, 100.0, "", 1.0, "",
                              shape == Shape::PendingProfit ? operand : na,
                              shape == Shape::PendingLoss ? operand : na);
            } else if (shape == Shape::Placeholder) {
                strategy_exit("X", "E", na, na, na, na, na, 100.0, "", na, "",
                              operand, na);
                observe_exit(true);
            }
        }
        if (index == 1 && shape == Shape::Placeholder) observe_exit(false);
        if (index == 2) {
            if (shape == Shape::Profit || shape == Shape::Loss) {
                strategy_exit("X", "E", na, na, na, na, na, 100.0, "", na, "",
                              shape == Shape::Profit ? operand : na,
                              shape == Shape::Loss ? operand : na);
            } else if (shape == Shape::Trail) {
                strategy_exit("X", "E", na, na, operand, 0.0);
            } else if (shape == Shape::Absolute) {
                strategy_exit("X", "E", operand, na);
            } else if (shape == Shape::Intraday) {
                set_pine_risk_max_intraday_loss(operand, true);
            } else if (shape == Shape::Preclose) {
                set_pine_risk_max_intraday_loss(operand, true);
                strategy_close("E", "", na, na, true);
                // This is the final bar. Keep the limit active through the
                // close and check for the settled fill even on error.
            }
        }
        if (index == 4 && (shape == Shape::Placeholder || shape == Shape::NoExit
                          || shape == Shape::FilledCounter))
            strategy_close("E", "", na, na, true);
    }
};
} // namespace

PINEFORGE_EXPORT_NATIVE_STRATEGY(SourceProbe);

namespace {
struct Run {
    pf_strategy_t handle = nullptr;
    SourceProbe* host = nullptr;
    pf_report_t report{};
    std::string code;
    std::string args;
    int status = -1;
    Run(Shape shape, double operand, double capital, double price, bool short_side = false,
        bool magnified_fills = false) {
        handle = strategy_create(nullptr);
        CHECK(handle != nullptr);
        if (!handle) return;
        host = dynamic_cast<SourceProbe*>(static_cast<BacktestEngine*>(handle));
        CHECK(host != nullptr);
        if (!host) return;
        host->setup(shape, operand, capital, short_side, magnified_fills);
        std::vector<pf_bar_t> bars;
        const int bar_count = shape == Shape::Preclose ? 3 : 40;
        for (int i = 0; i < bar_count; ++i) {
            const double p = (shape == Shape::Intraday || shape == Shape::Preclose) && i >= 2
                ? price - 1.0 : price;
            bars.push_back({p, p, p, p, 1.0, 1700000040000LL
                + static_cast<std::int64_t>(i) * 60000});
        }
        if (magnified_fills) {
            // The module wrapper accepts only the default sampler. Drive the
            // same module host with the C++ magnifier and publish its report.
            host->run(reinterpret_cast<const Bar*>(bars.data()),
                      static_cast<int>(bars.size()), "1", "1", true);
            native_module::publish_report(host, &report);
        } else {
            run_backtest_full(handle, bars.data(), static_cast<int>(bars.size()), "1", "1", 0, 4,
                              PF_MAGNIFIER_ENDPOINTS, &report);
        }
        code = text(strategy_get_last_error_code(handle));
        args = text(strategy_get_last_error_args(handle));
        status = strategy_last_run_status(handle);
    }
    ~Run() { report_free(&report); strategy_free(handle); }
    Run(const Run&) = delete;
    Run& operator=(const Run&) = delete;
};

void row15_finite_relative_sum_overflow() {
    struct Case { Shape shape; const char* name; int exit_bar; bool open; };
    const Case cases[] = {
        {Shape::Profit, "row15_known_profit_sum", 3, false},
        {Shape::Loss, "row15_known_loss_sum", 3, false},
        // A trail's stop stays the number it is beyond the count, so without an
        // offset the price is at it at the next look.
        {Shape::Trail, "row15_known_trail_sum", 3, false},
        {Shape::PendingProfit, "row15_fill_profit_sum", 1, false},
        {Shape::PendingLoss, "row15_fill_loss_sum", 1, false},
    };
    for (const auto& [shape, name, exit_bar, open] : cases) {
        row = name;
        Run run(shape, 0x1p1023, 0x1p1023, 0x1p1023,
                shape == Shape::Loss || shape == Shape::PendingLoss);
        CHECK(run.status == 0 && run.code.empty() && run.host && run.host->calls == 40); // moved: an overflow carries on and prints absent
        CHECK(run.report.total_trades == 1 && run.report.trades_len == 1 && run.report.trades);
        if (run.report.trades && run.report.trades_len == 1) {
            const auto& t = run.report.trades[0];
            CHECK(t.entry_price == 0x1p1023 && t.qty == 1 && t.pnl == 0);
            CHECK(t.entry_bar_index == 1 && t.exit_bar_index == exit_bar);
            CHECK(t.exit_price == 0x1p1023 && t.open_at_end == open);
        }
    }
}

void row16_placeholder_withdrawal_keep(bool raw_projection = false) {
    row = raw_projection ? "row16_invalid_installed_level_placeholder_keep"
                         : "row16_placeholder_withdrawal_keep";
    Run placeholder(Shape::Placeholder, 200.0, 10000.0, 100.0, true, raw_projection);
    Run control(Shape::NoExit, 0.0, 10000.0, 100.0, true, raw_projection);
    CHECK(placeholder.code.empty() && placeholder.args.empty() && placeholder.status == 0);
    CHECK(control.code.empty() && control.status == 0);
    CHECK(placeholder.report.trades_len == 1 && control.report.trades_len == 1);
    if (placeholder.report.trades_len == 1 && control.report.trades_len == 1) {
        const auto& a = placeholder.report.trades[0];
        const auto& b = control.report.trades[0];
        CHECK(a.entry_time == b.entry_time && a.exit_time == b.exit_time);
        CHECK(same_bits(a.entry_price, b.entry_price));
        CHECK(same_bits(a.exit_price, b.exit_price));
        CHECK(same_bits(a.pnl, b.pnl));
        CHECK(same_bits(a.pnl_pct, b.pnl_pct));
        CHECK(same_bits(a.max_runup, b.max_runup));
        CHECK(same_bits(a.max_drawdown, b.max_drawdown));
        CHECK(same_bits(a.qty, b.qty) && same_bits(a.commission, b.commission));
        CHECK(a.is_long == b.is_long && a.open_at_end == b.open_at_end);
        CHECK(a.entry_bar_index == b.entry_bar_index && a.exit_bar_index == b.exit_bar_index);
    }
    if (placeholder.host) {
        CHECK(placeholder.host->saw_entry_fill);
        const int withdrawn = placeholder.host->waiting - placeholder.host->working;
        // derived from the rule; the old value had no TradingView reading
        // 7, 9. expectation corrected: (1, 1) -> (1, 0), because X binds to the new lot.
        CHECK(placeholder.host->waiting == 1 && withdrawn == 0);
        int fills = 0;
        for (const auto& event : placeholder.host->native_events(0)) {
            if (!event.command) continue;
            const auto* fill = std::get_if<native_order::ExecutionAppliedEvent>(&*event.command);
            if (!fill) continue;
            CHECK(fill->definition && fill->definition->request.label != "X");
            ++fills;
        }
        CHECK(fills == 2);
        CHECK(placeholder.host->trade_count() == 1);
        if (placeholder.host->trade_count() == 1)
            CHECK(placeholder.host->get_trade(0).exit_id != "X");
    }
}

void row16_invalid_installed_level_placeholder_keep() {
    // The fill reply sees the same buy limit: 100 minus 200 ticks of 1.
    row16_placeholder_withdrawal_keep(true);
}

void overflowing_mark_without_a_risk_limit() {
    for (bool short_side : {false, true}) {
        row = short_side ? "short_equity_overflow" : "long_equity_overflow";
        SourceProbe host;
        host.setup(Shape::NoExit, 0, 0x1.8p1023, short_side);
        host.set_syminfo_pointvalue(0x1p1022);
        const double entry = short_side ? 2 : 1;
        const double mark = short_side ? 1 : 2;
        // One unit earns 2^1022 on the third bar; adding 3 * 2^1022 overflows.
        const Bar bars[] = {
            {entry, entry, entry, entry, 1, 1700000040000LL},
            {entry, entry, entry, entry, 1, 1700000100000LL},
            {mark, mark, mark, mark, 1, 1700000160000LL},
            {entry, entry, entry, entry, 1, 1700000220000LL},
        };
        host.run(bars, 4, "1", "1");
        CHECK(host.calls == 4);
        CHECK(host.last_run_status() == 0 && host.last_error().empty());
        ReportC report{};
        host.fill_report(&report);
        CHECK(report.equity_curve_len == 4 && report.equity_curve);
        if (report.equity_curve_len == 4 && report.equity_curve) {
            CHECK(std::isnan(report.equity_curve[2].equity));
            CHECK(report.equity_curve[3].equity == 0x1.8p1023);
        }
        BacktestEngine::free_report(&report);
    }
}

void row18_threshold_overflow() {
    for (const Shape shape : {Shape::Drawdown, Shape::Intraday, Shape::Preclose}) {
        row = shape == Shape::Drawdown ? "row18_drawdown_threshold"
            : shape == Shape::Intraday ? "row18_marked_intraday_threshold"
                                       : "row18_preclose_intraday_threshold";
        Run run(shape, 0x1p1023, 10000.0, 100.0);
        // A hundredth of the percentage, times the account balance, is above every double.
        CHECK(run.status == 0 && run.code.empty() && run.args.empty()); // moved: an overflow carries on and prints absent
        CHECK(run.host && run.host->calls == (shape == Shape::Preclose ? 3 : 40));
        CHECK(run.report.total_trades == (shape == Shape::Drawdown ? 0 : 1)); // moved: an overflow carries on and prints absent
        if (run.report.trades && run.report.trades_len == 1) {
            const auto& t = run.report.trades[0];
            CHECK(t.qty == 1 && t.entry_price == 100 && t.exit_price == 99 && t.pnl == -1);
            CHECK(t.open_at_end == (shape == Shape::Intraday));
        }
        if (shape == Shape::Preclose) {
            CHECK(run.host && run.host->calls == 3);
            int closed = 0;
            if (run.host) {
                for (const auto& event : run.host->native_events(0)) {
                    if (!event.command) continue;
                    const auto* applied = std::get_if<native_order::ExecutionAppliedEvent>(
                        &*event.command);
                    if (!applied || applied->closed_trade_count == 0) continue;
                    CHECK(applied->closed_trade_count == 1);
                    CHECK(same_bits(applied->closed_units, 1.0));
                    CHECK(same_bits(applied->resolved_price, 99.0));
                    ++closed;
                }
            }
            CHECK(closed == 1);
        }
    }
}

void row18_infinite_configured_limit_is_not_g() {
    row = "row18_infinite_configured_limit_is_not_g";
    Run run(Shape::InfiniteConfigured, std::numeric_limits<double>::infinity(), 10000.0, 100.0);
    CHECK(run.code.empty() && run.args.empty());
    CHECK(run.status == 0);
    CHECK(run.host && run.host->calls == 40);
    CHECK(run.report.total_trades == 0);
}

void row20_filled_counter_keep() {
    row = "row20_filled_counter_keep";
    Run run(Shape::FilledCounter, 0.0, 10000.0, 100.0);
    Run control(Shape::NoExit, 0.0, 10000.0, 100.0);
    CHECK(run.code.empty() && run.args.empty() && run.status == 0);
    CHECK(control.code.empty() && control.status == 0);
    CHECK(run.report.trades_len == 1 && control.report.trades_len == 1);
    CHECK(run.host && run.host->calls == 40);
    if (run.report.trades_len == 1 && control.report.trades_len == 1) {
        CHECK(same_bits(run.report.trades[0].entry_price, control.report.trades[0].entry_price));
        CHECK(same_bits(run.report.trades[0].exit_price, control.report.trades[0].exit_price));
        CHECK(same_bits(run.report.trades[0].pnl, control.report.trades[0].pnl));
        CHECK(same_bits(run.report.trades[0].qty, control.report.trades[0].qty));
        CHECK(same_bits(run.report.trades[0].qty, 1.0));
    }
}

void finite_relative_bits() {
    row = "row15_finite_relative_near_boundary_bits";
    Run relative(Shape::Profit, 0x1p1022, 0x1p1023, 0x1p1022);
    Run absolute(Shape::Absolute, 0x1p1023, 0x1p1023, 0x1p1022);
    CHECK(relative.code.empty() && absolute.code.empty());
    CHECK(relative.status == 0 && absolute.status == 0);
    CHECK(relative.report.trades_len == 1 && absolute.report.trades_len == 1);
    if (relative.report.trades_len == 1 && absolute.report.trades_len == 1) {
        const auto& a = relative.report.trades[0];
        const auto& b = absolute.report.trades[0];
        CHECK(same_bits(a.entry_price, 0x1p1022));
        CHECK(same_bits(a.entry_price, b.entry_price));
        CHECK(same_bits(a.exit_price, b.exit_price));
        CHECK(same_bits(a.pnl, b.pnl));
        CHECK(same_bits(a.pnl_pct, b.pnl_pct));
        CHECK(same_bits(a.qty, b.qty));
        CHECK(same_bits(a.max_runup, b.max_runup));
        CHECK(same_bits(a.max_drawdown, b.max_drawdown));
        CHECK(same_bits(a.commission, b.commission));
    }
}
} // namespace

int main() {
    row15_finite_relative_sum_overflow();
    row16_placeholder_withdrawal_keep();
    row16_invalid_installed_level_placeholder_keep();
    overflowing_mark_without_a_risk_limit();
    row18_threshold_overflow();
    row18_infinite_configured_limit_is_not_g();
    row20_filled_counter_keep();
    finite_relative_bits();
    std::printf("value-invalid relative/risk source: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
