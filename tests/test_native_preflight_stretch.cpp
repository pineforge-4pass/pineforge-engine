// The check of all bars before the first one answers as if it asked its calendar
// about each of them.
//
// preflight_native_inputs asks once for a stretch of bars that follow each other
// at one length and passes the bars at the openings of that stretch. The
// reference below asks for every bar and makes every check in the order of the
// refusals. Both read the same feeds: whole ones, and ones with a single bar
// spoiled at a place drawn at random. They must refuse the same bar for the same
// reason, for a batch and for the warmup of a stream, which also refuses gaps.
//
// Source-free: this TU links the generic kernel alone.

#include <pineforge/engine.hpp>
#include <pineforge/market_driver.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/native_run_spec.hpp>

#include "../src/native_calendar_memo.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <vector>

namespace {
using namespace pineforge;
namespace nc = pineforge::native_calendar;
using Error = NativeInputPreflightError;

int failures = 0;

#define CHECK(condition) do {                                                  \
    if (!(condition) && ++failures <= 20)                                      \
        std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
} while (0)

constexpr std::int64_t kDay = 24 * 60 * 60'000;
constexpr std::size_t kBars = 400;

struct Feed {
    const char* session;
    const char* zone;
    const char* length;
    std::int64_t from;
};

// Every answer is asked for alone, without a memo, and kept for its instant.
struct Reference {
    nc::SessionCalendar calendar;
    nc::Timeframe length;
    std::map<std::int64_t, std::optional<nc::NativeInterval>> kept;

    const std::optional<nc::NativeInterval>& at(std::int64_t ms) {
        const auto found = kept.find(ms);
        if (found != kept.end()) return found->second;
        return kept[ms] = nc::interval_containing(calendar, length, ms);
    }

    NativeInputPreflightResult check(const std::vector<Bar>& bars, NativeInputPolicy policy) {
        const auto refused = [](Error error, std::size_t index) {
            NativeInputPreflightResult out;
            out.error = error;
            out.index = static_cast<int>(index);
            return out;
        };
        nc::SessionDayMemo memo;
        // No feed here lists a date of its own.
        SymInfo symbol;
        symbol.timezone = calendar.timezone();
        symbol.session = calendar.literal();
        std::int64_t last_open = 0;
        for (std::size_t i = 0; i < bars.size(); ++i) {
            const Bar& bar = bars[i];
            const std::int64_t earlier = i ? bars[i - 1].timestamp : 0;
            if (!native_bar_structurally_valid(bar) || !(bar.low > 0.0))
                return refused(Error::StructuralInvalid, i);
            if (i && earlier < 0
                && bar.timestamp > std::numeric_limits<std::int64_t>::max() + earlier)
                return refused(Error::TimestampDeltaOverflow, i);
            const auto& interval = at(bar.timestamp);
            if (!interval) return refused(Error::Unaligned, i);
            if (bar.timestamp != interval->open_ms && bar.timestamp != interval->eligible_open_ms)
                return refused(Error::OffGridLabel, i);
            if (i && bar.timestamp <= earlier) return refused(Error::NotStrictlyIncreasing, i);
            if (i && interval->open_ms <= last_open) return refused(Error::OverlappingSlot, i);
            if (i && policy == NativeInputPolicy::StreamWarmup
                && !nc::follows_without_gap(calendar, symbol, length, last_open,
                                            interval->eligible_open_ms, memo))
                return refused(Error::InSessionGap, i);
            last_open = interval->open_ms;
        }
        return {};
    }
};

// What is wrong with the bar at the place drawn. The first one leaves it alone.
enum class Fault {
    None, NoPrice, BelowZero, OffTheGrid, Twice, Backward, LeftOut, LeftOutTen, HalfALengthOn,
    MidnightOfItsDay, FarBack, FarAhead, BothLabels, Count
};

std::vector<Bar> spoiled(std::vector<Bar> bars, Fault fault, std::size_t at, Reference& reference) {
    const auto place = bars.begin() + static_cast<std::ptrdiff_t>(at);
    Bar& bar = bars[at];
    switch (fault) {
    case Fault::None:
    case Fault::Count: break;
    case Fault::NoPrice: bar.close = std::numeric_limits<double>::quiet_NaN(); break;
    case Fault::BelowZero: bar.low = -1.0; break;
    case Fault::OffTheGrid: ++bar.timestamp; break;
    case Fault::Twice: bar.timestamp = bars[at - 1].timestamp; break;
    case Fault::Backward: bar.timestamp = bars[at - 2].timestamp; break;
    case Fault::LeftOut: bars.erase(place); break;
    case Fault::LeftOutTen: bars.erase(place, place + 10); break;
    case Fault::HalfALengthOn:
        bar.timestamp += (bars[at + 1].timestamp - bar.timestamp) / 2;
        break;
    case Fault::MidnightOfItsDay: bar.timestamp -= bar.timestamp % kDay; break;
    case Fault::FarBack: bar.timestamp = std::numeric_limits<std::int64_t>::min() + 1; break;
    case Fault::FarAhead: bar.timestamp = std::numeric_limits<std::int64_t>::max(); break;
    case Fault::BothLabels:
        // A bar whose slot opened in a break has two labels: here both come.
        for (std::size_t i = at; i < bars.size(); ++i) {
            const auto& slot = reference.at(bars[i].timestamp);
            if (!slot || slot->open_ms == slot->eligible_open_ms) continue;
            Bar other = bars[i];
            other.timestamp = slot->open_ms;
            bars[i].timestamp = slot->eligible_open_ms;
            bars.insert(bars.begin() + static_cast<std::ptrdiff_t>(i), other);
            break;
        }
        break;
    }
    return bars;
}

void both_refuse_the_same_bar() {
    const Feed feeds[] = {
        {"24x7", "UTC", "1", 1735689600000LL},                          // 2025-01-01 00:00 UTC
        {"24x7", "UTC", "45", 1735689600000LL},
        {"24x7", "UTC", "1", -3 * kDay},                                // before 1970
        {"0930-1130U1300-1600", "UTC", "60", 1736155800000LL},          // 2025-01-06 09:30 UTC
        {"0930-1600", "America/New_York", "5", 1741357800000LL},        // 2025-03-07 14:30 UTC
        {"0930-1600", "America/New_York", "60", 1741357800000LL},
        {"0900-1130,1230-1500", "Asia/Tokyo", "15", 1736121600000LL},   // 2025-01-06 00:00 UTC
        {"1800-1700", "America/New_York", "240", 1741302000000LL},      // 2025-03-06 23:00 UTC
        {"24x7", "UTC", "D", 1735689600000LL},
        {"0800-1630", "Europe/London", "W", 1736150400000LL},           // 2025-01-06 08:00 UTC
    };
    std::mt19937_64 random(20251222);
    std::array<int, 16> seen{};
    for (const Feed& feed : feeds) {
        const auto calendar = nc::parse_session(feed.session, feed.zone);
        const auto length = nc::parse_timeframe(feed.length);
        CHECK(calendar && length);
        if (!calendar || !length) continue;
        Reference reference{*calendar, *length, {}};
        std::vector<Bar> bars;
        for (std::int64_t open = feed.from; bars.size() < kBars;) {
            const auto& interval = reference.at(open);
            CHECK(interval && interval->next_input_open_ms > open);
            if (!interval || interval->next_input_open_ms <= open) return;
            bars.push_back({100.0, 101.0, 99.0, 100.0, 1.0, open});
            open = interval->next_input_open_ms;
        }
        NativeRunSpec spec;
        spec.identity = {"preflight-stretch", 1};
        spec.input_tf = spec.script_tf = feed.length;
        spec.session = feed.session;
        spec.timezone = feed.zone;
        for (int fault = 0; fault < static_cast<int>(Fault::Count); ++fault) {
            for (int place = 0; place < 6; ++place) {
                const std::size_t at = 2 + random() % (kBars - 13);
                const auto read = spoiled(bars, static_cast<Fault>(fault), at, reference);
                for (auto policy : {NativeInputPolicy::Batch, NativeInputPolicy::StreamWarmup}) {
                    const auto want = reference.check(read, policy);
                    const auto got = preflight_native_inputs(
                        spec, read.data(), static_cast<int>(read.size()), policy);
                    ++seen[static_cast<std::size_t>(want.error)];
                    const bool same = got.error == want.error && got.index == want.index;
                    CHECK(same);
                    if (!same)
                        std::fprintf(stderr, "  '%s' %s %s, fault %d at %zu: %d at %d, wanted %d at %d\n",
                                     feed.session, feed.zone, feed.length, fault, at,
                                     static_cast<int>(got.error), got.index,
                                     static_cast<int>(want.error), want.index);
                }
            }
        }
    }
    // Whole feeds passed, and every reason to refuse a bar was met.
    for (auto error : {Error::None, Error::StructuralInvalid, Error::Unaligned, Error::OffGridLabel,
                       Error::NotStrictlyIncreasing, Error::OverlappingSlot, Error::InSessionGap,
                       Error::TimestampDeltaOverflow}) {
        const int feeds_met = seen[static_cast<std::size_t>(error)];
        std::printf("answer %2d: %4d feeds\n", static_cast<int>(error), feeds_met);
        CHECK(feeds_met > 0);
    }
}

// The hourly bars of a run over lunch pass, and so do those of hours read as they
// are written, where a comma begins a new grid. Neither feed passes as the other.
void a_comma_joins_the_hours_as_in_a_run() {
    NativeRunSpec spec;
    spec.identity = {"preflight-comma", 1};
    spec.input_tf = spec.script_tf = "60";
    spec.session = "0930-1130,1300-1600";
    spec.timezone = "UTC";
    const auto feed = [](std::initializer_list<int> minutes) {
        std::vector<Bar> bars;
        for (int minute : minutes)  // from 2025-01-06 09:30 UTC
            bars.push_back({100.0, 101.0, 99.0, 100.0, 1.0, 1736155800000LL + minute * 60'000LL});
        return bars;
    };
    const auto joined = feed({0, 60, 210, 240, 300, 360});  // 13:00 is the bar of 12:30, then 13:30
    const auto written = feed({0, 60, 210, 270, 330});      // 13:00, then 14:00
    for (auto policy : {NativeInputPolicy::Batch, NativeInputPolicy::StreamWarmup}) {
        const auto check = [&](const std::vector<Bar>& bars, auto... reading) {
            return preflight_native_inputs(
                spec, bars.data(), static_cast<int>(bars.size()), policy, reading...);
        };
        CHECK(check(joined).error == Error::None);
        CHECK(check(written, nc::as_written).error == Error::None);
        const auto off = check(written);
        CHECK(off.error == Error::OffGridLabel && off.index == 3);
        const auto apart = check(joined, nc::as_written);
        CHECK(apart.error == Error::OffGridLabel && apart.index == 3);
    }
}

// The numbers of one bar, in every mixture of a few that matter, against what
// the headers say of them: finite prices, the open and the close between the low
// and the high, a finite volume not below zero, and above zero unless the feed's
// tolerance says otherwise. A feed whose prices can go below zero can also have no
// volume, which is NaN.
void a_bar_is_judged_by_its_own_numbers() {
    constexpr double none = std::numeric_limits<double>::quiet_NaN();
    constexpr double endless = std::numeric_limits<double>::infinity();
    const double numbers[] = {none, -endless, -1.0, -0.0, 0.0, 1.0,
                              std::numeric_limits<double>::max(), endless};
    const auto mixtures = [&numbers](auto&& look) {
        for (double open : numbers) for (double high : numbers) for (double low : numbers)
            for (double close : numbers) for (double volume : numbers) {
                const Bar bar{open, high, low, close, volume, 1735689600000LL};
                const bool shaped = std::isfinite(open) && std::isfinite(high) && std::isfinite(low)
                    && std::isfinite(close) && high >= std::max(open, close)
                    && low <= std::min(open, close);
                look(bar, shaped, std::isfinite(volume) && volume >= 0.0);
            }
    };
    NativeRunSpec spec;
    spec.identity = {"preflight-numbers", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.session = "24x7";
    spec.timezone = "UTC";
    for (auto tolerance : {NativeFeedTolerance::None, NativeFeedTolerance::BatchStructuralBars,
                           NativeFeedTolerance::WarmupNonNegativeOHLC}) {
        spec.legacy_tolerance = tolerance;
        const bool signed_prices = tolerance == NativeFeedTolerance::BatchStructuralBars;
        mixtures([&](const Bar& bar, bool shaped, bool counted) {
            const bool signed_bar = shaped && (counted || std::isnan(bar.volume));
            const bool priced_bar = shaped && counted && bar.low > 0.0;
            CHECK(native_signed_bar_structurally_valid(bar) == signed_bar);
            CHECK(native_bar_structurally_valid(bar) == priced_bar);
            CHECK(native_live_bar_structurally_valid(spec, bar) == (signed_prices ? signed_bar : priced_bar));
        });
        // The bars that pass make one feed. Of the others every seventh is read
        // as a feed of its own.
        for (auto policy : {NativeInputPolicy::Batch, NativeInputPolicy::StreamWarmup}) {
            const bool warmup = policy == NativeInputPolicy::StreamWarmup;
            std::vector<Bar> passed, refused;
            mixtures([&](Bar bar, bool shaped, bool counted) {
                const bool priced = signed_prices || bar.low > 0.0
                    || (warmup && tolerance == NativeFeedTolerance::WarmupNonNegativeOHLC
                        && bar.low == 0.0);
                const bool volume = counted || (signed_prices && std::isnan(bar.volume));
                auto& bars = shaped && priced && volume ? passed : refused;
                bar.timestamp += static_cast<std::int64_t>(bars.size()) * 60'000;
                bars.push_back(bar);
            });
            CHECK(!passed.empty() && !refused.empty());
            const auto whole = preflight_native_inputs(
                spec, passed.data(), static_cast<int>(passed.size()), policy);
            CHECK(whole.error == Error::None);
            if (whole.error != Error::None)
                std::fprintf(stderr, "  bar %d of the good ones refused\n", whole.index);
            for (std::size_t i = 0; i < refused.size(); i += 7) {
                const auto got = preflight_native_inputs(spec, &refused[i], 1, policy);
                CHECK(got.error == Error::StructuralInvalid && got.index == 0);
            }
        }
    }
}

}  // namespace

int main() {
    a_bar_is_judged_by_its_own_numbers();
    both_refuse_the_same_bar();
    a_comma_joins_the_hours_as_in_a_run();
    if (failures) std::fprintf(stderr, "%d checks failed\n", failures);
    return failures == 0 ? 0 : 1;
}
