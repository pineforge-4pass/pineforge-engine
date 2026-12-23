// SPDX-License-Identifier: Apache-2.0
// More orders wait than memory holds, and plain orders go to the files before a price has put them to sleep. The
// next price finds them by their entries: it reads none of the others, and the ones that it reaches trade there.
#include "../src/native_execution_consumer.hpp"

#include <pineforge/native_host.hpp>
#include <pineforge/order_action.hpp>

#include <cstdint>
#include <iostream>
#include <vector>

using namespace pineforge;
namespace no = pineforge::native_order;

namespace {
constexpr int many = 4600; // memory holds 4,096 waiting orders
order_action::TradeWork work;

// The first bar sends many buys far below the market, or many exits of one lot. Exits never sleep, so with
// those in memory all that the later bars send goes to the files.
class Host final : public NativeStrategyHost {
public:
    explicit Host(bool exits) : exits_(exits) {}

    std::uint64_t looked_at = 0; // waiting orders that walks of the whole book came to on the second and third bar
    bool in_files = false;
    int refused = 0;

    void on_native_run_begin() override {
        if (exits_) send(no::Transact{1}, no::Market{});
    }

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        ++bar_;
        if (bar_ == 2 || bar_ == 3) looked_at += work.book_rows;
        for (int i = 0; bar_ == 1 && i < many; ++i) {
            if (exits_) send(no::Reduce{no::ExplicitUnits{1}}, no::Limit{1000});
            else send(no::Transact{1}, no::Limit{10});
        }
        if (bar_ == 2) send(no::Transact{1}, no::Limit{99});
        if (bar_ == 3) {
            send(no::Transact{1}, no::Limit{99});
            send(no::Transact{1}, no::Stop{1000});
            send(no::Transact{1}, no::Market{});
        }
        in_files = as_native_consumer(execution_consumer()).request_core().book_spilled();
        work = {};
    }

private:
    void send(const no::OrderIntent& intent, const no::Trigger& trigger) {
        no::Request order{intent, "order", ""};
        order.trigger = trigger;
        if (!submit(order).handle) ++refused;
    }

    bool exits_;
    int bar_ = 0;
};

int check(bool exits) {
    NativeRunSpec spec;
    spec.identity = {"plain-in-files", 1};
    spec.input_tf = spec.script_tf = "5";
    spec.tickerid = "TEST:FILES";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
    spec.initial_capital = 1e9;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 0.25;
    std::vector<Bar> bars;
    for (std::int64_t i = 0; i < 4; ++i) {
        const double price = i == 3 ? 98 : 100;
        bars.push_back({price, price, price, price, 1, 1736121600000 + i * 300000});
    }

    Host host(exits);
    if (host.configure_native(spec).status == NativeSetupStatus::Applied) {
        order_action::TradeWork::active = &work;
        host.run(bars.data(), static_cast<int>(bars.size()));
        order_action::TradeWork::active = nullptr;
    }
    const char* what = exits ? "exits" : "buys";
    if (host.native_state().kind != NativeLifecycleKind::Completed || host.refused || !host.in_files) {
        std::cerr << "NOT COMPARED: " << host.refused << " orders refused, " << (host.in_files ? "some" : "none")
                  << " of the " << what << " in files; " << host.last_error() << '\n';
        return 1;
    }
    // Both buys at 99 and the one at market, beside the lot that the exits need.
    const double held = host.physical_position().signed_units, wanted = exits ? 4 : 3;
    std::cout << "the prices of two bars beside " << many << " far " << what << " come to " << host.looked_at
              << " waiting orders, wanted 0; the opening of the fourth leaves " << held << " units, wanted " << wanted
              << '\n';
    return host.looked_at != 0 || held != wanted;
}
} // namespace

int main() {
    const int buys = check(false), exits = check(true);
    return buys | exits;
}
