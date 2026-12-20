#include <pineforge/source/pine_strategy_host.hpp>

#include <cassert>
#include <variant>

namespace {
using namespace pineforge;
namespace no = native_order;

struct Orders : source::PineStrategyHost {
    Orders() {
        configure_pine_strategy({});
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
    }

    no::SubmitResult first;
    no::CancelResult last;
    virtual void between() {}

    void on_source_bar(const Bar&) override {
        no::Request request;
        request.label = "native";
        request.intent = no::Transact{1};
        request.trigger = no::Limit{40};
        first = submit(request);
        assert(first.status == no::SubmitStatus::Accepted && first.handle);
        between();
        last = cancel(*first.handle);
        assert(last.status == no::CancelStatus::Cancelled);
    }
};

struct Mixed final : Orders {
    std::uint64_t through = 0;
    void between() override { strategy_order("host", true, 1, 50); }

    void on_source_bar(const Bar& bar) override {
        Orders::on_source_bar(bar);
        const auto start = native_order_event_window_start();
        const auto rows = native_order_events(start - 1);
        assert(rows.size() == 3);
        const auto& a = std::get<no::AcceptedEvent>(rows[0].command.value());
        const auto& b = std::get<no::AcceptedEvent>(rows[1].command.value());
        const auto& c = std::get<no::CancelledEvent>(rows[2].command.value());
        assert(a.handle() == *first.handle && a.request().label == "native");
        assert(b.request().label == "host" && b.birth().acceptance_ordinal == b.ordinal);
        assert(std::get<no::Transact>(b.request().intent).signed_units == 1);
        assert(c.handle() == *first.handle && c.request().label == "native");
        assert(a.ordinal == first.event_ordinal && b.ordinal == a.ordinal + 1);
        assert(c.ordinal == b.ordinal + 1 && rows[2].ordinal == c.ordinal);
        through = b.ordinal;
        native_acknowledge_order_events(through);
        assert(native_order_event_window_start() == start);
        assert(native_order_events(through).size() == 1);
    }
};
}

int main() {
    const Bar warm{100, 101, 99, 100, 10, 60000};
    Orders control;
    Mixed host;
    assert(control.stream_begin(&warm, 1, "1", "1"));
    assert(host.stream_begin(&warm, 1, "1", "1"));
    assert(host.first.event_ordinal == control.first.event_ordinal);
    assert(host.last.event_ordinal == control.last.event_ordinal);
    assert(host.through && host.native_order_event_window_start() == host.through + 1);
    const auto tail = host.native_order_events(0);
    assert(tail.size() == 1 && tail.front().ordinal == host.through + 1);
    assert(std::get<no::CancelledEvent>(tail.front().command.value()).handle() == *host.first.handle);
    assert(host.native_order_events(tail.front().ordinal).empty());
}
