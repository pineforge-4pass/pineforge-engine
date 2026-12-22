#include <pineforge/native_calendar.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/timeframe.hpp>
#include "../src/timezone.hpp"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>

namespace {
std::uint64_t resolutions;
void* label_find;
void* clock_step;
struct Work { std::uint64_t finds, steps; };
Work work{};

// As in bench_waiting_orders, nonvirtual member pointers on the ELF C++
// ABI start with the code address. Capture them outside the profiler.
template<class Method>
void* address(Method method) {
    void* result;
    static_assert(sizeof method >= sizeof result);
    std::memcpy(&result, &method, sizeof result);
    return result;
}
}

// Count the full lookup, including calls inlined into the feed loop.
extern "C" __attribute__((no_instrument_function))
void __cyg_profile_func_enter(void* function, void*) {
    if (function == reinterpret_cast<void*>(&pineforge::session_period_last_traded_close_ms))
        ++resolutions;
    if (function == label_find) ++work.finds;
    if (function == clock_step) ++work.steps;
}

extern "C" __attribute__((no_instrument_function))
void __cyg_profile_func_exit(void*, void*) {}

namespace {
constexpr int weeks = 60;
constexpr int days = weeks * 7;
constexpr std::int64_t minute = 60000;

bool measure(const std::string& target, int periods) {
    using namespace pineforge;
    const std::string zone = "America/Toronto";
    TimeframeAggregator agg(target, "1", zone, "2300-0400:1234567");
    const auto first = native_calendar::native_civil_days(2024, 1, 7);
    const auto open = [&](int day) { return wall_minute_ms((first + day) * 1440 + 23 * 60, zone); };
    std::uint64_t digest = 14695981039346656037ULL;
    const auto mix = [&](const auto& value) {
        auto bytes = reinterpret_cast<const unsigned char*>(&value);
        for (std::size_t i = 0; i < sizeof value; ++i)
            digest = (digest ^ bytes[i]) * 1099511628211ULL;
    };
    const auto mix_bar = [&](const Bar& bar, int count) {
        mix(bar.timestamp); mix(bar.open); mix(bar.high); mix(bar.low);
        mix(bar.close); mix(bar.volume); mix(count);
    };
    int inputs = 0, complete = 0;
    resolutions = 0;
    for (int day = 0; day < days; ++day) {
        // Walk elapsed minutes through both the missing and repeated hour.
        const auto close = wall_minute_ms((first + day + 1) * 1440 + 4 * 60, zone);
        std::optional<std::int64_t> successor;
        if (day + 1 < days) successor = open(day + 1);
        for (auto ms = open(day); ms < close; ms += minute) {
            const double p = 100 + inputs++ % 97;
            const Bar input{p, p + 2, p - 2, p + 1, 1, ms};
            const auto out = agg.feed(input, ms + minute < close ? ms + minute : successor,
                                      std::nullopt, "1", target);
            mix_bar(out.bar, out.sub_bar_count);
            mix(out.is_complete); mix(out.current_reached_end);
            mix(out.earlier_completion.has_value());
            if (out.earlier_completion)
                mix_bar(out.earlier_completion->bar, out.earlier_completion->sub_bar_count);
            complete += out.is_complete;
        }
    }
    std::cout << target << " inputs=" << inputs << " periods=" << periods
              << " completed=" << complete << " resolutions=" << resolutions
              << " digest=" << digest << '\n';
    return complete == periods && resolutions > 0 && resolutions <= static_cast<unsigned>(periods);
}

bool measure_session(const std::string& session, int open, int close, unsigned expected) {
    using namespace pineforge;
    const std::string zone = "America/Toronto";
    const auto monday = native_calendar::native_civil_days(2024, 1, 8);
    // Two full weeks. Sample both sides of lunch, including the last minute
    // of each window. The final input has no known successor.
    constexpr int per_day = 4, count = 14 * per_day;
    std::int64_t stamps[count]{};
    int n = 0;
    for (int day = 0; day < 14; ++day)
        for (int at : {open, 12 * 60 - 1, 13 * 60, close - 1})
            stamps[n++] = wall_minute_ms((monday + day) * 1440 + at, zone);

    const auto check = [&](const std::string& target, int width) {
        TimeframeAggregator agg(target, "1", zone, session);
        resolutions = 0;
        for (int start = 0; start < count; start += width) {
            const auto before = resolutions;
            for (int j = 0; j < width; ++j) {
                const int i = start + j;
                const Bar input{10, 11, 9, 10, 1, stamps[i]};
                std::optional<std::int64_t> next;
                if (i + 1 < count) next = stamps[i + 1];
                const auto out = agg.feed(input, next, std::nullopt, "1", target);
                if (out.sub_bar_count != j + 1 || out.is_complete != (j + 1 == width)) {
                    std::cerr << "NOT COMPARED: " << target << " session='" << session
                              << "' input=" << i << " bars=" << out.sub_bar_count << '/' << j + 1
                              << " complete=" << out.is_complete << '/' << (j + 1 == width) << '\n';
                    return false;
                }
            }
            if (resolutions - before != expected) {
                std::cerr << "FAIL: " << target << " session='" << session << "' period="
                          << start / width << " resolutions=" << resolutions - before
                          << '/' << expected << '\n';
                return false;
            }
        }
        std::cout << target << " session='" << session << "' inputs=" << count
                  << " periods=" << count / width << " resolutions=" << resolutions << '\n';
        return true;
    };
    const bool daily = check("D", per_day);
    const bool weekly = check("W", 7 * per_day);
    return daily && weekly;
}
}  // namespace

namespace {
struct LateFeed final : pineforge::NativeStrategyHost {
    void on_native_bar(const pineforge::Bar&, const pineforge::NativeDecisionContext&) override {}

    Work measure(int gap) {
        using namespace pineforge;
        using Step = std::optional<AggregatedBar> (TimeframeAggregator::*)(
            FixedPeriodClock&, int64_t, int64_t, std::optional<int64_t>, const SessionDates*) const;
        label_find = address(&SecurityEvalState::Labels::find);
        clock_step = address(static_cast<Step>(&TimeframeAggregator::next_fixed_completion));
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        constexpr int64_t start = 1736121600000LL;
        const auto late = start + gap * kMsPerDay;
        const Bar input{10, 11, 9, 10, 4, start};
        const Bar feed[]{{20, 22, 19, 21, 3, late}, {24, 26, 23, 25, 8, late + 10000}};
        if (!set_native_security_feed("5S", feed, 2)) throw std::runtime_error(last_error());
        register_security_eval(0, "5S", "2S");
        prepare_native_security_feeds(&input, 1);
        auto& site = security_eval_states_.front();
        if (!native_fixed_security_clock(site)) throw std::runtime_error("not a fixed clock");
        site.fixed_clock.cursor_ms = start;
        site.aggregator.observe_fixed(site.fixed_clock, input);
        work = {};
        const auto horizon = late + 15000;
        for (const auto* expected : {&input, &feed[0], &feed[1]}) {
            const auto out = next_native_fixed_security_bar(site, horizon);
            if (!out || !out->is_complete || out->sub_bar_count != (expected == &input)
                || std::memcmp(&out->bar, expected, sizeof(Bar)) != 0)
                throw std::runtime_error("late feed changed the observed or official row");
        }
        if (next_native_fixed_security_bar(site, horizon) || site.fixed_clock.cursor_ms != horizon)
            throw std::runtime_error("late feed left the wrong cursor or an extra row");
        return work;
    }
};

bool late_feed_work() {
    const auto near = LateFeed{}.measure(1);
    const auto far = LateFeed{}.measure(30);
    std::cout << "1d finds/steps " << near.finds << '/' << near.steps
              << ", 30d " << far.finds << '/' << far.steps << '\n';
    return near.finds && near.steps && near.finds <= 4 && near.steps <= 5
        && far.finds == near.finds && far.steps == near.steps;
}
}

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "late-feed") == 0) return late_feed_work() ? 0 : 1;
    const bool daily = measure("D", days);
    const bool weekly = measure("W", weeks);
    const bool empty = measure_session("", 0, 24 * 60, 0);
    const bool continuous = measure_session("24x7", 0, 24 * 60, 0);
    // All seven days keep the split session on the nominal clock, not a masked interval.
    const bool lunch = measure_session("0900-1200,1300-1600:1234567", 9 * 60, 16 * 60, 1);
    // These hours open at 17:00 the evening before: one lookup a period too.
    const bool evening = measure_session("1700-1700:1234567", -7 * 60, 17 * 60, 1);
    return daily && weekly && empty && continuous && lunch && evening ? 0 : 1;
}
