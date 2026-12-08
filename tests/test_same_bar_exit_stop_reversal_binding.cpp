#include <cstdio>
#include <limits>
#include <optional>
#include <string>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

namespace {

using namespace pineforge;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kOldStop = 70.0;
constexpr double kControlTurnStop = 90.0;
constexpr double kControlOldStop = 65.0;
constexpr double kNewStop = 95.0;
constexpr char kOldStopComment[] = "Old stop";
constexpr char kTurnComment[] = "Turn";
int failures = 0;

void check(const char* field, const std::string& actual, const char* expected) {
    std::printf("%s: got '%s', expected '%s'\n", field, actual.c_str(), expected);
    if (actual != expected) {
        std::printf("FAIL %s\n", field);
        ++failures;
    }
}

void check(const char* field, double actual, double expected) {
    std::printf("%s: got %.12g, expected %.12g\n", field, actual, expected);
    if (actual != expected) {
        std::printf("FAIL %s\n", field);
        ++failures;
    }
}

class StopBindingScript final : public source::PineStrategyHost {
public:
    StopBindingScript(double turn_stop, double old_stop)
        : turn_stop_(turn_stop), old_stop_(old_stop) {
        attach_pine_execution_adapter();
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
        set_syminfo_pointvalue(1.0);
        source::PineStrategyConfig config;
        config.initial_capital = 1000.0;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 80.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.margin_long = 100.0;
        config.margin_short = 100.0;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
    }

    std::string lot_id = "(no lot)";
    std::string lot_comment = "(no lot)";
    double lot_price = kNaN;
    double units_after_fill = 0.0;
    double units_after_stop = 0.0;
    double units_after_close = 0.0;

    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
            case 0:
                strategy_entry("Long", true, kNaN, kNaN, 4.0);
                break;
            case 1:
                strategy_entry("Short", false, kNaN, turn_stop_, kNaN, kTurnComment);
                strategy_exit_with_leg_comments(
                    "Long Exit", "Long", 120.0, old_stop_, kNaN, kNaN, kNaN, 100.0, {},
                    kNaN, {}, kNaN, kNaN, std::nullopt, std::string{kOldStopComment});
                strategy_exit("Short Exit", "Short", 60.0, kNewStop);
                break;
            case 2:
                units_after_fill = signed_position_size();
                if (units_after_fill != 0.0) {
                    lot_id = open_trade_entry_id(0);
                    lot_comment = open_trade_entry_comment(0);
                    lot_price = open_trade_entry_price(0);
                }
                strategy_exit("Short Exit", "Short", 60.0, kNewStop);
                break;
            case 3:
                units_after_stop = signed_position_size();
                strategy_close("Short");
                break;
            case 4:
                units_after_close = signed_position_size();
                break;
        }
    }

private:
    double turn_stop_;
    double old_stop_;
};

// Not measured on TradingView: the bars are invented and every expected value is derived by hand
// here; the expected kinds follow #1485.
//
// Four long units open at 100. At the next signal equity is 1000. A sell stop
// at 70 sizes to floor(800 / 70) = 11 units. Those units cost 1100 at the
// signal mark, so the entry keeps only its close. The old leg sells its
// four units at 70, where a requirement of 280 fits the remaining equity of
// 880. Its label and stop comment name the only short lot.
//
// The control puts the entry stop at 90 and the old stop below the bar at 65.
// The entry's eight units cost 800 at the signal and 720 at the fill, below
// the respective equity marks of 1000 and 960. The turn closes the long and
// retires the old stop before it can be reached. The short bracket then
// closes eight units at 95.
void test_same_bar_stop_binding(bool coincident) {
    std::printf("%s\n", coincident ? "same point" : "separate stops (control)");
    const Bar bars[] = {
        {100.0, 100.0, 100.0, 100.0, 1.0, 1000},
        {100.0, 101.0,  99.0, 100.0, 1.0, 2000},
        {100.0, 100.0,  70.0,  85.0, 1.0, 3000},
        { 85.0,  96.0,  84.0,  90.0, 1.0, 4000},
        { 90.0,  92.0,  88.0,  90.0, 1.0, 5000},
    };
    StopBindingScript script(coincident ? kOldStop : kControlTurnStop,
                             coincident ? kOldStop : kControlOldStop);
    script.run(bars, 5);

    check("run error", script.last_error(), "");
    check("closed trades", script.trade_count(), coincident ? 1.0 : 2.0);
    if (script.trade_count() > 0) {
        const Trade old_lot = script.get_trade(0);
        check("old lot exit id", old_lot.exit_id, "Short");
        check("old lot exit price", old_lot.exit_price, coincident ? kOldStop : kControlTurnStop);
    } else {
        std::printf("NOT COMPARED old lot exit: got %d closed trades, expected at least 1\n",
                    script.trade_count());
        ++failures;
    }
    check("new lot entry id", script.lot_id, coincident ? "Long Exit" : "Short");
    check("new lot entry comment", script.lot_comment,
          coincident ? kOldStopComment : kTurnComment);
    check("new lot entry price", script.lot_price, coincident ? kOldStop : kControlTurnStop);
    check("units after fill", script.units_after_fill, coincident ? -4.0 : -8.0);
    check("units after named stop", script.units_after_stop, coincident ? -4.0 : 0.0);
    check("units after named close", script.units_after_close, coincident ? -4.0 : 0.0);
    if (!coincident) {
        if (script.trade_count() > 1) {
            const Trade short_lot = script.get_trade(1);
            check("control short exit id", short_lot.exit_id, "Short Exit");
            check("control short exit price", short_lot.exit_price, kNewStop);
            check("control short exit bar", short_lot.exit_bar_index, 3.0);
        } else {
            std::printf("NOT COMPARED control short exit: got %d closed trades, expected 2\n",
                        script.trade_count());
            ++failures;
        }
    }
}

} // namespace

int main() {
    test_same_bar_stop_binding(true);
    test_same_bar_stop_binding(false);
    return failures == 0 ? 0 : 1;
}
