#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <limits>
#include <string_view>

namespace {
using namespace pineforge;
constexpr double omitted = std::numeric_limits<double>::quiet_NaN();

struct Row {
    const char* name;
    bool partial_close;
    bool buy;
    double qty;
};

constexpr Row rows[] = {
    {"entry_long_15",   false, true,  1.5}, // recorded on TradingView, 2026-12-11
    {"entry_long_19",   false, true,  1.9}, // recorded on TradingView, 2026-12-11
    {"entry_short_15",  false, false, 1.5}, // recorded on TradingView, 2026-12-11
    {"entry_short_19",  false, false, 1.9}, // recorded on TradingView, 2026-12-11
    {"close_long_15",   true,  true,  1.5}, // recorded on TradingView, 2026-12-11
    {"close_long_19",   true,  true,  1.9}, // recorded on TradingView, 2026-12-11
    {"close_short_15",  true,  false, 1.5}, // recorded on TradingView, 2026-12-11
    {"close_short_19",  true,  false, 1.9}, // recorded on TradingView, 2026-12-11
};

class Book final : public source::PineStrategyHost {
public:
    explicit Book(Row row) : row_(row) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 4096;
        config.margin_long = config.margin_short = 100;
        config.commission_value = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) {
            initial = signed_position_size();
            strategy_entry("lot", row_.buy, omitted, omitted, row_.partial_close ? 3.0 : row_.qty);
        } else if (bar == 1 && row_.partial_close) {
            before_close = signed_position_size();
            strategy_close("lot", "partial", row_.qty);
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        ++fills;
        if (fill.request().label == "lot" && fill.interval_index() == 1)
            entry_units += fill.opened_units;
        if (fill.request().comment == "partial" && fill.interval_index() == 2) {
            closed_units += std::abs(fill.closed_units);
            opened_by_close += std::abs(fill.opened_units);
        }
    }

    int check() {
        const Bar bars[] = {{32, 32, 32, 32, 1, 900'000},
                            {32, 32, 32, 32, 1, 1'800'000},
                            {32, 32, 32, 32, 1, 2'700'000}};
        run(bars, 3, "15", "15");
        const int sign = row_.buy ? 1 : -1;
        const double seed = sign * 3;
        if (last_run_status() != 0 || !last_error().empty() || script_bars_processed() != 3
            || initial != 0 || (row_.partial_close && before_close != seed)) {
            std::fprintf(stderr, "%s NOT COMPARED: status %d expected 0; error '%s' expected ''; "
                         "bars %lld expected 3; initial %g expected 0; before close %g expected %g\n",
                         row_.name, last_run_status(), last_error().c_str(),
                         static_cast<long long>(script_bars_processed()), initial, before_close,
                         row_.partial_close ? seed : omitted);
            return 1;
        }
        const double want_entry = row_.partial_close ? seed : sign;
        const double want_closed = row_.partial_close ? 1 : 0;
        const double want_held = row_.partial_close ? 2 * sign : sign;
        const int want_fills = row_.partial_close ? 2 : 1;
        if (entry_units != want_entry || closed_units != want_closed || opened_by_close != 0
            || fills != want_fills || live_position_size() != want_held ||
            trade_count() != static_cast<int>(want_closed)) {
            std::fprintf(stderr, "%s FAIL: entry %g expected %g; closed %g expected %g; "
                         "opened by close %g expected 0; fills %d expected %d; held %g expected %g; "
                         "closed trades %d expected %d\n", row_.name, entry_units, want_entry,
                         closed_units, want_closed, opened_by_close, fills, want_fills,
                         live_position_size(), want_held, trade_count(), static_cast<int>(want_closed));
            return 1;
        }
        std::printf("%s PASS\n", row_.name);
        return 0;
    }
private:
    Row row_;
    double initial = omitted, before_close = omitted;
    double entry_units = 0, closed_units = 0, opened_by_close = 0;
    int fills = 0;
};
}

int main(int argc, char** argv) {
    if (argc == 2) for (const auto& row : rows) {
        if (std::string_view(argv[1]) == row.name) return Book(row).check();
    }
    std::fprintf(stderr, "NOT COMPARED: expected one O.29 row name, got %d arguments: %s\n",
                 argc - 1, argc > 1 ? argv[1] : "(missing)");
    return 2;
}
