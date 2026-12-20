#include "native_current_fixture.hpp"
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60'000;
constexpr int day = 24 * 60;
constexpr auto origin = (4 * day + 7 * 60) * minute;
constexpr auto hours = "0700-0800U0830-0930";
constexpr auto closing = origin + 150 * minute;

// Same two days as test_session_end_chart_bars, in minutes from 07:00.
void append(std::vector<Bar>& feed, int first, int last) {
    for (int at = first; at <= last; at += 15) {
        const double price = 100 + at;
        feed.push_back({price, price, price, price, at == 150 ? 10.0 : 1.0, origin + at * minute});
    }
}

struct Daily final : source::PineStrategyHost {
    struct Read { Bar chart, requested; };
    std::vector<Read> reads;
    Bar confirmed{};
    int publications = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) {
            confirmed = bar;
            ++publications;
        }
    }
    void on_source_bar(const Bar& bar) override { reads.push_back({bar, confirmed}); }
};

bool daily_request(const std::vector<Bar>& feed) {
    Daily host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(hours);
    host.run(feed.data(), static_cast<int>(feed.size()), "15", "60");
    if (host.last_run_status() || !host.last_error().empty() || host.reads.size() != 6) {
        std::cerr << "NOT COMPARED daily: expected 6 bars, status 0, no error; got "
                  << host.reads.size() << ", " << host.last_run_status() << ", "
                  << host.last_error() << '\n';
        return false;
    }
    // Rule 24: publish on the chart bar reaching the day's end. The break
    // counts on the clock. The last slot has 1+1+10, the day 4+2+12, and
    // both close at 100+150. Day two ends at 100+1440+135, with 4+2+2.
    const int opens[] = {0, 60, 120, day, day + 60, day + 120};
    const double closes[] = {0, 0, 250, 250, 250, 1675};
    const double volumes[] = {0, 0, 18, 18, 18, 8};
    bool ok = true;
    for (std::size_t i = 0; i < host.reads.size(); ++i) {
        const auto& read = host.reads[i];
        const auto open = origin + opens[i] * minute;
        if (read.chart.timestamp != open) {
            std::cerr << "NOT COMPARED daily bar " << i << ": expected open " << open
                      << ", got " << read.chart.timestamp << '\n';
            return false;
        }
        if (read.requested.close != closes[i] || read.requested.volume != volumes[i]) {
            std::cerr << "FAIL daily bar " << i << ": expected request close/volume "
                      << closes[i] << '/' << volumes[i] << ", got " << read.requested.close
                      << '/' << read.requested.volume << '\n';
            ok = false;
        }
        if (i == 2 || i == 5) {
            const double volume = i == 2 ? 12 : 2;
            if (read.chart.close != closes[i] || read.chart.volume != volume) {
                std::cerr << "FAIL daily bar " << i << ": expected chart close/volume "
                          << closes[i] << '/' << volume << ", got " << read.chart.close
                          << '/' << read.chart.volume << '\n';
                ok = false;
            }
        }
    }
    if (host.publications != 2) {
        std::cerr << "FAIL daily: expected 2 publications, got " << host.publications << '\n';
        ok = false;
    }
    return ok;
}

struct Live final : NativeStrategyHost {
    std::vector<std::int64_t> opens, calculations;
    int delivered = 0;
    bool placed = false;
    void on_native_bar_open(const Bar&, const NativeDecisionContext& ctx) override {
        opens.push_back(ctx.script_bar_open_ms);
    }
    void on_native_bar(const Bar&, const NativeDecisionContext& ctx) override {
        calculations.push_back(ctx.script_bar_open_ms);
        if (calculations.size() == 3)
            placed = submit(r4_test::tx(1)).status == native_order::SubmitStatus::Accepted;
    }
    void on_native_tick(const Bar& bar, const NativeTickContext&) override {
        if (bar.timestamp == closing && bar.close == 250 && bar.volume == 10) ++delivered;
    }
};

bool late_tick(const std::vector<Bar>& feed) {
    Live host;
    auto spec = r4_test::spec("session-end");
    spec.session = hours;
    spec.input_tf = "15";
    spec.script_tf = "60";
    spec.close_execution = NativeCloseExecution::NextEligiblePoint;
    bool ok = host.configure_native(spec).status == NativeSetupStatus::Applied
        && host.stream_begin(feed.data(), 4, "15", "60");
    std::uint64_t sequence = 0;
    for (int at : {90, 105, 120, 135, 149})
        ok = ok && host.stream_push_tick({origin + at * minute, ++sequence, 100.0 + at, 1});
    ok = ok && host.stream_advance_time(closing);
    // The clock sealed 09:00 after the 09:29 print. All three slots are
    // finished; the 09:30 print can fill the waiting unit but owns no bar.
    const std::vector<std::int64_t> slots{origin, origin + 60 * minute, origin + 120 * minute};
    if (!ok || host.calculations != slots || host.opens != slots || !host.placed
        || host.physical_position().signed_units != 0) {
        std::cerr << "NOT COMPARED tick: expected success, 3 opens/calculations, order waiting, flat; got "
                  << ok << ", " << host.opens.size() << '/' << host.calculations.size() << ", "
                  << host.placed << ", " << host.physical_position().signed_units << ' '
                  << host.last_error() << '\n';
        return false;
    }
    if (!host.stream_push_tick({closing, ++sequence, 250, 10})
        || !host.stream_advance_time(closing + 15 * minute) || !host.stream_end(false)) {
        std::cerr << "NOT COMPARED tick: expected accepted print and completed stream, got "
                  << host.last_error() << '\n';
        return false;
    }
    const auto lots = host.native_open_lots(250);
    if (host.delivered != 1 || lots.size() != 1 || lots.front().signed_units != 1
        || lots.front().entry_price != 250) {
        std::cerr << "FAIL tick: expected 1 delivery and 1 unit filled at 250, got "
                  << host.delivered << " deliveries, " << lots.size() << " lots at "
                  << (lots.empty() ? 0 : lots.front().entry_price) << '\n';
        ok = false;
    }
    if (host.opens != slots || host.calculations != slots) {
        std::cerr << "FAIL tick: expected 3 opens/calculations, got " << host.opens.size()
                  << '/' << host.calculations.size() << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    std::vector<Bar> feed;
    append(feed, 0, 45);
    append(feed, 90, 150);
    append(feed, day, day + 45);
    append(feed, day + 90, day + 135);
    bool ok = daily_request(feed);
    ok &= late_tick(feed);
    return ok ? 0 : 1;
}
