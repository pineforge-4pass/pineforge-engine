#include "adapter_rule_inputs.hpp"

#include <pineforge/detail/scratch_defaults.hpp>

namespace adapter_inputs {
struct Precommit { friend auto member(Precommit); };
struct Ranks { friend auto member(Ranks); };
struct Trail { friend auto member(Trail); };
template struct Access<Precommit, &Adapter::require_tree_precommit>;
template struct Access<Ranks, &Adapter::exit_rank_keys_>;
template struct Access<Trail, &Adapter::has_live_trail_policy>;

void opening_fills() {
    namespace storage = pineforge::detail;
    storage::ScratchManifest limits;
    limits.V = limits.B_V = 1;
    Adapter adapter;
    auto& ranks = adapter.*member(Ranks{});
    ranks.bind_scratch(std::make_shared<storage::ScratchSlab>(limits),
                       storage::ScratchResource::exit_rank);
    ranks.insert("A", 0);
    auto& row = (adapter.*member(Placements{})).try_emplace(1).first->second;
    row.source_id = "B";
    const auto needs_rank = [&](Family family, double opened) {
        row.family = family;
        pineforge::NativePrecommitView fill{};
        fill.target = {{"order", 1}, 1};
        fill.account.would_open = opened > 0;
        fill.inspected_opened_units = opened;
        fill.inspected_closed_units = 1;
        try {
            (adapter.*member(Precommit{}))(fill);
        } catch (const storage::ScratchCapacityError&) {
            return true;
        }
        return false;
    };
    require(!needs_rank(Family::Order, 0) && needs_rank(Family::Order, 1),
            "rank capacity must distinguish a close from a new lot");
    // expected value waits for the reading
    constexpr std::optional<bool> close{}, all{}, limit{}, stop{}, trail{}, margin{};
    compare("opening close", needs_rank(Family::Close, 1), close);
    compare("opening close all", needs_rank(Family::CloseAll, 1), all);
    compare("opening limit exit", needs_rank(Family::ExitLimit, 1), limit);
    compare("opening stop exit", needs_rank(Family::ExitStop, 1), stop);
    compare("opening trail exit", needs_rank(Family::ExitTrail, 1), trail);
    compare("opening margin fill", needs_rank(Family::Margin, 1), margin);
}

void live_orders() {
    Adapter adapter;
    const auto& state = adapter.*member(SweepState{});
    const auto unpriced = [&] { return state.live_families[state.market_order_slot] != 0; };
    const auto trail = [&] { return (adapter.*member(Trail{}))(); };
    auto& row = (adapter.*member(Placements{})).try_emplace(1).first->second;
    const auto observe = [&](Family family, double limit, double stop) {
        row.family = family;
        row.exit_levels.limit = limit;
        row.exit_levels.stop = stop;
        row.opening = family == Family::Entry || family == Family::Order;
        auto& handles = adapter.*member(Handles{});
        handles.push_back({{"order", 1}, 1});
        (adapter.*member(Count{}))(row, true);
        const auto result = std::make_pair(unpriced(), trail());
        (adapter.*member(Count{}))(row, false);
        handles.clear();
        require(!unpriced() && !trail(), "removing the only live order left a policy count");
        return result;
    };
    const auto na = std::numeric_limits<double>::quiet_NaN();
    require(observe(Family::Order, na, na).first && !observe(Family::Order, 10, na).first,
            "absent and positive levels need different input controls");
    // expected value waits for the reading
    constexpr std::optional<bool> zero{}, negative{}, both{};
    compare("zero limit", observe(Family::Order, 0, na).first, zero);
    compare("negative stop", observe(Family::Order, na, -1).first, negative);
    compare("both nonpositive", observe(Family::Order, -1, 0).first, both);
    // expected value waits for the reading
    constexpr std::optional<bool> entry{}, stop{}, trailing{}, limit{}, order{}, close{};
    compare("entry alone", observe(Family::Entry, na, na).second, entry);
    compare("stop alone", observe(Family::ExitStop, na, 9).second, stop);
    row.exit_levels.trail_price = 12;
    row.exit_levels.trail_offset = 1;
    compare("trail alone", observe(Family::ExitTrail, na, na).second, trailing);
    row.exit_levels = {};
    compare("limit alone", observe(Family::ExitLimit, 12, na).second, limit);
    compare("order alone", observe(Family::Order, na, na).second, order);
    compare("close alone", observe(Family::Close, na, na).second, close);
}
} // namespace adapter_inputs

int main() {
    adapter_inputs::opening_fills();
    adapter_inputs::live_orders();
}
