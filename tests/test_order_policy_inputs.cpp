#include "adapter_rule_inputs.hpp"

#include <pineforge/detail/disk_id_table.hpp>
#include <pineforge/detail/scratch_defaults.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <string>

namespace adapter_inputs {
struct OpeningHost final : pineforge::source::PineStrategyHost {
    explicit OpeningHost(unsigned count) : keys(count) {
        configure_pine_strategy({});
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    const unsigned keys;
    pineforge::detail::DiskIdTable<std::uint32_t> ranks;

    void on_source_bar(const pineforge::Bar&) override {
        if (pine_bar_index() == 0) {
            namespace storage = pineforge::detail;
            storage::ScratchManifest limits;
            limits.V = limits.B_V = keys;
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
        require(ranks.size() == keys && ranks.find("A") && !ranks.find("B"),
                "the independent rank store must contain only the seeded keys");
        // The table itself must be full for this to exercise the capacity limit.
        bool full = false;
        try {
            ranks.require_insert("B");
        } catch (const pineforge::detail::ScratchCapacityError&) {
            full = true;
        }
        require(full, "NOT COMPARED: B fits in scratch, expected no room for B");

        const auto admit = [&](double opened) {
            pineforge::NativePrecommitView fill{};
            fill.target = {{"order", 1}, 1};
            fill.account.would_open = opened > 0;
            fill.inspected_opened_units = opened;
            fill.inspected_closed_units = 1;
            require(validate_execution_precommit(fill) == pineforge::NativePrecommitVerdict::Admit,
                    "precommit must admit the inspected fill");
        };
        admit(0);
        admit(1);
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
} // namespace adapter_inputs

int main() {
    try {
        adapter_inputs::opening_fills();
    } catch (const std::exception& error) {
        std::cerr << "opening fills: " << error.what() << '\n';
        return 1;
    }
}
