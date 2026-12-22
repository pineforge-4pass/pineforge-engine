// A thread keeps the calendars of the session texts it has asked for, and the
// number it keeps has a fixed upper limit. A text whose calendar has gone is
// worked out again, a calendar just lent outlasts the next 64 other texts, and
// a stored loan ends when calendars go.

#include "../src/native_calendar_memo.hpp"
#include "../src/timezone.hpp"

#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <string>

#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

namespace pineforge::native_calendar {
inline namespace native_calendar_v2 {
// Internal to native_calendar.cpp. Every part below starts from an empty list.
void forget_interval_days() noexcept;
}  // inline namespace native_calendar_v2
}  // namespace pineforge::native_calendar

namespace {

namespace nc = pineforge::native_calendar;

constexpr int kShortRun = 10;
constexpr int kLongRun = 10'000;
constexpr int kRound = 64;
constexpr long kMostKept = 2 * kRound;  // the present round and the one before

const std::string kZone = "UTC";
int failures = 0;

#define CHECK(condition) do {                                                  \
    if (!(condition)) {                                                        \
        std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition);      \
        ++failures;                                                            \
    }                                                                          \
} while (0)

// Live heap blocks by size. A kept calendar sits in one block with its days,
// so the live blocks of that size are the calendars kept.
constexpr std::size_t kSizes = 4096;
std::array<long, kSizes> live{};
std::size_t kept_block = 0;
long made = 0;
long most_live = 0;

void on_new(std::size_t size) {
    if (size >= kSizes) return;
    ++live[size];
    if (size != kept_block) return;
    ++made;
    most_live = std::max(most_live, live[size]);
}

void on_delete(std::size_t size) {
    if (size < kSizes) --live[size];
}

// More than 10,000 different texts: 1,400 openings, and windows of 1 to 8
// minutes that never reach midnight.
std::string text(int i) {
    const int open = i % 1400;
    const int close = open + 1 + i / 1400;
    char out[64];
    std::snprintf(out, sizeof out, "%02d%02d-%02d%02d",
                  open / 60, open % 60, close / 60, close % 60);
    return out;
}

// The largest block of which every new text leaves exactly one behind.
std::size_t find_kept_block() {
    nc::forget_interval_days();
    const auto before = live;
    for (int i = 0; i < kShortRun; ++i) (void)nc::kept_calendar(text(i), kZone);
    for (std::size_t size = kSizes; size-- > 0;)
        if (live[size] - before[size] == kShortRun) return size;
    return 0;
}

struct Kept {
    long now;
    long most;
};

Kept ask(int texts) {
    nc::forget_interval_days();
    const long before = live[kept_block];
    most_live = before;
    for (int i = 0; i < texts; ++i) {
        const auto wanted = text(i);
        const auto* calendar = nc::kept_calendar(wanted, kZone);
        CHECK(calendar != nullptr && calendar->literal() == wanted);
    }
    return {live[kept_block] - before, most_live - before};
}

void the_number_kept_has_a_limit() {
    const auto few = ask(kShortRun);
    const auto many = ask(kLongRun);
    std::printf("%d texts: %ld kept, %ld at most; %d texts: %ld kept, %ld at most\n",
                kShortRun, few.now, few.most, kLongRun, many.now, many.most);
    CHECK(few.now == kShortRun);
    CHECK(many.now <= kMostKept);
    CHECK(many.most <= kMostKept + 1);  // one more while the newest joins
}

void an_old_text_is_worked_out_again() {
    (void)ask(kLongRun);
    const auto first = text(0);
    const auto fresh = nc::parse_session(first, kZone);
    const long before = made;
    const auto* again = nc::kept_calendar(first, kZone);
    CHECK(made == before + 1);
    CHECK(fresh.has_value() && again != nullptr);
    if (!fresh || !again) return;
    CHECK(again->literal() == fresh->literal() && again->timezone() == fresh->timezone());
    CHECK(again->day_mask() == fresh->day_mask());
    CHECK(again->origin_minutes() == fresh->origin_minutes());
    CHECK(again->windows().size() == 1 && fresh->windows().size() == 1);
    if (again->windows().size() != 1 || fresh->windows().size() != 1) return;
    CHECK(again->windows()[0].start_minutes() == fresh->windows()[0].start_minutes());
    CHECK(again->windows()[0].end_minutes() == fresh->windows()[0].end_minutes());
}

void a_lent_calendar_outlasts_a_round() {
    nc::forget_interval_days();
    for (int i = 1; i < kRound; ++i) (void)nc::kept_calendar(text(i), kZone);
    // The last text to join a full round is the first to run out of time.
    const auto mine = text(0);
    const auto* const lent = nc::kept_calendar(mine, kZone);
    for (int i = 0; i < kRound; ++i) (void)nc::kept_calendar(text(kRound + i), kZone);
    const long before = made;
    CHECK(nc::kept_calendar(mine, kZone) == lent);
    CHECK(made == before);
    CHECK(lent != nullptr && lent->literal() == mine);
}

void a_stored_loan_ends_when_calendars_go() {
    nc::forget_interval_days();
    const pineforge::tz_util::ZoneRestoreScope run;
    pineforge::internal::CalendarBinding binding;
    const auto session = text(0);
    const auto borrow = [&] {
        const nc::CalendarUse use(binding, session, kZone);
        return nc::kept_calendar(session, kZone);
    };
    const auto* const lent = borrow();
    CHECK(lent != nullptr && binding.zoned == lent);
    for (int i = 1; i <= 3 * kRound; ++i) (void)nc::kept_calendar(text(i), kZone);
    const long before = made;
    const auto* const again = borrow();
    CHECK(made == before + 1);
    CHECK(again != nullptr && binding.zoned == again);
    CHECK(again != nullptr && again->literal() == session);
}

}  // namespace

int main() {
    global_allocation::on_recorded = on_new;
    global_allocation::on_released = on_delete;
    global_allocation::recording = true;
    kept_block = find_kept_block();
    CHECK(kept_block >= sizeof(nc::SessionCalendar));
    the_number_kept_has_a_limit();
    an_old_text_is_worked_out_again();
    a_lent_calendar_outlasts_a_round();
    a_stored_loan_ends_when_calendars_go();
    nc::forget_interval_days();
    global_allocation::recording = false;
    return failures == 0 ? 0 : 1;
}
