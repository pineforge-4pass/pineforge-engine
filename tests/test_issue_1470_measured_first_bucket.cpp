#include <pineforge/bar.hpp>
#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <initializer_list>
#include <vector>

namespace {

using pineforge::Bar;
using Millis = std::int64_t;
constexpr Millis kMinute = 60'000, kQuarter = 15 * kMinute, kHour = 60 * kMinute;
constexpr Millis kDay = 24 * kHour, kMonday = (7 * 2800 + 4) * kDay;  // Invented week.
constexpr Millis kTuesday = kMonday + kDay, kThursday = kMonday + 3 * kDay;
constexpr int kAnyBar = -1;
enum Frame { D, H1, H3, H4, count };
constexpr const char* frames[] = {"D", "60", "180", "240"};
using Reads = std::array<double, count>;

// The owned script reads request.security(syminfo.tickerid, tf, time) for
// each frame on a 15-minute chart, with lookahead off and gaps off.
class TimeRequests final : public pineforge::source::PineStrategyHost {
public:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int id = 0; id < count; ++id)
            register_security_eval(id, frames[id], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) visible_[id] = static_cast<double>(bar.timestamp);
    }
    void on_source_bar(const Bar& bar) override {
        times.push_back(bar.timestamp);
        reads.push_back(visible_);
    }

    std::vector<Millis> times;
    std::vector<Reads> reads;

private:
    Reads visible_{pineforge::na<double>(), pineforge::na<double>(),
                   pineforge::na<double>(), pineforge::na<double>()};
};

struct Span { Millis open, close; };
struct First { Frame frame; int bar; Millis open, absent_open = 0; };
struct Later { Frame frame; int bar; Millis open, prior; };

int check(const char* row, const char* zone, const char* session, const char* type,
          std::initializer_list<Span> spans, std::initializer_list<First> expected,
          Millis origin = 0, std::initializer_list<Later> later = {}) {
    std::vector<Bar> bars;
    for (const auto& span : spans)
        for (auto ts = span.open; ts < span.close; ts += kQuarter)
            bars.push_back({10, 11, 9, 10, 1, ts});

    const auto start = std::find_if(bars.begin(), bars.end(),
                                    [=](const Bar& bar) { return bar.timestamp >= origin; });
    if (start == bars.end() || (origin && start->timestamp != origin)) {
        std::printf("NOT COMPARED %s: origin %lld, first eligible bar %lld\n", row,
                    static_cast<long long>(origin),
                    start == bars.end() ? 0LL : static_cast<long long>(start->timestamp));
        std::exit(1);
    }
    const int prefix = static_cast<int>(start - bars.begin());
    TimeRequests host;
    host.set_syminfo_timezone(zone);
    host.set_syminfo_session(session);
    host.set_syminfo_type(type);
    if (origin) {
        host.set_syminfo_metadata("series_origin_ms", static_cast<double>(origin));
        host.set_syminfo_metadata("security_range_start_na_warmup", 0.0);
    }
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (!host.last_error().empty() || host.reads.size() != bars.size()
        || host.times.size() != bars.size()) {
        std::printf("NOT COMPARED %s: reads %zu and stamps %zu, expected %zu each; "
                    "error '%s', expected none\n", row, host.reads.size(), host.times.size(),
                    bars.size(), host.last_error().c_str());
        std::exit(1);
    }
    for (std::size_t i = 0; i < bars.size(); ++i) {
        if (host.times[i] == bars[i].timestamp) continue;
        std::printf("NOT COMPARED %s: bar %zu stamp %lld, expected %lld\n", row, i,
                    static_cast<long long>(host.times[i]),
                    static_cast<long long>(bars[i].timestamp));
        std::exit(1);
    }

    bool pass = true;
    for (const auto& want : expected) {
        const auto first = std::find_if(host.reads.begin(), host.reads.end(),
            [&](const Reads& r) { return !pineforge::is_na(r[want.frame]); });
        const int bar = first == host.reads.end()
            ? -1 : static_cast<int>(first - host.reads.begin()) - prefix;
        const double open = first == host.reads.end()
            ? pineforge::na<double>() : (*first)[want.frame];
        const bool cut_seen = want.absent_open != 0
            && std::any_of(host.reads.begin(), host.reads.end(), [&](const Reads& r) {
                return r[want.frame] == static_cast<double>(want.absent_open);
            });
        if (want.bar == kAnyBar)
            std::printf("%s %s: first open %.0f, expected %lld; rejected label seen %d, expect 0\n",
                        row, frames[want.frame], open, static_cast<long long>(want.open), cut_seen);
        else
            std::printf("%s %s: first bar %d, expected %d; first open %.0f, expected %lld; "
                        "rejected label seen %d, expect 0\n",
                        row, frames[want.frame], bar, want.bar, open,
                        static_cast<long long>(want.open), cut_seen);
        pass &= open == static_cast<double>(want.open) && !cut_seen
            && (want.bar == kAnyBar || bar == want.bar);
    }
    for (const auto& want : later) {
        const auto at = static_cast<std::size_t>(prefix + want.bar);
        if (at == 0 || at >= host.reads.size()) {
            std::printf("NOT COMPARED %s %s: read index %zu, expected inside [1, %zu)\n",
                        row, frames[want.frame], at, host.reads.size());
            std::exit(1);
        }
        const double prior = host.reads[at - 1][want.frame], open = host.reads[at][want.frame];
        std::printf("%s %s: at bar %d open %.0f, expected %lld; prior open %.0f, expected %lld\n",
                    row, frames[want.frame], want.bar, open,
                    static_cast<long long>(want.open), prior, static_cast<long long>(want.prior));
        pass &= open == static_cast<double>(want.open) && prior == static_cast<double>(want.prior);
    }
    std::printf("%s %s\n", row, pass ? "PASS" : "FAIL");
    return !pass;
}

}  // namespace

int main() {
    int failures = 0;
    // Case 1, measured on TradingView 2026-12-08 on owned scripts.
    failures += check("overnight cut", "Etc/GMT+5", "1700-1600", "futures",
        {{kTuesday, kTuesday + 21 * kHour}, {kTuesday + 22 * kHour, kTuesday + 45 * kHour}},
        {{H1, 3, kTuesday}, {H3, 15, kTuesday + kHour, kTuesday - 2 * kHour},
         {D, 175, kTuesday + 22 * kHour, kTuesday - 2 * kHour}});

    // Case 3, measured on TradingView 2026-12-08 on owned scripts.
    const auto daytime = kTuesday + 570 * kMinute;
    failures += check("daytime open control", "UTC", "0930-1600", "stock",
        {{daytime, daytime + 390 * kMinute}, {daytime + kDay, daytime + kDay + 390 * kMinute}},
        {{H1, 3, daytime}, {H3, 11, daytime}, {D, 25, daytime}}, 0,
        {{H3, 23, daytime + 3 * kHour, daytime}, {D, 51, daytime + kDay, daytime}});

    // Case 4, measured on TradingView 2026-12-08 on owned scripts.
    // For the four-hour instance, shape measured at D on 2026-12-08.
    failures += check("label before any print", "Etc/GMT+5", "1700-1700", "cfd",
        {{kThursday + 7 * kHour, kThursday + 21 * kHour},
         {kThursday + 31 * kHour, kThursday + 45 * kHour},
         {kThursday + 103 * kHour, kThursday + 117 * kHour}},
        {{H3, 11, kThursday + 7 * kHour},
         {H4, 27, kThursday + 10 * kHour, kThursday + 6 * kHour},
         {D, kAnyBar, kThursday + 22 * kHour, kThursday - 2 * kHour}});

    // Case 6, measured on TradingView 2026-12-08 on owned scripts.
    failures += check("stamp leads first trade", "Etc/GMT+5", "1800-1700", "cfd",
        {{kTuesday, kTuesday + 22 * kHour}, {kTuesday + 23 * kHour, kTuesday + 46 * kHour}},
        {{D, 179, kTuesday + 22 * kHour, kTuesday - 2 * kHour}});

    // Case 7, measured on TradingView 2026-12-08 on owned scripts.
    failures += check("daytime cut", "Etc/GMT+10", "1200-1900", "stock",
        {{kTuesday, kTuesday + 5 * kHour}, {kTuesday + 22 * kHour, kTuesday + 29 * kHour},
         {kTuesday + 46 * kHour, kTuesday + 53 * kHour}},
        {{H3, 15, kTuesday + kHour, kTuesday - 2 * kHour},
         {H4, kAnyBar, kTuesday + 2 * kHour, kTuesday - 2 * kHour},
         {D, kAnyBar, kTuesday + 22 * kHour, kTuesday - 2 * kHour}});

    // Case 8, measured on TradingView 2026-12-08 on owned scripts.
    failures += check("weekday continuous cut", "Etc/GMT+4", "1700-1700:23456", "crypto",
        {{kTuesday, kTuesday + 48 * kHour}},
        {{H3, 11, kTuesday}, {H4, 19, kTuesday + kHour, kTuesday - 3 * kHour},
         {D, 179, kTuesday + 21 * kHour, kTuesday - 3 * kHour}});

    // Case 9, measured on TradingView 2026-12-08 on owned scripts.
    failures += check("continuous open", "UTC", "24x7", "crypto",
        {{kTuesday, kTuesday + 2 * kDay}},
        {{H3, 11, kTuesday}, {H4, 15, kTuesday}, {D, 95, kTuesday}});

    // Case 10, measured on TradingView 2026-12-08 on owned scripts.
    // Keep the fed prefix and apply the later chart origin with warm-up off.
    const auto origin = kMonday;
    failures += check("continuous cut with origin", "Etc/GMT-7", "24x7", "crypto",
        {{origin - 7 * kHour, origin + 2 * kDay}},
        {{H3, 19, origin + 2 * kHour, origin - kHour},
         {H4, 19, origin + kHour, origin - 3 * kHour},
         {D, 163, origin + 17 * kHour, origin - 7 * kHour}}, origin);
    return failures != 0;
}
