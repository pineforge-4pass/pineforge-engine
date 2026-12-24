// SPDX-License-Identifier: Apache-2.0
// A fill asks only the orders that it concerns, however many others wait. The rows of a debug
// build count steps instead of seconds. The rows behind them say which closes a fill ends while
// the program moves, changes or replaces some of them at the same price.
//
// What an account adds up again from its oldest lot on isn't counted here: a sum from which a
// term is taken away can end in another last digit. Neither are the lots: a build with
// assertions proves at each fill which of them it takes, by asking them all.
#include "native_current_fixture.hpp"

#include <pineforge/order_action.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <utility>
#include <vector>

using namespace r4_test;
using order_action::TradeWork;

namespace {

NativeRunSpec settings() {
    auto s = spec("stops-in-one-bar");
    s.initial_capital = 1e9;
    s.close_execution = NativeCloseExecution::NextEligiblePoint;
    return s;
}

#ifndef NDEBUG
constexpr int few = 100, many = 400;

// An entry with a limit and a stop for its lot, in a group of their own.
void put_bracket(Host& h, int group) {
    auto limit = reduce(1, "limit"), stop = reduce(1, "stop");
    limit.trigger = no::Limit{500};
    stop.trigger = no::Stop{50};
    limit.owner = stop.owner = no::WaitForApplied{put(h, tx(1, "held"))};
    limit.group = stop.group = no::Member{static_cast<std::uint64_t>(group), 0, no::GroupEffect::Cancel};
    put(h, limit);
    put(h, stop);
}

struct Counting {
    explicit Counting(TradeWork& work) { TradeWork::active = &work; }
    ~Counting() { TradeWork::active = nullptr; }
};

// Every lot has its bracket, and one opening reaches all stops. The steps of that bar.
TradeWork stops_at_one_opening(int lots) {
    TradeWork work;
    std::optional<Counting> counting;
    Host host;
    host.calculation = [&](Host& h) {
        counting.reset();
        if (h.calculations == 1)
            for (int i = 0; i < lots; ++i) put_bracket(h, i + 1);
        if (h.calculations == 3) {
            CHECK(h.lots().size() == std::size_t(lots));
            counting.emplace(work);
        }
        if (h.calculations == 4) CHECK(h.lots().empty() && h.native_working_requests().empty());
    };
    run(host, settings(), {100, 100, 100, 40});
    completed(host);
    CHECK(host.notified.size() == std::size_t(2 * lots) && host.trade_count() == lots);
    return work;
}

// Ten entries with their brackets trade at one opening, beside so many orders that go on waiting.
TradeWork entries_beside(int waiting) {
    TradeWork work;
    std::optional<Counting> counting;
    Host host;
    host.calculation = [&](Host& h) {
        counting.reset();
        if (h.calculations == 1)
            for (int i = 0; i < waiting; ++i) {
                auto order = tx(1, "waits");
                order.trigger = no::Limit{10};
                put(h, order);
            }
        if (h.calculations == 2) {
            for (int i = 0; i < 10; ++i) put_bracket(h, i + 1);
            counting.emplace(work);
        }
        if (h.calculations == 3) {
            CHECK(h.lots().size() == 10);
            CHECK(h.native_working_requests().size() == std::size_t(waiting) + 20);
        }
    };
    run(host, settings(), {100, 100, 100});
    completed(host);
    return work;
}

// At most `times` as many steps of each kind, and `more`.
void check_steps(const TradeWork& one, const TradeWork& four, std::uint64_t times, std::uint64_t more) {
    const std::pair<const char*, std::uint64_t TradeWork::*> kinds[] = {
        {"orders gone over for a turn", &TradeWork::queue_rows},
        {"orders put on a tick", &TradeWork::indexed},
        {"orders gone over for a ticket", &TradeWork::queued},
        {"closes asked for their lots", &TradeWork::closes_sought},
        {"closes ended with their lots", &TradeWork::close_looks},
        {"members of groups", &TradeWork::member_rows},
        {"tickets looked up", &TradeWork::lookups},
        {"lots and calls gone over", &TradeWork::asked},
        {"lots put into the table of openings", &TradeWork::lot_rows},
        {"lots put in the order of names", &TradeWork::ranked},
        {"lots spent", &TradeWork::spent_rows},
        {"rows moved", &TradeWork::moved_rows},
        {"rows of the waiting book", &TradeWork::book_rows},
        {"the host's lots gone over", &TradeWork::listed},
        {"rounds and their rows", &TradeWork::round_rows},
        {"sides of a close", &TradeWork::close_prices},
    };
    std::printf("%s, steps with %d and with %d:\n", scenario, few, many);
    for (const auto& [name, kind] : kinds) {
        const std::uint64_t before = one.*kind, after = four.*kind;
        const bool right = after <= times * before + more;
        if (before || after)
            std::printf("  %s: %llu and %llu%s\n", name, static_cast<unsigned long long>(before),
                        static_cast<unsigned long long>(after), right ? "" : ", TOO MANY");
        CHECK(right);
    }
}
#endif

// What the notice of the third stop does with the limit of a lot whose turn is still to come.
enum class Meanwhile { Nothing, Moved, Changed, SentAnew, Lowered };

// Forty lots, each with a limit at 500 and a stop at 50 that share no group. The opening at 40
// reaches the stops one behind the other, and each takes its lot. "CancelReason::OwnerGone is for
// what no group has ended, also for an order that has units left when its lots are gone"
// (docs/pages/native-engine.md). So the limits end in this order too, each with the stop of its lot
// as the cause. The last lot has its stop at 20 and keeps both.
void a_close_ends_with_its_lot(Meanwhile meanwhile) {
    constexpr std::size_t lots = 40, later = 20;
    struct Closes {
        no::RequestHandle entry, limit, stop, rest;
    };
    std::vector<Closes> book(lots);
    // This lot has two units. Its stop sells one, and their group lowers the limit. A second stop
    // sells the other.
    const auto lowered = [&](std::size_t lot) { return meanwhile == Meanwhile::Lowered && lot == later; };
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1)
            for (std::size_t i = 0; i < lots; ++i) {
                auto& lot = book[i];
                lot.entry = put(h, tx(lowered(i) ? 2 : 1, "held"));
                auto limit = reduce(lowered(i) ? 2 : 1, "limit"), stop = reduce(1, "stop");
                limit.trigger = no::Limit{500};
                stop.trigger = no::Stop{i + 1 < lots ? 50. : 20.};
                limit.owner = stop.owner = no::WaitForApplied{lot.entry};
                if (lowered(i)) {
                    limit.group = no::Member{1, 1, no::GroupEffect::Reduce};
                    stop.group = no::Member{1, 2, no::GroupEffect::Reduce};
                }
                lot.limit = put(h, limit);
                lot.stop = put(h, stop);
                if (!lowered(i)) continue;
                stop.group = no::NoGroup{};
                lot.rest = put(h, stop);
            }
        if (h.calculations != 4) return;
        CHECK(h.lots().size() == 1);
        CHECK(h.native_working_requests().size() == 2);
        CHECK(h.native_working_request(book.back().limit) && h.native_working_request(book.back().stop));
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() != book[2].stop) return;
        auto& lot = book[later];
        auto other = reduce(.5, "another limit");
        other.trigger = no::Limit{400};
        other.owner = no::BindOpening{lot.entry, h.cycle()};
        other.group = no::Member{2, 0, no::GroupEffect::Cancel};
        if (meanwhile == Meanwhile::Moved) {
            CHECK(h.reprice(lot.limit, 400).status == no::ReplaceStatus::Replaced);
        } else if (meanwhile == Meanwhile::Changed) {
            const auto changed = h.replace(lot.limit, other);
            REQUIRE(changed.status == no::ReplaceStatus::Replaced && changed.successor);
            lot.limit = *changed.successor;
        } else if (meanwhile == Meanwhile::SentAnew) {
            CHECK(h.cancel(lot.limit).status == no::CancelStatus::Cancelled);
            lot.limit = put(h, other);
        }
    };
    auto rules = settings();
    // "A lowered one goes to the back of the queue" then (native_run_spec.hpp).
    rules.order_rules.group_ends_other_side = meanwhile == Meanwhile::Lowered;
    run(host, rules, {100, 100, 40, 40});
    completed(host);

    const auto fills = events<no::ExecutionAppliedEvent>(host);
    std::vector<no::CancelledEvent> ended;
    for (const auto& end : events<no::CancelledEvent>(host))
        if (end.reason == no::CancelReason::OwnerGone) ended.push_back(end);
    REQUIRE(fills.size() == 2 * lots - 1 + (meanwhile == Meanwhile::Lowered));
    REQUIRE(ended.size() == lots - 1);
    auto sale = fills.begin() + lots;
    for (std::size_t i = 0; i + 1 < lots; ++i, ++sale) {
        CHECK(sale->handle() == book[i].stop && sale->resolved_price == 40);
        if (lowered(i)) CHECK((++sale)->handle() == book[i].rest && sale->resolved_price == 40);
        CHECK(ended[i].handle() == book[i].limit);
        CHECK(ended[i].cause && ended[i].cause->ordinal == sale->ordinal);
    }
}

} // namespace

int main() {
#ifndef NDEBUG
    test("one opening reaches all stops", [] {
        // Four times as many. A search that halves the rows takes a few steps more for each.
        check_steps(stops_at_one_opening(few), stops_at_one_opening(many), 8, many);
    });
    test("ten entries with brackets beside a waiting book", [] {
        check_steps(entries_beside(few), entries_beside(many), 1, 20);
    });
#endif
    test("nothing happens to a later close", [] { a_close_ends_with_its_lot(Meanwhile::Nothing); });
    test("a later close is moved", [] { a_close_ends_with_its_lot(Meanwhile::Moved); });
    test("a later close is changed", [] { a_close_ends_with_its_lot(Meanwhile::Changed); });
    test("a later close is cancelled and sent anew", [] { a_close_ends_with_its_lot(Meanwhile::SentAnew); });
    test("a later close is lowered by its group", [] { a_close_ends_with_its_lot(Meanwhile::Lowered); });
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
