#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <limits>

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000;

struct Host final : source::PineStrategyHost {
    Host() {
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    int calls = 0;
    double position = -1;

    void on_source_bar(const Bar&) override {
        if (++calls == 1)
            strategy_entry("buy", true, std::numeric_limits<double>::quiet_NaN(), 27, 1);
        else
            position = signed_position_size();
    }
};

bool check(std::int64_t signal, std::int64_t start, double expected) {
    const Bar bars[]{{23, 24, 22, 23, 1, signal}, {29, 30, 28, 29, 1, signal + minute}};
    Host host;
    host.set_trade_start_time(start);
    host.run(bars, 2, "1", "1", false);
    if (!host.last_error().empty() || host.calls != 2) {
        std::cerr << "NOT COMPARED: start " << start << ", error [" << host.last_error()
                  << "]/[], calls " << host.calls << "/2\n";
        return false;
    }
    if (host.position == expected) return true;
    std::cerr << "FAIL: start " << start << ", position after gap "
              << host.position << '/' << expected << '\n';
    return false;
}
} // namespace

int main() {
    // The gap through 27 can fill only a stop called on or after the start.
    bool ok = check(-minute, 0, 0);
    ok &= check(-minute, -minute, 1);
    constexpr auto first = std::numeric_limits<std::int64_t>::min();
    constexpr auto first_minute = first / minute * minute;
    ok &= check(first_minute, first + minute, 0);
    ok &= check(first_minute, first, 1);
    return ok ? 0 : 1;
}
