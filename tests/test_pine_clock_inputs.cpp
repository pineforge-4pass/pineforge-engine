#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>

using namespace pineforge;

namespace {
int failures = 0;
#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #expr); ++failures; } } while (false)

struct ClockHost : source::PineStrategyHost {
    void on_source_bar(const Bar&) override {}
    using PineStrategyHost::fixture_chart_time;
};

const Bar bars[] = {{100, 101, 99, 100, 1, 86400000},
                    {100, 101, 99, 100, 1, 172800000}};

void inferred_input_label() {
    NativeBeginArgs args{};
    args.bars = bars;
    args.n = 2;
    args.script_tf = "1D";
    source::PineExecutionAdapter adapter;
    const auto spec = adapter.project({}, {}, args);
    CHECK(spec.input_tf == "D");
    CHECK(spec.script_tf == "1D");
}

void chart_offset_conversion() {
    ClockHost host;
    host.set_chart_timezone("UTC+999999999999999999999:00");
    try {
        (void)host.fixture_chart_time(bars[0].timestamp);
        CHECK(false);
    } catch (const std::out_of_range&) {
        // The offset parser cannot represent this hour component.
    }
}

void announced_days() {
    ClockHost host;
    host.set_syminfo_metadata("symbol_calendar_days", 1000000001.0);
    host.set_syminfo_metadata("symbol_calendar_open:0000000000", 86400000);
    host.set_syminfo_metadata("symbol_calendar_close:0000000000", 172800000);
    host.run(bars, 2, "D", "D");
    CHECK(host.last_error().find("session day 1 of 1000000001 is missing") != std::string::npos);

    for (double count : {-1.0, 0x1p63, std::nan(""), std::numeric_limits<double>::infinity()}) {
        ClockHost invalid;
        CHECK(invalid.set_symbol_calendar({{86400000, 172800000}}));
        pf_strategy_t handle = static_cast<BacktestEngine*>(&invalid);
        strategy_set_syminfo_metadata(handle, "symbol_calendar_days", count);
        CHECK(strategy_last_run_status(handle) == 1);
        CHECK(std::string(strategy_get_last_error_code(handle)) == "setting_rejected");
        CHECK(std::string(strategy_get_last_error_args(handle)) ==
              R"({"input":"symbol_calendar_days","reason":"integer_out_of_range"})");
        CHECK(invalid.symbol_calendar().size() == 1);
        CHECK(!invalid.stream_begin(bars, 2, "D", "D"));
        CHECK(std::string(strategy_get_last_error_code(handle)) == "setting_rejected");
    }
}
} // namespace

int main() {
    inferred_input_label();
    chart_offset_conversion();
    announced_days();
    return failures != 0;
}
