// SPDX-License-Identifier: Apache-2.0
// A fill asks only the waiting orders that it can touch. A thousand entries far from the market have nothing
// to do with it: not when it opens the position, not when it adds to it, and not when it ends it. And of the
// exits of a thousand open lots only those of the lot that it ends are asked whether their lot is gone.
#include <pineforge/native_host.hpp>
#include <pineforge/native_toolkit.hpp>
#include <pineforge/order_action.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace pineforge;
namespace no = pineforge::native_order;

namespace {
constexpr int count = 1000;
order_action::TradeWork work;

class Host : public NativeStrategyHost {
public:
    std::vector<order_action::TradeWork> fills; // what the engine did for each fill of the last round
    std::size_t left = 0;                       // orders that wait at the end
    int refused = 0;

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        trade(bar_++);
        left = native_working_requests().size();
    }

    // The engine asks for the price of a fill just before it books it.
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        work = {};
        return NativeStrategyHost::resolve_execution_terms(facts);
    }

    // All the fills of one opening are told together, so a count holds for a fill that stands alone.
    void on_native_applied(const no::ExecutionAppliedEvent&, const NativeDecisionContext&) override {
        fills.push_back(work);
    }

protected:
    // What is sent on a bar trades at the opening of the next one.
    virtual void trade(int bar) = 0;

    no::RequestHandle send(const no::Request& order) {
        const auto sent = submit(order);
        if (!sent.handle) ++refused;
        return sent.handle.value_or(no::RequestHandle{});
    }

private:
    int bar_ = 0;
};

struct FarEntries final : Host {
    void trade(int bar) override {
        constexpr double units[] = {1, 1, -2};
        for (int i = 0; bar == 0 && i < count; ++i) {
            no::Request order{no::Transact{1}, "far " + std::to_string(i), ""};
            order.trigger = no::Limit{50 - 0.25 * (i % 100)};
            send(order);
        }
        if (bar < 3) send({no::Transact{units[bar]}, "trade", ""});
    }
};

struct Exits final : Host {
    void trade(int bar) override {
        for (int i = 0; bar == 0 && i < count; ++i) {
            native_toolkit::BracketSpec legs;
            legs.parent = send({no::Transact{1}, "lot " + std::to_string(i), ""});
            legs.take_profit = no::Request{no::Reduce{no::OwnerOpenedUnits{}}, "exit", ""};
            legs.take_profit->trigger = no::Limit{0};
            legs.take_profit->anchor = no::FromOwnerFill{+2000, /*ticks=*/true};
            legs.stop_loss = no::Request{no::Reduce{no::OwnerOpenedUnits{}}, "exit", ""};
            legs.stop_loss->trigger = no::Stop{0};
            legs.stop_loss->anchor = no::FromOwnerFill{-200, /*ticks=*/true};
            const auto placed = native_toolkit::submit_bracket(*this, legs);
            if (!placed.take_profit || !placed.stop_loss) ++refused;
        }
        if (bar == 1) send({no::Transact{-1}, "sale", ""});
    }
};

bool run(Host& host, std::size_t fills, std::size_t left) {
    NativeRunSpec spec;
    spec.identity = {"fill-book-rows", 1};
    spec.input_tf = spec.script_tf = "5";
    spec.tickerid = "TEST:ROWS";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
    spec.initial_capital = 1e9;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 0.25;
    std::vector<Bar> bars;
    for (std::int64_t i = 0; i < 5; ++i) bars.push_back({100, 100, 100, 100, 1, 1736121600000 + i * 300000});

    if (host.configure_native(spec).status == NativeSetupStatus::Applied) {
        order_action::TradeWork::active = &work;
        host.run(bars.data(), static_cast<int>(bars.size()));
        order_action::TradeWork::active = nullptr;
    }
    if (host.native_state().kind == NativeLifecycleKind::Completed && !host.refused && host.left == left
        && host.fills.size() == fills) return true;
    std::cerr << "NOT COMPARED: " << host.refused << " orders refused, " << host.left << " wait instead of " << left << ", "
              << host.fills.size() << " fills instead of " << fills << "; " << host.last_error() << '\n';
    return false;
}

int above(const char* what, const order_action::TradeWork& fill, std::uint64_t closes) {
    std::cout << "the fill that " << what << " reads " << fill.book_rows << " rows of the waiting book, wanted 0, and asks "
              << fill.close_looks << " closes for their lot, wanted at most " << closes << '\n';
    return fill.book_rows != 0 || fill.close_looks > closes;
}
} // namespace

int main() {
    FarEntries entries;
    Exits exits;
    if (!run(entries, 3, count) || !run(exits, count + 1, 2 * (count - 1))) return 1;
    int wrong = above("opens a position beside far entries", entries.fills[0], 0);
    wrong += above("adds to it", entries.fills[1], 0);
    wrong += above("ends it", entries.fills[2], 0);
    wrong += above("ends one lot of a thousand with an exit each", exits.fills.back(), 2);
    return wrong ? 1 : 0;
}
