#include <pineforge/cache_policy.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include "../src/source/pine_intent_state.hpp"
#include "../src/source/pine_host_reads.hpp"
#include "../src/source/multi_day_periods.hpp"
#include "../src/source/pine_position_tail_summary.hpp"
#include "../src/source/exit_scratch_versions_production.hpp"
#include "cohort_table_fixture.hpp"

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace {
using namespace pineforge;
using Handle = native_order::RequestHandle;

#define REQUIRE(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while (false)

void parked_runs() {
    CacheDefaults::LinkWindows small, large;
    small.roster_window_bytes = 128;
    large.roster_window_bytes = 256 * 1024;
    source::BracketRoster rows(small), reference(large);
    std::vector<Handle> remove;
    for (std::uint64_t i = 1; i <= 1024; ++i) {
        const Handle handle{{}, i * 257};
        rows.push_back(handle);
        reference.push_back(handle);
        if (i % 8 == 1) {
            remove.push_back(handle);
            remove.push_back(handle);
        }
    }
    const auto compare = [&] {
        // Both run descriptors and retained deltas fit.
        REQUIRE(rows.parked_resident_bytes() <= small.roster_window_bytes);
        // Both the prefix and the ordered gap words enter the fold.
        REQUIRE(rows.settled_count() == reference.settled_count());
        // Summarized and enumerated joins preserve the exact digest.
        REQUIRE(rows.settled_digest() == reference.settled_digest());
        const auto expected = reference.members();
        std::size_t seen = 0;
        rows.visit_members([&](const Handle& handle) {
            // Visit in the order of the owning export.
            REQUIRE(handle == expected.at(seen++));
        });
        // Every enumerable handle was emitted.
        REQUIRE(seen == expected.size());
        const auto gaps = reference.settled_gaps();
        seen = 0;
        rows.visit_settled_gaps([&](std::size_t at, std::size_t count) {
            // Preserve the positions and lengths of the owning export.
            REQUIRE(std::make_pair(at, count) == gaps.at(seen++));
        });
        // Include even runs whose identities are no longer retained.
        REQUIRE(seen == gaps.size());
    };
    for (auto* roster : {&rows, &reference})
        roster->settle([](auto id) { return id % 2 == 0; });
    // Each even handle is a separate gap after an odd handle.
    REQUIRE(reference.parked_resident_bytes() > small.roster_window_bytes);
    REQUIRE(rows.settled_gaps().size() == 512);
    REQUIRE(rows.members().size() == 1024);
    const auto before = rows;
    compare();
    for (auto* roster : {&rows, &reference})
        roster->settle([](auto id) { return id % 4 == 3; },
                       [](auto id) { return id % 16 != 3; });
    compare();
    for (auto* roster : {&rows, &reference}) roster->remove_all(remove);
    // Duplicate doomed handles remove every matching working member once.
    REQUIRE(rows.working_tail().size() == 1024 / 8);
    compare();
    const auto snapshot = reference.settled_gaps();
    std::size_t visited = 0;
    rows.visit_settled_gaps([&](std::size_t at, std::size_t count) {
        // A reentrant cancellation cannot invalidate this gap snapshot.
        REQUIRE(std::make_pair(at, count) == snapshot.at(visited++));
        rows.settle([](auto) { return true; });
    });
    // Finish walking the pre-cancellation snapshot.
    REQUIRE(visited == snapshot.size());
    REQUIRE(before.settled_gaps().size() == 512);
    REQUIRE(before.members().size() == 1024);
    reference.settle([](auto) { return true; });
    compare();
}
void intent_statements() {
    namespace capture = source::detail;
    CacheDefaults::LinkWindows small, large;
    small.intent_window_bytes = 113;
    large.intent_window_bytes = 1024 * 1024;
    capture::PineIntentRows rows(small), reference(large);
    std::string text(5000, 'a');
    text[11] = '\0';
    for (int i = 0; i < 96; ++i) {
        text.back() = static_cast<char>(i);
        for (auto* target : {&rows, &reference}) {
            target->push_back({capture::IntentCancel{text}, {}, {}});
            target->push_back({capture::IntentRiskMaxDrawdown{0.5 + i, i % 2 != 0}, {}, {}});
        }
    }
    text.clear();
    // Both commands and risk calls count, even across spill boundaries.
    REQUIRE(rows.size() == 2 * 96);
    // The long string cannot expand the resident window.
    REQUIRE(rows.resident_bytes() <= small.intent_window_bytes);
    BrokerStateHashSink actual, expected;
    rows.replay(actual);
    reference.replay(expected);
    // Preserve the hash including the bytes after embedded NULs.
    REQUIRE(actual.h == expected.h);
    rows.clear();
    rows.push_back({capture::IntentCancelAll{}, {}, {}});
    reference.clear();
    reference.push_back({capture::IntentCancelAll{}, {}, {}});
    // A new evaluation drops every preceding statement.
    REQUIRE(rows.size() == 1);
    rows.replay(actual);
    reference.replay(expected);
    // Stale spill bytes do not join the next fold.
    REQUIRE(actual.h == expected.h);
}
void partition_eviction() {
    CacheDefaults::LinkWindows small, large;
    small.partition_cache_bytes = 8192;
    large.partition_cache_bytes = 512 * 1024;
    source::detail::TimeframeChangeState rows(nullptr, 1, small), reference(nullptr, 1, large);
    std::vector<Bar> bars(90);
    for (std::size_t i = 0; i < bars.size(); ++i)
        bars[i].timestamp = 1609459200000LL + static_cast<std::int64_t>(i) * 86400000;
    source::MultiDayFeeds feeds;
    feeds.chart = bars.data();
    feeds.n_chart = static_cast<int>(bars.size());
    feeds.daily_chart = true;
    feeds.tz = "UTC";
    feeds.session = "24x7";
    std::size_t builds = 0, reference_builds = 0;
    for (int pass = 0; pass < 2; ++pass) {
        for (int days = 2; days < 40; ++days) {
            feeds.days = days;
            const auto ask = [&](auto& state, std::size_t& count) {
                auto periods = source::detail::timeframe_change_periods(state, days, [&] {
                    ++count;
                    return source::make_multi_day_period_source(feeds);
                });
                std::int64_t open = 0;
                bool last = false;
                // An evicted plan must still answer a date in the feed.
                REQUIRE(periods && periods->stamp_at(bars[73].timestamp, open, last));
                return std::make_pair(open, last);
            };
            // Rebuilding gives the same period stamp and terminal flag.
            REQUIRE(ask(rows, builds) == ask(reference, reference_builds));
            // Charge the directory, plans and lazy generators.
            REQUIRE(rows.resident_bytes() <= small.partition_cache_bytes);
        }
    }
    // Only the constrained directory needs to replan on a second sweep.
    REQUIRE(reference_builds == 38);
    REQUIRE(builds > reference_builds);
}
void tail_membership() {
    CacheDefaults::LinkWindows small, large;
    small.lot_window_bytes = 96;
    large.lot_window_bytes = 128 * 1024;
    source::detail::PositionTailSummary rows(small), reference(large);
    std::vector<Trade> trades(256);
    const auto read = [&](std::size_t i) -> const Trade& { return trades.at(i); };
    for (auto* summary : {&rows, &reference}) {
        summary->begin_position(1, 0, 0, read);
        for (std::size_t i = 0; i < trades.size(); ++i) {
            auto& trade = trades[i];
            trade.entry_incarnation = i + 1;
            trade.is_long = true;
            trade.qty = 0.25;
            trade.exit_time = 1;
            summary->open_origin(trade.entry_incarnation, true);
            summary->live_cohort(&trade, true);
            summary->live_cohort(&trade, true);
        }
        summary->observe(0, trades.size(), read);
        for (std::size_t i = 0; i < trades.size(); i += 4) {
            summary->retire_origin(i + 1);
            summary->live_cohort(&trades[i], false);
        }
    }
    // Charge both subtotals and handles after removals.
    REQUIRE(rows.lot_resident_bytes() <= small.lot_window_bytes);
    const auto query = [&](auto& summary) {
        std::size_t count = 0;
        double total = 0;
        const bool exact = summary.ancestry(true, [&](const auto& include) {
            summary.for_each_live_cohort([&](const void* row) {
                const auto id = static_cast<const Trade*>(row)->entry_incarnation;
                include(id);
                include(id);
                ++count;
            });
        }, total);
        // Quarter units have an exact certificate after a spill.
        REQUIRE(exact);
        return std::make_pair(count, total);
    };
    // Only the remaining unique handles contribute once per query.
    REQUIRE(query(rows) == std::make_pair(trades.size() * 3 / 4, 48.0));
    // The visit generation must also work on a second query.
    REQUIRE(query(rows) == query(reference));
}
void exit_versions() {
    namespace sd = source::detail;
    namespace pd = pineforge::detail;
    namespace no = native_order;
    CacheDefaults::LinkWindows small, large;
    small.exit_window_bytes = 31;
    small.owner_window_bytes = sizeof(Handle);
    large.exit_window_bytes = 512;
    large.owner_window_bytes = 128 * 1024;
    const no::RunIdentity run{"memlink", 7};
    std::vector<Handle> input;
    for (std::uint64_t i = 256; i > 0; --i) input.push_back({run, i});
    const auto read = [](void* opaque, std::uint64_t i, Handle& out) {
        out = static_cast<std::vector<Handle>*>(opaque)->at(i);
        return pd::ScratchStatus::ok;
    };
    const auto capture = [&](const CacheDefaults::LinkWindows& policy) {
        std::vector<std::byte> arena(1024 * 1024);
        pd::FixedMemoryScratchBacking backing({arena.data(), arena.size()}, 512);
        pd::CommandScratchStore store({2, 512, 1, 1, sd::exit_scratch_key_order(),
                                       pd::ScratchOpenMode::create_empty}, &backing);
        sd::ExitScratchVersionsProduction versions(store, policy);
        sd::ExitScratchContext context{store, run, &versions};
        no::Request request{no::Reduce{no::ExplicitUnits{1.0}}, "exit", std::string(9000, 'x')};
        request.owner = versions.freeze_openings(run, 1, input.size(), &input, read);
        const auto& binding = std::get<no::BindOpenings>(request.owner);
        // The owner cannot retain the input above its allowance.
        REQUIRE(binding.openings.capacity() * sizeof(Handle) <= policy.owner_window_bytes);
        REQUIRE(bool(binding.external_openings) == (input.size() > policy.owner_window_bytes / sizeof(Handle)));
        auto version = versions.pending(1, request, {}, std::string("key\0tail", 8));
        // The snapshot used during put has its own bounded prefix.
        REQUIRE(versions.binding_peak_bytes() <= policy.owner_window_bytes);
        struct Result {
            std::vector<std::byte> bytes;
            std::size_t peak = 0, text = 0;
            std::uint64_t elements = 0;
        } result;
        sd::visit_exit_payload(context, version, policy, &result,
            [](void* out, const sd::ExitPayloadPart& part) {
                auto& seen = *static_cast<Result*>(out);
                // Offsets cover the original positional record without gaps.
                REQUIRE(part.offset == seen.bytes.size());
                seen.bytes.insert(seen.bytes.end(), part.bytes.data, part.bytes.data + part.bytes.size);
                seen.peak = std::max(seen.peak, part.bytes.size);
                if (part.text) seen.text += part.bytes.size;
                if (part.element) seen.elements = std::max(seen.elements, *part.element + 1);
            });
        // A long field is delivered in bounded pieces.
        REQUIRE(result.peak <= policy.exit_window_bytes && result.text >= request.comment.size());
        // Every vector member has a record ordinal.
        REQUIRE(result.elements == input.size());
        pd::ScratchRecordInfo info{};
        // Compare against the store's own version.
        REQUIRE(store.point(version, info) == pd::ScratchStatus::ok);
        std::vector<std::byte> raw(info.value_bytes);
        // Read the entire owning payload as the byte oracle.
        REQUIRE(store.read(version, pd::ScratchField::value, 0, {raw.data(), raw.size()}) == pd::ScratchStatus::ok);
        // The visitor must deliver exactly the stored bytes.
        REQUIRE(result.bytes == raw);
        versions.release_scope(1);
        for (std::size_t i = 0; i < input.size(); ++i) {
            Handle handle;
            // Frozen membership outlives the scratch scope.
            REQUIRE(no::opening_at(binding.openings, binding.external_openings.get(), i, handle)
                    == pd::ScratchStatus::ok);
            // Do not sort the original membership.
            REQUIRE(handle == input[i]);
        }
        return result.bytes;
    };
    // The separately frozen external source emits the same bytes as inline input.
    REQUIRE(capture(small) == capture(large));
}
using Adapter = source::PineExecutionAdapter;
template<class Tag, auto Field> struct Access {
    friend auto member(Tag) { return Field; }
};
struct Legs { friend auto member(Legs); };
struct Entries { friend auto member(Entries); };
struct Commands { friend auto member(Commands); };
struct Shadows { friend auto member(Shadows); };
struct Requests { friend auto member(Requests); };
template struct Access<Legs, &Adapter::pending_bracket_legs_>;
template struct Access<Entries, &Adapter::pending_entries_>;
template struct Access<Commands, &Adapter::pending_same_bar_commands_>;
template struct Access<Shadows, &Adapter::source_shadow_pending_>;
template struct Access<Requests, &Adapter::pending_coof_requests_>;

void pending_snapshots() {
    const auto capture = [](std::size_t bytes) {
        CacheDefaults::LinkWindows policy;
        policy.snapshot_window_bytes = bytes;
        Adapter adapter;
        const auto exercise = [&](auto tag) {
            auto& rows = adapter.*member(tag);
            rows.configure(policy);
            for (unsigned i = 0; i < 80; ++i) {
                auto& row = rows.emplace_back();
                row.snapshot.source_id = std::string(125, 'x') + std::to_string(i);
                row.snapshot.command_ordinal = i;
                row.snapshot.market_cascade_depth = static_cast<std::uint8_t>(i);
                if constexpr (std::is_same_v<decltype(tag), Commands>) {
                    row.unbatched_snapshot = row.snapshot;
                    row.unbatched_request.emplace();
                    row.unbatched_context.current = i;
                }
            }
            rows.front().snapshot.source_id = "first";
            std::size_t seen = 0;
            for (const auto& row : rows) {
                // Keep raw order and a mutable front.
                REQUIRE(row.snapshot.command_ordinal == seen);
                // Preserve this digest field outside the version schema.
                REQUIRE(row.snapshot.market_cascade_depth == seen);
                // Check the text as well as the count.
                REQUIRE(row.snapshot.source_id == (seen ? std::string(125, 'x') + std::to_string(seen) : "first"));
                ++seen;
            }
            // Past slots cannot grow the queue's resident index.
            REQUIRE(rows.resident_bytes() <= bytes);
            // No truncation at overflow.
            REQUIRE(seen == 80);
        };
        exercise(Legs{});
        exercise(Entries{});
        exercise(Commands{});
        exercise(Shadows{});
        exercise(Requests{});
        BrokerStateHashSink sink;
        adapter.hash_state(sink);
        return sink.h;
    };
    // Compare all five spilled queues with the original in-memory rows.
    REQUIRE(capture(96) == capture(4 * 1024 * 1024));

    CacheDefaults::LinkWindows limited;
    limited.snapshot_payload_bytes = 4096;
    Adapter adapter;
    auto& shadows = adapter.*member(Shadows{});
    shadows.configure(limited);
    shadows.emplace_back().snapshot.comment.assign(limited.snapshot_payload_bytes + 1, 's');
    bool refused = false;
    try {
        BrokerStateHashSink sink;
        adapter.hash_state(sink);
    } catch (const RunFailureInfo& failure) {
        refused = failure.run_failure_code() == RunFailureCode::scratch_capacity_exceeded;
    }
    // A single oversized writable input is refused before publication.
    REQUIRE(refused);
}
struct Exposure { friend auto member(Exposure); };
template struct Access<Exposure, &Adapter::cohort_exposure_for>;

void cohort_handles() {
    CacheDefaults::LinkWindows small, large;
    small.roster_window_bytes = 96;
    large.roster_window_bytes = 128 * 1024;
    cohort_fixture::Facts rows(small), reference(large);
    for (auto* facts : {&rows, &reference}) {
        for (std::uint64_t i = 1; i <= 256; ++i) {
            const Handle h{{"cohort", 17}, 257 - i};
            facts->origins.push_back(h);
            facts->opened.push_back(h);
            facts->live_units_by_origin.emplace(i, i == 1 ? 1e20 : 0.125 * i);
        }
        facts->origins.push_back(facts->opened[0]);
        facts->live_units_by_origin.erase(13);
    }
    // The two windows share the roster allowance.
    REQUIRE(rows.opened.resident_bytes() + rows.live_units_by_origin.resident_bytes()
            <= small.roster_window_bytes);
    for (std::size_t i = 0; i < reference.opened.size(); ++i) {
        // Handles retain opening order, not sorted key order.
        REQUIRE(rows.opened[i] == reference.opened[i]);
    }
    Adapter adapter;
    const auto read = member(Exposure{});
    // Repeated terms, rounding and missing units agree after spilling.
    REQUIRE((adapter.*read)(rows) == (adapter.*read)(reference));
}
} // namespace

int main() {
    parked_runs();
    intent_statements();
    partition_eviction();
    tail_membership();
    exit_versions();
    pending_snapshots();
    cohort_handles();
}
