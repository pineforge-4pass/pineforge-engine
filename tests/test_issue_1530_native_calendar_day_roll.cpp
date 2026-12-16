// Fixed native grids start at the symbol's first window.
// The owned bars are 15-minute bars from the first trade through the close.
// The script grid is 240 minutes.
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/native_calendar_memo.hpp"

using namespace pineforge;

namespace {

int tests_passed = 0;
int tests_failed = 0;

#define CHECK(expr)                                                            \
    do {                                                                       \
        if (!(expr)) {                                                         \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);    \
            ++tests_failed;                                                    \
        } else {                                                               \
            ++tests_passed;                                                    \
        }                                                                      \
    } while (0)

#define CHECK_EQ_MS(actual, expected)                                           \
    do {                                                                       \
        const int64_t _a = (actual), _e = (expected);                           \
        if (_a != _e) {                                                        \
            std::printf("  FAIL  %s:%d  %s == %s  (got %lld, want %lld)\n",    \
                        __FILE__, __LINE__, #actual, #expected,               \
                        (long long)_a, (long long)_e);                         \
            ++tests_failed;                                                    \
        } else {                                                               \
            ++tests_passed;                                                    \
        }                                                                      \
    } while (0)

int64_t utc_ms(int y, int m, int d, int h = 0, int mi = 0) {
    y -= (m <= 2);
    const long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153u * static_cast<unsigned>(m + (m > 2 ? -3 : 9)) + 2) / 5
        + static_cast<unsigned>(d - 1);
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const long days = era * 146097L + static_cast<long>(doe) - 719468L;
    return (static_cast<int64_t>(days) * 86400 + h * 3600 + mi * 60) * 1000;
}

const std::string kZone = "America/New_York";
const std::string kSession = "1800-1700";
const std::string kDayRollKey = "day_starts_before_first_trade";
const int64_t k15m = 15 * 60 * 1000;
const int64_t kFirstBar = utc_ms(2025, 6, 1, 22, 0);
const int64_t kLastBar = kFirstBar + 91 * k15m;

struct Reading {
    bool seen = false;
    int64_t first_open = 0;
    int64_t last_open = 0;
    int64_t last_end = 0;
};

struct DayRollHost : public source::PineStrategyHost {
    DayRollHost()
        : calendar_(*native_calendar::parse_session(kSession, kZone)),
          input_tf_(*native_calendar::parse_timeframe("15")),
          script_tf_(*native_calendar::parse_timeframe("240")) {}

    Reading reading;
    native_calendar::SessionCalendar calendar_;
    native_calendar::Timeframe input_tf_;
    native_calendar::Timeframe script_tf_;

    void on_source_bar(const Bar& bar) override {
        if (bar.timestamp != kFirstBar && bar.timestamp != kLastBar) return;
        auto& memo = native_calendar::window_calendar_memo(calendar_);
        const auto interval = native_calendar::interval_containing(
            calendar_, script_tf_, input_tf_, bar.timestamp, memo);
        if (!interval) return;
        if (bar.timestamp == kFirstBar) {
            reading.seen = true;
            reading.first_open = interval->open_ms;
        } else {
            reading.last_open = interval->open_ms;
            // The fixed grid has a full step even when trading ends inside it.
            CHECK_EQ_MS(interval->next_period_open_ms, interval->open_ms + 240 * 60000);
            reading.last_end = interval->last_traded_close_ms;
        }
    }

    bool run_day() {
        reading = {};
        std::vector<Bar> bars;
        bars.reserve(92);
        for (int i = 0; i < 92; ++i) {
            Bar bar;
            bar.timestamp = kFirstBar + i * k15m;
            bar.open = 100.0;
            bar.high = 101.0;
            bar.low = 99.0;
            bar.close = 100.0;
            bar.volume = 1.0;
            bars.push_back(bar);
        }
        run(bars.data(), static_cast<int>(bars.size()), "15", "15");
        return last_error().empty() && reading.seen && reading.last_open != 0;
    }

    bool run_with_day_roll(double value) {
        set_syminfo_timezone(kZone);
        set_syminfo_session(kSession);
        set_syminfo_metadata(kDayRollKey, value);
        return run_day();
    }

    bool run_unset() {
        return run_with_day_roll(std::numeric_limits<double>::quiet_NaN());
    }
};

// The same symbol hours give the same first and last cells on every run.
void check_exchange_grid(const DayRollHost& host) {
    CHECK_EQ_MS(host.reading.first_open, kFirstBar);
    CHECK_EQ_MS(host.reading.last_open, utc_ms(2025, 6, 2, 18, 0));
    CHECK_EQ_MS(host.reading.last_end, utc_ms(2025, 6, 2, 21, 0));
}

void test_grid_on_fresh_hosts() {
    for (double setting : {0.0, 1.0}) {
        DayRollHost host;
        CHECK(host.run_with_day_roll(setting));
        check_exchange_grid(host);
    }
    DayRollHost host;
    CHECK(host.run_unset());
    check_exchange_grid(host);
}

void test_grid_on_reused_host() {
    DayRollHost host;
    CHECK(host.run_with_day_roll(0.0));
    check_exchange_grid(host);
    CHECK(host.run_with_day_roll(1.0));
    check_exchange_grid(host);
    CHECK(host.run_unset());
    check_exchange_grid(host);
}

}  // namespace

int main() {
    std::printf("=== Issue #1530: native calendar day roll ===\n\n");
    test_grid_on_fresh_hosts();
    test_grid_on_reused_host();
    std::printf("\n=== Results: %d passed, %d failed ===\n", tests_passed, tests_failed);
    return tests_failed > 0 ? 1 : 0;
}
