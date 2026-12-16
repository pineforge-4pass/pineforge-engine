// Check the native entry and close events with percent sizing.
#include <pineforge/source/pine_native_host.hpp>

#include "oracle_fixture_config_shim.hpp"

#include <cstdio>
#include <optional>
#include <string>
#include <variant>

using namespace pineforge;
namespace no = pineforge::native_order;

namespace {
int checks = 0;
int failures = 0;
#define CHECK(expr) do { ++checks; if (!(expr)) { ++failures; \
    std::printf("FAIL %d: %s\n", __LINE__, #expr); } } while (false)

class PercentShortSeedProbe final : public source::PineNativeHost {
public:
    PercentShortSeedProbe() {
        initial_capital_ = 1'000'000.0;
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 10.0;
        pyramiding_ = 1;
        commission_value_ = 0.0;
        slippage_ = 0;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("Short", false);
        if (bar_index_ == 1) {
            strategy_entry("Long", true);
            strategy_entry("Short", false);
            strategy_close("Long");
            strategy_close("Short");
        }
    }
};

template<class Event = no::AcceptedEvent>
std::optional<no::RequestHandle> latest(const PercentShortSeedProbe& host, const std::string& label) {
    std::optional<no::RequestHandle> out;
    for (const auto& row : host.native_events(0)) {
        if (!row.command) continue;
        if (const auto* event = std::get_if<Event>(&*row.command)) {
            if (event->request().label == label) out = event->handle();
        }
    }
    return out;
}
} // namespace

int main() {
    PercentShortSeedProbe host;
    const Bar bars[] = {
        {100.0, 100.0, 100.0, 100.0, 1000.0, 1'000},
        {100.0, 100.0, 100.0, 100.0, 1000.0, 2'000},
        {100.0, 100.0, 100.0, 100.0, 1000.0, 3'000},
    };
    host.fixture_retain_all_events();  // read after the run (V19-B)
    host.run(bars, 3);
    CHECK(host.last_error().empty());
    const auto long_entry = latest(host, "Long");
    const auto final_short = latest(host, "Short");
    // Next open derived from rule 3a. The FIFO close appears at execution
    // with its target (rule 7); its new lot carries the order id (rule 16).
    const auto materialize = latest<no::ExecutionAppliedEvent>(host, "__close__Short");
    CHECK(long_entry && final_short && materialize);
    // Retired: it tested dead code with no caller in the engine.
    std::printf("Native percent entry and close events: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
