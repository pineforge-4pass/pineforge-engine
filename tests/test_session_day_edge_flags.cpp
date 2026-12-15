#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

// Recorded on TradingView: the exchange session's comma splits legs, U joins them.
constexpr char kClippedRanges[] = "0230-0453U0600-0852:1234567";
constexpr char kReopenWithinBar[] = "0100-0330U0430-0737:1234567";
constexpr std::int64_t kMinute = 60'000;
constexpr std::int64_t kDay = 1440 * kMinute;
constexpr std::int64_t kStart = 1'894'579'200'000LL;  // Synthetic UTC day

constexpr std::int64_t stamp(int day, int hhmm) {
    return kStart + day * kDay + (hhmm / 100 * 60 + hhmm % 100) * kMinute;
}

Bar flat(std::int64_t timestamp) {
    return {100, 101, 99, 100, 1, timestamp};
}

void append_slots(std::vector<Bar>& bars, int day, int open, int close, int minutes) {
    for (auto at = stamp(day, open); at < stamp(day, close); at += minutes * kMinute)
        bars.push_back(flat(at));
}

struct Seen {
    std::int64_t timestamp;
    bool first;
    bool first_regular;
    bool last;
    bool last_regular;
    bool market;
    bool premarket;
    bool postmarket;
};

class FlagScript final : public source::PineStrategyHost {
public:
    explicit FlagScript(const char* session) : session_(session) {
        set_syminfo_session(session_);
        set_syminfo_timezone("UTC");
    }

    void on_source_bar(const Bar& bar) override {
        seen.push_back({bar.timestamp, session_isfirstbar_, session_isfirstbar_regular_,
                        session_islastbar_, session_islastbar_regular_, session_ismarket_,
                        pine_session_ispremarket(session_, "UTC", bar.timestamp),
                        pine_session_ispostmarket(session_, "UTC", bar.timestamp)});
    }

    std::vector<Seen> seen;

private:
    const std::string session_;
};

bool run_row(const char* row, const char* session, const char* interval,
             const std::vector<Bar>& bars, int first_open, int last_open,
             int omit_first_at = -1) {
    if (bars.empty()) {
        std::fprintf(stderr, "ROW %s NOT COMPARED: expected bars > 0, actual bars=0\n", row);
        return false;
    }
    FlagScript script(session);
    script.run(bars.data(), static_cast<int>(bars.size()), interval, interval);
    if (script.last_run_status() != 0 || !script.last_error().empty()
        || script.seen.size() != bars.size()) {
        std::fprintf(stderr, "ROW %s NOT COMPARED: expected status=0 error='' bars=%zu, "
                             "actual status=%d error='%s' callbacks=%zu\n",
                     row, bars.size(), script.last_run_status(), script.last_error().c_str(),
                     script.seen.size());
        return false;
    }
    for (std::size_t i = 0; i < bars.size(); ++i) {
        if (script.seen[i].timestamp == bars[i].timestamp) continue;
        std::fprintf(stderr, "ROW %s NOT COMPARED: bar %zu expected timestamp=%lld, actual=%lld\n",
                     row, i, static_cast<long long>(bars[i].timestamp),
                     static_cast<long long>(script.seen[i].timestamp));
        return false;
    }

    for (const Seen& bar : script.seen) {
        const auto at = (bar.timestamp - kStart) % kDay;
        const auto opens_at = [at](int hhmm) { return at == stamp(0, hhmm) - kStart; };
        const auto agrees = [&](const char* flag, bool expected, bool actual) {
            if (actual == expected) return true;
            std::fprintf(stderr, "ROW %s FAIL: bar %lld %s expected=%d actual=%d\n",
                         row, static_cast<long long>(bar.timestamp), flag, expected, actual);
            return false;
        };
        const bool first = opens_at(first_open);
        const bool last = opens_at(last_open);
        const bool compare_first = omit_first_at < 0 || !opens_at(omit_first_at);
        if (compare_first
            && (!agrees("isfirstbar", first, bar.first)
                || !agrees("isfirstbar_regular", first, bar.first_regular))) {
            return false;
        }
        if (!agrees("islastbar", last, bar.last)
            || !agrees("islastbar_regular", last, bar.last_regular)
            || !agrees("ismarket", true, bar.market)
            || !agrees("ispremarket", false, bar.premarket)
            || !agrees("ispostmarket", false, bar.postmarket)) {
            return false;
        }
    }
    std::printf("ROW %s PASS\n", row);
    return true;
}

}  // namespace

int main() {
    std::vector<Bar> clipped_hourly, clipped_quarter_hourly, reopen_hourly;
    for (int day = 0; day < 2; ++day) {
        // The hourly opening bar is short. The next range starts on both grids.
        clipped_hourly.push_back(flat(stamp(day, 230)));
        append_slots(clipped_hourly, day, 300, 453, 60);
        append_slots(clipped_hourly, day, 600, 852, 60);
        append_slots(clipped_quarter_hourly, day, 230, 453, 15);
        append_slots(clipped_quarter_hourly, day, 600, 852, 15);

        // The last bar of the first range and the first bar of the second
        // keep their hourly stamps on either side of the break.
        append_slots(reopen_hourly, day, 100, 330, 60);
        append_slots(reopen_hourly, day, 400, 737, 60);
    }

    // Hourly clipped ranges, measured on TradingView with owned scripts (2026-12-11).
    // The reading also marks the second bar first; leave both its first flags unpinned.
    if (!run_row("hourly clipped ranges", kClippedRanges, "60", clipped_hourly, 230, 800, 300)) {
        return 1;
    }
    // Quarter hourly clipped ranges, measured on TradingView with owned scripts (2026-12-11).
    if (!run_row("quarter hourly clipped ranges", kClippedRanges, "15", clipped_quarter_hourly,
                 230, 845)) {
        return 1;
    }
    // Hourly reopen within a bar, measured on TradingView with owned scripts (2026-12-11).
    return run_row("hourly reopen within a bar", kReopenWithinBar, "60", reopen_hourly, 100, 700)
        ? 0 : 1;
}
