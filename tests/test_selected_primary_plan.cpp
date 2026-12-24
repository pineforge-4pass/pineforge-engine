// Selected primary planner fixtures (pineforge::plan_selected_primary).
//
// Every expected value below is derived by hand from the frozen planner
// semantics and the native consumer's grouping and seal rules. The native
// observed-counter equality and the OFF identity are covered by the consumer's
// own counters, never by this file.
//
// Black box through the public call only: rows in, plan out. The planner reads
// timestamps only, so the prices are inert. Clocks are UTC 24x7 except where a
// row says otherwise, so the expected groups are plain hour/minute arithmetic
// from kBase. The rows that need the host's tzdata say so.
//
// Group arithmetic used throughout (1m input unless stated): a group is a run
// of rows under one script interval; an input at the interval's last minute
// reaches the script's next period open and seals it; a later group's first
// row seals a pending one; a final window group neither rule seals is never
// executed and is not counted in window_script_bars, though its rows are in
// window_input_bars.

#include <pineforge/engine.hpp>
#include <pineforge/selected_window_plan.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using pineforge::Bar;
using pineforge::SelectedPlanRequest;
using pineforge::SelectedPlanStatus;
using pineforge::SelectedPrimaryPlan;

static_assert(std::is_same<decltype(&pineforge::plan_selected_primary),
                           SelectedPrimaryPlan (*)(const Bar*, std::size_t,
                                                   const SelectedPlanRequest&)>::value,
              "the frozen call signature");

int failures = 0;
const char* scenario = "initialization";

#define CHECK(condition) do {                                                  \
    if (!(condition)) {                                                        \
        ++failures;                                                            \
        std::fprintf(stderr, "FAIL [%s] %s:%d %s\n", scenario, __FILE__,      \
                     __LINE__, #condition);                                    \
    }                                                                          \
} while (0)

constexpr std::int64_t kMin = 60'000;
constexpr std::int64_t kHour = 60 * kMin;
constexpr std::int64_t kBase = 1'704'067'200'000;  // 2024-01-01T00:00:00Z, a Monday
constexpr std::int64_t kI53 = (std::int64_t{1} << 53) - 1;

Bar row_at(std::int64_t timestamp) { return Bar{100.0, 101.0, 99.0, 100.5, 10.0, timestamp}; }

void add_span(std::vector<Bar>& rows, std::int64_t from, std::int64_t until, std::int64_t step) {
    for (std::int64_t at = from; at < until; at += step) rows.push_back(row_at(at));
}

std::vector<Bar> span(std::int64_t from, std::int64_t until, std::int64_t step) {
    std::vector<Bar> rows;
    add_span(rows, from, until, step);
    return rows;
}

std::vector<Bar> rows_at(std::initializer_list<std::int64_t> timestamps) {
    std::vector<Bar> rows;
    for (const std::int64_t at : timestamps) rows.push_back(row_at(at));
    return rows;
}

SelectedPlanRequest make_request(std::int64_t start, std::int64_t end, std::int64_t fed_start,
                                 std::uint32_t preroll, const char* input_tf,
                                 const char* script_tf) {
    SelectedPlanRequest request{};
    request.start_ms = start;
    request.end_ms = end;
    request.fed_start_ms = fed_start;
    request.preroll_bars = preroll;
    request.input_tf = input_tf;
    request.script_tf = script_tf;
    request.chart_timezone = "UTC";
    request.engine_timezone = "UTC";
    request.session = "";
    return request;
}

SelectedPrimaryPlan plan_of(const std::vector<Bar>& rows, const SelectedPlanRequest& request) {
    return pineforge::plan_selected_primary(rows.data(), rows.size(), request);
}

struct Expect {
    std::uint64_t supplied_input = 0, supplied_script = 0, available = 0, used = 0;
    std::uint64_t trimmed = 0, trim_index = 0, fed_input = 0, fed_script = 0;
    std::uint64_t preroll_input = 0, window_input = 0, window_script = 0;
    std::int64_t trim_start = 0;
    std::optional<std::int64_t> preroll_first, preroll_last, supplied_first, supplied_last;
    std::optional<std::int64_t> fed_first, fed_last, window_first, window_last;
    bool shortfall = false;
    bool horizon = false;
    // The bound at which no chart bar opens, its time and the openings around it.
    int bound = -1;
    std::int64_t value = 0, previous = 0, next = 0;
};

void expect_ok(const SelectedPrimaryPlan& p, const Expect& x) {
    CHECK(p.status == SelectedPlanStatus::Ok);
    CHECK(p.option.empty());
    CHECK(p.bound == x.bound);
    CHECK(p.value_ms == x.value);
    CHECK(p.previous_boundary_ms == x.previous);
    CHECK(p.next_boundary_ms == x.next);
    CHECK(p.supplied_input_bars == x.supplied_input);
    CHECK(p.supplied_script_bars == x.supplied_script);
    CHECK(p.available_script_bars == x.available);
    CHECK(p.used_script_bars == x.used);
    CHECK(p.trimmed_script_bars == x.trimmed);
    CHECK(p.trim_index == x.trim_index);
    CHECK(p.fed_input_bars == x.fed_input);
    CHECK(p.fed_script_bars == x.fed_script);
    CHECK(p.preroll_input_bars == x.preroll_input);
    CHECK(p.window_input_bars == x.window_input);
    CHECK(p.window_script_bars == x.window_script);
    CHECK(p.trim_start_ms == x.trim_start);
    CHECK(p.preroll_first_bar_ms == x.preroll_first);
    CHECK(p.preroll_last_bar_ms == x.preroll_last);
    CHECK(p.supplied_first_data_ms == x.supplied_first);
    CHECK(p.supplied_last_data_ms == x.supplied_last);
    CHECK(p.fed_first_data_ms == x.fed_first);
    CHECK(p.fed_last_data_ms == x.fed_last);
    CHECK(p.window_first_data_ms == x.window_first);
    CHECK(p.window_last_data_ms == x.window_last);
    CHECK(p.shortfall == x.shortfall);
    CHECK(p.complete_pending_preroll_at_horizon == x.horizon);
    // The frozen equalities, independent of the expected values above.
    CHECK(p.supplied_input_bars == p.trim_index + p.fed_input_bars);
    CHECK(p.supplied_script_bars == p.available_script_bars + p.window_script_bars);
    CHECK(p.fed_input_bars == p.preroll_input_bars + p.window_input_bars);
    CHECK(p.fed_script_bars == p.used_script_bars + p.window_script_bars);
    CHECK(p.available_script_bars == p.used_script_bars + p.trimmed_script_bars);
}

void expect_refused(const SelectedPrimaryPlan& p, SelectedPlanStatus status, const char* option,
                    int bound = -1, std::int64_t value = 0, std::int64_t previous = 0,
                    std::int64_t next = 0) {
    CHECK(p.status == status);
    CHECK(p.option == option);
    CHECK(p.bound == bound);
    CHECK(p.value_ms == value);
    CHECK(p.previous_boundary_ms == previous);
    CHECK(p.next_boundary_ms == next);
    CHECK(p.supplied_input_bars == 0);
    CHECK(p.fed_input_bars == 0);
    CHECK(p.window_script_bars == 0);
    CHECK(!p.shortfall);
    CHECK(!p.complete_pending_preroll_at_horizon);
    CHECK(!p.preroll_first_bar_ms.has_value());
    CHECK(!p.supplied_first_data_ms.has_value());
}

// Rows 00:00..05:59 every minute (six hourly groups), T = 03:00, E = 06:00,
// F = 00:00, N = 2: hours 0-2 are before T, hours 3-5 are the window.
std::vector<Bar> full_six_hours() { return span(kBase, kBase + 6 * kHour, kMin); }

SelectedPlanRequest full_six_hours_request(std::uint32_t preroll) {
    return make_request(kBase + 3 * kHour, kBase + 6 * kHour, kBase, preroll, "1", "60");
}

Expect expect_full_six_hours_n2() {
    Expect x;
    x.supplied_input = 360;
    x.supplied_script = 6;  // 3 available + 3 window
    x.available = 3;
    x.used = 2;
    x.trimmed = 1;
    x.trim_index = 60;  // the first row of hour 1
    x.fed_input = 300;
    x.fed_script = 5;
    x.preroll_input = 120;
    x.window_input = 180;
    x.window_script = 3;
    x.trim_start = kBase + kHour;
    x.preroll_first = kBase + kHour;
    x.preroll_last = kBase + 2 * kHour;
    x.supplied_first = kBase;
    x.supplied_last = kBase + 6 * kHour - kMin;
    x.fed_first = kBase + kHour;
    x.fed_last = kBase + 6 * kHour - kMin;
    x.window_first = kBase + 3 * kHour;
    x.window_last = kBase + 6 * kHour - kMin;
    return x;
}

void fixture_full_1m_to_60m() {
    scenario = "1m to 60m, full span, N=2";
    const SelectedPrimaryPlan p = plan_of(full_six_hours(), full_six_hours_request(2));
    expect_ok(p, expect_full_six_hours_n2());
}

void fixture_n_zero() {
    scenario = "1m to 60m, N=0 keeps no pre-roll";
    const SelectedPrimaryPlan p = plan_of(full_six_hours(), full_six_hours_request(0));
    Expect x;
    x.supplied_input = 360;
    x.supplied_script = 6;
    x.available = 3;
    x.used = 0;
    x.trimmed = 3;
    x.trim_index = 180;  // the first row at T
    x.fed_input = 180;
    x.fed_script = 3;
    x.preroll_input = 0;
    x.window_input = 180;
    x.window_script = 3;
    x.trim_start = kBase + 3 * kHour;  // T itself
    x.supplied_first = kBase;
    x.supplied_last = kBase + 6 * kHour - kMin;
    x.fed_first = kBase + 3 * kHour;
    x.fed_last = kBase + 6 * kHour - kMin;
    x.window_first = kBase + 3 * kHour;
    x.window_last = kBase + 6 * kHour - kMin;
    expect_ok(p, x);
}

void fixture_n_above_available() {
    scenario = "1m to 60m, N=10 above the 3 available groups";
    const SelectedPrimaryPlan p = plan_of(full_six_hours(), full_six_hours_request(10));
    Expect x;
    x.supplied_input = 360;
    x.supplied_script = 6;
    x.available = 3;
    x.used = 3;
    x.trimmed = 0;
    x.trim_index = 0;
    x.fed_input = 360;
    x.fed_script = 6;
    x.preroll_input = 180;
    x.window_input = 180;
    x.window_script = 3;
    x.trim_start = kBase;
    x.preroll_first = kBase;
    x.preroll_last = kBase + 2 * kHour;
    x.supplied_first = kBase;
    x.supplied_last = kBase + 6 * kHour - kMin;
    x.fed_first = kBase;
    x.fed_last = kBase + 6 * kHour - kMin;
    x.window_first = kBase + 3 * kHour;
    x.window_last = kBase + 6 * kHour - kMin;
    x.shortfall = true;  // available < N
    expect_ok(p, x);
}

void fixture_full_1m_to_240m() {
    scenario = "1m to 240m, full span, N=3 above the 1 available group";
    const std::vector<Bar> rows = span(kBase, kBase + 12 * kHour, kMin);  // 720 rows
    const SelectedPlanRequest request =
        make_request(kBase + 4 * kHour, kBase + 12 * kHour, kBase, 3, "1", "240");
    Expect x;
    x.supplied_input = 720;
    x.supplied_script = 3;  // [00,04) before T, [04,08) and [08,12) in the window
    x.available = 1;
    x.used = 1;
    x.trimmed = 0;
    x.trim_index = 0;
    x.fed_input = 720;
    x.fed_script = 3;
    x.preroll_input = 240;
    x.window_input = 480;
    x.window_script = 2;
    x.trim_start = kBase;
    x.preroll_first = kBase;
    x.preroll_last = kBase;
    x.supplied_first = kBase;
    x.supplied_last = kBase + 12 * kHour - kMin;
    x.fed_first = kBase;
    x.fed_last = kBase + 12 * kHour - kMin;
    x.window_first = kBase + 4 * kHour;
    x.window_last = kBase + 12 * kHour - kMin;
    x.shortfall = true;
    expect_ok(plan_of(rows, request), x);
}

void fixture_sparse_1m_to_60m() {
    scenario = "1m to 60m, sparse: a missing hour, partial hours, F above the first slot";
    // Hour 1 minutes 00-29 (before T, left pending, sealed by the next group),
    // hour 2 absent (no group), hour 3 full, hour 4 minutes 10-12 (sealed by
    // hour 5's first row, not by its own last minute), hour 5 full.
    std::vector<Bar> rows;
    add_span(rows, kBase + kHour, kBase + kHour + 30 * kMin, kMin);
    add_span(rows, kBase + 3 * kHour, kBase + 4 * kHour, kMin);
    add_span(rows, kBase + 4 * kHour + 10 * kMin, kBase + 4 * kHour + 13 * kMin, kMin);
    add_span(rows, kBase + 5 * kHour, kBase + 6 * kHour, kMin);
    const SelectedPlanRequest request =
        make_request(kBase + 3 * kHour, kBase + 6 * kHour, kBase + kHour, 2, "1", "60");
    Expect x;
    x.supplied_input = 153;
    x.supplied_script = 4;  // 1 available + 3 window groups
    x.available = 1;
    x.used = 1;
    x.trimmed = 0;
    x.trim_index = 0;
    x.fed_input = 153;
    x.fed_script = 4;
    x.preroll_input = 30;
    x.window_input = 123;
    x.window_script = 3;
    x.trim_start = kBase + kHour;
    x.preroll_first = kBase + kHour;
    x.preroll_last = kBase + kHour;
    x.supplied_first = kBase + kHour;
    x.supplied_last = kBase + 6 * kHour - kMin;
    x.fed_first = kBase + kHour;
    x.fed_last = kBase + 6 * kHour - kMin;
    x.window_first = kBase + 3 * kHour;
    x.window_last = kBase + 6 * kHour - kMin;
    x.shortfall = true;  // 1 available < 2
    expect_ok(plan_of(rows, request), x);
}

void fixture_sparse_1m_to_240m() {
    scenario = "1m to 240m, sparse rows, last group sealed at 15:59, N=1 trims one group";
    // [00,04): 00:00 and 03:59 (sealed by its last minute); [04,08): 05:30
    // (pending, sealed by the next group); [08,12): 09:10 and 09:11 (sealed by
    // 13:00); [12,16): 13:00 and 15:59 (sealed by its last minute).
    const std::vector<Bar> rows = rows_at({kBase, kBase + 3 * kHour + 59 * kMin,
                                           kBase + 5 * kHour + 30 * kMin,
                                           kBase + 9 * kHour + 10 * kMin,
                                           kBase + 9 * kHour + 11 * kMin, kBase + 13 * kHour,
                                           kBase + 15 * kHour + 59 * kMin});
    const SelectedPlanRequest request =
        make_request(kBase + 8 * kHour, kBase + 16 * kHour, kBase, 1, "1", "240");
    Expect x;
    x.supplied_input = 7;
    x.supplied_script = 4;
    x.available = 2;
    x.used = 1;
    x.trimmed = 1;
    x.trim_index = 2;  // the first row of [04,08)
    x.fed_input = 5;
    x.fed_script = 3;
    x.preroll_input = 1;
    x.window_input = 4;
    x.window_script = 2;
    x.trim_start = kBase + 4 * kHour;
    x.preroll_first = kBase + 4 * kHour;
    x.preroll_last = kBase + 4 * kHour;
    x.supplied_first = kBase;
    x.supplied_last = kBase + 15 * kHour + 59 * kMin;
    x.fed_first = kBase + 5 * kHour + 30 * kMin;
    x.fed_last = kBase + 15 * kHour + 59 * kMin;
    x.window_first = kBase + 9 * kHour + 10 * kMin;
    x.window_last = kBase + 15 * kHour + 59 * kMin;
    expect_ok(plan_of(rows, request), x);
}

void fixture_passthrough_raw() {
    scenario = "input = script (5m), FeedTolerant raw partition and the canonical path";
    const std::vector<Bar> rows = span(kBase, kBase + 60 * kMin, 5 * kMin);  // 12 rows
    for (const bool tolerant : {true, false}) {
        SelectedPlanRequest request =
            make_request(kBase + 30 * kMin, kBase + 60 * kMin, kBase, 4, "5", "5");
        request.feed_tolerant = tolerant;
        Expect x;
        x.supplied_input = 12;
        x.supplied_script = 12;  // every row is its own sealed bar
        x.available = 6;
        x.used = 4;
        x.trimmed = 2;
        x.trim_index = 2;
        x.fed_input = 10;
        x.fed_script = 10;
        x.preroll_input = 4;
        x.window_input = 6;
        x.window_script = 6;
        x.trim_start = kBase + 10 * kMin;
        x.preroll_first = kBase + 10 * kMin;
        x.preroll_last = kBase + 25 * kMin;
        x.supplied_first = kBase;
        x.supplied_last = kBase + 55 * kMin;
        x.fed_first = kBase + 10 * kMin;
        x.fed_last = kBase + 55 * kMin;
        x.window_first = kBase + 30 * kMin;
        x.window_last = kBase + 55 * kMin;
        expect_ok(plan_of(rows, request), x);
    }
}

void fixture_off_grid_raw_labels() {
    scenario = "FeedTolerant 5m passthrough on off-grid rows: the raw label is the row's own";
    const std::vector<Bar> rows =
        rows_at({kBase + 1 * kMin, kBase + 7 * kMin, kBase + 31 * kMin, kBase + 44 * kMin});
    const SelectedPlanRequest request =
        make_request(kBase + 30 * kMin, kBase + 60 * kMin, kBase, 1, "5", "5");
    const SelectedPrimaryPlan p = plan_of(rows, request);
    CHECK(p.status == SelectedPlanStatus::Ok);
    CHECK(p.available_script_bars == 2);
    CHECK(p.used_script_bars == 1);
    CHECK(p.trim_index == 1);
    CHECK(p.window_script_bars == 2);
    CHECK(p.window_input_bars == 2);
    CHECK(p.preroll_input_bars == 1);
    CHECK(p.trim_start_ms == kBase + 7 * kMin);
    CHECK(p.preroll_first_bar_ms == std::optional<std::int64_t>(kBase + 7 * kMin));
    CHECK(p.preroll_last_bar_ms == std::optional<std::int64_t>(kBase + 7 * kMin));
    CHECK(p.fed_first_data_ms == std::optional<std::int64_t>(kBase + 7 * kMin));
}

void fixture_empty_feed() {
    scenario = "empty feed";
    const SelectedPlanRequest request = full_six_hours_request(3);
    const SelectedPrimaryPlan p = pineforge::plan_selected_primary(nullptr, 0, request);
    Expect x;
    x.trim_start = kBase + 3 * kHour;  // no kept group: T itself
    x.shortfall = true;                // requested 3, available 0
    expect_ok(p, x);

    const SelectedPrimaryPlan zero =
        pineforge::plan_selected_primary(nullptr, 0, full_six_hours_request(0));
    Expect y;
    y.trim_start = kBase + 3 * kHour;
    expect_ok(zero, y);

    // A non-null array of count 0 is the same empty feed.
    const std::vector<Bar> none;
    expect_ok(plan_of(none, request), x);
}

void fixture_no_window_pending_preroll() {
    scenario = "no window row: a pending pre-T group needs completion at the horizon";
    // Hour 1 full (sealed by its last minute), hour 2 minutes 00-29 (pending
    // when the rows end; T = 03:00 is never reached).
    const std::vector<Bar> rows = span(kBase + kHour, kBase + 2 * kHour + 30 * kMin, kMin);
    Expect x;
    x.supplied_input = 90;
    x.supplied_script = 2;
    x.available = 2;
    x.used = 2;
    x.trimmed = 0;
    x.trim_index = 0;
    x.fed_input = 90;
    x.fed_script = 2;
    x.preroll_input = 90;
    x.window_input = 0;
    x.window_script = 0;
    x.trim_start = kBase + kHour;
    x.preroll_first = kBase + kHour;
    x.preroll_last = kBase + 2 * kHour;
    x.supplied_first = kBase + kHour;
    x.supplied_last = kBase + 2 * kHour + 29 * kMin;
    x.fed_first = kBase + kHour;
    x.fed_last = kBase + 2 * kHour + 29 * kMin;
    x.horizon = true;
    expect_ok(plan_of(rows, full_six_hours_request(2)), x);

    // N=0 keeps no group, so there is nothing to complete.
    const SelectedPrimaryPlan none = plan_of(rows, full_six_hours_request(0));
    CHECK(none.status == SelectedPlanStatus::Ok);
    CHECK(none.used_script_bars == 0);
    CHECK(none.trim_index == 90);
    CHECK(none.fed_input_bars == 0);
    CHECK(none.fed_script_bars == 0);
    CHECK(!none.fed_first_data_ms.has_value());
    CHECK(!none.complete_pending_preroll_at_horizon);

    // A pre-T group its own last minute sealed is not pending.
    const std::vector<Bar> sealed = span(kBase + kHour, kBase + 3 * kHour, kMin);
    const SelectedPrimaryPlan done = plan_of(sealed, full_six_hours_request(2));
    CHECK(done.status == SelectedPlanStatus::Ok);
    CHECK(done.used_script_bars == 2);
    CHECK(done.window_input_bars == 0);
    CHECK(!done.complete_pending_preroll_at_horizon);
}

void fixture_unsealed_window_tail() {
    scenario = "the ordinary unsealed window tail is not an executed window callback";
    // Hours 2, 3 and 4 full, hour 5 minutes 00-29 only. T = 03:00, E = 06:00.
    const std::vector<Bar> rows = span(kBase + 2 * kHour, kBase + 5 * kHour + 30 * kMin, kMin);
    const SelectedPlanRequest request =
        make_request(kBase + 3 * kHour, kBase + 6 * kHour, kBase + 2 * kHour, 1, "1", "60");
    Expect x;
    x.supplied_input = 210;
    x.supplied_script = 3;  // 1 available + 2 executed window bars
    x.available = 1;
    x.used = 1;
    x.trimmed = 0;
    x.trim_index = 0;
    x.fed_input = 210;
    x.fed_script = 3;
    x.preroll_input = 60;
    x.window_input = 150;  // the tail's 30 rows still count as window rows
    x.window_script = 2;   // hour 5 never seals
    x.trim_start = kBase + 2 * kHour;
    x.preroll_first = kBase + 2 * kHour;
    x.preroll_last = kBase + 2 * kHour;
    x.supplied_first = kBase + 2 * kHour;
    x.supplied_last = kBase + 5 * kHour + 29 * kMin;
    x.fed_first = kBase + 2 * kHour;
    x.fed_last = kBase + 5 * kHour + 29 * kMin;
    x.window_first = kBase + 3 * kHour;
    x.window_last = kBase + 5 * kHour + 29 * kMin;
    expect_ok(plan_of(rows, request), x);
}

void fixture_closing_seal_clipped_session() {
    scenario = "session 0930-1600: the final input reaching the last traded close seals";
    const std::int64_t open = kBase + 9 * kHour + 30 * kMin;
    // 09:30..15:59 every minute: groups open at 09:30, 10:30, ..., 15:30; the
    // 15:30 group's nominal end is 16:30 but trading ends at 16:00.
    std::vector<Bar> rows = span(open, kBase + 16 * kHour, kMin);  // 390 rows
    SelectedPlanRequest request =
        make_request(open + 5 * kHour, open + 24 * kHour, open, 1, "1", "60");
    request.session = "0930-1600";
    Expect x;
    x.supplied_input = 390;
    x.supplied_script = 7;  // 5 available + 2 window bars
    x.available = 5;
    x.used = 1;
    x.trimmed = 4;
    x.trim_index = 240;
    x.fed_input = 150;
    x.fed_script = 3;
    x.preroll_input = 60;
    x.window_input = 90;
    x.window_script = 2;  // 14:30 by its last minute, 15:30 by the closing rule
    x.trim_start = open + 4 * kHour;
    x.preroll_first = open + 4 * kHour;
    x.preroll_last = open + 4 * kHour;
    x.supplied_first = open;
    x.supplied_last = kBase + 16 * kHour - kMin;
    x.fed_first = open + 4 * kHour;
    x.fed_last = kBase + 16 * kHour - kMin;
    x.window_first = open + 5 * kHour;
    x.window_last = kBase + 16 * kHour - kMin;
    expect_ok(plan_of(rows, request), x);

    // Without the 15:59 row the final input stops short of 16:00: unsealed.
    rows.pop_back();
    Expect y = x;
    y.supplied_input = 389;
    y.supplied_script = 6;
    y.fed_input = 149;
    y.fed_script = 2;
    y.window_input = 89;
    y.window_script = 1;
    y.supplied_last = kBase + 16 * kHour - 2 * kMin;
    y.fed_last = kBase + 16 * kHour - 2 * kMin;
    y.window_last = kBase + 16 * kHour - 2 * kMin;
    expect_ok(plan_of(rows, request), y);
}

void fixture_minute_charts() {
    // Input 1m over 00:00..15:59, T = 08:00, E = 16:00, N = 2: every chart's
    // grid divides 480 minutes, so each hour/minute count is exact.
    static const struct {
        const char* token;
        std::int64_t minutes;
    } kTokens[] = {{"1", 1}, {"2", 2}, {"3", 3},   {"5", 5},     {"10", 10}, {"15", 15},
                   {"30", 30}, {"60", 60}, {"120", 120}, {"240", 240}};
    const std::vector<Bar> rows = span(kBase, kBase + 16 * kHour, kMin);  // 960 rows
    for (const bool tolerant : {true, false}) {
        for (const auto& entry : kTokens) {
            scenario = entry.token;
            SelectedPlanRequest request =
                make_request(kBase + 8 * kHour, kBase + 16 * kHour, kBase, 2, "1", entry.token);
            request.feed_tolerant = tolerant;
            const std::int64_t m = entry.minutes;
            const std::uint64_t groups = static_cast<std::uint64_t>(480 / m);
            Expect x;
            x.supplied_input = 960;
            x.supplied_script = 2 * groups;
            x.available = groups;
            x.used = 2;
            x.trimmed = groups - 2;
            x.trim_index = static_cast<std::uint64_t>(480 - 2 * m);
            x.fed_input = static_cast<std::uint64_t>(480 + 2 * m);
            x.fed_script = 2 + groups;
            x.preroll_input = static_cast<std::uint64_t>(2 * m);
            x.window_input = 480;
            x.window_script = groups;
            x.trim_start = kBase + (480 - 2 * m) * kMin;
            x.preroll_first = x.trim_start;
            x.preroll_last = kBase + (480 - m) * kMin;
            x.supplied_first = kBase;
            x.supplied_last = kBase + 16 * kHour - kMin;
            x.fed_first = x.trim_start;
            x.fed_last = x.supplied_last;
            x.window_first = kBase + 8 * kHour;
            x.window_last = x.supplied_last;
            expect_ok(plan_of(rows, request), x);
        }
    }
}

void fixture_crossing_input() {
    // Rows of 2 minutes over one hour, chart bars of 15, T = 00:30, N = 1. A row
    // goes to the bar in which it last trades. The row of 00:14 trades until
    // 00:16 and that of 00:44 until 00:46, so the bars hold 7, 8, 7 and 8 rows.
    scenario = "2m to 15m, rows that cross a chart bar's end";
    const SelectedPrimaryPlan p = plan_of(
        span(kBase, kBase + kHour, 2 * kMin),
        make_request(kBase + 30 * kMin, kBase + kHour, kBase, 1, "2", "15"));
    Expect x;
    x.supplied_input = 30;
    x.supplied_script = 4;
    x.available = 2;
    x.used = 1;
    x.trimmed = 1;
    x.trim_index = 7;  // the row of 00:14, the first of the bar of 00:15
    x.fed_input = 23;
    x.fed_script = 3;
    x.preroll_input = 8;
    x.window_input = 15;
    x.window_script = 2;
    x.trim_start = kBase + 15 * kMin;
    x.preroll_first = kBase + 15 * kMin;
    x.preroll_last = kBase + 15 * kMin;
    x.supplied_first = kBase;
    x.supplied_last = kBase + 58 * kMin;
    x.fed_first = kBase + 14 * kMin;
    x.fed_last = kBase + 58 * kMin;
    x.window_first = kBase + 30 * kMin;
    x.window_last = kBase + 58 * kMin;
    expect_ok(p, x);
}

void fixture_utc_aliases() {
    scenario = "UTC aliases admit pairwise";
    const char* const names[] = {"", "UTC", "GMT", "Etc/UTC", "Etc/GMT"};
    for (const char* chart : names) {
        for (const char* engine : names) {
            SelectedPlanRequest request = full_six_hours_request(2);
            request.chart_timezone = chart;
            request.engine_timezone = engine;
            expect_ok(plan_of(full_six_hours(), request), expect_full_six_hours_n2());
        }
    }
}

void fixture_same_non_utc_zone() {
    // Needs the host's tzdata for America/New_York. January is standard time
    // all day, so the hourly grid stays on the UTC hours and the counts are
    // the UTC fixture's.
    scenario = "the same non-UTC zone admits (needs tzdata)";
    SelectedPlanRequest request = full_six_hours_request(2);
    request.chart_timezone = "America/New_York";
    request.engine_timezone = "America/New_York";
    expect_ok(plan_of(full_six_hours(), request), expect_full_six_hours_n2());
}

void fixture_two_zones() {
    // Needs the host's tzdata for America/New_York and Asia/Tokyo. Both are whole
    // hours from UTC in January, so the counts are the UTC fixture's.
    // expectation corrected: CalendarUnsupported -> Ok, because "engine_timezone, the
    // market's zone, dates the bars" and chart_timezone "decides nothing here"
    // (include/pineforge/selected_window_plan.hpp).
    scenario = "the chart's zone decides nothing (needs tzdata)";
    struct Pair {
        const char* chart;
        const char* engine;
    };
    static const Pair kPairs[] = {
        {"UTC", "America/New_York"}, {"America/New_York", "UTC"},
        {"US/Eastern", "America/New_York"}, {"Etc/UTC", "Asia/Tokyo"},
        {" UTC", "UTC"}, {"utc", "UTC"}, {"UTC+0", "UTC"}, {"Etc/GMT+0", "UTC"}};
    for (const Pair& pair : kPairs) {
        SelectedPlanRequest request = full_six_hours_request(2);
        request.chart_timezone = pair.chart;
        request.engine_timezone = pair.engine;
        expect_ok(plan_of(full_six_hours(), request), expect_full_six_hours_n2());
    }
}

void fixture_clock_refusals() {
    scenario = "an unknown zone and an invalid session refuse";
    SelectedPlanRequest zone = full_six_hours_request(2);
    zone.chart_timezone = "Not/AZone";
    zone.engine_timezone = "Not/AZone";
    expect_refused(plan_of(full_six_hours(), zone), SelectedPlanStatus::CalendarUnsupported,
                   "engine_timezone");

    SelectedPlanRequest session = full_six_hours_request(2);
    session.session = "garbage";
    expect_refused(plan_of(full_six_hours(), session), SelectedPlanStatus::CalendarUnsupported,
                   "session");
    session.session = "2500-0100";
    expect_refused(plan_of(full_six_hours(), session), SelectedPlanStatus::CalendarUnsupported,
                   "session");
}

void fixture_request_refusals() {
    scenario = "primary token and input timeframe";
    // expectation corrected: 14 -> 4 refused texts, because a range "works on every chart
    // timeframe" (docs/pages/public-contract.md). These four are no timeframes.
    const char* const bad_scripts[] = {"", "1H", " 5", "05"};
    for (const char* token : bad_scripts) {
        SelectedPlanRequest request = full_six_hours_request(2);
        request.script_tf = token;
        expect_refused(plan_of(full_six_hours(), request), SelectedPlanStatus::RequestInvalid,
                       "script_tf");
    }
    const char* const bad_inputs[] = {"", "1H", "01"};
    for (const char* token : bad_inputs) {
        SelectedPlanRequest request = full_six_hours_request(2);
        request.input_tf = token;
        expect_refused(plan_of(full_six_hours(), request), SelectedPlanStatus::RequestInvalid,
                       "input_tf");
    }
    // Valid grammar, an input longer than the chart's bar.
    // expectation corrected: "7" into "60" is planned as in fixture_crossing_input, because a run
    // that walks sub-bars takes such a pair.
    static const struct {
        const char* input;
        const char* script;
    } bad_pairs[] = {{"D", "60"}, {"120", "60"}, {"1", "15S"}};
    for (const auto& pair : bad_pairs) {
        SelectedPlanRequest request = full_six_hours_request(2);
        request.input_tf = pair.input;
        request.script_tf = pair.script;
        expect_refused(plan_of(full_six_hours(), request), SelectedPlanStatus::CalendarUnsupported,
                       "timeframes");
    }

    scenario = "i53 bounds, order, pre-roll cap and the row array";
    const std::int64_t over = kI53 + 1;
    SelectedPlanRequest request = full_six_hours_request(2);
    request.start_ms = over;
    expect_refused(plan_of(full_six_hours(), request), SelectedPlanStatus::RequestInvalid,
                   "start_ms", 0, over);
    request = full_six_hours_request(2);
    request.end_ms = over;
    expect_refused(plan_of(full_six_hours(), request), SelectedPlanStatus::RequestInvalid, "end_ms",
                   1, over);
    request = full_six_hours_request(2);
    request.fed_start_ms = -over;
    expect_refused(plan_of(full_six_hours(), request), SelectedPlanStatus::RequestInvalid,
                   "fed_start_ms", 2, -over);

    request = full_six_hours_request(2);
    request.end_ms = request.start_ms;  // T == E
    expect_refused(plan_of(full_six_hours(), request), SelectedPlanStatus::RequestInvalid, "end_ms",
                   1, request.end_ms, request.start_ms);
    request = full_six_hours_request(2);
    request.end_ms = request.start_ms - kHour;  // T > E
    expect_refused(plan_of(full_six_hours(), request), SelectedPlanStatus::RequestInvalid, "end_ms",
                   1, request.end_ms, request.start_ms);
    request = full_six_hours_request(2);
    request.fed_start_ms = request.start_ms + kHour;  // F > T
    expect_refused(plan_of(full_six_hours(), request), SelectedPlanStatus::RequestInvalid,
                   "fed_start_ms", 2, request.fed_start_ms, 0, request.start_ms);

    // expectation corrected: RequestInvalid -> Ok, because "preroll_bars is any number"
    // (include/pineforge/selected_window_plan.hpp). Three hours lie before T.
    for (const std::uint32_t asked : {5001u, 0xFFFFFFFFu}) {
        const SelectedPrimaryPlan plan = plan_of(full_six_hours(), full_six_hours_request(asked));
        CHECK(plan.status == SelectedPlanStatus::Ok);
        CHECK(plan.available_script_bars == 3 && plan.used_script_bars == 3);
        CHECK(plan.trim_index == 0 && plan.shortfall);
    }
    const SelectedPrimaryPlan cap = pineforge::plan_selected_primary(
        nullptr, 0, full_six_hours_request(5000));
    CHECK(cap.status == SelectedPlanStatus::Ok);
    CHECK(cap.shortfall);

    expect_refused(pineforge::plan_selected_primary(nullptr, 3, full_six_hours_request(2)),
                   SelectedPlanStatus::RequestInvalid, "rows");
}

void fixture_bounded_hourly_start() {
    scenario = "a cut first hour is the one pre-roll hour of the bounded feed";
    // expectation corrected: BoundaryUnaligned -> Ok, because no bound has to be a chart open.
    // expectation corrected: 0 -> 1 pre-roll hours and 3 -> 4 fed hours, because the hour
    // beginning at minute 60 opens before T = 61 and is the last warm-up bar
    // (docs/pages/public-contract.md, "Window reports and stability").
    const auto rows = span(kHour, 5 * kHour, kHour);
    const auto request = make_request(kHour + kMin, 5 * kHour, kHour, 1, "60", "60");
    const auto plan = plan_of(rows, request);
    CHECK(plan.status == SelectedPlanStatus::Ok);
    CHECK(plan.supplied_input_bars == 4 && plan.supplied_script_bars == 4);
    CHECK(plan.available_script_bars == 1 && plan.used_script_bars == 1 && !plan.shortfall);
    CHECK(plan.trim_index == 0 && plan.preroll_input_bars == 1);
    CHECK(plan.fed_input_bars == 4 && plan.fed_script_bars == 4);
    CHECK(plan.window_input_bars == 3 && plan.window_script_bars == 3);
    CHECK(plan.fed_first_data_ms == kHour && plan.window_first_data_ms == 2 * kHour);
}

void fixture_bounds_inside_a_period() {
    scenario = "T, E and F can lie inside a period";
    const std::vector<Bar> rows = full_six_hours();
    SelectedPlanRequest request = full_six_hours_request(2);
    request.start_ms = kBase + 3 * kHour + kMin;
    // Source: docs/pages/public-contract.md, "Window reports and stability". Hours 0-3 open
    // before 03:01 and the last two of them warm up; hours 4 and 5 are the range. Each minute
    // counts by its own time: 02:00-03:00 before the start, 03:01-05:59 from it on.
    // expectation corrected: warm-up hours 1 and 2 -> 2 and 3, and minutes 120 + 120 -> 61 + 179,
    // because hour 3 is cut by the start and no longer left out.
    const auto hourly = plan_of(rows, request);
    CHECK(hourly.status == SelectedPlanStatus::Ok);
    CHECK(hourly.option.empty() && hourly.bound == -1);  // T is never named
    CHECK(hourly.value_ms == 0 && hourly.previous_boundary_ms == 0 && hourly.next_boundary_ms == 0);
    CHECK(hourly.supplied_input_bars == 360 && hourly.supplied_script_bars == 6);
    CHECK(hourly.available_script_bars == 4 && hourly.used_script_bars == 2);
    CHECK(hourly.trim_index == 120 && hourly.trimmed_script_bars == 2);
    CHECK(hourly.fed_input_bars == 240 && hourly.fed_script_bars == 4);
    CHECK(hourly.preroll_input_bars == 61 && hourly.window_input_bars == 179);
    CHECK(hourly.window_script_bars == 2);
    CHECK(hourly.preroll_first_bar_ms == kBase + 2 * kHour);
    CHECK(hourly.preroll_last_bar_ms == kBase + 3 * kHour);
    CHECK(hourly.window_first_data_ms == kBase + 3 * kHour + kMin);
    CHECK(!hourly.shortfall && !hourly.complete_pending_preroll_at_horizon);

    // expectation corrected in the cases with such an E or F: BoundaryUnaligned -> Ok, because "a
    // chart bar belongs to the range in which it opens" (docs/pages/public-contract.md).
    // With E = 06:05 and with E = 05:30 the hour of 05:00 is the last one, and it is whole.
    // expectation corrected in the cases with such an E: bound -1 -> 1 with the hours around E,
    // because "the plan names an E, or else an F, at which no chart bar opens"
    // (include/pineforge/selected_window_plan.hpp).
    request = full_six_hours_request(2);
    request.end_ms = kBase + 6 * kHour + 5 * kMin;
    Expect cut = expect_full_six_hours_n2();
    cut.bound = 1;
    cut.value = request.end_ms;
    cut.previous = kBase + 6 * kHour;
    cut.next = kBase + 7 * kHour;
    expect_ok(plan_of(rows, request), cut);
    const std::int64_t half_past = kBase + 5 * kHour + 30 * kMin;
    request.end_ms = half_past;
    cut.value = half_past;
    cut.previous = kBase + 5 * kHour;
    cut.next = kBase + 6 * kHour;
    expect_ok(plan_of(rows, request), cut);

    // A row at 06:00 opens a later hour.
    std::vector<Bar> later = rows;
    later.push_back(row_at(kBase + 6 * kHour));
    expect_refused(plan_of(later, request), SelectedPlanStatus::FeedRangeInvalid, "rows", 1,
                   kBase + 6 * kHour, kBase, half_past);

    // Rows that stop at 05:29 leave the last hour unfinished: 30 rows in the window and no bar.
    const std::vector<Bar> stopped = span(kBase, half_past, kMin);
    Expect unfinished = cut;
    unfinished.supplied_input = 330;
    unfinished.supplied_script = 5;
    unfinished.fed_input = 270;
    unfinished.fed_script = 4;
    unfinished.window_input = 150;
    unfinished.window_script = 2;
    unfinished.supplied_last = unfinished.fed_last = unfinished.window_last = half_past - kMin;
    expect_ok(plan_of(stopped, request), unfinished);

    // T = 03:01 cuts the hour of 03:00. It warms up with that of 02:00, and 61 of their rows lie
    // before T. From T on there are the other 59 of it, the 60 of 04:00 and the 30 of 05:00.
    request.start_ms = kBase + 3 * kHour + kMin;
    const auto both = plan_of(stopped, request);
    CHECK(both.status == SelectedPlanStatus::Ok);
    CHECK(both.preroll_input_bars == 61 && both.window_input_bars == 149);
    CHECK(both.fed_script_bars == 3 && both.window_script_bars == 1);
    CHECK(both.window_first_data_ms == request.start_ms);

    // F = 01:01: the hour of 01:00 has the 59 rows that are there. With 02:00 it is the pre-roll.
    request = full_six_hours_request(2);
    request.fed_start_ms = kBase + kHour + kMin;
    const auto late_feed = plan_of(span(request.fed_start_ms, kBase + 6 * kHour, kMin), request);
    CHECK(late_feed.status == SelectedPlanStatus::Ok);
    CHECK(late_feed.available_script_bars == 2 && late_feed.used_script_bars == 2);
    CHECK(late_feed.trim_index == 0 && late_feed.preroll_input_bars == 119);
    CHECK(late_feed.preroll_first_bar_ms == kBase + kHour);
    CHECK(late_feed.window_script_bars == 3 && !late_feed.shortfall);
    CHECK(late_feed.bound == 2 && late_feed.value_ms == request.fed_start_ms);
    CHECK(late_feed.previous_boundary_ms == kBase + kHour);
    CHECK(late_feed.next_boundary_ms == kBase + 2 * kHour);
    // With E = 05:30 beside it the plan names E.
    request.end_ms = half_past;
    CHECK(plan_of(span(request.fed_start_ms, half_past, kMin), request).bound == 1);

    // 240m: 03:00 is on the hour grid but not on the 4-hour grid.
    request = make_request(kBase + 3 * kHour, kBase + 8 * kHour, kBase, 1, "1", "240");
    // Source: the same section. The bar of 00:00 opens before 03:00 and is the warm-up bar;
    // 180 of its minutes come before the start.
    // expectation corrected: 0 -> 1 warm-up bars and minutes 0 + 120 -> 180 + 180, because the
    // bar that the start cuts is no longer left out.
    const auto four_hour = plan_of(rows, request);
    CHECK(four_hour.status == SelectedPlanStatus::Ok);
    CHECK(four_hour.option.empty() && four_hour.bound == -1);
    CHECK(four_hour.available_script_bars == 1 && !four_hour.shortfall);
    CHECK(four_hour.trim_index == 0 && four_hour.fed_input_bars == 360);
    CHECK(four_hour.preroll_input_bars == 180 && four_hour.window_input_bars == 180);
    CHECK(four_hour.window_first_data_ms == kBase + 3 * kHour);
    CHECK(four_hour.window_script_bars == 0);  // 04:00-08:00 never seals.
}

void fixture_row_refusals() {
    scenario = "rows must strictly increase from F on, and none may open a bar at or after E";
    const SelectedPlanRequest request = full_six_hours_request(2);

    expect_refused(plan_of(rows_at({kBase + 3 * kHour, kBase + 3 * kHour + 2 * kMin,
                                    kBase + 3 * kHour + kMin}),
                           request),
                   SelectedPlanStatus::RowsUnordered, "rows", -1, kBase + 3 * kHour + kMin,
                   kBase + 3 * kHour + 2 * kMin);
    expect_refused(plan_of(rows_at({kBase + kHour, kBase + kHour}), request),
                   SelectedPlanStatus::RowsUnordered, "rows", -1, kBase + kHour, kBase + kHour);

    expect_refused(plan_of(rows_at({kBase - kMin, kBase}), request),
                   SelectedPlanStatus::FeedRangeInvalid, "rows", 2, kBase - kMin, kBase,
                   kBase + 6 * kHour);
    expect_refused(plan_of(rows_at({kBase + 5 * kHour, kBase + 6 * kHour}), request),
                   SelectedPlanStatus::FeedRangeInvalid, "rows", 1, kBase + 6 * kHour, kBase,
                   kBase + 6 * kHour);
    // One row short of E is admitted.
    const SelectedPrimaryPlan edge =
        plan_of(rows_at({kBase, kBase + 6 * kHour - kMin}), request);
    CHECK(edge.status == SelectedPlanStatus::Ok);
    CHECK(edge.supplied_input_bars == 2);
}

constexpr std::int64_t kDay = 24 * kHour;

// Hours from 09:30 to 16:00, Monday to Friday.
void fixture_listed_days_end_the_last_bar() {
    scenario = "the market's own days end the last bar where the usual hours go on";
    const std::int64_t opening = 9 * kHour + 30 * kMin;
    pineforge::SymInfo symbol;
    symbol.timezone = "UTC";
    symbol.session = "0930-1600:23456";
    pineforge::SessionDates listed;
    const auto window_bars = [&](const std::vector<Bar>& rows, const SelectedPlanRequest& request) {
        const auto plan = pineforge::plan_selected_primary_with_days(
            rows.data(), rows.size(), request, {symbol, listed, {}});
        CHECK(plan.status == SelectedPlanStatus::Ok);
        CHECK(plan.window_input_bars == rows.size());
        return plan.window_script_bars;
    };

    // Two weeks from Monday, 1 January, a row a day. The second one has no Friday, the 12th.
    std::vector<Bar> days;
    std::vector<std::pair<std::int64_t, std::int64_t>> dates;
    for (const int day : {0, 1, 2, 3, 4, 7, 8, 9, 10}) {
        days.push_back(row_at(kBase + day * kDay + opening));
        dates.emplace_back(days.back().timestamp, kBase + day * kDay + 16 * kHour);
    }
    SelectedPlanRequest request = make_request(kBase, kBase + 14 * kDay, kBase, 0, "1D", "1W");
    request.session = symbol.session;
    CHECK(window_bars(days, request) == 1);  // nothing says that Friday is off
    symbol.session_holidays = {20240112};
    CHECK(window_bars(days, request) == 2);
    symbol.session_holidays.clear();
    dates.emplace_back(kBase + 14 * kDay + opening, kBase + 14 * kDay + 16 * kHour);  // Monday, the 15th
    listed = dates;
    CHECK(window_bars(days, request) == 2);
    listed.clear();

    // The half hours of Thursday, 4 January, until 13:00. The bar of 09:30 goes on until 13:30.
    const auto half_hours = span(kBase + 3 * kDay + opening, kBase + 3 * kDay + 13 * kHour, 30 * kMin);
    request = make_request(kBase + 3 * kDay, kBase + 4 * kDay, kBase, 0, "30", "240");
    request.session = symbol.session;
    CHECK(window_bars(half_hours, request) == 0);
    symbol.session_corrections = {{20240104, "0930-1300"}};
    CHECK(window_bars(half_hours, request) == 1);

    // Its minutes from 12:30 to 13:00. The row of 13:00 is a bar of its own: the
    // print at the early close ends it, and the usual hours go on.
    const auto minutes = span(half_hours.back().timestamp, kBase + 3 * kDay + 13 * kHour + kMin, kMin);
    request = make_request(kBase + 3 * kDay, kBase + 4 * kDay, kBase, 0, "1", "30");
    request.session = symbol.session;
    CHECK(window_bars(minutes, request) == 2);
    symbol.session_corrections.clear();
    CHECK(window_bars(minutes, request) == 1);
}

// An end at which no bar of days, weeks or months opens. Hours from 09:30 to 16:00, Monday to
// Friday, and T = F = the opening of Monday, 1 January. The openings need no rows.
void fixture_openings_around_an_end() {
    const auto january = [](int day) { return kBase + (day - 1) * kDay + 9 * kHour + 30 * kMin; };
    pineforge::SymInfo symbol;
    symbol.timezone = "UTC";
    symbol.session = "0930-1600:23456";
    pineforge::SessionDates all_days;  // none are listed at first
    const auto plan = [&](const char* input, const char* chart, std::int64_t end,
                          const std::vector<Bar>& rows) {
        SelectedPlanRequest request = make_request(january(1), end, january(1), 0, input, chart);
        request.session = symbol.session;
        return pineforge::plan_selected_primary_with_days(rows.data(), rows.size(), request,
                                                          {symbol, all_days, {}});
    };
    const auto expect_around = [&](const char* what, const char* input, const char* chart,
                                   std::int64_t end, std::int64_t previous, std::int64_t next) {
        scenario = what;
        const auto named = plan(input, chart, end, {});
        CHECK(named.status == SelectedPlanStatus::Ok);
        CHECK(named.bound == 1 && named.value_ms == end);
        CHECK(named.previous_boundary_ms == previous && named.next_boundary_ms == next);
    };

    // The 12th is a Friday. Its bar is the last one before the weekend, which has no hours.
    const std::int64_t friday_evening = january(12) + 7 * kHour, sunday = january(14) + kHour;
    expect_around("days, an end on a Friday evening", "60", "1D", friday_evening,
                  january(12), january(15));
    expect_around("days, an end on a Sunday", "60", "1D", sunday, january(12), january(15));
    scenario = "days, a row shows trading on the Saturday";
    const auto traded = plan("60", "1D", sunday, {row_at(january(13))});
    CHECK(traded.status == SelectedPlanStatus::Ok && traded.bound == 1);
    CHECK(traded.previous_boundary_ms == january(13) && traded.next_boundary_ms == january(15));
    symbol.session_holidays = {20240115};
    expect_around("days, the Monday behind the weekend is off", "60", "1D", friday_evening,
                  january(12), january(16));

    // Tuesday, the 9th, at 09:00.
    const std::int64_t tuesday = january(9) - 30 * kMin;
    symbol.session_holidays.clear();
    expect_around("weeks", "1D", "1W", tuesday, january(8), january(15));
    symbol.session_holidays = {20240108};
    expect_around("a week whose Monday is off", "1D", "1W", tuesday, january(1), january(9));
    expect_around("the chart's own week whose Monday is off", "1W", "1W", tuesday,
                  january(1), january(9));
    scenario = "an end where that week opens";
    const auto opening = plan("1D", "1W", january(9), {});
    CHECK(opening.status == SelectedPlanStatus::Ok && opening.bound == -1);
    CHECK(opening.value_ms == 0);
    CHECK(opening.previous_boundary_ms == 0 && opening.next_boundary_ms == 0);

    // The 12th is off. Without trading it changes no opening. A row on it shows trading, and that
    // opens the week of the next trading date, the 15th (docs/pages/timeframes.md, "Holidays and
    // dates with hours of their own").
    symbol.session_holidays = {20240112};
    expect_around("a week whose Friday is off", "1D", "1W", sunday, january(8), january(15));
    expect_around("the chart's own week whose Friday is off", "1W", "1W", sunday,
                  january(8), january(15));
    scenario = "a week that a row on a day off has opened";
    const auto early = plan("1D", "1W", january(12) + kHour, {row_at(january(12))});
    CHECK(early.status == SelectedPlanStatus::Ok && early.bound == 1);
    CHECK(early.previous_boundary_ms == january(12) && early.next_boundary_ms == january(22));
    // On a list of all trading days the 15th begins with the trading of the 12th.
    symbol.session_holidays.clear();
    all_days = {{january(11), january(11) + 390 * kMin}, {january(12), january(15) + 390 * kMin}};
    for (const auto& [chart, next] : {std::pair{"1D", january(16)}, std::pair{"1W", january(22)}}) {
        const auto listed = plan("60", chart, january(12) + kHour, {row_at(january(12))});
        CHECK(listed.status == SelectedPlanStatus::Ok && listed.bound == 1);
        CHECK(listed.previous_boundary_ms == january(12) && listed.next_boundary_ms == next);
    }
    all_days.clear();

    // Monday, the 8th, at 10:00. It opens at 11:00.
    symbol.session_corrections = {{20240108, "1100-1600"}};
    expect_around("a week whose Monday opens late", "1D", "1W", january(8) + 30 * kMin,
                  january(1), january(8) + 90 * kMin);

    // 1 January at 12:00. 1 December is a Friday and 1 February a Thursday.
    symbol.session_corrections.clear();
    const std::int64_t noon = january(1) + 150 * kMin;
    expect_around("months", "1D", "1M", noon, january(1), january(1) + 31 * kDay);
    symbol.session_holidays = {20240101};
    expect_around("a month whose first day is off", "1D", "1M", noon,
                  january(1) - 31 * kDay, january(2));
}

// Two weeks from Monday, 1 January, a row a day. Monday, the 8th, has none.
void fixture_first_day_opens_the_bar() {
    scenario = "a bar of several days opens with its first day that trades";
    const std::int64_t opening = 9 * kHour + 30 * kMin;
    const std::int64_t tuesday = kBase + 8 * kDay;
    pineforge::SymInfo symbol;
    symbol.timezone = "UTC";
    symbol.session = "0930-1600:23456";
    pineforge::SessionDates all_days;  // none are listed at first
    std::vector<Bar> rows;
    for (const int day : {0, 1, 2, 3, 4, 8, 9, 10, 11}) rows.push_back(row_at(kBase + day * kDay + opening));
    const auto plan = [&](std::int64_t start, std::int64_t end) {
        SelectedPlanRequest request = make_request(start, end, kBase, 2, "1D", "1W");
        request.session = symbol.session;
        return pineforge::plan_selected_primary_with_days(rows.data(), rows.size(), request,
                                                          {symbol, all_days, {}});
    };

    // Nothing says that Monday is off. The week opened there, and a start on Tuesday cuts it.
    CHECK(plan(tuesday, tuesday + 4 * kDay).status == SelectedPlanStatus::Ok);
    CHECK(plan(tuesday, tuesday + 4 * kDay).window_script_bars == 0);

    symbol.session_holidays = {20240108};
    const auto whole = plan(tuesday, tuesday + 4 * kDay);
    CHECK(whole.status == SelectedPlanStatus::Ok);
    CHECK(whole.used_script_bars == 1);
    CHECK(whole.preroll_input_bars == 5);
    CHECK(whole.window_script_bars == 1);
    CHECK(whole.window_input_bars == 4);
    CHECK(whole.window_first_data_ms == tuesday + opening);
    CHECK(plan(tuesday + opening, tuesday + 4 * kDay).window_script_bars == 1);
    CHECK(plan(tuesday + opening + kMin, tuesday + 4 * kDay).window_script_bars == 0);

    // As warm-up both weeks show their first days.
    const auto before = plan(kBase + 14 * kDay, kBase + 21 * kDay);
    CHECK(before.used_script_bars == 2);
    CHECK(before.preroll_first_bar_ms == kBase + opening);
    CHECK(before.preroll_last_bar_ms == tuesday + opening);

    // With an end before Tuesday's opening the week is behind it.
    expect_refused(plan(kBase, tuesday), SelectedPlanStatus::FeedRangeInvalid, "rows", 1,
                   tuesday + opening, kBase, tuesday);

    // A list of all trading days without that Monday says the same.
    symbol.session_holidays.clear();
    std::vector<std::pair<std::int64_t, std::int64_t>> sessions;
    for (const Bar& row : rows) sessions.emplace_back(row.timestamp, row.timestamp + 390 * kMin);
    all_days = sessions;
    CHECK(plan(tuesday + opening, tuesday + 4 * kDay).window_script_bars == 1);
    CHECK(plan(tuesday + opening + kMin, tuesday + 4 * kDay).window_script_bars == 0);
    CHECK(plan(kBase + 14 * kDay, kBase + 21 * kDay).preroll_last_bar_ms == tuesday + opening);
}

// Bars of some days each from kBase on, whatever the rows are.
class SomeDays final : public pineforge::TimeframeAggregator::PeriodSource {
public:
    explicit SomeDays(int days) : length_(days * kDay) {}
    bool stamp_at(std::int64_t ms, std::int64_t& stamp, bool& last) override {
        std::int64_t next = 0;
        last = false;
        return period_bounds(ms, stamp, next);
    }
    std::int64_t last_stamp() const override { return kBase; }
    std::size_t stamps_held() const override { return 0; }
    bool period_bounds(std::int64_t ms, std::int64_t& open, std::int64_t& next) override {
        open = ms - (ms - kBase) % length_;
        next = open + length_;
        return true;
    }

private:
    std::int64_t length_;
};

// A chart of three days from daily rows, 21 days from 1 January. T is the 16th, and two of the
// five bars before it are wanted: those of the 10th and the 13th.
void fixture_bars_counted_from_the_rows() {
    scenario = "the bars of several days are planned over the rows that the run gets";
    pineforge::SymInfo symbol;
    symbol.timezone = "UTC";
    symbol.session = "24x7";
    const pineforge::SessionDates none{};
    const SelectedPlanRequest request =
        make_request(kBase + 15 * kDay, kBase + 21 * kDay, kBase, 2, "1D", "3D");
    const auto plan_without = [&](std::initializer_list<int> missing) {
        std::vector<Bar> rows;
        for (int day = 0; day < 21; ++day) {
            bool held = true;
            for (const int gone : missing) held = held && day != gone;
            if (held) rows.push_back(row_at(kBase + day * kDay));
        }
        return pineforge::plan_selected_primary_with_days(rows.data(), rows.size(), request,
            {symbol, none, [](const Bar*, std::size_t) { return std::make_shared<SomeDays>(3); }});
    };

    // Without a row on the 10th that bar's first row is the one of the 11th. A run from there has
    // no bar of the 10th, because it opens before the first row. So the rows start on the 9th.
    Expect x;
    x.supplied_input = 20;
    x.supplied_script = 7;
    x.available = 5;
    x.used = 2;
    x.trimmed = 3;
    x.trim_index = 8;
    x.fed_input = 12;
    x.fed_script = 4;
    x.preroll_input = 6;
    x.window_input = 6;
    x.window_script = 2;
    x.trim_start = kBase + 9 * kDay;
    x.preroll_first = kBase + 9 * kDay;
    x.preroll_last = kBase + 12 * kDay;
    x.supplied_first = kBase;
    x.supplied_last = x.fed_last = x.window_last = kBase + 20 * kDay;
    x.fed_first = kBase + 8 * kDay;
    x.window_first = kBase + 15 * kDay;
    expect_ok(plan_without({9}), x);

    // The bar of the 7th has only the row at its open. From there it is a third bar before T, and
    // from the 11th there is only one.
    expect_refused(plan_without({7, 8, 9}), SelectedPlanStatus::CalendarUnsupported, "rows", -1,
                   kBase + 10 * kDay);
}

// A bar of 3 and 4 January. The 4th closes at 13:00 by its own hours, so at 14:00 the bar's trading
// is over: a range from there on does not cut it, and it counts among the bars before. The bar of
// the 1st and 2nd opens before the first row, so it is no chart bar.
void fixture_a_short_day_ends_a_counted_bar() {
    scenario = "a range behind the early close of a bar's last day leaves the bar whole";
    pineforge::SymInfo symbol;
    symbol.timezone = "UTC";
    symbol.session = "0930-1600:23456";
    symbol.session_corrections = {{20240104, "0930-1300"}};
    const pineforge::SessionDates none{};
    std::vector<Bar> rows;
    for (const int day : {1, 2, 3, 4}) {
        const auto opening = kBase + day * kDay + 9 * kHour + 30 * kMin;
        add_span(rows, opening, opening + (day == 3 ? 4 : 7) * kHour, kHour);
    }
    auto request = make_request(kBase + 3 * kDay + 14 * kHour, kBase + 6 * kDay, kBase, 1, "60", "2D");
    request.session = symbol.session;
    const auto plan = pineforge::plan_selected_primary_with_days(rows.data(), rows.size(), request,
        {symbol, none, [](const Bar*, std::size_t) { return std::make_shared<SomeDays>(2); }});
    CHECK(plan.status == SelectedPlanStatus::Ok);
    CHECK(plan.available_script_bars == 1 && plan.used_script_bars == 1);
    CHECK(plan.preroll_input_bars == 18 && plan.window_input_bars == 7);
}

}  // namespace

int main() {
    fixture_full_1m_to_60m();
    fixture_n_zero();
    fixture_n_above_available();
    fixture_full_1m_to_240m();
    fixture_sparse_1m_to_60m();
    fixture_sparse_1m_to_240m();
    fixture_passthrough_raw();
    fixture_off_grid_raw_labels();
    fixture_empty_feed();
    fixture_no_window_pending_preroll();
    fixture_unsealed_window_tail();
    fixture_closing_seal_clipped_session();
    fixture_minute_charts();
    fixture_crossing_input();
    fixture_utc_aliases();
    fixture_same_non_utc_zone();
    fixture_two_zones();
    fixture_clock_refusals();
    fixture_request_refusals();
    fixture_bounded_hourly_start();
    fixture_bounds_inside_a_period();
    fixture_row_refusals();
    fixture_openings_around_an_end();
    fixture_listed_days_end_the_last_bar();
    fixture_first_day_opens_the_bar();
    fixture_bars_counted_from_the_rows();
    fixture_a_short_day_ends_a_counted_bar();
    if (failures != 0) {
        std::fprintf(stderr, "test_selected_primary_plan: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("test_selected_primary_plan: all checks passed\n");
    return 0;
}
