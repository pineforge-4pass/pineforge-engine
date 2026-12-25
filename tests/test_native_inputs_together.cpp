// Several inputs can make one bar of the script. Those that only make it longer go into it
// together, and nobody can tell. Each program here runs as it is, and once more hearing every
// input, so that each goes in by itself. Both see the same bars, trade the same and leave the
// same state: also where the day has a break, where minutes are missing, where the last bar stays
// open, where the run is stopped, and with a path inside the bar.
//
// Red where an input that ends its bar, or one next to a gap, goes in with others, and where all
// of them go in one by one.
//
// Source-free: this TU runs in the kernel-only profile.
#include "native_current_fixture.hpp"
#include <pineforge/order_action.hpp>

#include <cstdint>
#include <cstring>
#include <random>
#include <utility>
#include <vector>

namespace {
using namespace r4_test;

constexpr std::int64_t kMinute = 60000, kDay = 1440 * kMinute;

// Every value as it stands in memory.
struct Words {
    std::vector<std::uint64_t> list;
    template<class... T> void operator()(T... values) { (add(values), ...); }

private:
    template<class T> void add(T value) {
        static_assert(std::is_arithmetic_v<T> || std::is_enum_v<T>);
        std::uint64_t word = 0;
        std::memcpy(&word, &value, sizeof value);
        list.push_back(word);
    }
};

// Holds a unit between a stop and a goal, and buys the next one when it is out.
struct Program : NativeStrategyHost {
    Words seen;
    int bars = 0, stops_at = -1;

    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        const auto& at = context.coordinate;
        seen(bar.open, bar.high, bar.low, bar.close, bar.volume, bar.timestamp, at.ordinal,
             at.interval_index, at.input_interval_index, at.open_ms, at.last_traded_close_ms,
             at.next_period_open_ms, at.effective_time_ms, context.decision_floor_ms,
             context.opens_session_day, context.closes_session_day, current_bar_.volume,
             bar_index_, diag_input_bars_processed_, native_continuation_hash());
        if (std::exchange(wants_in_, false)) (void)submit({no::Transact{1}, "in", ""});
        if (bars++ == stops_at) request_abort();
    }

    void on_native_applied(const no::ExecutionAppliedEvent& event,
                           const NativeDecisionContext& context) override {
        seen(event.ordinal, event.resolved_price, event.opened_units, event.closed_units,
             context.coordinate.effective_time_ms);
        if (!physical_position().lot_count) {
            (void)cancel_all();
            guarded_ = false;
            wants_in_ = true;
        } else if (!std::exchange(guarded_, true)) {
            (void)submit({no::Flatten{}, "stop", "", no::Stop{event.resolved_price - .4}});
            (void)submit({no::Flatten{}, "goal", "", no::Limit{event.resolved_price + .4}});
        }
    }

    std::vector<std::uint64_t> ending() {
        seen(bars, native_state().kind, last_error().size(), broker_state_hash(),
             native_continuation_hash(), bar_index_);
        ReportC report{};
        fill_report(&report);
        seen(report.total_trades, report.net_profit, report.input_bars_processed,
             report.script_bars_processed, report.equity_curve_len);
        for (std::int64_t i = 0; i < report.equity_curve_len; ++i)
            seen(report.equity_curve[i].time_ms, report.equity_curve[i].equity);
        free_report(&report);
        return seen.list;
    }

private:
    bool wants_in_ = true, guarded_ = false;
};

struct Listener : Program {
    std::size_t inputs = 0;
    void on_native_input(const Bar&, const NativeInputContext&) override { ++inputs; }
};

struct Case {
    const char* name;
    const char* script_tf;
    std::vector<Bar> bars;
    std::size_t tenths; // of its inputs go in together at least
    const char* session = "24x7";
    bool samples = false; // a path inside the bar
    int stops_at = -1;    // the bar at which its program stops the run
};

// Prices in hundredths that wander, at every minute that is wanted.
template<class Wanted>
std::vector<Bar> minutes(std::size_t count, std::int64_t start, Wanted wanted) {
    std::mt19937 random(20241223);
    const auto up_to = [&](unsigned most) { return static_cast<int>(random() % (most + 1)); };
    std::vector<Bar> bars;
    int close = 10000;
    for (std::int64_t at = start; bars.size() < count; at += kMinute) {
        if (!wanted(at / kMinute)) continue;
        const int from = close;
        close += up_to(12) - 6;
        const int high = std::max(from, close) + up_to(3);
        const int low = std::min(from, close) - up_to(3);
        bars.push_back({from / 100., high / 100., low / 100., close / 100., .1 + up_to(9), at});
    }
    return bars;
}

template<class P>
std::vector<std::uint64_t> play(P& program, const Case& run) {
    program.stops_at = run.stops_at;
    auto s = spec(run.name, .5);
    s.script_tf = run.script_tf;
    s.session = run.session;
    s.close_execution = NativeCloseExecution::NextEligiblePoint;
    s.event_retention = NativeEventRetention::Window;
    s.report_policy = NativeReportPolicy::KernelRecorded;
    if (run.samples) s.intrabar.value = IntrabarPath::synthesized{};
    REQUIRE(program.configure_native(s).status == NativeSetupStatus::Applied);
    program.run(run.bars.data(), static_cast<int>(run.bars.size()));
    return program.ending();
}

void same(const Case& run) {
    order_action::TradeWork work;
    order_action::TradeWork::active = &work;
    Program calm;
    Listener listener;
    const auto left = play(calm, run);
    const auto together = std::exchange(work.inputs, 0);
    const auto one_by_one = play(listener, run);
    order_action::TradeWork::active = nullptr;
    CHECK(left == one_by_one);
    CHECK(calm.bars > 1 && listener.inputs > static_cast<std::size_t>(calm.bars) && work.inputs == 0);
    CHECK(run.stops_at < 0 || calm.bars == run.stops_at + 1);
    // Only a library with assertions counts its work. The steps of the orders show whether this
    // one does.
    const auto wanted = work.journal_steps ? run.bars.size() * run.tenths : 0;
    CHECK(together * 10 >= wanted);
    if (together * 10 < wanted)
        std::printf("  %llu of %zu inputs\n", static_cast<unsigned long long>(together), run.bars.size());
}
}  // namespace

int main() {
    const auto always = [](std::int64_t) { return true; };
    const auto evening = T + kDay - 240 * kMinute; // so that they go over midnight
    const auto parted = minutes(900, T, [](std::int64_t minute) {
        const auto of_day = minute % 1440;
        return (of_day >= 540 && of_day < 720) || (of_day >= 780 && of_day < 1020);
    });
    const auto torn = minutes(1500, evening, [](std::int64_t minute) { return minute % 97 > 2; });
    const auto many = minutes(4000, T, always); // two days and most of a third
    const auto some = minutes(607, evening, always);
    const Case cases[] = {
        {"five", "5", some, 3},
        {"fifteen, and a break at noon", "15", parted, 7, "0900-1200,1300-1700"},
        {"an hour, and minutes missing", "60", torn, 8},
        {"a day", "D", many, 9},
        {"fifteen with a path", "15", some, 7, "24x7", true},
        {"stopped", "15", some, 3, "24x7", false, 20},
    };
    for (const auto& run : cases) test(run.name, [&] { same(run); });
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
