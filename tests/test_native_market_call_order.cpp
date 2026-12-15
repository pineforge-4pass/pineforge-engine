#include "native_current_fixture.hpp"
#include "../src/native_execution_consumer.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

using namespace r4_test;

namespace {

enum class First { Reduce, Entry };

// These callbacks delegate all opening decisions to the kernel.
struct KernelHost : Host {
    KernelHost() { declare_native_precommit_hook(false); }
};

struct Expected {
    std::size_t trades;
    std::optional<int> x3_open;
    std::size_t cap_rejections;
    const char* fills_at_open;
};

// The recorded runs count lots at the call. Fill priority is independent.
constexpr Expected full_book{2, std::nullopt, 1, "X1"};
constexpr Expected long_after_cut{3, 4, 0, "X3X1"};
constexpr Expected short_after_cut{3, 4, 0, "X1X3"};

// These calls share a price. The host supplies their side rank independently
// of the order in which it asks for room.
no::Request ranked(no::Request request, bool buy) {
    request.fill_priority = no::fill_point_priority(request.trigger, buy);
    return request;
}

void check_order(double units, First first, const Expected& expected) {
    Host host;
    no::RequestHandle older;
    host.calculation = [=, &older](Host& h) {
        switch (h.calculations - 1) {
        case 0: older = put(h, tx(units, "X1")); break;
        case 1: put(h, tx(units, "X2")); break;
        case 3: {
            REQUIRE(h.lots().size() == 2);
            auto cut = ranked(reduce(1, "X1"), units < 0);
            cut.owner = no::BindOpening{older, h.cycle()};
            const auto entry = ranked(tx(units, "X3"), units > 0);
            if (first == First::Reduce) {
                put(h, cut);
                put(h, entry);
            } else {
                expect_placement_refusal(h, entry);
                put(h, cut);
            }
            break;
        }
        case 4:
            REQUIRE(h.lots().size() == expected.trades - 1);
            CHECK(h.lots().front().entry_id == "X2");
            if (expected.x3_open) CHECK(h.lots().back().entry_id == "X3");
            break;
        case 6: put(h, flat()); break;
        }
    };
    auto setup = spec("entry-call-order");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.max_open_lots = 2;
    run(host, setup, {100, 100, 100, 100, 100, 100, 100, 100});
    if (!host.last_error().empty() || host.native_state().kind != NativeLifecycleKind::Completed
        || host.calculations != 8) {
        std::cerr << scenario << " NOT COMPARED: expected 8 calculations and a completed run"
                  << " without error, got " << host.calculations << ", state "
                  << static_cast<int>(host.native_state().kind) << " expected "
                  << static_cast<int>(NativeLifecycleKind::Completed) << ", error '"
                  << host.last_error() << "'\n";
        ++failures;
        return;
    }

    std::optional<int> x3_open;
    for (const auto& trade : host.rows()) {
        if (trade.entry_id == "X3") x3_open = trade.entry_bar_index;
    }
    std::size_t cap_rejections = 0;
    for (const auto& event : events<no::RejectedEvent>(host)) {
        if (event.reason == no::RequestRejectReason::PlacementAdmission) ++cap_rejections;
    }
    CHECK(events<no::MatchRejectedEvent>(host).empty());
    std::string fills_at_open;
    for (const auto& fill : events<no::ExecutionAppliedEvent>(host)) {
        if (fill.interval_index() == 4 && fill.cursor.point.path_phase == NativePathPhase::Open)
            fills_at_open += fill.request().label;
    }
    if (host.rows().size() != expected.trades || x3_open != expected.x3_open
        || cap_rejections != expected.cap_rejections || fills_at_open != expected.fills_at_open) {
        const auto bar = [](std::optional<int> i) { return i ? std::to_string(*i) : "absent"; };
        std::cerr << scenario << " FAIL: closed trades " << host.rows().size()
                  << " expected " << expected.trades << ", X3 open bar " << bar(x3_open)
                  << " expected " << bar(expected.x3_open) << ", PlacementAdmission rejections "
                  << cap_rejections << " expected " << expected.cap_rejections
                  << ", fills at open " << fills_at_open << " expected " << expected.fills_at_open << '\n';
        ++failures;
    }
}

no::Request cash_buy(double amount, no::SizeTime time = no::SizeTime::AtAcceptance) {
    no::Sized size{no::Side::Long, no::CashValue{amount}, time};
    if (time == no::SizeTime::AtAcceptance) size.price = no::SizePrice::Signal;
    return {size, "cash", ""};
}

no::Request resting_buy() {
    return {no::Transact{1}, "rest", "", no::Limit{90}};
}

// Cancel a waiting limit to restore the held book while keeping a market
// handle from this callback available for immediate execution.
no::RequestHandle working_across_cancel(Host& h, const no::Request& order) {
    const auto resting = put(h, resting_buy());
    const auto handle = put(h, order);
    REQUIRE(h.cancel(resting).status == no::CancelStatus::Cancelled);
    REQUIRE(h.native_working_request(handle));
    return handle;
}

template<class H>
void reached_in_reverse_order() {
    H host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, {no::Transact{1}, "far", "", no::Limit{80}});
        put(h, {no::Transact{1}, "near", "", no::Limit{90}});
    };
    auto setup = spec("resting-places");
    setup.max_open_lots = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 90, 80});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // Waiting limits take no place and are not checked again at the fill.
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].request().label == "near" && fills[0].resolved_price == 90);
    CHECK(fills[1].request().label == "far" && fills[1].resolved_price == 80);
}

void two_market_entries(bool cancel_first) {
    KernelHost host;
    host.calculation = [cancel_first](Host& h) {
        if (h.calculations != 1) return;
        const auto a = put(h, tx(1, "A"));
        if (cancel_first) {
            REQUIRE(h.cancel(a).status == no::CancelStatus::Cancelled);
            put(h, tx(1, "B"));
        } else {
            expect_placement_refusal(h, tx(1, "B"));
        }
        CHECK(h.lots().empty());
    };
    auto setup = spec("market-entries");
    setup.max_open_lots = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100});
    completed(host);
    REQUIRE(host.lots().size() == 1);
    CHECK(host.lots().front().entry_id == (cancel_first ? "B" : "A"));
    CHECK(events<no::ExecutionAppliedEvent>(host).size() == 1);
    CHECK(events<no::MatchRejectedEvent>(host).empty());
}

void two_pending_sales() {
    KernelHost host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) {
            put(h, tx(1, "first"));
            put(h, tx(1, "second"));
        }
        if (h.calculations != 2) return;
        REQUIRE(h.lots().size() == 2);
        put(h, ranked(reduce(2), false));
        put(h, ranked(tx(1, "X"), true));
        put(h, ranked(tx(1, "Y"), true));
    };
    auto setup = spec("two-places");
    setup.max_open_lots = 2;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // The close freed both places at the call. The buys fill first.
    REQUIRE(fills.size() == 5);
    CHECK(fills[2].request().label == "X" && fills[3].request().label == "Y");
    CHECK(fills[4].closed_units == 2 && host.physical_position().signed_units == 2);
    CHECK(events<no::RejectedEvent>(host).empty());
    CHECK(events<no::MatchRejectedEvent>(host).empty());
}

// Read the result inside the calculation, before any matching point.
template<class Calls>
void at_close(Calls calls, std::uint64_t limit = 1, std::uint32_t slip = 0,
              const NativeFxCurve& curve = {}) {
    KernelHost host;
    auto setup = spec("projected-lots");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.max_open_lots = limit;
    setup.quantity_grid = 1;
    setup.price_tick = 1;
    setup.slippage_ticks = slip;
    host.calculation = calls;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    if (!curve.effective_from_ms.empty())
        REQUIRE(host.configure_native_fx_curve(curve).status == NativeSetupStatus::Applied);
    const Bar bar{100, 100, 100, 100, 1, T};
    host.run(&bar, 1);
    completed(host);
    REQUIRE(host.calculations == 1);
}

void replaced_cash_buy() {
    at_close([](Host& h) {
        const auto first = put(h, cash_buy(100));
        const auto changed = h.replace(first, cash_buy(200));
        REQUIRE(changed.successor && *changed.successor != first);
        CHECK(!h.native_working_request(first));
        // The first unit and the increase take separate places at the call.
        expect_placement_refusal(h, tx(1, "B"));
        CHECK(apply(h, *changed.successor).opened_units == 2);
    }, 2);
}

void market_correction_at_capacity() {
    at_close([](Host& h) {
        auto first = tx(1, "A");
        first.group = no::Member{7, 1, no::GroupEffect::Cancel};
        const auto handle = put(h, first);
        auto other = cash_buy(100);
        other.label = first.label;
        other.group = first.group;
        // Changing how the same entry is sized is a correction.
        const auto cash = h.replace(handle, other);
        REQUIRE(cash.successor && !cash.reason);
        auto next = first;
        next.group = no::Member{8, 1, no::GroupEffect::Cancel};
        CHECK(h.replace(*cash.successor, next).reason == no::RequestRejectReason::PlacementAdmission);
        // A different effect does not change the group's name.
        next.group = no::Member{7, 1, no::GroupEffect::Reduce};
        const auto changed = h.replace(*cash.successor, next);
        REQUIRE(changed.successor);
        CHECK(apply(h, *changed.successor).opened_units == 1);
    });
}

void corrected_close_keeps_its_first_play() {
    at_close([](Host& h) {
        const auto a = put(h, tx(1, "A"));
        apply(h, a);
        const auto b = put(h, tx(2, "B"));
        apply(h, b);
        auto cut = reduce(1);
        cut.owner = no::BindOpening{a, h.cycle()};
        const auto first = put(h, cut);
        cut.owner = no::BindOpening{b, h.cycle()};
        const auto changed = h.replace(first, cut);
        REQUIRE(changed.successor && *changed.successor != first);
        CHECK(!h.native_working_request(first));
        // The first close took A. The equal correction plays no further units.
        CHECK(h.native_working_request(put(h, tx(1, "C"))));
        CHECK(h.lots().size() == 2);
    }, 2);
}

void third_entry_while_flat() {
    KernelHost host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, tx(1, "A"));
        put(h, tx(1, "B"));
        REQUIRE(h.lots().empty());
        expect_placement_refusal(h, tx(1, "C"));
    };
    auto setup = spec("third-entry");
    setup.max_open_lots = 2;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100});
    completed(host);
    REQUIRE(host.lots().size() == 2);
    CHECK(host.lots()[0].entry_id == "A" && host.lots()[1].entry_id == "B");
    CHECK(events<no::ExecutionAppliedEvent>(host).size() == 2);
    CHECK(events<no::MatchRejectedEvent>(host).empty());
}

void change_to_limit() {
    at_close([](Host& h) {
        const auto first = put(h, tx(1));
        auto next = tx(1);
        next.trigger = no::Limit{90};
        const auto replacement = h.replace(first, next);
        // A limit is a new order, not a correction of the market order.
        CHECK(replacement.reason == no::RequestRejectReason::PlacementAdmission);
        CHECK(!replacement.successor && h.native_working_request(first));
    });
}

void replace_at_limit() {
    at_close([](Host& h) {
        const auto first = put(h, resting_buy());
        const auto buy = put(h, tx(1));
        const auto replacement = h.replace(first, cash_buy(100, no::SizeTime::AtAcceptance));
        CHECK(replacement.reason == no::RequestRejectReason::PlacementAdmission);
        REQUIRE(!replacement.successor);
        CHECK(h.native_working_requests().size() == 2 && h.native_working_request(buy)
              && h.native_working_request(first));
    });
}

void cancel_resets_book() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        const auto resting = put(h, resting_buy());
        put(h, tx(1, "A"));
        REQUIRE(h.cancel(resting).status == no::CancelStatus::Cancelled);
        const auto next = put(h, tx(1, "B"));
        // A successful cancel restores the book even with A still working.
        CHECK(h.native_working_request(next));
    };
    auto setup = spec("cancel-and-fill");
    setup.max_open_lots = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // Both calls were admitted. Neither is checked again at the fill.
    CHECK(fills.size() == 2 && fills[0].request().label == "A" && fills[1].request().label == "B");
}

void replacement_changes_the_book() {
    at_close([](Host& h) {
        const auto first = h.submit(tx(1));
        REQUIRE(first.handle);
        const auto next = h.replace(*first.handle, tx(2));
        // Increasing the buy plays the extra unit after the first one.
        REQUIRE(next.successor && h.native_working_request(*next.successor));
        expect_placement_refusal(h, tx(1, "B"));
    }, 2);
    at_close([](Host& h) {
        const auto first = h.submit(tx(1, "cash"));
        REQUIRE(first.handle);
        const auto next = h.replace(*first.handle, cash_buy(200, no::SizeTime::AtAcceptance));
        // A correction can change the size of its own market order at the cap.
        CHECK(next.successor && h.native_working_request(*next.successor));
    });
}

void sizing_at_call() {
    // The host supplies no amount to project at the call.
    at_close([](Host& h) {
        put(h, tx(1, "A"));
        const auto b = put(h, {no::HostSized{no::HostSizedKind::Open, no::Side::Long}, "B", ""});
        put(h, reduce(1));
        const auto next = put(h, tx(1, "C"));
        CHECK(h.native_working_request(next));
        CHECK(h.native_working_request(put(h, tx(1, "D"))));
        const auto result = h.execute_current(command(b));
        const auto* rejected = std::get_if<no::MatchRejectedEvent>(&result);
        CHECK(rejected && rejected->reason == no::MatchRejectReason::TermsUnresolved);
    }, 2);
    at_close([](Host& h) {
        const auto cash = put(h, cash_buy(50));
        // The cash amount cannot buy one step.
        CHECK(h.native_working_request(cash));
        const auto next = put(h, tx(1));
        CHECK(h.native_working_request(next));
    });
    at_close([](Host& h) {
        put(h, cash_buy(200));
        put(h, tx(-1));
        const auto next = put(h, tx(1));
        // One unit bought and sold leaves the projection flat.
        CHECK(h.native_working_request(next));
    }, 1, 1);
    at_close([](Host& h) {
        put(h, cash_buy(200));
        put(h, tx(-1));
        // The rate at the call buys two units. The sale leaves one.
        expect_placement_refusal(h, tx(1));
    }, 1, 0, NativeFxCurve{{T, T + 30000}, {1, 2}});
}

void unresolved_size_leaves_room() {
    at_close([](Host& h) {
        const auto cash = put(h, cash_buy(50));
        const auto a = put(h, tx(1, "A"));
        CHECK(h.native_working_request(cash));
        expect_placement_refusal(h, tx(1, "B"));
        CHECK(h.native_working_request(a));
    });
}

void input_calls_see_projected_lots() {
    struct InputHost final : KernelHost {
        bool called = false;
        void on_native_input(const Bar&, const NativeInputContext&) override {
            if (called) return;
            called = true;
            const auto a = put(*this, tx(1, "A"));
            expect_placement_refusal(*this, tx(1, "B"));
            CHECK(!current_execution_point());
            CHECK(native_working_request(a));
        }
    } host;
    auto setup = spec("input-call-book");
    setup.max_open_lots = 1;
    run(host, setup, {100, 100, 100});
    completed(host);
    REQUIRE(host.called);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills.front().request().label == "A");
}

void host_quantity_takes_its_place() {
    struct SizedHost final : KernelHost {
        no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
            if (std::holds_alternative<no::HostSized>(facts.definition->request.intent))
                return {facts.default_resolved_price, 1.0, no::OpeningShape::Transact};
            return Host::resolve_execution_terms(facts);
        }
    } host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, {no::HostSized{no::HostSizedKind::Open, no::Side::Long}, "A", ""});
        const auto b = put(h, tx(1, "B"));
        CHECK(h.native_working_request(b));
    };
    auto setup = spec("host-call-book");
    setup.max_open_lots = 1;
    run(host, setup, {100, 100});
    completed(host);
    CHECK(host.physical_position().lot_count == 2);
}

void replace_turn_with_sale() {
    at_close([](Host& h) {
        apply(h, put(h, tx(1)));
        const auto a = h.submit({no::ReverseTo{-1}, "A", ""});
        REQUIRE(a.handle);
        const auto changed = h.replace(*a.handle, tx(-1, "A"));
        REQUIRE(changed.successor);
        const auto b = put(h, tx(-1, "B"));
        CHECK(h.native_working_request(b));
    }, 2);
}

void replace_turn_with_larger_turn() {
    at_close([](Host& h) {
        apply(h, put(h, tx(1)));
        const auto first = h.submit({no::ReverseTo{-1}, "A", ""});
        REQUIRE(first.handle);
        const auto next = h.replace(*first.handle, {no::ReverseTo{-3}, "A", ""});
        REQUIRE(next.successor);
        // The correction plays the change in magnitude as a buy.
        CHECK(h.native_working_request(put(h, tx(-1, "B"))));
    });
}

void pending_replacement_keeps_both_lots() {
    at_close([](Host& h) {
        apply(h, put(h, tx(-1, "A")));
        const auto younger = put(h, tx(-3, "B"));
        apply(h, younger);
        auto cut = reduce(1);
        cut.owner = no::BindOpening{younger, h.cycle()};
        const auto first = h.submit(cut);
        REQUIRE(first.handle);
        cut.intent = reduce(2).intent;
        const auto next = h.replace(*first.handle, cut);
        REQUIRE(next.successor);
        // The younger lot is only partly covered.
        expect_placement_refusal(h, tx(-1, "C"));
    }, 2);
}

void replacement_closes_after_add() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        const auto original = put(h, tx(2, "A"));
        apply(h, original);
        auto cut = ranked(reduce(1), false);
        cut.owner = no::BindOpening{original, h.cycle()};
        const auto first = h.submit(cut);
        REQUIRE(first.handle);
        cut.intent = reduce(2).intent;
        const auto next = h.replace(*first.handle, cut);
        REQUIRE(next.successor);
        // The earlier close does not prevent an add.
        CHECK(h.native_working_request(put(h, ranked(tx(1, "B"), true))));
    };
    auto setup = spec("clipped-close");
    setup.max_open_lots = 2;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // The bound reduction cannot take the later add.
    CHECK(fills.size() == 3 && fills[1].request().label == "B" && fills[2].closed_units == 2);
}

void replacement_closes_new_owner() {
    at_close([](Host& h) {
        const auto older = put(h, tx(-1, "A"));
        apply(h, older);
        const auto younger = put(h, tx(-3, "B"));
        apply(h, younger);
        auto cut = reduce(1);
        cut.owner = no::BindOpening{younger, h.cycle()};
        const auto first = h.submit(cut);
        REQUIRE(first.handle);
        cut.owner = no::BindOpening{older, h.cycle()};
        cut.intent = reduce(2).intent;
        const auto next = h.replace(*first.handle, cut);
        REQUIRE(next.successor);
        const auto fill = apply(h, *next.successor);
        // The new owner limits the close.
        REQUIRE(fill.closed_units == 1 && h.lots().size() == 1);
        CHECK(h.lots()[0].entry_incarnation == younger.incarnation && h.lots()[0].qty == 3);
    }, 2);
}

void replacement_measures_open_scope() {
    at_close([](Host& h) {
        apply(h, put(h, tx(1, "A")));
        const auto younger = put(h, tx(2, "B"));
        apply(h, younger);
        auto cut = reduce(1);
        cut.owner = no::BindOpening{younger, h.cycle()};
        const auto first = h.submit(cut);
        REQUIRE(first.handle);
        cut.intent = reduce(2).intent;
        const auto next = h.replace(*first.handle, cut);
        REQUIRE(next.successor);
        const auto fill = apply(h, *next.successor);
        // The replacement takes the younger lot only.
        CHECK(fill.closed_units == 2 && h.lots().size() == 1 && h.lots()[0].qty == 1);
    }, 2);
}

void replacement_is_capped_by_the_filled_lot() {
    at_close([](Host& h) {
        apply(h, put(h, tx(1)));
        const auto first = h.submit(reduce(1));
        REQUIRE(first.handle);
        const auto result = h.replace(*first.handle, reduce(2));
        CHECK(result.event_ordinal > first.event_ordinal);
        REQUIRE(result.successor && h.native_working_request(*result.successor));
        // Only the units in the bound scope can close.
        CHECK(apply(h, *result.successor).closed_units == 1);
    });
}

void replacement_sees_both_lots() {
    at_close([](Host& h) {
        apply(h, put(h, tx(1)));
        apply(h, put(h, tx(3)));
        const auto cut = h.submit(reduce(1));
        REQUIRE(cut.handle);
        const auto next = h.replace(*cut.handle, reduce(2));
        // Replacing the close records a new event before any lot trades.
        CHECK(next.event_ordinal > cut.event_ordinal);
        REQUIRE(next.successor && h.native_working_request(*next.successor));
        CHECK(apply(h, *next.successor).closed_units == 2);
    }, 2);
}

void replacement_counts_the_new_share() {
    at_close([](Host& h) {
        const auto a = put(h, tx(2));
        apply(h, a);
        const auto b = put(h, tx(4));
        apply(h, b);
        auto cut = reduce(1);
        cut.owner = no::BindOpening{b, h.cycle()};
        const auto first = h.submit(cut);
        REQUIRE(first.handle);
        cut.owner = no::BindOpening{a, h.cycle()};
        cut.intent = no::Reduce{no::ScopeFraction{0.5, no::ScopeClaim::Gross,
                                                 no::ScopeBasis::AtAcceptance}};
        const auto next = h.replace(*first.handle, cut);
        REQUIRE(next.successor);
        // Half the new owner's two units is one unit.
        CHECK(apply(h, *next.successor).closed_units == 1);
        REQUIRE(h.lots().size() == 2);
        CHECK(h.lots()[0].qty == 1 && h.lots()[1].qty == 4);
    }, 2);
}

void validate_close_replacement() {
    at_close([](Host& h) {
        const auto lot = put(h, tx(4));
        apply(h, lot);
        auto cut = reduce(1);
        cut.owner = no::BindOpening{lot, h.cycle()};
        const auto first = h.submit(cut);
        REQUIRE(first.handle);
        cut.owner = no::BindOpening{lot, h.cycle() + 1};
        // Refusal leaves the original order working.
        const auto stale = h.replace(*first.handle, cut);
        CHECK(stale.reason == no::RequestRejectReason::InvalidOwner);
        cut.owner = no::BindOpening{lot, h.cycle()};
        cut.intent = no::Reduce{no::ScopeFraction{0, no::ScopeClaim::Gross,
                                                 no::ScopeBasis::AtAcceptance}};
        const auto invalid = h.replace(*first.handle, cut);
        CHECK(invalid.reason == no::RequestRejectReason::InvalidQuantityBasis);
        REQUIRE(h.native_working_request(*first.handle));
        CHECK(apply(h, *first.handle).closed_units == 1);
    });
}

void share_after_sibling() {
    at_close([](Host& h) {
        apply(h, put(h, tx(6)));
        auto sibling = reduce(2);
        sibling.trigger = no::Limit{120};
        put(h, sibling);
        const auto first = h.submit(reduce(1));
        REQUIRE(first.handle);
        auto cut = reduce(1);
        cut.intent = no::Reduce{no::ScopeFraction{0.5, no::ScopeClaim::NetOfSiblings,
                                                 no::ScopeBasis::AtAcceptance}};
        const auto next = h.replace(*first.handle, cut);
        REQUIRE(next.successor);
        // The sibling claims two units before the share is measured.
        CHECK(apply(h, *next.successor).closed_units == 2);
    });
}

void fractional_claim_below_step() {
    at_close([](Host& h) {
        apply(h, put(h, tx(3)));
        auto cut = reduce(1);
        cut.intent = no::Reduce{no::ScopeFraction{0.01, no::ScopeClaim::Gross,
                                                 no::ScopeBasis::AtAcceptance}};
        // The grid floors 3 * 0.01 to zero at either clock.
        const auto first = put(h, cut);
        const auto amended = h.replace(first, cut);
        REQUIRE(amended.successor);
        const auto result = h.execute_current(command(*amended.successor));
        const auto* declined = std::get_if<no::MatchRejectedEvent>(&result);
        CHECK(declined && declined->reason == no::MatchRejectReason::TermsUnresolved);
        auto sibling = cut;
        sibling.trigger = no::Limit{120};
        put(h, sibling);
        // A claim below one step leaves all three units available.
        cut.intent = no::Reduce{no::ScopeFraction{1, no::ScopeClaim::NetOfSiblings,
                                                 no::ScopeBasis::AtMatch}};
        CHECK(apply(h, put(h, cut)).closed_units == 3);
        CHECK(h.physical_position().signed_units == 0);
    });
}

void replaced_close_does_not_spill() {
    at_close([](Host& h) {
        const auto a = put(h, tx(3));
        apply(h, a);
        const auto b = put(h, tx(1));
        apply(h, b);
        auto cut = reduce(1);
        cut.owner = no::BindOpening{b, h.cycle()};
        const auto first = h.submit(cut);
        REQUIRE(first.handle);
        cut.owner = no::BindOpening{a, h.cycle()};
        cut.intent = reduce(2).intent;
        const auto next = h.replace(*first.handle, cut);
        REQUIRE(next.successor);
        // Only the replacement's owner pays the close.
        CHECK(apply(h, *next.successor).closed_units == 2);
        REQUIRE(h.lots().size() == 2);
        CHECK(h.lots()[0].entry_incarnation == a.incarnation && h.lots()[0].qty == 1);
        CHECK(h.lots()[1].entry_incarnation == b.incarnation && h.lots()[1].qty == 1);
    }, 2);
}

void equal_replacement_ranks_last() {
    KernelHost host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        auto a = ranked(tx(1, "A"), true);
        const auto first = h.submit(a);
        REQUIRE(first.handle);
        auto b = ranked(tx(1, "B"), true);
        put(h, b);
        a.comment = "amended";
        const auto next = h.replace(*first.handle, a);
        REQUIRE(next.successor);
        CHECK(*next.successor != *first.handle);
    };
    auto setup = spec("equal-replacement");
    setup.max_open_lots = 2;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // The successor takes its own place in the fill queue.
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].request().label == "B");
    CHECK(fills[1].request().label == "A" && fills[1].request().comment == "amended");
}

void different_close_operations() {
    at_close([](Host& h) {
        apply(h, put(h, tx(2)));
        const auto cut = put(h, reduce(1));
        const auto changed = h.replace(cut, flat());
        REQUIRE(changed.successor);
        CHECK(h.native_working_request(put(h, tx(1))));
    });
}

void replacement_asks_again() {
    at_close([](Host& h) {
        const auto a = working_across_cancel(h, tx(1, "A"));
        apply(h, put(h, tx(1, "B")));
        REQUIRE(h.native_working_request(a));
        const auto replacement = h.replace(a, tx(1, "A"));
        // B filled the only place. A no longer owns a projected lot.
        REQUIRE(replacement.status == no::ReplaceStatus::ReplaceRejected && !replacement.successor);
        CHECK(replacement.reason == no::RequestRejectReason::PlacementAdmission);
        REQUIRE(h.native_working_request(a));
        const auto rejected = events<no::ReplaceRejectedEvent>(h);
        REQUIRE(rejected.size() == 1);
        CHECK(rejected.front().target() == a && rejected.front().ordinal == replacement.event_ordinal);
        CHECK(rejected.front().reason == no::RequestRejectReason::PlacementAdmission);
        CHECK(apply(h, a).opened_units == 1);
    });
}

struct BucketHost final : KernelHost {
    std::optional<bool> next;
    void on_native_timeframe_bar(const Bar&, const NativeTimeframeBarContext&) override {
        if (next) return;
        put(*this, cash_buy(150));
        next = native_working_request(put(*this, tx(1))).has_value();
    }
};

bool bucket_admission(double second, const NativeFxCurve& curve) {
    BucketHost host;
    auto setup = spec("bucket-admission");
    setup.script_tf = "5";
    setup.max_open_lots = 1;
    setup.quantity_grid = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    NativeTimeframeSubscription subscription;
    subscription.tf = "2";
    setup.subscriptions.push_back(subscription);
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    REQUIRE(host.configure_native_fx_curve(curve).status == NativeSetupStatus::Applied);
    const Bar bars[] = {{100, 100, 100, 100, 1, T},
                        {second, second, second, second, 1, T + 60000}};
    host.run(bars, 2, "1", "5", false, 4, MagnifierDistribution::ENDPOINTS);
    REQUIRE(host.last_error().empty() && host.native_state().kind == NativeLifecycleKind::Completed);
    REQUIRE(host.next);
    return *host.next;
}

void bucket_quote() {
    // The subscription supplies no price for the cash order.
    CHECK(bucket_admission(200, {}));
}

void bucket_opening_rate() {
    // The rate alone cannot size the cash order.
    CHECK(bucket_admission(100, NativeFxCurve{{T, T + 30000}, {1, 2}}));
}

struct TermsBook final : KernelHost {
    std::function<no::ExecutionTerms(const NativeExecutionTermsFacts&)> answer;
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent))
            return answer(facts);
        return Host::resolve_execution_terms(facts);
    }
};

void one_close(TermsBook& host, NativeRunSpec setup) {
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100});
    completed(host);
    REQUIRE(host.calculations == 1);
}

no::Request host_buy() {
    return {no::HostSized{no::HostSizedKind::Open, no::Side::Long}, "add", ""};
}

void equal_host_correction() {
    TermsBook host;
    host.answer = [](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{facts.default_resolved_price, 1};
    };
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        auto entry = host_buy();
        entry.group = no::Member{7, 1, no::GroupEffect::Cancel};
        const auto first = put(h, entry);
        const auto changed = h.replace(first, entry);
        REQUIRE(changed.successor && *changed.successor != first);
        const auto b = put(h, tx(1, "B"));
        CHECK(h.native_working_request(*changed.successor) && h.native_working_request(b));
    };
    auto setup = spec("equal-host-correction");
    setup.max_open_lots = 2;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100});
    completed(host);
    REQUIRE(host.lots().size() == 2);
    CHECK(host.lots()[0].entry_id == "add" && host.lots()[1].entry_id == "B");
    CHECK(host.lots()[0].qty == 1 && host.lots()[1].qty == 1);
}

void same_side_scope() {
    TermsBook host;
    host.answer = [](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{facts.default_resolved_price, facts.scope_exposure_units};
    };
    host.calculation = [](Host& h) {
        apply(h, put(h, tx(1)));
        const auto sized = put(h, host_buy());
        CHECK(h.native_working_request(put(h, tx(1))));
        const auto actual = apply(h, sized);
        CHECK(actual.opened_units == 1 && h.physical_position().lot_count == 2);
    };
    auto setup = spec("same-side-scope");
    setup.max_open_lots = 2;
    one_close(host, setup);
}

void settled_fills_use_the_run_trigger() {
    struct SettlingHost final : Host {
        int fill_calculations = 0;

        void on_native_recalculate(const Bar& bar, const NativeDecisionContext& context,
                                   NativeCalculationReason reason,
                                   const no::ExecutionAppliedEvent* cause) override {
            if (reason == NativeCalculationReason::BarClose) {
                on_native_bar(bar, context);
                return;
            }
            CHECK(reason == NativeCalculationReason::OrderFill);
            CHECK(cause && !notified.empty() && cause->ordinal == notified.back());
            const int index = fill_calculations++;
            CHECK(context.coordinate.interval_index == index);
            CHECK(bar.timestamp == T + index * 60'000);
            CHECK(context.coordinate.effective_time_ms == T + (index + 1) * 60'000);
            CHECK(physical_position().signed_units == index + 1);
        }
    };

    for (const auto trigger : {NativeCalculationTrigger::BarCloseAndFills,
                               NativeCalculationTrigger::BarClose}) {
        SettlingHost host;
        const bool on_fills = trigger == NativeCalculationTrigger::BarCloseAndFills;
        host.calculation = [&](Host& h) {
            auto& consumer = NativeExecutionConsumer::bound(h);
            auto definition = std::make_shared<no::RequestDefinition>();
            const auto id = static_cast<std::uint64_t>(h.calculations);
            definition->handle = {consumer.request_core().identity(), id};
            definition->request = tx(1, "literal");
            no::ExecutionAppliedEvent event;
            event.definition = definition;
            event.cursor.point = h.current_execution_point()->decision.coordinate;
            event.cycle_before = h.cycle();
            h.seed(1, 100, id);
            event.cycle_after = h.cycle();
            event.opened_lot_incarnation = id;
            event.raw_price = event.resolved_price = 100;
            event.opened_units = event.filled_working = 1;
            consumer.publish_settled_execution(h, event, 1);
            // When enabled, the fill calculation precedes the return to the host.
            CHECK(host.fill_calculations == (on_fills ? h.calculations : 0));
        };
        auto setup = spec("settled-fills");
        setup.calculation = trigger;
        setup.max_open_lots = 2;
        run(host, setup, {100, 100});
        if (!host.last_error().empty() || host.native_state().kind != NativeLifecycleKind::Completed
            || host.calculations != 2 || host.notified.size() != 2) {
            std::cerr << scenario << " NOT COMPARED: expected a completed run without error, "
                      << "2 closes and 2 notifications; got state "
                      << static_cast<int>(host.native_state().kind) << ", error '" << host.last_error()
                      << "', " << host.calculations << " closes and " << host.notified.size()
                      << " notifications\n";
            ++failures;
            return;
        }
        CHECK(host.fill_calculations == (on_fills ? 2 : 0));
    }
}

void nested_flatten() {
    Host host;
    host.notification = [](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.request().label == "published") apply(h, put(h, flat()));
    };
    host.calculation = [](Host& h) {
        put(h, cash_buy(50));
        auto& consumer = NativeExecutionConsumer::bound(h);
        auto definition = std::make_shared<no::RequestDefinition>();
        definition->handle = {consumer.request_core().identity(), 100};
        definition->request = tx(1, "published");
        h.seed(1, 100, definition->handle.incarnation);
        no::ExecutionAppliedEvent event;
        event.definition = definition;
        event.cursor.point = h.current_execution_point()->decision.coordinate;
        event.opened_lot_incarnation = definition->handle.incarnation;
        event.cycle_after = h.cycle();
        event.raw_price = event.resolved_price = 100;
        event.opened_units = event.filled_working = 1;
        consumer.publish_settled_execution(h, event, 1);
        // The callback flattened the published lot.
        REQUIRE(h.physical_position().lot_count == 0);
        CHECK(h.native_working_request(put(h, tx(1))));
    };
    auto setup = spec("nested-flatten");
    setup.quantity_grid = 1;
    setup.max_open_lots = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100});
    REQUIRE(host.last_error().empty() && host.native_state().kind == NativeLifecycleKind::Completed);
    REQUIRE(host.calculations == 1);
}

void cohort_owns_younger_lot() {
    TermsBook host;
    host.answer = [](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{facts.default_resolved_price, 1};
    };
    host.calculation = [](Host& h) {
        apply(h, put(h, tx(2)));
        const auto younger = put(h, tx(1));
        const auto cohort = h.cohort_open();
        h.cohort_add(cohort, younger);
        apply(h, younger);
        no::Request cut{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "cut", ""};
        cut.owner = no::BindCohort{cohort};
        put(h, cut);
        // The host has not supplied a close quantity yet.
        expect_placement_refusal(h, tx(1));
    };
    auto setup = spec("younger-lot");
    setup.max_open_lots = 2;
    one_close(host, setup);
}

void queued_terms() {
    TermsBook host;
    host.answer = [](const NativeExecutionTermsFacts& facts) {
        no::ExecutionTerms terms;
        terms.resolved_price = facts.default_resolved_price;
        if (facts.driver_class == no::DriverEligibilityClass::ConfirmedOpen
            && facts.cursor.point.path_phase == NativePathPhase::Open) terms.units = 1;
        return terms;
    };
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, host_buy());
        put(h, tx(1, "B"));
    };
    auto setup = spec("queued-terms");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.max_open_lots = 1;
    run(host, setup, {100, 100});
    completed(host);
    CHECK(host.physical_position().lot_count == 2);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills.front().request().label == "add" && fills.back().request().label == "B");
    CHECK(fills.back().cursor.point.path_phase == NativePathPhase::Open);
    const auto rejected = events<no::MatchRejectedEvent>(host);
    CHECK(rejected.empty());
}

void a_cheaper_open_cannot_revive_dust() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, cash_buy(50, no::SizeTime::AtMatch));
        put(h, tx(1, "B"));
    };
    auto setup = spec("deferred-cash");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.quantity_grid = 1;
    setup.max_open_lots = 1;
    run(host, setup, {100, 50});
    completed(host);
    // Below one step at the call, the cash order cannot gain a unit later.
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills.front().request().label == "B" && fills.front().opened_units == 1);
    const auto rejected = events<no::MatchRejectedEvent>(host);
    REQUIRE(rejected.size() == 1);
    CHECK(rejected.front().request().label == "cash");
    CHECK(rejected.front().reason == no::MatchRejectReason::TermsUnresolved);
}

void only_fill(const Host& host, const char* label, double price) {
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    CHECK(fills.size() == 1 && fills[0].request().label == label
          && fills[0].opened_units == 1 && fills[0].resolved_price == price);
}

NativeRunSpec one_slot() {
    auto setup = spec("one-slot");
    setup.max_open_lots = 1;
    setup.quantity_grid = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    return setup;
}

void lot_limit_at_placement() {
    // A new entry needs a free place. A market correction owns its place.
    struct Row {
        std::uint64_t limit;
        no::SubmitStatus submit;
        no::ReplaceStatus replace;
        std::vector<std::string> fills;
    };
    const Row rows[] = {
        {1, no::SubmitStatus::Rejected, no::ReplaceStatus::Replaced,
         {"successor"}},
        {2, no::SubmitStatus::Rejected, no::ReplaceStatus::Replaced,
         {"peer", "successor"}},
        {3, no::SubmitStatus::Accepted, no::ReplaceStatus::Replaced,
         {"peer", "submitted", "successor"}},
    };
    for (auto request : {tx(1), cash_buy(100), host_buy()}) {
        // A fill starts a new projection. Neither a fresh order nor a
        // replacement of an earlier order owns a place in the full book.
        TermsBook seeded;
        no::RequestHandle original, child;
        seeded.calculation = [&](Host& h) {
            if (h.calculations != 1) return;
            original = working_across_cancel(h, tx(1, "original"));
            working_across_cancel(h, tx(1, "peer"));
            auto exit = reduce(1);
            exit.owner = no::WaitForApplied{original};
            exit.trigger = no::Limit{120};
            child = put(h, exit);
            const auto seed = apply(h, put(h, tx(1, "seed")));
            REQUIRE(h.physical_position().lot_count == 1);
            request.label = "submitted";
            const auto placed = h.submit(request);
            request.label = "successor";
            const auto changed = h.replace(original, request);
            constexpr auto reason = no::RequestRejectReason::PlacementAdmission;
            CHECK(placed.status == no::SubmitStatus::Rejected && !placed.handle && placed.reason == reason);
            CHECK(changed.status == no::ReplaceStatus::ReplaceRejected && !changed.successor
                  && changed.reason == reason);
            const auto history = h.native_events(seed.ordinal);
            REQUIRE(history.size() == 2 && history[0].command && history[1].command);
            CHECK(history[0].ordinal == placed.event_ordinal && history[1].ordinal == changed.event_ordinal);
            const auto* first = std::get_if<no::RejectedEvent>(&*history[0].command);
            const auto* second = std::get_if<no::ReplaceRejectedEvent>(&*history[1].command);
            CHECK(first && first->reason == reason && first->request.label == "submitted");
            CHECK(second && second->reason == reason && second->target() == original
                  && second->attempted.label == "successor");
            CHECK(h.native_working_request(original) && h.native_working_request(child));
        };
        run(seeded, one_slot(), {100, 100});
        completed(seeded);
        const auto fills = events<no::ExecutionAppliedEvent>(seeded);
        REQUIRE(fills.size() == 3);
        CHECK(fills[0].request().label == "seed" && fills[0].opened_units == 1);
        CHECK(fills[1].handle() == original && fills[1].request().label == "original"
              && fills[1].opened_units == 1);
        CHECK(fills[2].request().label == "peer" && fills[2].opened_units == 1);
        CHECK(accounts(seeded) == 3 && events<no::MatchRejectedEvent>(seeded).empty());
        const auto armed = events<no::ArmedEvent>(seeded);
        CHECK(armed.size() == 1 && armed.front().definition->handle == child);

        for (const auto& row : rows) {
            TermsBook host;
            host.answer = [](const NativeExecutionTermsFacts& facts) {
                return no::ExecutionTerms{facts.default_resolved_price, 1.0, no::OpeningShape::Transact};
            };
            no::RequestHandle original, child;
            host.calculation = [&](Host& h) {
                if (h.calculations != 1) return;
                request.label = "original";
                original = put(h, request);
                if (row.limit == 1) expect_placement_refusal(h, tx(1, "peer"));
                else put(h, tx(1, "peer"));
                auto exit = reduce(1);
                exit.owner = no::WaitForApplied{original};
                exit.trigger = no::Limit{120};
                child = put(h, exit);
                REQUIRE(h.physical_position().lot_count == 0);
                const auto before = events<no::AcceptedEvent>(h).back().ordinal;

                request.label = "submitted";
                const auto placed = h.submit(request);
                request.label = "successor";
                const auto changed = h.replace(original, request);
                CHECK(placed.status == row.submit && changed.status == row.replace);
                // Compare every event of both calls before the next driver point.
                const auto history = h.native_events(before);
                REQUIRE(history.size() == 3);
                REQUIRE(history[0].command && history[1].command);
                CHECK(history[0].ordinal == placed.event_ordinal);
                CHECK(history[1].ordinal == changed.event_ordinal);
                if (row.submit == no::SubmitStatus::Rejected) {
                    constexpr auto reason = no::RequestRejectReason::PlacementAdmission;
                    CHECK(!placed.handle && placed.reason == reason);
                    const auto* first = std::get_if<no::RejectedEvent>(&*history[0].command);
                    CHECK(first && first->reason == reason && first->request.label == "submitted");
                } else {
                    REQUIRE(placed.handle && !placed.reason);
                    const auto* first = std::get_if<no::AcceptedEvent>(&*history[0].command);
                    CHECK(first && first->handle() == *placed.handle && first->request().label == "submitted");
                }
                REQUIRE(changed.successor && !changed.reason);
                const auto* second = std::get_if<no::ReplacedEvent>(&*history[1].command);
                CHECK(second && second->predecessor() == original && second->successor() == *changed.successor
                      && second->successor_request().label == "successor");
                REQUIRE(history[2].command);
                const auto* ended = std::get_if<no::CancelledEvent>(&*history[2].command);
                CHECK(ended && ended->handle() == child && ended->reason == no::CancelReason::OwnerGone);
                CHECK(!h.native_working_request(original) && !h.native_working_request(child));
            };
            auto setup = one_slot();
            setup.max_open_lots = row.limit;
            run(host, setup, {100, 100});
            completed(host);
            const auto fills = events<no::ExecutionAppliedEvent>(host);
            REQUIRE(fills.size() == row.fills.size());
            for (std::size_t i = 0; i < fills.size(); ++i)
                CHECK(fills[i].request().label == row.fills[i] && fills[i].opened_units == 1);
            CHECK(accounts(host) == row.fills.size());
            CHECK(events<no::MatchRejectedEvent>(host).empty());
            CHECK(events<no::ArmedEvent>(host).empty());
        }
    }
}

void a_dearer_open_keeps_the_unit() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, cash_buy(100, no::SizeTime::AtMatch));
        expect_placement_refusal(h, tx(1, "B"));
    };
    run(host, one_slot(), {100, 200});
    completed(host);
    // The call bought one whole unit. The higher open changes only its price.
    only_fill(host, "cash", 200);
}

void sizing_clock_with_and_without_limit() {
    for (const auto cap : {0, 10}) {
        KernelHost host;
        host.calculation = [](Host& h) {
            if (h.calculations == 1) put(h, cash_buy(200));
        };
        auto setup = one_slot();
        if (cap) setup.max_open_lots = cap;
        else setup.max_open_lots.reset();
        REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
        REQUIRE(host.configure_native_fx_curve({{T, T + 30000}, {1, 2}}).status
                == NativeSetupStatus::Applied);
        const Bar bars[] = {{100, 100, 100, 100, 1, T}, {100, 110, 100, 110, 1, T + 60000}};
        host.run(bars, 2);
        completed(host);
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        // At acceptance 200 buys one unit at 100 and rate two.
        // Marking it at 110 adds 20 to equity with either lot limit.
        CHECK(fills.size() == 1 && fills.front().opened_units == 1
              && host.native_marked_equity(110) == 10020);
    }
}

void input_is_not_a_sizing_point() {
    struct Input final : KernelHost {
        void on_native_input(const Bar&, const NativeInputContext& input) override {
            if (!input.input_index) put(*this, cash_buy(150));
        }
    } host;
    run(host, one_slot(), {100, 100, 100});
    completed(host);
    // Outside a decision point the signal has no price to freeze.
    CHECK(events<no::ExecutionAppliedEvent>(host).empty());
}

void match_owns_answer() {
    TermsBook host;
    host.answer = [](const NativeExecutionTermsFacts& facts) {
        const double units = facts.cursor.point.path_phase == NativePathPhase::Open ? 2 : 1;
        return no::ExecutionTerms{facts.default_resolved_price, units};
    };
    host.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, host_buy());
    };
    run(host, one_slot(), {100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // The host answers at the matching point.
    CHECK(fills.size() == 1 && fills[0].opened_units == 2 && host.native_marked_equity(110) == 10020);
}

void changed_opening_funds() {
    KernelHost host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        const auto first = put(h, tx(101, "A"));
        CHECK(h.native_working_request(first));
        put(h, tx(1, "B"));
    };
    auto setup = one_slot();
    setup.initial_margin_fraction = 1;
    run(host, setup, {100, 50});
    completed(host);
    // The cheaper open funds both market orders.
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].request().label == "A" && fills[0].opened_units == 101);
    CHECK(fills[1].request().label == "B" && fills[1].opened_units == 1);
    CHECK(fills[0].resolved_price == 50 && fills[1].resolved_price == 50);
}

void crossing_sale_at_gap() {
    // Only the part that closes the other side fits the available funds.
    const order_action::SubmitFunds funds{100, 1, 1, 1, 1, 150};
    const auto clipped = funds.admit(1, order_action::Transact{-3});
    CHECK(clipped.signed_units == -1);
    for (const auto cap : {0, 1}) {
        KernelHost host;
        host.calculation = [](Host& h) {
            if (h.calculations != 1) return;
            apply(h, put(h, tx(1)));
            put(h, tx(-3));
        };
        auto setup = one_slot();
        if (!cap) setup.max_open_lots.reset();
        setup.initial_capital = 150;
        setup.initial_margin_fraction = 1;
        run(host, setup, {100, 50});
        completed(host);
        // A literal sale uses the fill check: equity and required funds are both 100.
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 2);
        CHECK(fills.back().closed_units == 1 && fills.back().opened_units == -2);
        CHECK(host.balance() == 100 && host.physical_position().signed_units == -2);
    }
}

void filled_units_set_the_cost() {
    KernelHost host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, tx(1, "A"));
        const auto second = put(h, tx(1, "B"));
        CHECK(h.native_working_request(second));
    };
    auto setup = one_slot();
    setup.max_open_lots = 2;
    setup.initial_capital = 100;
    setup.initial_margin_fraction = 1;
    run(host, setup, {100, 50});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // Both lots are priced when they fill.
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].resolved_price == 50 && fills[1].resolved_price == 50);
    CHECK(host.physical_position().signed_units == 2);
}

void retain_funded_order() {
    KernelHost host;
    host.calculation = [](Host& h) {
        const auto first = h.submit(tx(1));
        REQUIRE(first.handle);
        const auto changed = h.replace(*first.handle, cash_buy(10100));
        // A rejected replacement leaves the funded order working.
        CHECK(changed.status == no::ReplaceStatus::ReplaceRejected);
        REQUIRE(h.native_working_request(*first.handle));
        CHECK(apply(h, *first.handle).opened_units == 1);
    };
    auto setup = one_slot();
    setup.initial_margin_fraction = 1;
    run(host, setup, {100});
    completed(host);
}

void size_from_the_signal() {
    KernelHost host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        apply(h, put(h, tx(1)));
        no::Sized amount{no::Side::Long, no::EquityFraction{1}, no::SizeTime::AtAcceptance};
        amount.price = no::SizePrice::Signal;
        put(h, {amount, "add", "", no::Limit{50}});
    };
    auto setup = one_slot();
    setup.initial_capital = 1000;
    setup.max_open_lots = 2;
    run(host, setup, {100, 50});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // Mark equity at the call, then divide by the better limit price.
    REQUIRE(fills.size() == 2);
    CHECK(fills.back().opened_units == 20 && fills.back().resolved_price == 50);
}

void zero_then_one() {
    TermsBook host;
    host.answer = [](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{facts.default_resolved_price,
                                  facts.cursor.point.path_phase == NativePathPhase::Open ? 1.0 : 0.0};
    };
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, host_buy());
        put(h, tx(1, "B"));
    };
    run(host, one_slot(), {100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].request().label == "add" && fills[1].request().label == "B");
}

struct DeclineFirst : Host {
    mutable std::vector<std::string> attempts;
    NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView& view) const override {
        attempts.push_back(view.definition->request.label);
        return attempts.size() == 1
            ? NativePrecommitVerdict::Refuse : NativePrecommitVerdict::Admit;
    }
};

void veto_does_not_revive_peer() {
    DeclineFirst host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, tx(1, "A"));
        expect_placement_refusal(h, tx(1, "B"));
    };
    run(host, one_slot(), {100, 100});
    completed(host);
    const auto rejected = events<no::MatchRejectedEvent>(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // Only A made it to a ready attempt.
    CHECK((host.attempts == std::vector<std::string>{"A"}));
    CHECK(rejected.size() == 1 && rejected[0].reason == no::MatchRejectReason::HostPrecommit
          && rejected[0].request().label == "A" && fills.empty());
}

void peer_is_refused_before_veto() {
    DeclineFirst host;
    host.calculation = [&host](Host& h) {
        if (h.calculations != 1) return;
        const auto a = put(h, tx(1, "A"));
        expect_placement_refusal(h, tx(1, "B"));
        // A preview does not ask the host to commit.
        REQUIRE(h.native_working_request(a));
        CHECK(h.inspect_current_execution(command(a)).settlement_readiness == ex::Status::Applied);
        CHECK(host.attempts.empty());
        const auto result = h.execute_current(command(a));
        REQUIRE(std::holds_alternative<no::MatchRejectedEvent>(result));
        CHECK(host.attempts.size() == 1 && host.attempts.front() == "A");
        CHECK(h.native_working_requests().empty());
    };
    run(host, one_slot(), {100, 100});
    completed(host);
    const auto rejected = events<no::MatchRejectedEvent>(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    CHECK((host.attempts == std::vector<std::string>{"A"}));
    CHECK(rejected.size() == 1 && rejected[0].reason == no::MatchRejectReason::HostPrecommit
          && rejected[0].request().label == "A" && fills.empty()
          && host.physical_position().signed_units == 0);
}

struct DeclineCut : Host {
    NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView& view) const override {
        return view.inspected_closed_units > 0 ? NativePrecommitVerdict::Refuse
                                               : NativePrecommitVerdict::Admit;
    }
};

no::RequestHandle queue_cut_then_entry(Host& h) {
    apply(h, put(h, tx(1, "seed")));
    put(h, ranked(reduce(1), false));
    return put(h, ranked(tx(1, "B"), true));
}

void pending_cut_keeps_the_seed() {
    DeclineCut host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) queue_cut_then_entry(h);
    };
    run(host, one_slot(), {100, 100});
    completed(host);
    const auto rejected = events<no::MatchRejectedEvent>(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // The later veto cannot undo admission of B.
    CHECK(events<no::RejectedEvent>(host).empty());
    REQUIRE(rejected.size() == 1 && rejected[0].reason == no::MatchRejectReason::HostPrecommit);
    REQUIRE(fills.size() == 2 && fills.front().request().label == "seed");
    CHECK(fills.back().request().label == "B" && fills.back().ordinal < rejected[0].ordinal);
    CHECK(host.physical_position().signed_units == 2 && host.rows().empty());
}

void immediate_entry_after_a_pending_cut() {
    DeclineCut host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        const auto b = queue_cut_then_entry(h);
        CHECK(apply(h, b).opened_units == 1);
        CHECK(h.native_working_requests().size() == 1);
        CHECK(accounts(h) == 2);
    };
    run(host, one_slot(), {100, 100});
    completed(host);
    const auto rejected = events<no::MatchRejectedEvent>(host);
    // The close is still subject to the host's veto.
    CHECK(rejected.size() == 1 && rejected[0].reason == no::MatchRejectReason::HostPrecommit
          && rejected[0].request().label == "close"
          && host.physical_position().signed_units == 2 && host.rows().empty());
}

void flatten_inspects_both_lots() {
    struct LimitClose final : Host {
        NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView& view) const override {
            return view.inspected_closed_units > 1 ? NativePrecommitVerdict::Refuse
                                                   : NativePrecommitVerdict::Admit;
        }
    } host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        apply(h, put(h, tx(1, "seed")));
        put(h, ranked(flat(), false));
        put(h, ranked(tx(1, "B"), true));
    };
    run(host, one_slot(), {100, 100});
    completed(host);
    const auto rejected = events<no::MatchRejectedEvent>(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // B fills before the flatten is inspected, so the host sees two lots.
    CHECK(events<no::RejectedEvent>(host).empty());
    CHECK(rejected.size() == 1 && rejected[0].reason == no::MatchRejectReason::HostPrecommit
          && rejected[0].request().label == "close" && fills.size() == 2
          && fills[1].request().label == "B" && host.rows().empty()
          && host.physical_position().signed_units == 2);
}

void priced_size(no::SizeTime time) {
    KernelHost host;
    host.calculation = [time](Host& h) {
        if (h.calculations != 1) return;
        put(h, resting_buy());
        auto cash = cash_buy(180, time);
        cash.trigger = no::Limit{90};
        put(h, cash);
    };
    run(host, one_slot(), {100, 60});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // The better of 100 and the limit is 90. The gap to 60 comes later.
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].request().label == "rest" && fills[0].opened_units == 1);
    CHECK(fills[1].request().label == "cash" && fills[1].opened_units == 2);
    CHECK(fills[0].resolved_price == 60 && fills[1].resolved_price == 60);
}

void match_measures_scope() {
    KernelHost host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        apply(h, put(h, tx(4)));
        put(h, ranked(tx(2, "B"), true));
        put(h, ranked({no::Reduce{no::ScopeFraction{0.5, no::ScopeClaim::Gross, no::ScopeBasis::AtMatch}},
                       "half", ""}, false));
        put(h, ranked(tx(2, "C"), true));
    };
    auto setup = one_slot();
    setup.max_open_lots = 3;
    run(host, setup, {100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // At the match both adds are already in the scope.
    CHECK(fills.size() == 4 && fills.back().closed_units == 4 && host.physical_position().signed_units == 4);
}

void input_accepts_zero_price() {
    struct Input final : KernelHost {
        void on_native_input(const Bar&, const NativeInputContext& input) override {
            if (input.input_index) return;
            put(*this, tx(1, "A"));
            expect_placement_refusal(*this, tx(1, "B"));
        }
        no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
            auto answer = Host::resolve_execution_terms(facts);
            if (facts.definition->request.label == "A") answer.resolved_price = 0;
            return answer;
        }
    } host;
    run(host, one_slot(), {100, 100, 100});
    completed(host);
    // The request states the size, so the host may supply zero as its price.
    only_fill(host, "A", 0);
    CHECK(events<no::MatchRejectedEvent>(host).empty());
}

void deferred_does_not_disable_limits() {
    KernelHost host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, cash_buy(50, no::SizeTime::AtMatch));
        put(h, resting_buy());
        put(h, {no::Transact{1}, "second", "", no::Limit{90}});
    };
    run(host, one_slot(), {100, 90});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // Neither waiting limit occupies a place.
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].resolved_price == 90 && fills[1].resolved_price == 90);
    CHECK(fills[0].request().label == "rest" && fills[1].request().label == "second");
}

void resting_after_flatten() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) {
            // Fund one unit at the call so the flatten has a lot to close.
            put(h, cash_buy(100, no::SizeTime::AtMatch));
            expect_placement_refusal(h, {no::Transact{1}, "B", "", no::Limit{40}});
        }
        if (h.calculations == 2) put(h, flat());
    };
    run(host, one_slot(), {100, 50, 50, 40});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // A later flatten cannot revive the refused limit.
    CHECK(fills.size() == 2 && fills[0].request().label == "cash"
          && fills[1].closed_units == 1 && host.lots().empty());
}

void queued_cut_at_zero() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        apply(h, put(h, tx(1, "A")));
        put(h, ranked(reduce(1), false));
        put(h, ranked(tx(1, "B"), true));
    };
    auto setup = one_slot();
    setup.slippage_ticks = 1;
    setup.price_tick = 1;
    run(host, setup, {1, 1});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // The stated reduction can fill at zero.
    REQUIRE(fills.size() == 3);
    CHECK(fills[0].request().label == "A" && fills[0].resolved_price == 2);
    CHECK(fills[1].request().label == "B" && fills[1].resolved_price == 2);
    CHECK(fills[2].closed_units == 1 && fills[2].resolved_price == 0);
    CHECK(host.lots().size() == 1 && host.lots().front().entry_id == "B");
    CHECK(events<no::RejectedEvent>(host).empty());
    CHECK(events<no::MatchRejectedEvent>(host).empty());
}

void explicit_sale_at_the_open() {
    for (const auto price : {1.0, 3.0}) {
        KernelHost host;
        host.calculation = [](Host& h) {
            if (h.calculations != 1) return;
            const auto order = put(h, tx(-1));
            CHECK(h.native_working_request(order));
        };
        auto setup = one_slot();
        setup.slippage_ticks = 1;
        setup.price_tick = 1;
        run(host, setup, {1, price});
        completed(host);
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        // The stated sale can fill even when slippage takes the price to zero.
        REQUIRE(fills.size() == 1);
        CHECK(fills.front().opened_units == -1 && fills.front().resolved_price == price - 1);
    }
}

void calculation_is_not_the_open() {
    TermsBook host;
    host.answer = [](const NativeExecutionTermsFacts& facts) {
        no::ExecutionTerms terms;
        terms.resolved_price = facts.default_resolved_price;
        const auto& point = facts.cursor.point;
        if (point.provenance == NativePriceProvenance::Calculation
            && point.path_phase == NativePathPhase::None && point.effective_time_ms == T)
            terms.units = 1;
        return terms;
    };
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, host_buy());
        put(h, tx(1, "B"));
    };
    run(host, one_slot(), {100, 100});
    completed(host);
    // The open did not supply a size for the first order.
    only_fill(host, "B", 100);
}

void partial_amounts_share_a_budget() {
    TermsBook host;
    host.answer = [](const NativeExecutionTermsFacts& facts) {
        const double answer = facts.cursor.point.path_phase == NativePathPhase::Open ? 0 : 2;
        return no::ExecutionTerms{facts.default_resolved_price, answer};
    };
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        auto buy = host_buy();
        buy.capacity = no::PointBudget{1};
        put(h, buy);
        const auto b = put(h, tx(1, "B"));
        CHECK(h.native_working_request(b));
    };
    run(host, one_slot(), {100, 100});
    completed(host);
    only_fill(host, "B", 100);
    struct Slices final : Host {
        mutable std::vector<std::string> attempts;
        NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView& view) const override {
            attempts.push_back(view.definition->request.label);
            return NativePrecommitVerdict::Admit;
        }
    } explicit_host;
    explicit_host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        auto buy = tx(2, "A");
        buy.capacity = no::PointBudget{1};
        put(h, buy);
        expect_placement_refusal(h, tx(1, "B"));
    };
    run(explicit_host, one_slot(), {100, 100, 100});
    completed(explicit_host);
    const auto actual = events<no::ExecutionAppliedEvent>(explicit_host);
    // One admission covers both slices, with one host call per ready attempt.
    REQUIRE(actual.size() == 2);
    CHECK(actual[0].request().label == "A" && actual[1].request().label == "A");
    CHECK(actual[1].cursor.point.ordinal > actual[0].cursor.point.ordinal);
    CHECK(actual[0].opened_units == 1 && actual[1].opened_units == 1);
    CHECK((explicit_host.attempts == std::vector<std::string>{"A", "A"}));
    CHECK(events<no::MatchRejectedEvent>(explicit_host).empty());
}

void full_budget_close() {
    at_close([](Host& h) {
        apply(h, put(h, tx(1)));
        auto cut = reduce(1);
        cut.capacity = no::PointBudget{1};
        put(h, cut);
        CHECK(h.native_working_request(put(h, tx(1))));
    });
}

void preview_leaves_admission_to_execution() {
    Host host;
    host.calculation = [](Host& h) {
        const auto a = working_across_cancel(h, tx(1, "A"));
        const auto b = put(h, tx(1, "B"));
        apply(h, a);
        REQUIRE(h.lots().size() == 1 && h.native_working_request(b));
        const auto preview = h.inspect_current_execution(command(b));
        CHECK(!preview.refusal && !preview.terms_rejection && preview.settlement_readiness == ex::Status::Applied);
    };
    run(host, one_slot(), {100});
    completed(host);
}

void immediate_before_deferred() {
    TermsBook host;
    host.answer = [](const NativeExecutionTermsFacts& facts) {
        no::ExecutionTerms terms;
        terms.resolved_price = facts.default_resolved_price;
        if (facts.driver_class == no::DriverEligibilityClass::ConfirmedOpen
            && facts.cursor.point.path_phase == NativePathPhase::Open) terms.units = 1;
        return terms;
    };
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, host_buy());
        apply(h, put(h, tx(1, "B")));
    };
    run(host, one_slot(), {100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].request().label == "B" && fills[1].request().label == "add");
}

void refused_opening_leaves_room() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        const auto a = put(h, tx(101, "A"));
        CHECK(h.native_working_request(a));
        put(h, tx(1, "B"));
    };
    auto setup = spec("opening-funds");
    setup.initial_margin_fraction = 1;
    setup.max_open_lots = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // A is still working when B is placed. Margin is tested at the fill.
    const auto rejected = events<no::MatchRejectedEvent>(host);
    REQUIRE(rejected.size() == 1);
    CHECK(rejected[0].reason == no::MatchRejectReason::InitialMargin);
    CHECK(fills.size() == 1 && fills.front().request().label == "B");
}

void affordable_entry_reaches_liquidation() {
    struct Liquidations final : Host {
        int calls = 0;
        void on_native_margin_call(const no::MarginCallEvent&) override { ++calls; }
    } host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        const auto a = put(h, tx(21, "A"));
        CHECK(h.native_working_request(a));
        put(h, tx(20, "B"));
    };
    auto setup = spec("opening-liquidation");
    setup.initial_capital = 1000;
    setup.max_open_lots = 1;
    NativeMarginModel margin;
    margin.initial_long = margin.initial_short = 0.5;
    margin.maintenance_long = margin.maintenance_short = 0.375;
    margin.sizing = NativeLiquidationSizing::Flatten;
    margin.check = NativeLiquidationCheck::PathAdverseExtreme;
    setup.margin = margin;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const Bar bars[] = {{100, 100, 100, 100, 1, T}, {100, 101, 75, 78, 1, T + 60000}};
    host.run(bars, 2);
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2 && fills.front().request().label == "B");
    CHECK(host.calls == 1 && fills.front().opened_units == 20 && fills.front().resolved_price == 100
          && fills.back().closed_units == 20 && fills.back().resolved_price == 80
          && host.net() == -400 && host.balance() == 600);
}

void untradeable_units() {
    at_close([](Host& h) {
        auto cash = cash_buy(50);
        std::get<no::Sized>(cash.intent).grid_policy = no::ExecutionGridPolicy::ExplicitUnits;
        put(h, cash);
        // The off-grid amount cannot open a lot.
        CHECK(h.native_working_request(put(h, tx(1))));
    });
}

void rejected_shape(no::OpeningShape shape, no::Capacity capacity) {
    TermsBook host;
    host.answer = [shape](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{facts.default_resolved_price, 2, shape};
    };
    host.calculation = [capacity](Host& h) {
        if (h.calculations != 1) return;
        apply(h, put(h, tx(1)));
        no::Request sell{no::HostSized{no::HostSizedKind::Open, no::Side::Short}, "sell", ""};
        sell.capacity = capacity;
        put(h, sell);
        // No closing amount has been supplied for the opposite order.
        expect_placement_refusal(h, tx(1));
    };
    auto setup = spec("refused-shape");
    setup.max_open_lots = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100});
    completed(host);
    REQUIRE(host.calculations == 2);
    const auto rejected = events<no::MatchRejectedEvent>(host);
    CHECK(std::any_of(rejected.begin(), rejected.end(), [](const auto& row) {
        return row.request().label == "sell" && row.reason == no::MatchRejectReason::InvalidTerms;
    }));
}

void equal_step_replacement() {
    TermsBook host;
    host.calculation = [](Host& h) {
        apply(h, put(h, tx(0.1)));
        const auto a = h.submit({no::ReverseTo{-0.2}, "A", ""});
        REQUIRE(a.handle);
        const auto changed = h.replace(*a.handle, tx(-0.3, "A"));
        REQUIRE(changed.successor && h.native_working_request(*changed.successor));
        // An equal correction adds no place.
        CHECK(h.native_working_request(put(h, tx(-0.1, "B"))));
    };
    auto setup = spec("same-steps");
    setup.max_open_lots = 2;
    setup.quantity_grid = 0.1;
    one_close(host, setup);
}

void continuous_boundary() {
    TermsBook host;
    host.calculation = [](Host& h) {
        apply(h, put(h, tx(1)));
        const auto cut = put(h, reduce(0.995));
        // The call leaves a positive residual even if settlement later absorbs it.
        expect_placement_refusal(h, tx(1));
        const auto actual = apply(h, cut);
        CHECK(actual.closed_units == 1 && h.physical_position().lot_count == 0);
    };
    auto setup = spec("continuous-boundary");
    setup.quantity_tolerance = 0.01;
    setup.max_open_lots = 1;
    one_close(host, setup);
}

void single_budgeted_order() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        auto buy = tx(2);
        buy.capacity = no::PointBudget{1};
        put(h, buy);
    };
    run(host, one_slot(), {10, 10, 10});
    completed(host);
    // The two points spend one unit each under the original admission.
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills.front().handle() == fills.back().handle());
    CHECK(fills[0].opened_units == 1 && fills[1].opened_units == 1);
    CHECK(fills[0].cursor.point.ordinal < fills[1].cursor.point.ordinal);
    CHECK(events<no::MatchRejectedEvent>(host).empty());
}

void pending_host_close() {
    TermsBook host;
    host.answer = [](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{facts.default_resolved_price, facts.scope_exposure_units};
    };
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        apply(h, put(h, tx(1)));
        no::Request close{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "cut", ""};
        put(h, ranked(close, false));
        // An unanswered close has no units to spend yet.
        expect_placement_refusal(h, ranked(tx(1), true));
    };
    run(host, one_slot(), {10, 10});
    completed(host);
    // The host supplies the close amount at the match.
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills.back().closed_units == 1 && host.lots().empty());
}

void frozen_replacement_at_capacity() {
    at_close([](Host& h) {
        const auto first = working_across_cancel(h, tx(1));
        apply(h, put(h, tx(1)));
        // A rejected replacement leaves the original market buy executable.
        const auto result = h.replace(first, cash_buy(100));
        CHECK(result.status == no::ReplaceStatus::ReplaceRejected && !result.successor);
        CHECK(result.reason == no::RequestRejectReason::PlacementAdmission);
        REQUIRE(h.native_working_request(first));
        CHECK(apply(h, first).opened_units == 1);
    });
}

void frozen_stop_size() {
    KernelHost host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        auto buy = cash_buy(22);
        buy.trigger = no::Stop{12};
        put(h, buy);
    };
    run(host, one_slot(), {10, 12});
    completed(host);
    // The stop is farther than the call price. Only one whole unit fits.
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills.front().opened_units == 1 && fills.front().resolved_price == 12);
}

}  // namespace

int main() {
    test("a cash correction keeps the first play and adds the difference", replaced_cash_buy);
    test("a market entry may change its sizing within its group", market_correction_at_capacity);
    test("an equal host correction leaves room for a literal buy", equal_host_correction);
    test("an equal close correction keeps the first reduction", corrected_close_keeps_its_first_play);
    test("a third market entry is refused before any fills", third_entry_while_flat);
    test("the lot limit applies to both calls for every quantity", lot_limit_at_placement);
    test("a close validates its new owner and share", validate_close_replacement);
    test("an amended share allows for its sibling", share_after_sibling);
    test("a share below one step reserves no units", fractional_claim_below_step);
    test("the second fill pays for the resulting position", filled_units_set_the_cost);
    test("a refused increase keeps the funded order", retain_funded_order);
    test("the signal price sets the equity basis", size_from_the_signal);
    test("explicit sales use the actual opening quote", explicit_sale_at_the_open);
    test("the first market entry takes the only place", [] { two_market_entries(false); });
    test("cancelling the first market entry restores its place", [] { two_market_entries(true); });
    test("closing two lots makes room for two entries", two_pending_sales);
    test("resting orders keep their admission", [] {
        reached_in_reverse_order<Host>();
        reached_in_reverse_order<KernelHost>();
    });
    test("a replacement can close across two lots", replacement_sees_both_lots);
    test("a replacement measures the new share", replacement_counts_the_new_share);
    test("a replacement spends only its own lot", replaced_close_does_not_spill);
    test("long reduce before entry", [] { check_order(1, First::Reduce, long_after_cut); });
    test("long entry before reduce", [] { check_order(1, First::Entry, full_book); });
    test("short reduce before entry", [] { check_order(-1, First::Reduce, short_after_cut); });
    test("a limit cannot displace a market entry at capacity", change_to_limit);
    test("a pending buy blocks replacement of a resting order", replace_at_limit);
    test("a cancellation restores the projected book", cancel_resets_book);
    test("a market correction plays its size change", replacement_changes_the_book);
    test("the size available at the call determines the projection", sizing_at_call);
    test("an unresolved cash amount leaves room for one entry", unresolved_size_leaves_room);
    test("input calls see projected lots without a decision point", input_calls_see_projected_lots);
    test("a host quantity waits for its answer", host_quantity_takes_its_place);
    test("a turn replaced by a sale stays pending", replace_turn_with_sale);
    test("growing a turn plays a buy", replace_turn_with_larger_turn);
    test("a pending replacement leaves both lots occupied", pending_replacement_keeps_both_lots);
    test("a replaced close follows the ranked add", replacement_closes_after_add);
    test("a replaced close settles against its new owner", replacement_closes_new_owner);
    test("a replaced close uses the live scope", replacement_measures_open_scope);
    test("a replacement is capped by the filled lot", replacement_is_capped_by_the_filled_lot);
    test("an equal replacement goes behind its peer", equal_replacement_ranks_last);
    test("replacing a partial close with a flatten frees a place", different_close_operations);
    test("a replacement asks again after a peer fills", replacement_asks_again);
    test("a changed subscription price supplies no sizing point", bucket_quote);
    test("a changed conversion rate supplies no subscription sizing point", bucket_opening_rate);
    test("same-side scope", same_side_scope);
    test("settled fills use the run trigger", settled_fills_use_the_run_trigger);
    test("nested flatten", nested_flatten);
    test("a pending cohort close leaves both lots occupied", cohort_owns_younger_lot);
    test("queued terms", queued_terms);
    test("a cheaper open cannot revive dust", a_cheaper_open_cannot_revive_dust);
    test("a dearer open keeps the unit", a_dearer_open_keeps_the_unit);
    test("sizing rate is independent of the limit", sizing_clock_with_and_without_limit);
    test("input alone cannot freeze an amount", input_is_not_a_sizing_point);
    test("the actual answer determines quantity", match_owns_answer);
    test("a cheaper open can fund both transactions", changed_opening_funds);
    test("a lot limit does not clip a crossing sale", crossing_sale_at_gap);
    test("an amount supplied at the open trades alongside its peer", zero_then_one);
    test("a veto cannot revive a refused peer", veto_does_not_revive_peer);
    test("the peer is refused before the immediate veto", peer_is_refused_before_veto);
    test("a pending cut keeps the seed", pending_cut_keeps_the_seed);
    test("an immediate entry uses the place freed by a cut", immediate_entry_after_a_pending_cut);
    test("flatten inspects both lots after the add fills", flatten_inspects_both_lots);
    test("a signal uses the limit at the call", [] { priced_size(no::SizeTime::AtAcceptance); });
    test("a resolved order keeps the limit size across a gap", [] { priced_size(no::SizeTime::AtMatch); });
    test("a deferred fraction measures all actual lots", match_measures_scope);
    test("a stated buy can open at a host quote of zero", input_accepts_zero_price);
    test("a deferred quantity does not disable priced calls", deferred_does_not_disable_limits);
    test("a later flatten cannot revive a refused limit", resting_after_flatten);
    test("an explicit queued cut can close at zero", queued_cut_at_zero);
    test("a calculation keeps its own time", calculation_is_not_the_open);
    test("a point budget measures the resolved amount", partial_amounts_share_a_budget);
    test("an entire close fits its point budget", full_budget_close);
    test("preview reports readiness for an accepted request", preview_leaves_admission_to_execution);
    test("an immediate entry precedes a deferred answer", immediate_before_deferred);
    test("a refused opening leaves room", refused_opening_leaves_room);
    test("an affordable entry reaches liquidation", affordable_entry_reaches_liquidation);
    test("off-grid quantity", untradeable_units);
    test("turn over budget", [] { rejected_shape(no::OpeningShape::ReverseTo, no::PointBudget{1}); });
    test("oversized opposite close", [] {
        rejected_shape(no::OpeningShape::CloseOpposite, no::ImmediateRemaining{});
    });
    test("equal step replacement", equal_step_replacement);
    test("continuous boundary", continuous_boundary);
    test("a partial fill does not renew the lot check", single_budgeted_order);
    test("a pending host close does not free a place", pending_host_close);
    test("a frozen replacement reports admission at the call", frozen_replacement_at_capacity);
    test("the stop sets the sizing price when farther away", frozen_stop_size);
    return failures == 0 ? 0 : 1;
}
