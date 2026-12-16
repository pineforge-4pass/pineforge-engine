#include "adapter_rule_inputs.hpp"
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdint>

namespace adapter_inputs {
namespace legs = pineforge::exit_legs;
using Cause = pineforge::source::PineCancellationCause;
using Handle = pineforge::native_order::RequestHandle;

void apply(Row& row, std::uint64_t event, legs::Operation operation) {
    const auto target = row.legs.target();
    const legs::Action action{target, row.legs.revision(), {event, 0}, std::move(operation)};
    require(row.legs.apply(target, action) == legs::Result::Applied, "invalid exit input");
}

void suspend(Row& row) {
    apply(row, 1, legs::Suspend{{legs::Leg::Stop}, {}, {}, {}});
    require(row.legs.suspended(legs::Leg::Stop), "stop did not suspend");
}

void withdraw(Row& row, Cause cause = Cause::Explicit) {
    apply(row, 2, legs::Cancel{{legs::Leg::Stop, legs::Leg::Limit, legs::Leg::Trail}});
    row.cancellation.cause = cause;
    require(row.legs.retired(legs::Leg::Stop), "withdrawn stop did not retire");
}

struct CoverHost final : pineforge::source::PineStrategyHost {
    int observations = 0;

    CoverHost() {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 1000;
        config.default_qty_type = static_cast<int>(pineforge::QtyType::FIXED);
        config.default_qty_value = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
    }

    void on_source_bar(const pineforge::Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_entry("entry", true);
            return;
        }
        const auto cycle = position_cycle_seq();
        require(cycle > 0, "exit inputs need an open lot");
        // Exercise the leg transitions directly, independently of order storage.
        const Handle origin{{"cover", 1}, 100};
        const auto leg = [&](std::uint64_t id, const char* name, Handle parent,
                             std::int64_t owner) {
            Row row;
            row.family = Family::ExitStop;
            row.source_id = name;
            row.from_entry = "entry";
            row.command_sequence = id;
            row.bracket_origin = parent;
            row.capture_cycle(owner, owner);
            row.exit_levels.stop = 9;
            row.legs.attach(id, owner);
            row.legs.set_stop_price(9);
            return row;
        };
        const auto previous = cycle - 1;
        auto first = leg(101, "paused", origin, previous);
        suspend(first);
        withdraw(first);
        auto second = leg(102, "paused", origin, previous);
        suspend(second);
        auto gone = leg(103, "gone", {}, previous);
        suspend(gone);
        auto replaced = leg(104, "replaced", origin, previous);
        withdraw(replaced);
        auto current = leg(106, "current", {}, cycle);
        suspend(current);
        auto cancelled = leg(108, "cancelled", {}, cycle);
        withdraw(cancelled);
        auto explicit_exit = leg(130, "explicit", {}, previous);
        suspend(explicit_exit);
        withdraw(explicit_exit, Cause::Explicit);
        auto replacement = leg(131, "replacement", {}, previous);
        suspend(replacement);
        withdraw(replacement, Cause::Replacement);
        require(!second.legs.retired(legs::Leg::Stop) && !current.legs.retired(legs::Leg::Stop),
                "withdrawal retired a different stop");
        ++observations;
    }
};
} // namespace adapter_inputs

int main() {
    adapter_inputs::CoverHost host;
    const std::array<pineforge::Bar, 2> bars{{
        {10, 11, 9, 10, 1, 0}, {10, 11, 9, 10, 1, 60000}
    }};
    host.run(bars.data(), static_cast<int>(bars.size()));
    adapter_inputs::require(host.last_error().empty() && host.observations == 1,
                            "exit inputs need one completed observation");
}
