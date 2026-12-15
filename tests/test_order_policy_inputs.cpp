#include "adapter_rule_inputs.hpp"

#include <pineforge/detail/scratch_defaults.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <string>

namespace adapter_inputs {
struct Precommit { friend auto member(Precommit); };
struct Ranks { friend auto member(Ranks); };
struct Trail { friend auto member(Trail); };
template struct Access<Precommit, &Adapter::require_tree_precommit>;
template struct Access<Ranks, &Adapter::exit_rank_keys_>;
template struct Access<Trail, &Adapter::has_live_trail_policy>;

struct OpeningHost final : pineforge::source::PineStrategyHost {
    explicit OpeningHost(unsigned count) : keys(count) {
        configure_pine_strategy({});
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    const unsigned keys;

    void on_source_bar(const pineforge::Bar&) override {
        if (pine_bar_index() == 0) {
            namespace storage = pineforge::detail;
            storage::ScratchManifest limits;
            limits.V = limits.B_V = keys;
            auto& ranks = adapter_.*member(Ranks{});
            ranks.bind_scratch(std::make_shared<storage::ScratchSlab>(limits),
                               storage::ScratchResource::exit_rank);
            ranks.insert("A", 0);
            for (unsigned i = 1; i < keys; ++i)
                ranks.insert(std::string(1, static_cast<char>('a' + i - 1)), i);
            strategy_order("A", false, 1);
        } else if (pine_bar_index() == 1) {
            strategy_order("B", true, 2);
        } else if (pine_bar_index() == 2) {
            strategy_close("B");
        }
    }

    void check_precommit() {
        const auto& ranks = adapter_.*member(Ranks{});
        require(ranks.size() == keys && ranks.find("A") && !ranks.find("B"),
                "the order book must keep B without a second scratch key");
        // The table itself must be full for this to exercise the capacity limit.
        bool full = false;
        try {
            ranks.require_insert("B");
        } catch (const pineforge::detail::ScratchCapacityError&) {
            full = true;
        }
        require(full, "NOT COMPARED: B fits in scratch, expected no room for B");

        auto& row = (adapter_.*member(Placements{})).try_emplace(1).first->second;
        row.source_id = "B";
        const auto admit = [&](Family family, double opened) {
            row.family = family;
            pineforge::NativePrecommitView fill{};
            fill.target = {{"order", 1}, 1};
            fill.account.would_open = opened > 0;
            fill.inspected_opened_units = opened;
            fill.inspected_closed_units = 1;
            (adapter_.*member(Precommit{}))(fill);
            require(validate_execution_precommit(fill) == pineforge::NativePrecommitVerdict::Admit,
                    "a full rank table must not block a fill");
        };
        admit(Family::Order, 0);
        for (auto family : {Family::Order, Family::Entry, Family::Close, Family::CloseAll,
                            Family::ExitLimit, Family::ExitStop, Family::ExitTrail, Family::Margin})
            admit(family, 1);
    }
};

void opening_fills() {
    const pineforge::Bar bars[] = {{10, 10, 10, 10, 1, 60000}, {10, 10, 10, 10, 1, 120000},
                                   {10, 10, 10, 10, 1, 180000}, {10, 10, 10, 10, 1, 240000}};
    for (unsigned keys : {27u, 26u}) {
        OpeningHost host(keys);
        host.run(bars, 4, "1", "1");
        if (!host.last_error().empty() || host.trade_count() != 2) {
            std::cerr << "NOT COMPARED: " << keys << " keys, error '" << host.last_error()
                      << "'/'', trades " << host.trade_count() << "/2\n";
            throw std::runtime_error("the turn and named close must both complete");
        }
        require(host.get_trade(0).entry_id == "A" && host.get_trade(1).entry_id == "B"
                && host.live_position_size() == 0, "the new lot must keep its own name");
        host.check_precommit();
    }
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
    try {
        adapter_inputs::opening_fills();
    } catch (const std::exception& error) {
        std::cerr << "opening fills: " << error.what() << '\n';
        return 1;
    }
    adapter_inputs::live_orders();
}
