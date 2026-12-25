// A book with more orders than it keeps in memory holds on to those that are
// asked for again soon: what was sent since the last price, and a trail that
// runs.
#include "../src/native_execution_consumer.hpp"

#include <pineforge/native_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <vector>

namespace {
using namespace pineforge;
namespace no = pineforge::native_order;

constexpr std::size_t resident = 4096; // the rows that a book keeps in memory

void require(bool value, const char* text) {
    if (!value) throw std::runtime_error(text);
}

no::Request buy_at(double level) { return {no::Transact{1}, "", "", no::Limit{level}}; }

// Every price is 100, and no order that waits comes near it.
class Host final : public NativeStrategyHost {
public:
    std::size_t reads = 0; // the rows that came back from the file behind the second bar
    bool spilled = false;

private:
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        const auto& core = as_native_consumer(execution_consumer()).request_core();
        if (++bar_ == 1) {
            send({no::Transact{1}, "", ""});
            for (std::size_t i = 0; i != resident; ++i) send(buy_at(50));
            no::Trail behind;
            behind.offset = 5;
            trail_ = send({no::Flatten{}, "", "", behind});
        } else if (bar_ == 2) {
            const auto state = trail_state(trail_);
            require(state && state->activated, "the trail does not run");
            for (auto& one : moved_) one = send(buy_at(50));
            before_ = core.book_lookup_reads().rows;
        } else {
            no::ReplaceOptions keep;
            keep.keep_handle = true;
            for (const auto& one : moved_) {
                require(core.find_live(one) != nullptr, "an order got lost");
                require(replace(one, buy_at(60 + bar_), keep).successor == one, "an order did not move");
            }
            send(buy_at(50)); // needs a place in memory
            require(core.find_live(trail_) != nullptr, "the trail got lost");
            spilled = core.book_spilled();
            reads = core.book_lookup_reads().rows - before_;
        }
    }
    no::RequestHandle send(const no::Request& request) {
        const auto sent = submit(request).handle;
        require(sent.has_value(), "an order was refused");
        return *sent;
    }

    int bar_ = 0;
    no::RequestHandle trail_;
    no::RequestHandle moved_[2];
    std::size_t before_ = 0;
};
} // namespace

int main() {
    try {
        NativeRunSpec spec;
        spec.identity = {"waiting-orders", 1};
        spec.input_tf = spec.script_tf = "5";
        spec.tickerid = "TEST:DORMANT";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
        spec.initial_capital = 1e9;
        spec.point_value = spec.account_fx = 1;
        spec.price_tick = 0.25;
        spec.report_policy = NativeReportPolicy::HostRecorded;
        Host host;
        require(host.configure_native(spec).status == NativeSetupStatus::Applied, "the run was refused");
        std::vector<Bar> bars;
        for (std::int64_t i = 0; i != 22; ++i)
            bars.push_back({100, 100, 100, 100, 1, 1736121600000 + i * 300000});
        host.run(bars.data(), static_cast<int>(bars.size()));
        require(host.native_state().kind == NativeLifecycleKind::Completed, host.last_error().c_str());
        require(host.spilled, "NOT COMPARED: every row is in memory");
        require(host.reads == 0, "an order that every bar asks for was read back from the file");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL what is asked for again stays in memory: %s\n", e.what());
        return 1;
    }
    return 0;
}
