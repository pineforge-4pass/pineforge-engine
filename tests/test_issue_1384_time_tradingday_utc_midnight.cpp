#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
using namespace pineforge;
constexpr std::int64_t hour = 3'600'000, day = 24 * hour;
constexpr auto wednesday = native_calendar::native_civil_days(2030, 1, 16) * day;

struct Reading {
    std::int64_t bar, stamp;
};

class Clock final : public source::PineStrategyHost {
public:
    explicit Clock(const char* session) {
        set_syminfo_session(session);
        set_syminfo_timezone("Etc/GMT-8");
    }

    void on_source_bar(const Bar& bar) override {
        const auto stamp = pine_time_tradingday(bar.timestamp, syminfo_.session, syminfo_.timezone);
        readings.push_back({bar.timestamp, stamp});
    }
    std::vector<Reading> readings;
};

bool check(const char* row, const char* session, bool all_day) {
    // Local Tuesday 16:00, Wednesday 02:00 and Wednesday 09:00, at UTC+8.
    const std::int64_t times[] = {wednesday - 16 * hour, wednesday - 6 * hour, wednesday + hour};
    const Bar bars[] = {{8, 9, 7, 8, 1, times[0]}, {9, 10, 8, 9, 1, times[1]},
                        {9, 11, 8, 10, 1, times[2]}};
    Clock clock(session);
    clock.run(bars, 3, "15", "15");
    if (clock.last_run_status() || !clock.last_error().empty() || clock.readings.size() != 3) {
        std::printf("%s NOT COMPARED: status=%d error='%s' bars=%zu; want 0, '', 3\n",
                    row, clock.last_run_status(), clock.last_error().c_str(),
                    clock.readings.size());
        return false;
    }
    bool ok = true;
    for (int i = 0; i < 3; ++i) {
        const auto& got = clock.readings[i];
        if (got.bar != times[i]) {
            std::printf("%s NOT COMPARED: bar %d at %lld; want %lld\n", row, i,
                        (long long)got.bar, (long long)times[i]);
            return false;
        }
        // The split session ends Wednesday. The all-day clock already uses each bar's UTC date.
        const auto want = all_day && i < 2 ? wednesday - day : wednesday;
        std::printf("%s %s bar %d: trading day %lld; want %lld\n", row,
                    got.stamp == want ? "PASS" : "FAIL", i, (long long)got.stamp, (long long)want);
        ok &= got.stamp == want;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = check("two legs", "1500-0500,0845-1345", false);
    ok &= check("two legs with weekdays", "1500-0500,0845-1345:23456", false);
    ok &= check("all day", "24x7", true);
    return ok ? 0 : 1;
}
