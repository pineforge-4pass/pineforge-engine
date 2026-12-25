// SPDX-License-Identifier: Apache-2.0
// A bar on which nothing happens reads no order back from the files.
//
// N orders wait for the fill of one buy far below the market, and N closes hang
// on one lot. Memory holds the oldest orders of a large book and files hold the
// others, here only such children and closes. A price has no question for them.
//
// On the last bar the price reaches the close that was sent last, which lies in
// a file. It trades from there, and the other closes end with the lot.
#include "../src/native_execution_consumer.hpp"

#include <pineforge/native_host.hpp>
#include <pineforge/order_action.hpp>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <variant>

using namespace pineforge;
namespace no = pineforge::native_order;

namespace {
order_action::TradeWork work;

class Host final : public NativeStrategyHost {
public:
    explicit Host(std::size_t count) : count_(count) {}

    std::uint64_t looks = 0; // rows of the waiting book that the quiet bar came to
    std::size_t waiting = 0, left = 0; // orders that wait on the quiet bar, and at the end
    bool in_files = false;

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        switch (bar_++) {
        case 0: build(); break;
        case 1: before_ = seen(); break;
        case 2:
            looks = seen() - before_;
            waiting = core().live_size();
            break;
        default: left = core().live_size();
        }
    }

private:
    const no::WorkingRequestCore& core() {
        return as_native_consumer(execution_consumer()).request_core();
    }
    // Rows that walks of the whole book came to, and rows read back to find an order.
    std::uint64_t seen() { return work.book_rows + core().book_lookup_reads().rows; }
    no::RequestHandle send(const no::Request& order) {
        const auto sent = submit(order);
        if (!sent.handle) throw std::runtime_error("an order was refused");
        return *sent.handle;
    }
    void sell_after(const no::RequestHandle& parent, double limit) {
        no::Request exit{no::Reduce{no::OwnerOpenedUnits{}}, "exit", ""};
        exit.owner = no::WaitForApplied{parent};
        exit.trigger = no::Limit{limit};
        send(exit);
    }
    void build() {
        no::Request buy{no::Transact{1}, "buy", ""};
        const auto lot = send(buy);
        buy.trigger = no::Limit{10};
        const auto far = send(buy);
        for (std::size_t i = 1; i <= count_; ++i) {
            sell_after(far, 1000);
            sell_after(lot, i == count_ ? 101 : 1000);
        }
        if (!std::holds_alternative<no::ExecutionAppliedEvent>(execute_current(NativeCurrentExecution{lot})))
            throw std::runtime_error("the buy did not trade");
        in_files = core().book_spilled();
    }

    std::size_t count_;
    std::uint64_t before_ = 0;
    int bar_ = 0;
};

NativeRunSpec spec() {
    NativeRunSpec spec;
    spec.identity = {"big-book-bar", 1};
    spec.input_tf = spec.script_tf = "5";
    spec.tickerid = "TEST:BIG";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
    spec.close_execution = NativeCloseExecution::AfterCalculation;
    spec.initial_capital = 1e9;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 0.25;
    return spec;
}

int check(std::size_t count, bool in_files) {
    Host host(count);
    Bar bars[4]{};
    for (auto& bar : bars) bar = {100, 100, 100, 100, 1, 1736121600000 + (&bar - bars) * 300000};
    bars[3].high = 102;
    if (host.configure_native(spec()).status == NativeSetupStatus::Applied) {
        order_action::TradeWork::active = &work;
        host.run(bars, 4);
        order_action::TradeWork::active = nullptr;
    }
    // The buy, its children and the closes of the lot.
    const std::size_t waiting = 1 + 2 * count;
    if (host.native_state().kind != NativeLifecycleKind::Completed || host.in_files != in_files
        || host.waiting != waiting) {
        std::cerr << "NOT COMPARED: " << host.waiting << " orders wait instead of " << waiting << ", "
                  << (host.in_files ? "some" : "none") << " in files; " << host.last_error() << '\n';
        return 1;
    }
    // One close has traded, and the others have ended with it.
    std::cout << "beside " << count << " children and " << count << " closes a quiet bar comes to " << host.looks
              << " of them, wanted 0; then " << host.trade_count() << " close trades, wanted 1, and " << host.left
              << " orders are left, wanted " << 1 + count << '\n';
    return host.looks != 0 || host.trade_count() != 1 || host.left != 1 + count;
}
} // namespace

int main() {
    try {
        int wrong = check(100, false);
        wrong += check(400, false);
        wrong += check(2200, true); // memory holds 4,096 waiting orders
        return wrong ? 1 : 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
