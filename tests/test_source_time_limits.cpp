#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <limits>
#include <string>

namespace {
using pineforge::Bar;
constexpr Bar days[]{{100, 100, 100, 100, 1, 0}, {100, 100, 100, 100, 1, 86'400'000}};
constexpr Bar minutes[]{{100, 100, 100, 100, 1, 0}, {100, 100, 100, 100, 1, 60'000}};

struct Host : pineforge::source::PineStrategyHost {
    int calls = 0;
    bool enter = false;
    bool read_last = false;
    int index = -1;
    int pending = 0;
    std::int64_t projected_time() const { return last_bar_time_; }
    void on_source_bar(const Bar&) override {
        index = read_last ? pine_last_bar_index() : pine_bar_index();
        if (enter) {
            strategy_entry("L", true, 90);
            pending = pending_order_count();
        }
        ++calls;
    }
};

struct Offset : pineforge::source::PineStrategyHost {
    void on_source_bar(const Bar& bar) override {
        (void)pine_time_offset(bar.timestamp, 0, "99D", "", "", 1'100'000'000, false);
    }
};

bool calendar_error(const pineforge::source::PineStrategyHost& host) {
    return host.last_error().find("calendar boundary in milliseconds") != std::string::npos;
}
} // namespace

int main() {
    Host grouped;
    grouped.set_realtime_tail(true, 1'100'000'000);
    grouped.run(days, 2, "1D", "100D");
    if (!calendar_error(grouped) || grouped.calls) return 1;

    Host direct;
    direct.set_realtime_tail(true, 1'100'000'000);
    direct.run(days, 1, "100D", "100D");
    if (!calendar_error(direct) || direct.calls) return 2;

    // The full duration exceeds the clock, but the starting instant offsets it.
    constexpr std::int64_t day = 86'400'000;
    const Bar before{100, 100, 100, 100, 1, -100 * day};
    Host fits;
    fits.set_realtime_tail(true, 1'067'519'913);
    fits.run(&before, 1, "100D", "100D");
    if (!fits.last_error().empty() || fits.projected_time() != 106751991100LL * day) return 7;

    Offset offset;
    offset.run(days, 1, "100D", "100D");
    if (!calendar_error(offset)) return 3;

    constexpr int last = std::numeric_limits<int>::max();
    Host current;
    current.set_syminfo_metadata("bar_index_offset", last);
    current.run(minutes, 2, "1", "1");
    if (current.calls != 1 || current.index != last
        || current.last_error() != "integer out of range") return 4;

    Host horizon;
    horizon.read_last = true;
    horizon.set_syminfo_metadata("bar_index_offset", last);
    horizon.set_realtime_tail(true, 2);
    horizon.run(minutes, 1, "1", "1");
    if (horizon.last_error() != "integer out of range") return 5;

    Host early;
    early.enter = true;
    early.set_trade_start_time(std::numeric_limits<std::int64_t>::min() + 1);
    early.run(minutes, 1, "1", "1");
    if (!early.last_error().empty() || early.pending != 1) return 6;
    return 0;
}
