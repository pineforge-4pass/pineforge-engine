// A long public batch run must spill unique requests at the existing resident
// limit, and again when the same host runs once more.
// Only the OHLCV tape scales; the manifest remains fixed size.
#include "../src/native_execution_consumer.hpp"

#include <pineforge/detail/scratch_slab.hpp>
#include <pineforge/native_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
namespace no = pineforge::native_order;
namespace detail = pineforge::detail;
constexpr std::size_t bars_count = 200000;
constexpr std::int64_t start = 1736121600000LL;

void require(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}

std::array<std::uint64_t, 11> manifest_words(const detail::ScratchManifest& m) {
    return {{m.K_q, m.B_q, m.K_e, m.B_e, m.K_c, m.B_c,
             m.U, m.B_U, m.V, m.B_V, m.R}};
}

class Host final : public NativeStrategyHost {
public:
    std::array<std::uint64_t, 11> manifest{};
    std::size_t placed = 0;
    NativeExecutionConsumer& consumer() { return as_native_consumer(execution_consumer()); }
    void prepare_native_begin(const NativeBeginArgs& args) override {
        require(!args.is_stream && args.n == static_cast<int>(bars_count),
                "capacity run did not use the declared finite batch horizon");
        const auto& slab = scratch_tables_for_run();
        require(static_cast<bool>(slab), "capacity run did not install the bounded default manifest");
        manifest = manifest_words(slab->manifest());
        // Hand oracle: the existing finite-batch root reserve is 2 * bars.
        require(slab->manifest().R == 2 * bars_count,
                "capacity manifest root reserve did not scale with the input bars");
    }
    void on_native_run_begin() override { placed = 0; }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        // Labels are distinct and every accepted incarnation is distinct;
        // neither a modulo id nor a workload literal reaches production.
        no::Request r{no::Transact{(placed & 1) ? -1.0 : 1.0},
                      "unique-" + std::to_string(placed), ""};
        const double offset = static_cast<double>(placed) / static_cast<double>(bars_count);
        const bool buy = (placed & 1) == 0;
        const bool stop = (placed & 2) != 0;
        const double level = buy == stop ? 200 + offset : 50 - offset;
        if (stop) r.trigger = no::Stop{level};
        else r.trigger = no::Limit{level};
        require(submit(r).handle.has_value(), "capacity run unique request placement refused");
        ++placed;
    }
};
} // namespace

int main() {
    try {
        Host h;
        pf_scratch_tables_v1 tables{};
        tables.struct_size = static_cast<std::uint32_t>(sizeof(tables));
        tables.version = 1;
        tables.backend = PF_SCRATCH_TABLE_BOUNDED_MEMORY;
        require(h.set_scratch_tables_v1(&tables) == 0, "capacity run bounded scratch policy refused");
        NativeRunSpec s;
        s.identity = {"c3-dormant-capacity", 1};
        // This run deliberately exceeds the default 100,000 tickets.
        s.max_unfilled_orders = bars_count;
        s.input_tf = "5"; s.script_tf = "5";
        s.tickerid = "TEST:DORMANT"; s.timezone = "UTC"; s.session = "24x7";
        s.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
        s.initial_capital = 1.0e9; s.point_value = 1; s.account_fx = 1;
        s.report_policy = NativeReportPolicy::HostRecorded;
        // Each bar adds one order and none of them trade.
        s.max_unfilled_orders = bars_count;
        require(h.configure_native(s).status == NativeSetupStatus::Applied,
                "capacity run configuration refused");
        std::vector<Bar> bars(bars_count);
        for (std::size_t i = 0; i < bars.size(); ++i)
            bars[i] = {100, 100, 100, 100, 1,
                       start + static_cast<std::int64_t>(i) * 300000};
        std::array<std::uint64_t, 11> first_manifest{};
        for (int trial = 0; trial < 2; ++trial) {
            h.run(bars.data(), static_cast<int>(bars.size()));
            require(h.native_state().kind == NativeLifecycleKind::Completed, h.last_error().c_str());
            require(h.placed == bars.size(), "capacity run did not execute the full input horizon");
            require(h.consumer().request_core().live_size() == bars.size()
                        && h.consumer().request_core().book_spilled() && h.trade_count() == 0,
                    "capacity run resting book changed membership or traded");
            if (trial == 0) first_manifest = h.manifest;
            else
                require(h.manifest == first_manifest,
                        "repeated capacity runs produced different manifest rows");
        }
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_native_dormant_book_capacity: %s\n", e.what());
        return 1;
    }
}
