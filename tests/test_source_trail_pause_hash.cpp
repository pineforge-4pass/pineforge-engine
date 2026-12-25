// "Each trail start makes one pause of its own, the first time the price is there" (docs/order-machine.md, "Start
// visited"). At the next pass over that start the orders have another turn or none, by whether the pause is used. So two
// states of a script that differ in this alone have two numbers.
#include "../src/source/order_link_run.hpp"
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <limits>

namespace pineforge::source {
struct OrderLinkTest {
    static auto& active(OrderLink& link) { return *link.run_; }
};
}  // namespace pineforge::source

namespace {
using namespace pineforge;
using Pause = order_machine::TrailState::Halt;

constexpr double none = std::numeric_limits<double>::quiet_NaN();

int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

// It buys one unit at 100. Its exit is a trail that starts at 105, 50 ticks behind the best price, or a stop at 50.
class Script final : public source::PineStrategyHost {
public:
    explicit Script(bool trails) : trails_(trails) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("lot", true, none, none, 1);
        if (pine_bar_index() != 1) return;
        if (trails_) strategy_exit("out", "lot", none, none, none, 50, 105);
        else strategy_exit("out", "lot", none, 50);
    }

    order_machine::TrailState& trail() {
        const auto& lots = source::OrderLinkTest::active(link_).machine.lots();
        CHECK(lots.size() == 1 && lots[0].exits.size() == 1);
        return const_cast<order_machine::TrailState&>(lots[0].exits[0].trail);
    }

    // The machine is read here and not run. One fact is turned round between two reads, and back.
    bool pause_is_in_the_number() {
        auto& pause = trail().halt;
        const auto kept = pause;
        const auto number = broker_state_hash();
        pause = kept == Pause::Visited ? Pause::Pending : Pause::Visited;
        const bool shows = broker_state_hash() != number;
        pause = kept;
        CHECK(broker_state_hash() == number);
        return shows;
    }

private:
    const bool trails_;
};
}  // namespace

int main() {
    // The third bar opens beyond the start. Nothing lies between that price and the last one, so the start isn't visited,
    // and the trail runs with its best price at 107. The fourth bar comes back to 105. That uses the pause, and the best
    // price stays.
    const Bar bars[] = {{100, 100, 100, 100, 1, 0}, {100, 100, 100, 100, 1, 60000},
                        {107, 107, 106, 107, 1, 120000}, {107, 107, 105, 106, 1, 180000}};
    Script jumped(true), visited(true), stop(false);
    jumped.run(bars, 3);
    visited.run(bars, 4);
    stop.run(bars, 4);
    CHECK(jumped.last_error().empty() && visited.last_error().empty() && stop.last_error().empty());

    CHECK(jumped.trail().best == 107 && jumped.trail().pending());
    CHECK(visited.trail().best == 107 && visited.trail().place != 0 && !visited.trail().pending());
    CHECK(jumped.pause_is_in_the_number());
    CHECK(visited.pause_is_in_the_number());

    // An exit without a trail has no start to visit, and its number says nothing of one.
    CHECK(stop.trail().place == 0 && !stop.pause_is_in_the_number());

    if (failures == 0) std::printf("test_source_trail_pause_hash: ok\n");
    return failures == 0 ? 0 : 1;
}
