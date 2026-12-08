// A one-input request bucket whose end is the session close (#1466).
//
// A "30" request on a 15-minute chart, fed from a one-minute auxiliary feed,
// lookahead off, on a one-window session in UTC that closes at 15:00. Every
// minute of a chart bar closes at that chart bar's own value.
//
// The rules (TimeframeAggregator::feed_ratio_mode): a bucket completes on the
// chart bar whose close reaches its end when the next input opens a later
// bucket (the caller's close hint), whatever its slots hold; and the
// session's close caps the end of its last bucket. So the last bucket of a
// session completes on the session's last chart bar, here the 14:45 bar,
// before that bar's body runs.
//
// Each session gets two rows. In the "pending" row the bucket before the
// last one holds a single minute and is still pending when the last bucket's
// only input, the 14:45 minute, arrives; that minute completes the earlier
// bucket and then its own. In the "complete" row (the control) the earlier
// bucket prints both of its chart bars and completes on its own last minute.
//   0900-1500: "30" buckets open at 09:00, 09:30, ..., 14:30; the close lies
//     on that grid.
//   0915-1500: "30" buckets open at 09:15, 09:45, ..., 14:45, and the last
//     one is cut to 15 minutes by the close, so the close lies inside that
//     bucket's grid cell. Before the fix the "pending" row's last bucket
//     waited for the next session's first minute: the caller's close was
//     tested by the open of the bucket holding it, which is the last
//     bucket's own open; and the session-final rule for a bucket's only
//     input runs only after a complete bucket.
//
// Expected, derived from the rules: the "30" close seen on each chart bar
// (0 = na before the first completed bucket), and the completed closes in
// order, with no bucket dropped or repeated.
// Engine-only: no TradingView side.

#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using pineforge::Bar;

constexpr std::int64_t kMinute = 60000;
constexpr std::int64_t kHour = 60 * kMinute;
constexpr std::int64_t kDay = 24 * kHour;
// 2024-02-05 00:00 UTC, an invented Monday.
constexpr std::int64_t kDayOne = 1707091200000;

int failures = 0;

std::int64_t at(int day, int hour, int minute) {
    return kDayOne + day * kDay + hour * kHour + minute * kMinute;
}

class HalfHourHost : public pineforge::source::PineStrategyHost {
public:
    explicit HalfHourHost(const char* session) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(session);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "30", input_tf_, false, false);
    }
    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0 || !is_complete) return;
        req_latest_ = bar.close;
        completed_.push_back(bar.close);
    }
    void on_source_bar(const Bar&) override { req_seen_.push_back(req_latest_); }
    const std::vector<double>& seen() const { return req_seen_; }
    const std::vector<double>& completed() const { return completed_; }

private:
    double req_latest_ = 0.0;  // 0 = na: no bucket completed yet
    std::vector<double> req_seen_;
    std::vector<double> completed_;
};

struct Candle {
    std::int64_t open_ms;
    double price;
    int minutes_traded;
};

void row(const char* name, const char* session, const std::vector<Candle>& candles,
         const std::vector<double>& expected_seen,
         const std::vector<double>& expected_completed) {
    std::vector<Bar> chart;
    std::vector<Bar> minutes;
    for (const Candle& c : candles) {
        const double p = c.price;
        chart.push_back(Bar{p, p, p, p, static_cast<double>(c.minutes_traded), c.open_ms});
        for (int i = 0; i < c.minutes_traded; ++i)
            minutes.push_back(Bar{p, p, p, p, 1.0, c.open_ms + i * kMinute});
    }
    HalfHourHost host(session);
    if (!host.set_aux_security_feed(minutes.data(), static_cast<int>(minutes.size()), "1")) {
        ++failures;
        std::printf("ROW %s FAIL \"minute feed installed\" \"NOT COMPARED: %s\"\n", name,
                    host.last_error().c_str());
        return;
    }
    host.run(chart.data(), static_cast<int>(chart.size()), "15", "15");
    if (!host.last_error().empty()) {
        ++failures;
        std::printf("ROW %s FAIL \"run succeeds\" \"%s\"\n", name, host.last_error().c_str());
        return;
    }
    const std::vector<double>& seen = host.seen();
    if (seen.size() != expected_seen.size()) {
        ++failures;
        std::printf("ROW %s FAIL \"chart bars %zu\" \"NOT COMPARED: chart bars %zu\"\n", name,
                    expected_seen.size(), seen.size());
        return;
    }
    for (std::size_t i = 0; i < seen.size(); ++i) {
        if (seen[i] == expected_seen[i]) continue;
        ++failures;
        std::printf("ROW %s FAIL \"bar %zu (%lld) sees %.17g\" \"%.17g\"\n", name, i,
                    static_cast<long long>(chart[i].timestamp), expected_seen[i], seen[i]);
        return;
    }
    if (host.completed() != expected_completed) {
        ++failures;
        std::printf("ROW %s FAIL \"%zu completed buckets\" \"%zu completed\"\n", name,
                    expected_completed.size(), host.completed().size());
        return;
    }
    std::printf("ROW %s PASS\n", name);
}

}  // namespace

int main() {
    // The close on the grid. Pending: the 14:00 bucket holds only 14:00 when
    // the 14:30 bucket's only minute, 14:45, arrives.
    row("close_on_the_grid_after_a_pending_bucket", "0900-1500",
        {{at(0, 13, 30), 110.0, 15}, {at(0, 13, 45), 111.0, 15}, {at(0, 14, 0), 120.0, 1},
         {at(0, 14, 45), 145.0, 1}, {at(1, 9, 0), 150.0, 15}, {at(1, 9, 15), 151.0, 15}},
        {0.0, 111.0, 111.0, 145.0, 145.0, 151.0}, {111.0, 120.0, 145.0, 151.0});
    // Control: the 14:00 bucket completed on its own last minute.
    row("close_on_the_grid_after_a_complete_bucket", "0900-1500",
        {{at(0, 13, 30), 110.0, 15}, {at(0, 13, 45), 111.0, 15}, {at(0, 14, 0), 120.0, 15},
         {at(0, 14, 15), 121.0, 15}, {at(0, 14, 45), 145.0, 1}, {at(1, 9, 0), 150.0, 15},
         {at(1, 9, 15), 151.0, 15}},
        {0.0, 111.0, 111.0, 121.0, 145.0, 145.0, 151.0}, {111.0, 121.0, 145.0, 151.0});
    // The close off the grid. Pending: the 14:15 bucket holds only 14:15 when
    // the 14:45 bucket's only minute, 14:45, arrives.
    row("close_off_the_grid_after_a_pending_bucket", "0915-1500",
        {{at(0, 13, 45), 110.0, 15}, {at(0, 14, 0), 111.0, 15}, {at(0, 14, 15), 120.0, 1},
         {at(0, 14, 45), 145.0, 1}, {at(1, 9, 15), 150.0, 15}, {at(1, 9, 30), 151.0, 15}},
        {0.0, 111.0, 111.0, 145.0, 145.0, 151.0}, {111.0, 120.0, 145.0, 151.0});
    // Control: the 14:15 bucket completed on its own last minute.
    row("close_off_the_grid_after_a_complete_bucket", "0915-1500",
        {{at(0, 13, 45), 110.0, 15}, {at(0, 14, 0), 111.0, 15}, {at(0, 14, 15), 120.0, 15},
         {at(0, 14, 30), 121.0, 15}, {at(0, 14, 45), 145.0, 1}, {at(1, 9, 15), 150.0, 15},
         {at(1, 9, 30), 151.0, 15}},
        {0.0, 111.0, 111.0, 121.0, 145.0, 145.0, 151.0}, {111.0, 121.0, 145.0, 151.0});
    std::printf("test_issue_1466_session_close_one_input: %s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
