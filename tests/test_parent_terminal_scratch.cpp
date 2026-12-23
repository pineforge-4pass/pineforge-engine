// The journal keeps its newest events in memory and writes the older ones to
// its file in pages. A long run reserves no more than what stays in memory, the
// journal holds four pages at one time that it has read back, and an event comes
// back as it was written, also one that fills a page or needs two of them.
#include "native_order_full_fold.hpp"

#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <type_traits>
#include <variant>

namespace {
using namespace pineforge;
namespace no = native_order;

int failures = 0;
#define CHECK(condition) do {                                                  \
    if (!(condition)) {                                                        \
        ++failures;                                                            \
        std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition);  \
    }                                                                          \
} while (false)

std::size_t peak_bytes = 0;
void record_bytes(std::size_t) {
    peak_bytes = std::max(peak_bytes, global_allocation::live_bytes);
}

// Mirrors JournalStore's private constants; the event value itself is public.
constexpr std::size_t kJournalMaxResident = 2048;
constexpr std::size_t kJournalChunk = 32;
constexpr std::size_t kJournalSpillPageBytes = 32768;
// JournalStore::cache has four decoded slots; SpillStorage::read has four buffers.
// exercise_reload_control counts the decoded storage slots through history_at.
constexpr std::size_t kJournalCacheSlots = 4;

// GNU make_shared: one vptr and two uint32_t reference counts. Other standard
// libraries retain the prior conservative control-block/rounding allowance.
#if defined(__GLIBCXX__)
constexpr auto kSharedControlBytes = sizeof(void*) + 2 * sizeof(std::uint32_t);
#else
constexpr auto kSharedControlAlignment = alignof(std::max_align_t);
constexpr auto kSharedControlBytes =
    (2 * sizeof(void*) + sizeof(std::size_t) + kSharedControlAlignment - 1)
    / kSharedControlAlignment * kSharedControlAlignment;
#endif
constexpr auto kDefinitionAllocationBytes = sizeof(no::RequestDefinition) + kSharedControlBytes;

std::size_t reserve_bytes(std::size_t expected_events) {
    no::WorkingRequestCore core{no::RunIdentity{"journal-reserve", 1}};
    core.reset(no::RunIdentity{"journal-reserve", 1});
    peak_bytes = 0;
    global_allocation::live_bytes = 0;
    global_allocation::on_recorded = record_bytes;
    global_allocation::recording = true;
    core.reserve(expected_events);
    global_allocation::recording = false;
    global_allocation::on_recorded = nullptr;
    return peak_bytes;
}

// Both numbers lie above the cap. Without it they would need a different number
// of chunks.
void exercise_reserve() {
    reserve_bytes(kJournalMaxResident + 1); // whatever a process allocates only once
    const auto first = reserve_bytes(kJournalMaxResident + 2 * kJournalChunk);
    const auto second = reserve_bytes(kJournalMaxResident + 2 * kJournalChunk + 2);
    CHECK(first >= kJournalMaxResident * sizeof(std::optional<no::CommandEvent>));
    CHECK(first == second);
}

void exercise_reload_control() {
    constexpr auto page_count = kJournalCacheSlots + 2;
    constexpr auto definition_count = page_count * kJournalChunk;
    const no::Request request{no::Transact{1.0}, "root", ""};
    const no::Request filler{no::Transact{0.0}, "filler", ""};
    // One definition for each decoded event. Bound both of its texts by the
    // largest capacity of these strings, including terminators, even where
    // short-string storage is already included in sizeof(definition).
    const auto label_capacity = std::max(request.label.capacity(), filler.label.capacity());
    const auto comment_capacity = std::max(request.comment.capacity(), filler.comment.capacity());
    const auto reload_budget_bytes = kJournalCacheSlots * kJournalChunk
        * (kDefinitionAllocationBytes + label_capacity + 1 + comment_capacity + 1);
    // A fifth full decoded page must exceed this budget.
    CHECK(reload_budget_bytes < (kJournalCacheSlots + 1) * kJournalChunk * sizeof(no::RequestDefinition));
    no::WorkingRequestCore core{no::RunIdentity{"x08-reload-control", 1}};
    core.reset(no::RunIdentity{"x08-reload-control", 1});
    core.reserve(kJournalMaxResident + definition_count);
    std::uint64_t incarnation = 1, ordinal = 1;
    for (std::size_t index = 0; index < definition_count; ++index)
        CHECK(core.submit(request, 0, incarnation, ordinal).status == no::SubmitStatus::Accepted);
    CHECK(core.history_end() == definition_count);
    CHECK(core.live().size() == definition_count);
    std::array<std::uintptr_t, definition_count> resident_addresses{};
    std::array<std::uint64_t, definition_count> values{};
    for (std::size_t index = 0; index < definition_count; ++index) {
        const auto& event = core.history_at(index);
        resident_addresses[index] = reinterpret_cast<std::uintptr_t>(&event);
        values[index] = full_fold::value(event);
    }
    while (core.history_end() < kJournalMaxResident)
        CHECK(core.submit(filler, 0, incarnation, ordinal).status == no::SubmitStatus::Rejected);

    // The next append spills [0,32); every further 32 appends spills another
    // chunk in JournalStore::spill_front_chunk. Do not read any spilled row until
    // recording: all six distinct pages must be cold. Below, verify that each
    // entire chunk moved into one contiguous decoded CommandEvent vector.
    std::array<std::size_t, page_count> page_positions{};
    for (std::size_t page = 0; page < page_count; ++page) {
        page_positions[page] = page * kJournalChunk;
        const auto spill_end = kJournalMaxResident + page_positions[page] + 1;
        while (core.history_end() < spill_end)
            CHECK(core.submit(filler, 0, incarnation, ordinal).status == no::SubmitStatus::Rejected);
        CHECK(core.history_end() == spill_end);
    }
    CHECK(core.history_base() == 0);
    CHECK(core.history_end() == kJournalMaxResident + (page_count - 1) * kJournalChunk + 1);
    std::array<std::uintptr_t, page_count> decoded_addresses{};
    std::size_t spilled_pages = 0, distinct_reloads = 0, observed_slots = 0;
    const auto allocations_before = global_allocation::allocations;
    peak_bytes = 0;
    global_allocation::live_bytes = 0;
    global_allocation::on_recorded = record_bytes;
    global_allocation::recording = true;
    for (std::size_t page = 0; page < page_count; ++page) {
        const auto first = page_positions[page];
        decoded_addresses[page] = reinterpret_cast<std::uintptr_t>(&core.history_at(first));
        bool full_spilled_page = true;
        for (std::size_t offset = 0; offset < kJournalChunk; ++offset) {
            const auto position = first + offset;
            const auto& event = core.history_at(position);
            const auto address = reinterpret_cast<std::uintptr_t>(&event);
            const bool moved = address != resident_addresses[position];
            const bool contiguous =
                address == decoded_addresses[page] + offset * sizeof(no::CommandEvent);
            const bool accepted = std::holds_alternative<no::AcceptedEvent>(event);
            const bool unchanged = full_fold::value(event) == values[position];
            CHECK(moved && contiguous && accepted && unchanged);
            full_spilled_page = full_spilled_page && moved && contiguous && accepted && unchanged;
        }
        if (full_spilled_page) {
            ++spilled_pages;
            const auto previous = page_positions.begin() + static_cast<std::ptrdiff_t>(page);
            if (std::find(page_positions.begin(), previous, first) == previous) ++distinct_reloads;
        }
        const auto previous = decoded_addresses.begin() + static_cast<std::ptrdiff_t>(page);
        if (std::find(decoded_addresses.begin(), previous, decoded_addresses[page]) == previous)
            ++observed_slots;
    }
    global_allocation::recording = false;
    global_allocation::on_recorded = nullptr;
    const auto measured_reload_peak = peak_bytes;
    const auto allocations = global_allocation::allocations - allocations_before;
    CHECK(spilled_pages == page_count);
    CHECK(distinct_reloads == spilled_pages && distinct_reloads > kJournalCacheSlots);
    CHECK(observed_slots == kJournalCacheSlots);
    CHECK(allocations >= distinct_reloads * kJournalChunk);
    CHECK(measured_reload_peak >= kJournalCacheSlots * kJournalChunk * sizeof(no::RequestDefinition));
    CHECK(measured_reload_peak <= reload_budget_bytes);
}

void exercise_limits() {
    // Match SaveAr, not sizeof(Request): each variant has a uint32_t tag,
    // strings have uint64_t lengths, empty alternatives still write sizeof(T),
    // and each absent optional / present definition writes a one-byte flag.
    // These accepted requests have no predecessor, root or kept binding.
    static_assert(std::is_trivially_copyable_v<no::RequestHandle>
                  && std::is_trivially_copyable_v<no::Birth>);
    constexpr auto tag = sizeof(std::uint32_t);
    constexpr auto flag = sizeof(unsigned char);
    constexpr auto request_bytes =
        tag + sizeof(no::Transact) + 2 * sizeof(std::uint64_t)
        + tag + sizeof(no::Market) + tag + sizeof(no::ImmediateRemaining)
        + tag + sizeof(no::Independent) + tag + sizeof(no::NoGroup)
        + tag + sizeof(no::Absolute) + 2 * sizeof(std::uint64_t);
    constexpr auto accepted_bytes =
        tag + sizeof(std::uint64_t) + flag + sizeof(no::RequestHandle) + request_bytes
        + sizeof(no::Birth) + flag + sizeof(no::RequestOrigin) + flag
        + sizeof(std::uint64_t) + flag + sizeof(no::CommandSurface);
    static_assert(accepted_bytes < kJournalSpillPageBytes);
    constexpr auto under_label = kJournalSpillPageBytes - accepted_bytes - 1;
    constexpr auto exact_label = kJournalSpillPageBytes - accepted_bytes;
    constexpr auto over_label = kJournalSpillPageBytes - accepted_bytes + 1;
    const no::Request filler{no::Transact{0.0}, "filler", ""};
    {
        no::WorkingRequestCore core{no::RunIdentity{"x08-limits-fit", 1}};
        core.reset(no::RunIdentity{"x08-limits-fit", 1});
        core.reserve(kJournalMaxResident + 64);
        std::uint64_t incarnation = 1, ordinal = 1;
        const no::Request under{no::Transact{1.0}, std::string(under_label, 'u'), ""};
        const no::Request exact{no::Transact{1.0}, std::string(exact_label, 'e'), ""};
        CHECK(core.submit(under, 0, incarnation, ordinal).status == no::SubmitStatus::Accepted);
        CHECK(core.submit(exact, 0, incarnation, ordinal).status == no::SubmitStatus::Accepted);
        while (core.history_end() < kJournalMaxResident)
            CHECK(core.submit(filler, 0, incarnation, ordinal).status
                  == no::SubmitStatus::Rejected);
        std::array<std::uint64_t, kJournalChunk + 1> values{}, ordinals{};
        std::array<std::uintptr_t, kJournalChunk + 1> addresses{};
        for (std::size_t index = 0; index < values.size(); ++index) {
            const auto& event = core.history_at(index);
            values[index] = full_fold::value(event);
            ordinals[index] = std::visit([](const auto& row) { return row.ordinal; }, event);
            addresses[index] = reinterpret_cast<std::uintptr_t>(&event);
        }
        // Successive appends must spill pages [0,1), [1,2), then [2,32).
        // The first two pages cannot include even the following event's tag.
        for (std::size_t step = 0; step < 3; ++step) {
            CHECK(core.submit(filler, 0, incarnation, ordinal).status
                  == no::SubmitStatus::Rejected);
            CHECK(core.history_end() == kJournalMaxResident + step + 1);
            CHECK(reinterpret_cast<std::uintptr_t>(&core.history_at(step)) != addresses[step]);
            if (step < 2)
                CHECK(reinterpret_cast<std::uintptr_t>(&core.history_at(step + 1))
                      == addresses[step + 1]);
        }
        for (std::size_t index = 0; index < values.size(); ++index) {
            CHECK(full_fold::value(core.history_at(index)) == values[index]);
            const auto* found = core.event_at(no::EventId{core.identity(), ordinals[index]});
            CHECK(found && full_fold::value(*found) == values[index]);
        }
        const auto& under_read = std::get<no::AcceptedEvent>(core.history_at(0));
        const auto& exact_read = std::get<no::AcceptedEvent>(core.history_at(1));
        CHECK(under_read.request().label == under.label);
        CHECK(exact_read.request().label == exact.label);

        // Retire at a short-page boundary, inside the remaining chunk, then
        // through every spilled row. A new spill reuses page number zero.
        CHECK(core.retire_history(ordinals[0]) == 1);
        CHECK(core.history_base() == 1);
        CHECK(!core.event_at(no::EventId{core.identity(), ordinals[0]}));
        CHECK(full_fold::value(core.history_at(1)) == values[1]);
        CHECK(core.retire_history(ordinals[15]) == 15);
        CHECK(core.history_base() == 16);
        CHECK(full_fold::value(core.history_at(16)) == values[16]);
        CHECK(core.retire_history(ordinals[kJournalChunk - 1]) == kJournalChunk - 16);
        CHECK(core.history_base() == kJournalChunk);
        CHECK(full_fold::value(core.history_at(kJournalChunk)) == values[kJournalChunk]);
        for (std::size_t index = 0; index < kJournalChunk - 2; ++index)
            CHECK(core.submit(filler, 0, incarnation, ordinal).status
                  == no::SubmitStatus::Rejected);
        CHECK(reinterpret_cast<std::uintptr_t>(&core.history_at(kJournalChunk))
              != addresses[kJournalChunk]);
        CHECK(full_fold::value(core.history_at(kJournalChunk)) == values[kJournalChunk]);
        const auto* found = core.event_at(no::EventId{core.identity(), ordinals[kJournalChunk]});
        CHECK(found && full_fold::value(*found) == values[kJournalChunk]);
    }
    {
        no::WorkingRequestCore core{no::RunIdentity{"x08-limits-spanning", 1}};
        core.reset(no::RunIdentity{"x08-limits-spanning", 1});
        core.reserve(kJournalMaxResident + 64);
        std::uint64_t incarnation = 1, ordinal = 1;
        const no::Request over{no::Transact{1.0}, std::string(over_label, 'o'), ""};
        const auto accepted = core.submit(over, 0, incarnation, ordinal);
        CHECK(accepted.status == no::SubmitStatus::Accepted);
        while (core.history_end() < kJournalMaxResident)
            CHECK(core.submit(filler, 0, incarnation, ordinal).status
                  == no::SubmitStatus::Rejected);
        const auto over_value = full_fold::value(core.history_at(0));
        const auto before_end = core.history_end();
        const auto before_incarnation = incarnation, before_ordinal = ordinal;
        std::array<std::uintptr_t, kJournalChunk> addresses{};
        for (std::size_t index = 0; index < addresses.size(); ++index)
            addresses[index] = reinterpret_cast<std::uintptr_t>(&core.history_at(index));
        // expectation corrected: spill EFBIG -> one published filler, because
        // this page-plus-one event now spans two transfers of its own.
        const auto appended = core.submit(filler, 0, incarnation, ordinal);
        CHECK(appended.status == no::SubmitStatus::Rejected && appended.event_ordinal == before_ordinal);
        CHECK(core.history_end() == before_end + 1 && core.history_base() == 0);
        CHECK(incarnation == before_incarnation && ordinal == before_ordinal + 1);
        CHECK(reinterpret_cast<std::uintptr_t>(&core.history_at(0)) != addresses[0]);
        CHECK(full_fold::value(core.history_at(0)) == over_value);
        CHECK(std::get<no::AcceptedEvent>(core.history_at(0)).request().label == over.label);
        for (std::size_t index = 1; index < addresses.size(); ++index)
            CHECK(reinterpret_cast<std::uintptr_t>(&core.history_at(index)) == addresses[index]);

        // Retire the spanning event, then spill/read the surviving chunk prefix.
        const auto survivor = full_fold::value(core.history_at(1));
        CHECK(core.retire_history(accepted.event_ordinal) == 1);
        CHECK(!core.event_at(no::EventId{core.identity(), accepted.event_ordinal}));
        CHECK(core.submit(filler, 0, incarnation, ordinal).status
              == no::SubmitStatus::Rejected);
        CHECK(core.history_base() == 1 && core.history_end() == before_end + 2);
        CHECK(incarnation == before_incarnation && ordinal == before_ordinal + 2);
        CHECK(reinterpret_cast<std::uintptr_t>(&core.history_at(1)) != addresses[1]);
        CHECK(full_fold::value(core.history_at(1)) == survivor);
    }
}
}  // namespace

int main() {
    exercise_reserve();
    exercise_reload_control();
    exercise_limits();
    std::printf("%s journal pages (%d failures)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
