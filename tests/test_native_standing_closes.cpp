// SPDX-License-Identifier: Apache-2.0
// A fill ends the closes that lose the last of their lots by it. A program with a target and
// a stop pays for no look into the pool of the orders there, and a close leaves nothing in
// memory as it ends, whatever ends it.
//
// The prices are our own.
#include "native_current_fixture.hpp"
#include "../src/native_execution_consumer.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace pineforge {
inline namespace engine_script_run_v23 {
struct NativeExecutionConsumerProbe {
    static NativeOrderLink& link(NativeExecutionConsumer& consumer) { return *consumer.orders_; }
};
} // inline namespace engine_script_run_v23
namespace order_machine::storage {
struct NameReads {
    static std::uint64_t count(const Pool& pool) { return pool.file_.backing_reads(); }
};
} // namespace order_machine::storage
} // namespace pineforge

namespace {
using namespace r4_test;
using Handle = no::RequestHandle;
using Reads = pineforge::order_machine::storage::NameReads;

// The market stands at 100 in every bar.
no::Request priced(no::Request request, no::Trigger trigger = no::Limit{150}) {
    request.trigger = trigger;
    return request;
}

// One unit with a target and a stop, each a close of everything. The target moves under its
// handle, so it stands behind the stop. A sale at once ends both, the stop first. Neither the
// pool nor the run keeps a page in memory here, so every look into the pool reads its file.
void no_look_into_the_pool() {
    Host host;
    CacheDefaults policy;
    policy.order_cache_bytes = 0;
    policy.ta_history_pages = {};
    host.set_cache_policy(policy);
    std::optional<Handle> target, stop;
    bool asked = false;
    host.beginning = [](Host& h) { put(h, tx(1)); };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            target = put(h, priced(flat()));
            stop = put(h, priced(flat(), no::Stop{50}));
            no::ReplaceOptions same_handle;
            same_handle.keep_handle = true;
            const auto moved = h.replace(*target, priced(flat(), no::Limit{140}), same_handle);
            REQUIRE(moved.status == no::ReplaceStatus::Replaced);
        }
        if (h.calculations != 2) return;
        const auto& link = NativeExecutionConsumerProbe::link(NativeExecutionConsumer::bound(h));
        const auto& pool = *link.state().groups.pool();
        const auto sale = put(h, flat());
        const auto before = Reads::count(pool);
        apply(h, sale);
        const auto looks = Reads::count(pool) - before;
        if (looks) std::printf(" %llu looks into the pool\n", static_cast<unsigned long long>(looks));
        CHECK(looks == 0);
        asked = true;
    };
    run(host, spec("no-look"), {100, 100});
    completed(host);
    REQUIRE(asked);
    const auto gone = events<no::CancelledEvent>(host);
    REQUIRE(gone.size() == 2);
    CHECK(gone[0].handle() == *stop && gone[1].handle() == *target);
    for (const auto& end : gone) CHECK(end.reason == no::CancelReason::OwnerGone);
}

void run_bars(Host& host, const char* key, int count) {
    REQUIRE(host.configure_native(spec(key)).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars(count, Bar{100, 100, 100, 100, 1, T});
    for (int i = 0; i < count; ++i) bars[i].timestamp += std::int64_t(i) * 60'000;
    host.run(bars.data(), count);
    completed(host);
    REQUIRE(host.calculations == count);
}

// Each of 2000 calculations plays the round, with so many units held at the first one. What
// the run keeps alive at the end is what it kept after a hundred of them.
void leaves_nothing(double units, const std::function<void(Host&)>& round) {
    constexpr int rounds = 2000;
    Host host;
    std::size_t early = 0, late = 0;
    if (units) host.beginning = [units](Host& h) { put(h, tx(units)); };
    host.calculation = [&](Host& h) {
        round(h);
        late = pineforge::detail::LiveMemory::current()->held();
        if (h.calculations == 100) early = late;
        if (h.calculations == rounds) CHECK(h.native_working_requests().size() <= 4);
    };
    run_bars(host, "leaves-nothing", rounds);
    if (late > early + 4096) std::printf(" %zu bytes early, %zu at the end\n", early, late);
    CHECK(late <= early + 4096);
}

void replaced() {
    std::optional<Handle> close;
    leaves_nothing(2, [&](Host& h) {
        if (!close) {
            close = put(h, priced(flat()));
            return;
        }
        close = h.replace(*close, priced(flat())).successor;
        REQUIRE(close);
    });
}

// Sent anew it opens, so it is no close any more.
void replaced_by_an_entry(Host& h) {
    const auto close = put(h, priced(flat()));
    const auto entry = h.replace(close, priced(tx(1), no::Limit{50})).successor;
    REQUIRE(entry);
    REQUIRE(h.cancel(*entry).status == no::CancelStatus::Cancelled);
}

void cancelled(Host& h) {
    REQUIRE(h.cancel(put(h, priced(flat()))).status == no::CancelStatus::Cancelled);
}

// The market has reached the target already.
void traded(Host& h) {
    put(h, tx(1));
    put(h, priced(reduce(1), no::Limit{100}));
}

void nothing_to_close(Host& h) { put(h, priced(reduce(1))); }

void nothing_to_close_at_once(Host& h) {
    REQUIRE(std::holds_alternative<no::NoEffectEvent>(h.execute_current(command(put(h, flat())))));
}

void its_lot_has_gone(Host& h) {
    if (h.calculations > 1) put(h, flat());
    auto child = priced(reduce(1));
    child.owner = no::WaitForApplied{put(h, tx(1))};
    put(h, child);
}

void its_position_has_ended(Host& h) {
    if (h.calculations > 1) apply(h, put(h, flat()));
    apply(h, put(h, tx(1)));
    put(h, priced(flat()));
}

// The list goes on with its first opening once the second has no lot, and ends with that.
void the_last_of_its_lots_has_gone(Host& h) {
    const auto first = put(h, tx(1)), second = put(h, tx(1));
    apply(h, first);
    apply(h, second);
    auto list = priced(reduce(2)), one = reduce(1);
    list.owner = no::BindOpenings{{first, second}, h.cycle(), {}};
    one.owner = no::BindOpening{second, h.cycle()};
    const auto close = put(h, list);
    apply(h, put(h, one));
    CHECK(h.native_working_requests().size() == 1);
    apply(h, put(h, flat()));
    CHECK(h.cancel(close).status == no::CancelStatus::NotWorking);
}

void another_of_its_group_has_traded(Host& h) {
    const auto group = static_cast<std::uint64_t>(h.calculations);
    auto target = priced(reduce(1)), sale = reduce(1);
    target.group = no::Member{group, 1, no::GroupEffect::Cancel};
    sale.group = no::Member{group, 2, no::GroupEffect::Cancel};
    put(h, tx(1));
    put(h, target);
    put(h, sale);
}
} // namespace

int main() {
    test("no look into the pool", no_look_into_the_pool);
    test("replaced", replaced);
    test("replaced by an entry", [] { leaves_nothing(2, replaced_by_an_entry); });
    test("cancelled", [] { leaves_nothing(2, cancelled); });
    test("traded", [] { leaves_nothing(2, traded); });
    test("nothing to close", [] { leaves_nothing(0, nothing_to_close); });
    test("nothing to close, at once", [] { leaves_nothing(0, nothing_to_close_at_once); });
    test("its lot has gone", [] { leaves_nothing(0, its_lot_has_gone); });
    test("its position has ended", [] { leaves_nothing(0, its_position_has_ended); });
    test("the last of its lots has gone", [] { leaves_nothing(0, the_last_of_its_lots_has_gone); });
    test("another of its group has traded", [] { leaves_nothing(2, another_of_its_group_has_traded); });
    if (failures) std::printf("%d of %d checks failed\n", failures, checks);
    return failures ? 1 : 0;
}
