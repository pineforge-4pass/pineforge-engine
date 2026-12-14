#include "adapter_rule_inputs.hpp"
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstdint>

namespace adapter_inputs {
namespace legs = pineforge::exit_legs;
using Cause = pineforge::source::PineCancellationCause;
using Handle = pineforge::native_order::RequestHandle;

struct Sweep { friend auto member(Sweep); };
struct Cursor { friend auto member(Cursor); };
struct Families { friend auto member(Families); };
struct Settled { friend auto member(Settled); };
struct Key { friend auto member(Key); };
template struct Access<Sweep, &Adapter::sweep_retired_rows>;
template struct Access<Cursor, &Adapter::receipt_cursor_>;
template struct Access<Families, &Adapter::bracket_families_>;
template struct Access<Settled, &Adapter::settled_bracket_families_>;
template struct Access<Key, &Adapter::key_for>;

void apply(Row& row, std::uint64_t event, legs::Operation operation) {
    const auto target = row.legs.target();
    const legs::Action action{target, row.legs.revision(), {event, 0}, std::move(operation)};
    require(row.legs.apply(target, action) == legs::Result::Applied, "invalid exit input");
}

void suspend(Row& row) {
    apply(row, 1, legs::Suspend{{legs::Leg::Stop}, {}, {}, {}});
}

void withdraw(Row& row, Cause cause = Cause::Explicit) {
    apply(row, 2, legs::Cancel{{legs::Leg::Stop, legs::Leg::Limit, legs::Leg::Trail}});
    row.cancellation.cause = cause;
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
        // Isolate the sweep's placements from the live host's commands.
        Adapter book(*this);
        book.*member(Cursor{}) = adapter_.*member(Cursor{});
        book.bind_exit_scratch(pineforge::source::detail::exit_scratch(adapter_));
        auto& rows = book.*member(Placements{});
        rows.fixture_use_memory_auxiliary_tables();
        const Handle origin{{"cover", 1}, 100};
        auto& opening = rows.try_emplace(origin.incarnation).first->second;
        opening.source_id = "entry";
        opening.opening = true;
        (book.*member(Handles{})).push_back(origin);
        (book.*member(Count{}))(opening, true);

        const auto leg = [&](std::uint64_t id, const char* name, Handle parent,
                             std::int64_t owner, std::uint64_t target) -> Row& {
            Row row;
            row.family = Family::ExitStop;
            row.source_id = name;
            row.from_entry = "entry";
            row.command_sequence = id;
            row.bracket_origin = parent;
            row.capture_cycle(owner, owner);
            row.exit_levels.stop = 9;
            if (target) {
                row.legs.attach(target, owner);
                row.legs.set_stop_price(9);
            }
            return rows.try_emplace(id, std::move(row)).first->second;
        };
        const auto previous = cycle - 1;
        auto& first = leg(101, "paused", origin, previous, 101);
        suspend(first);
        withdraw(first);
        suspend(leg(102, "paused", origin, previous, 102));
        suspend(leg(103, "gone", {}, previous, 103));
        withdraw(leg(104, "replaced", origin, previous, 104));
        leg(105, "replaced", origin, cycle, 105);
        suspend(leg(106, "current", {}, cycle, 106));
        leg(107, "unnamed", {}, cycle, 107).from_entry.clear();
        withdraw(leg(108, "cancelled", {}, cycle, 108));
        leg(109, "no target", {}, cycle, 0);

        leg(110, "peer cycle", {}, cycle, 110);
        leg(111, "peer cycle", {}, previous, 111).projection_predecessor = 110;
        leg(112, "row", {}, cycle, 112);
        leg(113, "row", {}, cycle, 113).projection_predecessor = 112;
        leg(114, "target", {}, cycle, 99);
        leg(115, "target", {}, cycle, 115).projection_predecessor = 99;
        leg(116, "visible", origin, cycle, 116);
        leg(117, "visible", origin, cycle, 117).projection_predecessor = 116;

        const auto reissue = [&](std::uint64_t id, const char* name, std::int64_t time,
                                 double stop, Handle parent) {
            leg(id, name, parent, cycle, id);
            auto& later = leg(id + 1, name, parent, cycle, id + 1);
            later.placement_script_open_ms = time;
            later.exit_levels.stop = stop;
            later.legs.set_stop_price(stop);
        };
        reissue(120, "same bar", 0, 8, {});
        reissue(122, "same price", 60000, 9, {});
        reissue(124, "same tick", 60000, std::nextafter(9.0, 10.0), {});
        reissue(126, "new tick", 60000, 8, {});
        reissue(128, "visible origin", 60000, 8, origin);

        auto& families = book.*member(Families{});
        const auto enroll = [&](std::uint64_t id) {
            const auto& row = rows.at(id);
            const auto key = (book.*member(Key{}))(row.source_id, row.from_entry);
            families[key].push_back({origin.run, id});
            return key;
        };
        const auto cancelled = [&](std::uint64_t id, const char* name, Cause cause) {
            auto& row = leg(id, name, {}, previous, id);
            suspend(row);
            withdraw(row, cause);
            return enroll(id);
        };
        const auto explicit_key = cancelled(130, "explicit", Cause::Explicit);
        const auto replaced_key = cancelled(131, "replacement", Cause::Replacement);
        leg(132, "unfilled", origin, previous, 0);
        const auto unfilled_key = enroll(132);
        // This unbound close forces a full pass even without a release.
        rows.try_emplace(133).first->second.family = Family::Close;

        pineforge::NativeDecisionContext context{};
        context.coordinate.interval_index = pine_bar_index();
        Adapter::RetirementWork work;
        (book.*member(Sweep{}))(context, work);
        require(work.final_rows > 0 && !rows.contains(133) && rows.contains(origin.incarnation),
                "full sweep must retire the spare close and preserve the live origin");
        const auto& state = book.*member(SweepState{});
        const auto has = [](const auto& ids, std::uint64_t id) {
            return std::find(ids.begin(), ids.end(), id) != ids.end();
        };
        const auto candidate = [&](std::uint64_t id) {
            return std::any_of(state.candidates.begin(), state.candidates.end(),
                               [id](const auto& item) { return item.first == id; });
        };
        // expected value waits for the reading
        constexpr std::optional<bool> oldest{}, newer{}, hidden{}, withdrawn{}, current{};
        compare("oldest withdrawn sleeper retained", rows.contains(101), oldest);
        compare("second sleeper retained", rows.contains(102), newer);
        compare("old sleeper without origin retained", rows.contains(103), hidden);
        compare("withdrawn before new target retained", rows.contains(104), withdrawn);
        compare("current sleeper retained", rows.contains(106), current);
        // expected value waits for the reading
        constexpr std::optional<bool> global{}, cancelled_leg{}, untargeted{}, named{}, visible{};
        compare("global candidate", candidate(107), global);
        compare("withdrawn candidate", candidate(108), cancelled_leg);
        compare("untargeted candidate", candidate(109), untargeted);
        compare("named release keeps witnesses", candidate(112), named);
        compare("visible origin keeps witnesses", candidate(116), visible);
        // expected value waits for the reading
        constexpr std::optional<bool> other_cycle{}, row_link{}, target_link{}, visible_link{};
        compare("other cycle releases", has(state.released, 110), other_cycle);
        compare("row link releases", has(state.released, 112), row_link);
        compare("target link releases", has(state.released, 114), target_link);
        compare("visible origin releases", has(state.released, 116), visible_link);
        // expected value waits for the reading
        constexpr std::optional<bool> same_bar{}, same_price{}, same_tick{}, new_tick{};
        constexpr std::optional<bool> same_tick_witness{}, new_tick_witness{}, visible_witness{};
        compare("same bar releases", has(state.released, 120), same_bar);
        compare("same price releases", has(state.released, 122), same_price);
        compare("same tick releases", has(state.released, 124), same_tick);
        compare("new tick releases", has(state.released, 126), new_tick);
        compare("same tick witness", has(state.first_reissues, 125), same_tick_witness);
        compare("new tick witness", has(state.first_reissues, 127), new_tick_witness);
        compare("visible witness", has(state.first_reissues, 129), visible_witness);
        // expected value waits for the reading
        constexpr std::optional<bool> cancel_ends{}, replacement_ends{}, consumed{};
        const auto& settled = book.*member(Settled{});
        compare("cancel ended binding", settled.count(explicit_key) == 0, cancel_ends);
        compare("replacement ended binding", settled.count(replaced_key) == 0, replacement_ends);
        const auto found = families.find(unfilled_key);
        compare("consumed without a fill",
                found != families.end() && !found->second.consumed_facts().empty(), consumed);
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
                            "exit inputs need one completed sweep");
}
