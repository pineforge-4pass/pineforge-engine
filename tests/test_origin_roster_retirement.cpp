// The first opening of a repeated id stays held while its later orders are cancelled.
#include <pineforge/source/pine_strategy_host.hpp>
#include "order_link_replay.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNa = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kStart = 1736121600000LL;

int checks = 0;
int failures = 0;
#define CHECK(condition) do {                                                  \
    ++checks;                                                                 \
    if (!(condition)) {                                                       \
        std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
        ++failures;                                                           \
    }                                                                         \
} while (false)

std::vector<Bar> tape(int count) {
    std::vector<Bar> bars;
    bars.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i)
        bars.push_back({100.0, 101.0, 99.0, 100.0, 1.0, kStart + i * 60000LL});
    return bars;
}

class HeldOriginHost final : public source::PineStrategyHost {
public:
    static constexpr int kCancelled = 24;
    static constexpr int kCloseBar = kCancelled * 4 + 8;

    HeldOriginHost() {
        source::PineStrategyConfig config;
        config.initial_capital = 1000000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.process_orders_on_close = true;
        config.pyramiding = 2;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
    }

    const auto& run_state() const { return source::OrderLinkTest::active(link_); }

    std::uint64_t opening = 0;
    int cancelled = 0;

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        const auto& run = run_state();
        const auto& orders = run.machine.orders();
        const auto& lots = run.machine.lots();
        if (i == 0) {
            strategy_entry("entry", true, kNa, kNa, 1.0);
            opening = orders.at(0).place;
            CHECK(opening != 0);
        }
        if (i >= 4 && i < kCloseBar - 4) {
            if (i % 4 == 0) strategy_entry("entry", true, 50.0, kNa, 1.0);
            if (i % 4 == 2) {
                // Rules 5 and 8: cancel the younger order, not the filled lot.
                CHECK(orders.size() == 1 && orders.front().terms.key == "entry"
                      && orders.front().place > opening);
                strategy_cancel("entry");
                CHECK(orders.empty());
                CHECK(lots.size() == 1 && lots.front().number == opening);
                ++cancelled;
            }
        }
        if (i == kCloseBar) {
            // Rules 3a and 16: the first fill still owns the sole live lot.
            CHECK(cancelled == kCancelled);
            CHECK(lots.size() == 1 && lots.front().id == "entry" && lots.front().number == opening);
            CHECK(run.entry_lots.size() == 1 && run.entry_lots.front().ticket == opening
                  && run.entry_lots.front().opening == opening);
            CHECK(run.openings.size() == 1 && run.list_index(opening) == std::size_t{0});
            CHECK(live_position_size() == 1.0);
            strategy_close_all();
        }
    }
};

void the_oldest_opening_survives_cancellation_until_close() {
    HeldOriginHost host;
    const auto bars = tape(HeldOriginHost::kCloseBar + 9);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    CHECK(host.last_error().empty());
    // Rules 7 and 15: the trade keeps its origin after the live indexes release it.
    CHECK(host.trade_count() == 1 && host.get_trade(0).entry_incarnation == host.opening);
    const auto& run = host.run_state();
    CHECK(run.machine.lots().empty() && run.machine.orders().empty());
    CHECK(run.entry_lots.empty() && run.openings.empty());
}

} // namespace

int main() {
    the_oldest_opening_survives_cancellation_until_close();
    std::printf("held opening: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
