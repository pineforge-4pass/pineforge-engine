#include <pineforge/native_host.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>

namespace {
using namespace pineforge;

// Each margin look uses its own signed price, even if the bar recovers by the close.
struct Row {
    const char* name;
    double capital, low;
    int calls;
};

template<class Base>
struct LongBook : Base {
    int bars = 0, calls = 0;
    NativePhysicalPosition before;
    native_order::MarginCallEvent call;

    bool first_bar() {
        if (++bars == 2) before = this->physical_position();
        return bars == 1;
    }

    void on_margin_call(const native_order::MarginCallEvent& event) override {
        ++calls;
        call = event;
    }
};

struct Pine final : LongBook<source::PineStrategyHost> {
    explicit Pine(double capital) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.margin_long = 50;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        constexpr double market = std::numeric_limits<double>::quiet_NaN();
        if (first_bar()) strategy_entry("long", true, market, market, 1);
    }
};

struct Native final : LongBook<NativeStrategyHost> {
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (first_bar()) submit({native_order::Transact{1}, "long", ""});
    }
};

template<class Host>
bool check(Host& host, const char* name, const Row& row) {
    const Bar bars[] = {{10, 10, 10, 10, 1, 60000}, {10, 10, 10, 10, 1, 120000},
                        {10, 11, row.low, 10, 1, 180000}};
    host.run(bars, 3);
    const auto& before = host.before;
    if (host.last_run_status() || host.bars != 3 || before.signed_units != 1 || before.average_price != 10) {
        std::cerr << name << ' ' << row.name << " NOT COMPARED: status " << host.last_run_status()
                  << "/0, bars " << host.bars << "/3, held " << before.signed_units << "/1 at "
                  << before.average_price << "/10: " << host.last_error() << '\n';
        return false;
    }
    const auto left = host.physical_position().signed_units;
    if (host.calls != row.calls || left != 1 - row.calls) {
        std::cerr << name << ' ' << row.name << " FAIL: calls " << host.calls << '/' << row.calls
                  << ", remaining " << left << '/' << 1 - row.calls << '\n';
        return false;
    }
    if (!row.calls) return true;
    const auto& call = host.call;
    if (call.bar_time_ms == bars[2].timestamp && call.units == 1 && call.fill_price == row.low
        && call.equity == -3 && call.required == -2) return true;
    std::cerr << name << ' ' << row.name << " FAIL: bar " << call.bar_time_ms << "/180000, units "
              << call.units << "/1 at " << call.fill_price << '/' << row.low << ", equity "
              << call.equity << "/-3, required " << call.required << "/-2\n";
    return false;
}
} // namespace

int main() {
    constexpr Row rows[] = {
        // Equity 11 + (-4 - 10) = -3, required -4 / 2 = -2. The gap of 1 is half a unit: sell one.
        {"shortfall", 11, -4, 1},
        // Equity 11 + (4 - 10) = 5 covers 4 / 2 = 2.
        {"positive low", 11, 4, 0},
        // Equity 12 + (-4 - 10) = -2 exactly covers -4 / 2 = -2.
        {"negative tie", 12, -4, 0},
        // Equity 9 + (0 - 10) = -1 is short of money, but at 0 a unit needs no margin. Recorded
        // for a script: no call. A program had none there in 1.16.0 either.
        {"low at zero", 9, 0, 0},
    };
    NativeRunSpec spec;
    spec.identity = {"signed-margin-look", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "TEST:LONG";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.legacy_tolerance = NativeFeedTolerance::BatchStructuralBars;
    spec.account_fx = spec.point_value = spec.price_tick = 1;
    spec.quantity_grid = 1;
    spec.margin = NativeMarginModel{0.5, 0.5, 0.5, 0.5, 4};

    bool ok = true;
    for (const auto& row : rows) {
        Pine pine(row.capital);
        ok &= check(pine, "pine", row);
        Native native;
        spec.initial_capital = row.capital;
        const auto status = native.configure_native(spec).status;
        if (status != NativeSetupStatus::Applied) {
            std::cerr << "native " << row.name << " NOT COMPARED: setup " << static_cast<int>(status)
                      << '/' << static_cast<int>(NativeSetupStatus::Applied) << '\n';
            return 1;
        }
        ok &= check(native, "native", row);
    }
    return ok ? 0 : 1;
}
