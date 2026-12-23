// test_issue_1519_halt_with_day_feed -- a sub-day request of the chart's own
// symbol on a run with a native daily feed completes the bucket a mid-day
// halt leaves open on the halt's last chart bar, not on the reopen bar.
//
// A "D" feed dates the chart's day partition: a session halted in the middle
// of a day and its reopen that evening are one daily bar there, which is the
// chart's own day for its D readers. A request's sub-day bucket is cut, fed
// and completed under that partition only when the chart's own bars date it
// or the session is night window first. Otherwise the session's last chart
// bar before the halt completes the bucket it leaves open, early closes
// included, as the reference platform does (measured 2026-09-05).
//
// The script the row stands for, on a 15-minute chart:
//   h4 = request.security(syminfo.tickerid, "240", close)
//
// Invented bars, session 1800-1600 UTC, every price 100, volume 1 a bar:
//   A  Mon 2031-03-03 18:00, 22 hours
//   B  Tue 03-04 18:00, halted at Wed 03-05 12:00 after 18 hours
//   C  Wed 03-05 18:00, the reopen on the halt's date, 22 hours
//   D  Thu 03-06 18:00, 2 hours
// The native daily feed holds three bars, stamped at the opens of A, B and D:
// B and C are one daily bar.
//
// The "240" grid of B starts at its open: 18:00, 22:00, 02:00, 06:00, 10:00.
// The halt cuts the 10:00 bucket after its 11:45 chart bar, whose close is
// the halt.
//
// Rows:
//   H1  the "240" bucket that opens Wed 10:00 completes on the 11:45 chart
//       bar, not on the 18:00 reopen bar
//   H2  the same where the run lists Wednesday's hours, 1800-1200
//   H3  a cfd without a list waits for the usual end of that bucket, 14:00.
//       No chart bar reaches it, so the 18:00 reopen bar completes it
// Their precondition: the whole 06:00 bucket completes on its own last chart
// bar, 09:45, so a completion is read on the chart bar whose input made it.

#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/pineforge.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

using namespace pineforge;

namespace {

int failures = 0;

#define CHECK(cond, tag) do { \
    if (!(cond)) { \
        std::printf("FAIL: %s (line %d)\n", (tag), __LINE__); \
        ++failures; \
    } \
} while (0)

constexpr std::int64_t kMinute = 60'000;
constexpr std::int64_t kBar = 15 * kMinute;
constexpr std::int64_t kHour = 60 * kMinute;

// Unix ms of a UTC civil date-time (days_from_civil).
std::int64_t utc_ms(int y, int m, int d, int h = 0, int mi = 0) {
    y -= (m <= 2);
    const long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153u * static_cast<unsigned>(m + (m > 2 ? -3 : 9)) + 2) / 5
        + static_cast<unsigned>(d) - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const long days = era * 146097L + static_cast<long>(doe) - 719468L;
    return (static_cast<std::int64_t>(days) * 86400 + h * 3600 + mi * 60) * 1000;
}

// One lookahead_off "240" evaluator of the chart's own symbol. Each completed
// bucket is kept once, with the chart bar on which it is read: an input bar
// reaches the request before the chart bar it belongs to runs.
class RequestedBucketHarness : public pineforge::source::PineStrategyHost {
public:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "240", input_tf_, false, false);
    }
    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0 || !is_complete) return;
        if (!completed_opens.empty() && completed_opens.back() == bar.timestamp) return;
        completed_opens.push_back(bar.timestamp);
    }
    void on_source_bar(const Bar& bar) override {
        while (read_on.size() < completed_opens.size()) read_on.push_back(bar.timestamp);
    }

    std::vector<std::int64_t> completed_opens;
    std::vector<std::int64_t> read_on;
};

void append_session(std::vector<Bar>& bars, std::int64_t open_ms, int hours) {
    for (std::int64_t t = open_ms; t < open_ms + hours * kHour; t += kBar) {
        bars.push_back(Bar{100.0, 100.0, 100.0, 100.0, 1.0, t});
    }
}

// The chart bar on which the bucket that opens at `open_ms` completes. A
// bucket never read complete is a failed precondition, reported as such and
// never as a match.
void check_read_on(const RequestedBucketHarness& h, const char* what, std::int64_t open_ms,
                   std::int64_t want_ms) {
    for (std::size_t i = 0; i < h.completed_opens.size() && i < h.read_on.size(); ++i) {
        if (h.completed_opens[i] != open_ms) continue;
        if (h.read_on[i] != want_ms) {
            std::printf("FAIL: %s: completes on the chart bar %lld minutes after its open, "
                        "want %lld\n", what,
                        static_cast<long long>((h.read_on[i] - open_ms) / kMinute),
                        static_cast<long long>((want_ms - open_ms) / kMinute));
            ++failures;
        }
        return;
    }
    std::printf("FAIL: %s NOT COMPARED: no completed bucket opens at %lld (%zu read)\n",
                what, static_cast<long long>(open_ms), h.completed_opens.size());
    ++failures;
}

const std::int64_t kOpenA = utc_ms(2031, 3, 3, 18);
const std::int64_t kOpenB = utc_ms(2031, 3, 4, 18);
const std::int64_t kReopen = utc_ms(2031, 3, 5, 18);
const std::int64_t kOpenD = utc_ms(2031, 3, 6, 18);
const std::int64_t kHaltBucket = utc_ms(2031, 3, 5, 10);

// The run with the native daily feed's partition.
void test_halt_with_day_feed(const char* row, const char* type, bool listed, std::int64_t want_ms) {
    const int before = failures;
    std::vector<Bar> chart;
    append_session(chart, kOpenA, 22);
    append_session(chart, kOpenB, 18);
    append_session(chart, kReopen, 22);
    append_session(chart, kOpenD, 2);
    // B and the reopen are one daily bar: no stamp at the reopen.
    const std::vector<Bar> daily = {Bar{100.0, 100.0, 100.0, 100.0, 88.0, kOpenA},
                                    Bar{100.0, 100.0, 100.0, 100.0, 160.0, kOpenB},
                                    Bar{100.0, 100.0, 100.0, 100.0, 8.0, kOpenD}};
    RequestedBucketHarness h;
    strategy_set_syminfo_timezone(static_cast<pf_strategy_t>(&h), "UTC");
    strategy_set_syminfo_session(static_cast<pf_strategy_t>(&h), "1800-1600");
    strategy_set_syminfo_type(static_cast<pf_strategy_t>(&h), type);
    CHECK(!listed || h.add_session_correction(20310305, "1800-1200"), "the listed hours are accepted");
    CHECK(h.set_native_security_feed("D", daily.data(), static_cast<int>(daily.size())),
          "the native daily feed is attached");
    h.run(chart.data(), static_cast<int>(chart.size()), "15", "15", false, 4,
          MagnifierDistribution::ENDPOINTS);
    CHECK(h.last_error().empty(), "the run succeeds");
    if (!h.last_error().empty()) std::printf("   engine error: %s\n", h.last_error().c_str());
    CHECK(h.chart_day_partition_installed(), "the run has the daily feed's partition");

    // Precondition: the whole 06:00 bucket completes on its 09:45 chart bar.
    check_read_on(h, "precondition, the whole 06:00 bucket", kHaltBucket - 4 * kHour,
                  kHaltBucket - kBar);
    check_read_on(h, row, kHaltBucket, want_ms);
    std::printf("test_halt_with_day_feed, %s: %s\n", row, failures > before ? "FAIL" : "ok");
}

}  // namespace

int main() {
    // The 11:45 chart bar, the last before the halt, completes the 10:00 bucket;
    // the 18:00 reopen bar is one session late.
    const std::int64_t halt = kHaltBucket + 7 * kBar;
    test_halt_with_day_feed("H1, the bucket the halt cuts short", "futures", false, halt);
    test_halt_with_day_feed("H2, the same with a list", "futures", true, halt);
    test_halt_with_day_feed("H3, a cfd without a list", "cfd", false, kReopen);
    if (failures) {
        std::printf("%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("test_issue_1519_halt_with_day_feed passed.\n");
    return 0;
}
