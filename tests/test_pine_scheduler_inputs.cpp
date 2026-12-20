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

void epoch_chart_changes() {
    struct Chart : Host {
        std::vector<bool> utc, session;
        void on_source_bar(const Bar& bar) override {
            utc.push_back(tf_change(prev_bar_timestamp_, bar.timestamp, "1"));
            session.push_back(tf_change(prev_bar_timestamp_, bar.timestamp, "D", "UTC", "24x7"));
        }
    } chart;
    const Bar bars[] = {{2, 2, 2, 2, 1, -60000}, {3, 3, 3, 3, 1, 0}, {4, 4, 4, 4, 1, 60000}};
    chart.run(bars, 3, "1", "1");
    CHECK(chart.last_error().empty());
    CHECK(chart.utc == std::vector<bool>({false, true, true}));
    CHECK(chart.session == std::vector<bool>({false, true, false}));
}

void source_index_limit() {
    struct LateHost : Host {
        using Host::source_bar_index_;
    } host;
    const Bar warmup{100, 100, 100, 100, 1, 60000};
    const bool started = host.stream_begin(&warmup, 1, "1", "1");
    CHECK(started);
    if (!started) return;
    host.source_bar_index_ = std::numeric_limits<int>::max() - 1;
    CHECK(host.stream_push_bar({100, 100, 100, 100, 1, 120000}));
    CHECK(host.source_bar_index_ == std::numeric_limits<int>::max());
    CHECK(!host.stream_push_bar({100, 100, 100, 100, 1, 180000}));
    CHECK(host.opens.size() == 2);
    pf_strategy_t handle = static_cast<BacktestEngine*>(&host);
    CHECK(std::string(strategy_get_last_error_code(handle)) == "engine_invariant");
    CHECK(host.last_error().find("source bar index exhausted") != std::string::npos);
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
    epoch_chart_changes();
    source_index_limit();
    terminal_dispatches();
    return failures != 0;
}
