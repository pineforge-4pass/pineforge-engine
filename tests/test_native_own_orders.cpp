// SPDX-License-Identifier: Apache-2.0
// A cancel and a fill ask the orders that hang on them, and no others.
//
// The program has N buy limits far below the market, each with a limit and a
// stop that wait for its fill, and N lots, each with a limit and a stop of its
// own. Then one buy is cancelled, one buy with two waiting children is filled
// and one lot is closed. On the next bar the price reaches the limit of another
// lot, whose fill ends the stop of the same group. None of this walks the
// waiting book, and the closes that are asked whether their lot is gone are
// those of the lot that is gone, however many other orders there are.
//
// Memory holds the oldest orders of a large book and files hold the others. The
// orders asked for are the oldest, so nothing comes back from a file.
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
int wrong = 0;

struct Looks {
    std::uint64_t book = 0;   // rows that walks of the whole waiting book came to
    std::uint64_t files = 0;  // rows read back from the files to find an order
    std::uint64_t closes = 0; // closes asked whether their lot is gone
};

class Host final : public NativeStrategyHost {
public:
    explicit Host(std::size_t others) : others_(others) {}

    Looks cancelled, opened, closed, reached;
    std::size_t left = 0; // orders that wait at the end
    bool in_files = false;

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (bar_++) {
            left = core().live_size();
            return;
        }
        const auto waiting = buy(no::Limit{10});
        const auto opening = buy(no::Market{});
        const auto lot = buy(no::Market{});
        fill(lot);
        fill(buy(no::Market{}, 101));
        for (std::size_t i = 0; i != others_; ++i) buy(no::Limit{10});
        for (std::size_t i = 0; i != others_; ++i) fill(buy(no::Market{}));
        no::Request sale{no::Flatten{}, "sale", ""};
        sale.owner = no::BindOpening{lot, position_cycle_seq_};
        const auto closing = send(sale);
        in_files = core().book_spilled();
        cancelled = count([&] {
            if (cancel(waiting).status != no::CancelStatus::Cancelled) throw std::runtime_error("nothing cancelled");
        });
        opened = count([&] { fill(opening); });
        closed = count([&] { fill(closing); });
        before_ = now();
    }

    // The last fill of the run is that of the limit on the second bar. The program
    // hears of it once everything that hangs on it is done.
    void on_native_applied(const no::ExecutionAppliedEvent&, const NativeDecisionContext&) override {
        reached = since(before_);
    }

private:
    const no::WorkingRequestCore& core() {
        return as_native_consumer(execution_consumer()).request_core();
    }
    Looks now() { return {work.book_rows, core().book_lookup_reads().rows, work.close_looks}; }
    Looks since(const Looks& before) {
        const auto after = now();
        return {after.book - before.book, after.files - before.files, after.closes - before.closes};
    }
    template <class Step>
    Looks count(Step&& step) {
        const auto before = now();
        step();
        return since(before);
    }
    no::RequestHandle send(const no::Request& order) {
        const auto sent = submit(order);
        if (!sent.handle) throw std::runtime_error("an order was refused");
        return *sent.handle;
    }
    // A buy with a limit and a stop in one group that wait for its fill.
    no::RequestHandle buy(const no::Trigger& trigger, double limit = 1000) {
        no::Request order{no::Transact{1}, "buy", ""};
        order.trigger = trigger;
        const auto parent = send(order);
        no::Request exit{no::Reduce{no::OwnerOpenedUnits{}}, "exit", ""};
        exit.owner = no::WaitForApplied{parent};
        exit.trigger = no::Limit{limit};
        exit.group = no::Member{parent.incarnation, 1};
        send(exit);
        exit.trigger = no::Stop{1};
        exit.group = no::Member{parent.incarnation, 2};
        send(exit);
        return parent;
    }
    void fill(const no::RequestHandle& order) {
        if (!std::holds_alternative<no::ExecutionAppliedEvent>(execute_current(NativeCurrentExecution{order})))
            throw std::runtime_error("an order did not trade");
    }

    std::size_t others_;
    Looks before_;
    int bar_ = 0;
};

NativeRunSpec spec() {
    NativeRunSpec spec;
    spec.identity = {"own-orders", 1};
    spec.input_tf = spec.script_tf = "5";
    spec.tickerid = "TEST:OWN";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
    spec.close_execution = NativeCloseExecution::AfterCalculation;
    spec.initial_capital = 1e9;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 0.25;
    return spec;
}

void check(const char* step, const Looks& looks, std::uint64_t closes) {
    std::cout << "  " << step << " comes to " << looks.book << " rows of the waiting book and reads " << looks.files
              << " back from files, wanted 0 and 0, and asks " << looks.closes << " closes for their lot, wanted "
              << closes << '\n';
    wrong += looks.book != 0 || looks.files != 0 || looks.closes != closes;
}

void check(std::size_t others, bool in_files) {
    Host host(others);
    Bar bars[2]{};
    for (auto& bar : bars) bar = {100, 100, 100, 100, 1, 1736121600000 + (&bar - bars) * 300000};
    bars[1].high = 102;
    if (host.configure_native(spec()).status == NativeSetupStatus::Applied) {
        order_action::TradeWork::active = &work;
        host.run(bars, 2);
        order_action::TradeWork::active = nullptr;
    }
    // Three rows for each other buy limit, two for each other lot, and two for the
    // lot that was opened last.
    const std::size_t left = 5 * others + 2;
    if (host.native_state().kind != NativeLifecycleKind::Completed || host.in_files != in_files || host.left != left) {
        std::cerr << "NOT COMPARED: " << host.left << " orders wait instead of " << left << ", "
                  << (host.in_files ? "some" : "none") << " in files; " << host.last_error() << '\n';
        ++wrong;
        return;
    }
    std::cout << "beside " << others << " buys and " << others << " lots\n";
    check("a cancel", host.cancelled, 0);
    check("an opening", host.opened, 0);
    check("the close of a lot with two closes", host.closed, 2);
    // The group has ended the stop, so no close of that lot is left to ask.
    check("a limit in a group", host.reached, 0);
}
} // namespace

int main() {
    try {
        check(100, false);
        check(400, false);
        check(1000, true); // memory holds 4,096 waiting orders
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return wrong ? 1 : 0;
}
