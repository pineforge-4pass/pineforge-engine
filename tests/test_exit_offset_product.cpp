// SPDX-License-Identifier: Apache-2.0
#include <pineforge/bar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>
#include <string_view>

namespace {
using namespace pineforge;
constexpr double na = std::numeric_limits<double>::quiet_NaN();

struct Script final : source::PineStrategyHost {
    explicit Script(const char* parent) : parent(parent) {
        attach_pine_execution_adapter();
        configure_pine_strategy({});
        set_syminfo_mintick(2);
    }

    void on_source_bar(const Bar&) override {
        constexpr double offset = std::numeric_limits<double>::max();
        strategy_entry("E", true, na, 120, 1);
        // Without a start the offset is unused. With a start it must scale.
        strategy_exit("X", parent, 140, na, na, offset);
        waiting = pending_order_count();
        strategy_exit("X", parent, 140, na, 1, offset);
    }

    const char* parent;
    int waiting = -1;
};

int check(const char* parent) {
    const Bar bar{100, 100, 100, 100, 1, 60000};
    Script script(parent);
    script.run(&bar, 1, "1", "1", false);
    if (script.waiting < 1) {
        std::cerr << "Offset NOT COMPARED: parent " << parent << " pending " << script.waiting
                  << " expected at least 1 after the unused offset; " << script.last_error() << '\n';
        return 1;
    }
    auto* host = static_cast<BacktestEngine*>(&script);
    const std::string_view code = strategy_get_last_error_code(host);
    const std::string_view args = strategy_get_last_error_args(host);
    constexpr std::string_view expected =
        R"({"field":"relative_price.level","reason":"numeric_overflow","stage":"relative_price"})";
    if (script.last_run_status() == 1 && code == "engine_command_value_invalid" && args == expected)
        return 0;
    std::cerr << "Offset FAIL: parent " << parent << " status " << script.last_run_status()
              << "/1 code " << code << "/engine_command_value_invalid args " << args
              << '/' << expected << '\n';
    return 1;
}
} // namespace

int main() {
    const int waiting = check("E");
    const int unrelated = check("absent");
    return waiting || unrelated;
}
