// SPDX-License-Identifier: Apache-2.0
// More exits wait than memory holds, so some of them lie in files. A price that none of them waits for reads
// none of them back.
#include "../src/native_execution_consumer.hpp"

#include <pineforge/native_host.hpp>
#include <pineforge/order_action.hpp>

#include <cstdint>
#include <iostream>
#include <vector>

using namespace pineforge;
namespace no = pineforge::native_order;

namespace {
constexpr int exits = 4600; // memory holds 4,096 waiting orders
order_action::TradeWork work;

class Host final : public NativeStrategyHost {
public:
    std::uint64_t looked_at = 0; // waiting orders that walks of the whole book came to on the last two bars
    bool in_files = false;
    int refused = 0;

    void on_native_run_begin() override { send({no::Transact{1}, "lot", ""}); }

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        ++bar_;
        if (bar_ > 2) looked_at += work.book_rows;
        for (int i = 0; bar_ == 1 && i < exits; ++i) {
            no::Request order{no::Reduce{no::ExplicitUnits{1}}, "exit", ""};
            order.trigger = no::Limit{1000};
            send(order);
        }
        in_files = as_native_consumer(execution_consumer()).request_core().book_spilled();
        work = {};
    }

private:
    void send(const no::Request& order) {
        if (!submit(order).handle) ++refused;
    }

    int bar_ = 0;
};
} // namespace

int main() {
    NativeRunSpec spec;
    spec.identity = {"exits-in-files", 1};
    spec.input_tf = spec.script_tf = "5";
    spec.tickerid = "TEST:FILES";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
    spec.initial_capital = 1e9;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 0.25;
    std::vector<Bar> bars;
    for (std::int64_t i = 0; i < 4; ++i) bars.push_back({100, 100, 100, 100, 1, 1736121600000 + i * 300000});

    Host host;
    if (host.configure_native(spec).status == NativeSetupStatus::Applied) {
        order_action::TradeWork::active = &work;
        host.run(bars.data(), static_cast<int>(bars.size()));
        order_action::TradeWork::active = nullptr;
    }
    if (host.native_state().kind != NativeLifecycleKind::Completed || host.refused || !host.in_files) {
        std::cerr << "NOT COMPARED: " << host.refused << " orders refused, " << (host.in_files ? "some" : "none")
                  << " of the exits in files; " << host.last_error() << '\n';
        return 1;
    }
    std::cout << "the prices of two bars beside " << exits << " far exits come to " << host.looked_at
              << " waiting orders, wanted 0\n";
    return host.looked_at != 0;
}
