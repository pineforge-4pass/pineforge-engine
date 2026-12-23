#include <pineforge/source/pine_strategy_host.hpp>

#include <cassert>
#include <variant>

namespace {
using namespace pineforge;
namespace no = native_order;

struct Orders final : source::PineStrategyHost {
    Orders() {
        configure_pine_strategy({});
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
    }

    no::RequestHandle first;
    std::uint64_t through = 0;

    // The cancel passes the second order on its way into the journal. Readers
    // still see the three in the order of their calls.
    void on_source_bar(const Bar&) override {
        strategy_order("first", true, 1, 40);
        strategy_order("second", true, 1, 50);
        strategy_cancel("first");
        const auto start = native_order_event_window_start();
        const auto rows = native_order_events(start - 1);
        assert(rows.size() == 3);
        const auto& a = std::get<no::AcceptedEvent>(rows[0].command.value());
        const auto& b = std::get<no::AcceptedEvent>(rows[1].command.value());
        const auto& c = std::get<no::CancelledEvent>(rows[2].command.value());
        assert(a.request().label == "first" && a.birth().acceptance_ordinal == a.ordinal);
        assert(b.request().label == "second" && b.birth().acceptance_ordinal == b.ordinal);
        assert(std::get<no::Transact>(b.request().intent).signed_units == 1);
        assert(c.handle() == a.handle() && c.request().label == "first");
        assert(b.ordinal == a.ordinal + 1);
        assert(c.ordinal == b.ordinal + 1 && rows[2].ordinal == c.ordinal);
        first = a.handle();
        through = b.ordinal;
        native_acknowledge_order_events(through);
        assert(native_order_event_window_start() == start);
        assert(native_order_events(through).size() == 1);
    }
};
}

int main() {
    const Bar warm{100, 101, 99, 100, 10, 60000};
    Orders host;
    assert(host.stream_begin(&warm, 1, "1", "1"));
    assert(host.through && host.native_order_event_window_start() == host.through + 1);
    const auto tail = host.native_order_events(0);
    assert(tail.size() == 1 && tail.front().ordinal == host.through + 1);
    assert(std::get<no::CancelledEvent>(tail.front().command.value()).handle() == host.first);
    assert(host.native_order_events(tail.front().ordinal).empty());
}
