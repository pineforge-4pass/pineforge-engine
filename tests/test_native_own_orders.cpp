// A cancel and a fill ask the orders that hang on them, and no others.
//
// The program has N buy limits far below the market, each with a limit and a
// stop that wait for its fill, and N lots, each with a limit and a stop of its
// own. Then one buy is cancelled, one buy with two waiting children is filled,
// one lot is closed, and on the next bar one lot reaches its own limit, which
// ends the stop of the same group. The rows of the book that are looked at are
// counted by hand and are the same number however many other orders there are.
// The heap keeps the oldest rows of a large book and a work file the others;
// the orders asked for are the oldest, so nothing comes back from the file.
// The buy limits are sent before the lots, and the file holds closes alone: a
// plain order that went there awake would come back at the next price.
//
// On that bar the program also sends a sale at the market, which takes the
// oldest lot. It finds the two closes of that lot and reads no other order.
//
// Last the program settles a sale by itself, without an order. No fill has cut
// the lot that goes, and still the next one ends the two closes it leaves.
//
// Source-free: this TU runs in the kernel-only profile.
#include "../src/native_execution_consumer.hpp"
#include "../src/native_order_links.hpp"

#include <pineforge/native_host.hpp>
#include <pineforge/order_action.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <string>
#include <variant>

namespace {

using namespace pineforge;
namespace no = pineforge::native_order;

int failures = 0;
#define CHECK(x)                                                                    \
    do {                                                                            \
        if (!(x)) {                                                                 \
            ++failures;                                                             \
            std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x);            \
        }                                                                           \
    } while (false)

struct Rows {
    std::uint64_t looked_at = 0, read_back = 0;
};

class Host final : public NativeStrategyHost {
public:
    explicit Host(std::size_t others) : others_(others) {}

    Rows cancelled, opened, closed, reached, sold;
    std::size_t left = 0, left_at_end = 0;
    bool spilled = false;

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (links_) return sell_twice();
        links_ = &core().book_links();
        const auto waiting = buy(no::Limit{10.0});
        const auto opening = buy(no::Market{});
        const auto lot = buy(no::Market{});
        fill(lot);
        fill(buy(no::Market{}, 101.0));
        for (std::size_t i = 0; i != others_; ++i) buy(no::Limit{10.0});
        for (std::size_t i = 0; i != others_; ++i) fill(buy(no::Market{}));
        no::Request sell{no::Flatten{}, "sell", ""};
        sell.owner = no::BindOpening{lot, position_cycle_seq_};
        const auto closing = send(sell);
        spilled = core().book_spilled();
        cancelled = count([&] { CHECK(cancel(waiting).status == no::CancelStatus::Cancelled); });
        opened = count([&] { fill(opening); });
        closed = count([&] { fill(closing); });
    }
    // The matcher fills one order, the limit that the second bar reaches, and
    // the print ends before the path goes on. The fills of a calculation end
    // the print of the close, so the count is taken before they come.
    NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView&) const override {
        before_ = now();
        return NativePrecommitVerdict::Admit;
    }
    void on_native_print_end(const NativeDecisionContext&) override { matched_ = since(before_); }

private:
    const no::WorkingRequestCore& core() {
        return as_native_consumer(execution_consumer()).request_core();
    }
    Rows now() const { return {links_->looked_at, links_->read_back}; }
    Rows since(const Rows& before) const {
        return {links_->looked_at - before.looked_at, links_->read_back - before.read_back};
    }
    template <class Step>
    Rows count(Step&& step) {
        const auto before = now();
        step();
        return since(before);
    }
    void sell_twice() {
        reached = matched_;
        no::RequestHandle sale;
        sold = count([&] { sale = send({no::Transact{-1.0}, "sale", ""}); });
        fill(sale);
        left = core().live_size();
        CHECK(settle_native_execution_at(
                  order_action::Reduce{1.0}, execution::Fill{100.0, "own", ""},
                  execution::PhysicalExecutionContext{current_bar_.timestamp, bar_index_, {}, {}})
                  .status == execution::Status::Applied);
        fill(buy(no::Market{}));
        left_at_end = core().live_size();
    }
    no::RequestHandle send(const no::Request& request) {
        const auto sent = submit(request);
        CHECK(sent.handle);
        return sent.handle.value();
    }
    // A buy with a limit and a stop in one group that wait for its fill.
    no::RequestHandle buy(const no::Trigger& trigger, double limit = 1000.0) {
        no::Request order{no::Transact{1.0}, "buy", ""};
        order.trigger = trigger;
        const auto parent = send(order);
        no::Request exit{no::Reduce{no::OwnerOpenedUnits{}}, "exit", ""};
        exit.owner = no::WaitForApplied{parent};
        exit.trigger = no::Limit{limit};
        exit.group = no::Member{parent.incarnation, 1};
        send(exit);
        exit.trigger = no::Stop{1.0};
        exit.group = no::Member{parent.incarnation, 2};
        send(exit);
        return parent;
    }
    void fill(const no::RequestHandle& order) {
        CHECK(std::holds_alternative<no::ExecutionAppliedEvent>(
            execute_current(NativeCurrentExecution{order})));
    }

    std::size_t others_;
    const detail::BookLinks* links_ = nullptr;
    mutable Rows before_;
    Rows matched_;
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
    spec.initial_capital = 1.0e9;
    spec.point_value = 1;
    spec.account_fx = 1;
    spec.price_tick = 0.25;
    return spec;
}

void check(const char* step, const Rows& rows, std::uint64_t looks) {
    std::printf("  %s looks at %llu rows and reads %llu back\n", step,
                static_cast<unsigned long long>(rows.looked_at),
                static_cast<unsigned long long>(rows.read_back));
    CHECK(rows.looked_at == looks);
    CHECK(rows.read_back == 0);
}

void check(std::size_t others, bool spilled) {
    Host host(others);
    CHECK(host.configure_native(spec()).status == NativeSetupStatus::Applied);
    Bar bars[2]{};
    for (auto& bar : bars) {
        bar.open = bar.high = bar.low = bar.close = 100.0;
        bar.volume = 1.0;
        bar.timestamp = 1736121600000LL + (&bar - bars) * 300000LL;
    }
    bars[1].high = 102.0;
    host.run(bars, 2);
    if (host.native_state().kind != NativeLifecycleKind::Completed) {
        ++failures;
        std::fprintf(stderr, "%zu others: %s\n", others, host.last_error().c_str());
    }
    std::printf("%zu others\n", others);
    CHECK(host.spilled == spilled);
    // One look says that somebody waits, two find the children, and for these
    // nobody waits.
    check("a cancel", host.cancelled, 3);
    // Two looks find the children. The lots of nobody else are touched.
    check("an opening", host.opened, 2);
    // Two looks find the closes of the lot.
    check("a close", host.closed, 2);
    // The group has ended the stop, no close of the lot is left, and no close
    // of the group waits for a position.
    check("a limit in a group", host.reached, 0);
    // Two looks find the closes of the oldest lot.
    check("a sale", host.sold, 2);
    // Three rows for each other buy limit, two for each other lot but the one
    // that was sold, and two for the lot that was opened last.
    CHECK(host.left == 5 * others);
    // Two exits have come with a new lot, two have gone with the one that the
    // program sold by itself.
    CHECK(host.left_at_end == host.left);
}

}  // namespace

int main() {
    try {
        check(100, false);
        check(400, false);
        check(1000, true);
    } catch (const std::exception& error) {
        ++failures;
        std::fprintf(stderr, "own orders: %s\n", error.what());
    }
    return failures == 0 ? 0 : 1;
}
