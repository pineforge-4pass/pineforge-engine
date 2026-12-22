// SPDX-License-Identifier: Apache-2.0
// The calendars that a thread keeps for session texts hold no more than the
// memory plan counts for them, however many texts a script makes up.
#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include "../src/memory_plan.hpp"
#include "../src/native_calendar_memo.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <string>

namespace pineforge::native_calendar {
inline namespace native_calendar_v2 {
void forget_interval_days() noexcept; // internal to native_calendar.cpp
}
} // namespace pineforge::native_calendar

namespace {
namespace heap = global_allocation;
namespace nc = pineforge::native_calendar;

constexpr std::size_t kLength = 64; // a usual text is no longer
constexpr std::int64_t kHour = 1704816000000LL; // a Tuesday, 11:00 in New York

// As many windows as the length holds, on listed days. The first window has
// 120 openings and 120 lengths, so 10,000 texts are all different.
std::string text(int i) {
    const int open = i % 120, close = open + 1 + i / 120;
    char out[kLength + 1];
    std::snprintf(out, sizeof out,
                  "%02d%02d-%02d%02d,0500-0600,0700-0800,0900-1000,1100-1200,1300-1400:2345",
                  open / 60, open % 60, close / 60, close % 60);
    return out;
}

// What the texts leave on the heap, at most, after any one of them.
bool held(const char* name, int texts, std::uint64_t counted) {
    nc::forget_interval_days();
    heap::live_bytes = 0;
    heap::recording = true;
    std::size_t used = 0;
    int read = 0;
    for (int i = 0; i < texts; ++i) {
        const auto* calendar = nc::window_mask_calendar(text(i), "America/New_York", kHour);
        if (calendar && nc::in_session(*calendar, kHour, nc::window_calendar_memo(*calendar))) ++read;
        used = std::max(used, heap::live_bytes);
    }
    nc::forget_interval_days();
    heap::recording = false;
    std::cout << name << " counted=" << counted << " used=" << used << " counted/used="
              << static_cast<double>(counted) / static_cast<double>(used) << '\n';
    if (read != texts) std::cerr << "NOT COMPARED " << read << " of " << texts << " texts hold the hour\n";
    else if (used > counted) std::cerr << "FAIL " << name << ": used=" << used << " expected at most "
                                       << counted << '\n';
    else return true;
    return false;
}
} // namespace

int main() {
    if (text(0).size() != kLength) {
        std::cerr << "NOT COMPARED the text has " << text(0).size() << " characters\n";
        return 1;
    }
    bool ok = held("10000 texts made at run time", 10000, nc::kept_calendar_bytes(kLength, true));
    ok &= held("64 texts of the script", 64, nc::kept_calendar_bytes(kLength, false));
    return ok ? 0 : 1;
}
