#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

using namespace pineforge;

namespace {
int failures = 0;
#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #expr); ++failures; } } while (false)

struct Host : source::PineStrategyHost {
    std::vector<std::int64_t> opens;
    void on_source_bar(const Bar& bar) override { opens.push_back(bar.timestamp); }
    double offset() const { return get_syminfo_metadata("bar_index_offset"); }
    bool terminal() const { return scheduler_.terminal_source_bar(); }
};

void offset_update() {
    constexpr double inf = std::numeric_limits<double>::infinity();
    for (double invalid : {std::nan(""), -inf, inf}) {
        Host host;
        pf_strategy_t handle = static_cast<BacktestEngine*>(&host);
        strategy_set_syminfo_metadata(handle, "bar_index_offset", 17);
        strategy_set_syminfo_metadata(handle, "bar_index_offset", invalid);
        // Derived from the rule; the old value had no TradingView reading.
        CHECK(strategy_last_run_status(handle) == 1);
        CHECK(std::string(strategy_get_last_error_code(handle)) == "setting_rejected");
        CHECK(std::string(strategy_get_last_error_args(handle)) ==
              R"({"input":"bar_index_offset","reason":"integer_out_of_range"})");
        CHECK(host.offset() == 17);
        const Bar warmup{100, 100, 100, 100, 1, 60000};
        CHECK(!host.stream_begin(&warmup, 1, "1", "1"));
        CHECK(host.opens.empty());
    }
}

void terminal_dispatches() {
    Host host;
    const Bar warmup{100, 100, 100, 100, 1, 60000};
    const bool started = host.stream_begin(&warmup, 1, "1", "1");
    CHECK(started);
    if (!started) return;
    CHECK(host.terminal());
    // Deliver driver callbacks directly: the public feed requires increasing stamps.
    // A quiet slot before the warm-up close must not advance the script.
    host.on_native_bar({100, 100, 100, 100, 0, 0}, {});
    CHECK(host.terminal());
    const std::vector<std::int64_t> opens{warmup.timestamp, 180000};
    int index = 0;
    for (const auto open : {180000, 180000, 120000}) {
        NativeDecisionContext point{};
        point.coordinate.open_ms = point.script_bar_open_ms = point.sub_bar_open_ms = open;
        point.coordinate.interval_index = point.coordinate.input_interval_index = ++index;
        host.on_native_bar({100, 100, 100, 100, 1, open}, point);
        CHECK(!host.terminal());
    }
    CHECK(host.opens == opens);
    CHECK(host.stream_end(false));
}
} // namespace

int main() {
    offset_update();
    terminal_dispatches();
    return failures != 0;
}
