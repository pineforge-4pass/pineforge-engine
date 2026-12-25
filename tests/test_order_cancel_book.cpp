// SPDX-License-Identifier: Apache-2.0
// An order that leaves the queue takes only itself out of the index. The book
// must then trade, ticket for ticket and bit for bit, like the same book whose
// index is read from nothing after every cancel. Each bar goes one tick further
// than the one before it, so every order first stands one tick outside a bar
// and then exactly at its edge, whichever order left in between.
#include "native_terms_fixture.hpp"
#include "native_event_rows_fixture.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <variant>
#include <vector>

using namespace r4_test;

namespace {

enum class Leaver { Bound, Beside, Oldest, Newest, Market, CancelGroup, ReduceGroup };

constexpr std::size_t resting = 40;
constexpr int turns = 100;
constexpr int spread = 101;
constexpr double base_price = 1000; // every bar opens and closes here

struct Book : Host {
    Book(Leaver leaver, double side, int through, bool rebuilt)
        : leaver(leaver), side(side), through(through), rebuilt(rebuilt) {
        calculation = [this](Host&) { calculate(); };
    }

    double distance(const no::Request& request) const {
        return side * (base_price - std::get<no::Limit>(request.trigger).price);
    }

    std::size_t queued() {
        return as_native_consumer(execution_consumer()).orders_->state().orders.size();
    }

    void calculate() {
        const int bar = calculations - 1;
        const auto waiting = native_working_requests();
        REQUIRE(queued() == waiting.size());
        // The bar traded every order it reached.
        for (const auto& row : waiting) CHECK(distance(row.definition->request) + through > bar);
        if (bar > 0 && bar <= turns) cancel_one(waiting);
        if (rebuilt) rebuild();
        if (bar <= turns)
            for (auto count = queued(); count < resting; ++count) send(bar);
        record();
    }

    // Neighbours in the queue stand far apart in price. The nearest level is
    // the one the next bar reaches.
    void send(int bar) {
        auto request = tx(side, "waiting");
        request.trigger = no::Limit{base_price - side * (bar + 1 + placed * 37 % spread)};
        if (leaver == Leaver::CancelGroup || leaver == Leaver::ReduceGroup)
            request.group = no::Member{static_cast<std::uint64_t>(placed / 4 + 1), placed % 4 + 1,
                leaver == Leaver::CancelGroup ? no::GroupEffect::Cancel : no::GroupEffect::Reduce};
        put(*this, request);
        ++placed;
    }

    void cancel_one(std::vector<NativeWorkingRequest> waiting) {
        const auto before = waiting.size();
        REQUIRE(before > 1);
        no::RequestHandle leaving;
        if (leaver == Leaver::Market) {
            leaving = put(*this, tx(side, "market"));
            REQUIRE(queued() == before + 1);
        } else {
            std::size_t at = 0;
            if (leaver == Leaver::Newest) at = before - 1;
            if (leaver == Leaver::CancelGroup || leaver == Leaver::ReduceGroup) at = before / 2;
            if (leaver == Leaver::Bound || leaver == Leaver::Beside) {
                at = leaver == Leaver::Beside;
                std::stable_sort(waiting.begin(), waiting.end(), [this](const auto& a, const auto& b) {
                    return distance(a.definition->request) < distance(b.definition->request);
                });
            }
            leaving = waiting[at].definition->handle;
        }
        REQUIRE(cancel(leaving).status == no::CancelStatus::Cancelled);
        // expectation corrected: 4 -> 1 of a cancel group, because a program's cancel takes the
        // order it names. Only the fill of a member ends the others.
        const std::size_t gone = leaver == Leaver::Market ? 0 : 1;
        REQUIRE(queued() + gone == before);
    }

    // Hand the machine its own rows. Nothing it derived from them is left.
    void rebuild() {
        auto& link = *as_native_consumer(execution_consumer()).orders_;
        auto rows = link.state();
        link.machine_.restore(std::move(rows));
    }

    // The digest has the tickets, keys and sizes, but no prices or groups.
    void record() {
        const auto& book = as_native_consumer(execution_consumer()).orders_->state();
        states.push_back(native_continuation_hash());
        states.push_back(book.tail);
        for (const auto& order : book.orders)
            states.insert(states.end(), {order.place, order.team, r4_terms::bits(order.price.level)});
    }

    const Leaver leaver;
    const double side; // 1 buys below the price, -1 sells above it
    const int through; // ticks a limit has to be passed by
    const bool rebuilt;
    int placed = 0;
    std::vector<std::uint64_t> states;
};

void walk(Book& book) {
    auto setup = spec("order-cancel");
    setup.initial_capital = 1000000;
    setup.price_tick = 1;
    setup.quantity_grid = 1;
    setup.limit_fill_penetration_ticks = static_cast<std::uint32_t>(book.through);
    REQUIRE(book.configure_native(setup).status == NativeSetupStatus::Applied);
    // The last bar reaches the farthest order the last turn can send.
    std::vector<Bar> bars;
    for (int i = 0; i <= turns + spread + book.through; ++i) {
        const double edge = base_price - book.side * i;
        bars.push_back({base_price, std::max(base_price, edge), std::min(base_price, edge), base_price,
                        1, T + std::int64_t{i} * 60000});
    }
    book.run(bars.data(), static_cast<int>(bars.size()));
    completed(book);
    CHECK(book.native_working_requests().empty());
    const auto fills = events<no::ExecutionAppliedEvent>(book);
    REQUIRE(!fills.empty());
    for (const auto& fill : fills)
        CHECK(book.distance(fill.request()) + book.through == static_cast<double>(fill.interval_index()));
}

void compare(Leaver leaver, double side, int through) {
    Book kept(leaver, side, through, false), rebuilt(leaver, side, through, true);
    walk(kept);
    walk(rebuilt);
    CHECK(kept.calculations == turns + spread + through + 1);
    CHECK(kept.states == rebuilt.states);
    const auto a = event_rows::record(kept.native_events(0));
    const auto b = event_rows::record(rebuilt.native_events(0));
    CHECK(a.rows == b.rows && a.digest == b.digest);
}

} // namespace

int main() {
    const struct { const char* name; Leaver leaver; } cases[] = {
        {"the bound leaves", Leaver::Bound},
        {"the order beside the bound leaves", Leaver::Beside},
        {"the oldest order leaves", Leaver::Oldest},
        {"the newest order leaves", Leaver::Newest},
        {"a market order leaves", Leaver::Market},
        {"a member of a cancel group leaves", Leaver::CancelGroup},
        {"a member of a reduce group leaves", Leaver::ReduceGroup},
    };
    for (const auto& row : cases)
        for (const double side : {1.0, -1.0})
            for (const int through : {0, 2})
                test(row.name, [&] { compare(row.leaver, side, through); });
    return failures == 0 ? 0 : 1;
}
