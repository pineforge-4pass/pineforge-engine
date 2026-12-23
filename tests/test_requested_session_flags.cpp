#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000;
constexpr std::int64_t midnight = 1'893'974'400'000LL;

struct Reading {
    std::int64_t open;
    std::array<bool, 8> flags;
};

class Reader final : public source::PineStrategyHost {
public:
    std::string target;
    bool asks_itself = false;  // requests the chart's own symbol and timeframe
    std::vector<Reading> requested, chart;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (asks_itself) register_security_eval(0, input_tf_, input_tf_, false);
        if (target.empty()) return;
        register_security_eval(0, "TEST:B", target, input_tf_, false, false, false);
    }
    Reading read(const Bar& bar) const {
        const auto& hours = syminfo_.session;
        const auto& zone = syminfo_.timezone;
        return {bar.timestamp, {session_isfirstbar_, session_islastbar_,
                session_isfirstbar_regular_, session_islastbar_regular_,
                pine_session_ismarket(hours, zone, bar.timestamp),
                pine_session_ispremarket(hours, zone, bar.timestamp),
                pine_session_ispostmarket(hours, zone, bar.timestamp),
                session_ismarket_}};
    }
    void evaluate_security(int, const Bar& bar, bool) override {
        requested.push_back(read(bar));
    }
    void on_source_bar(const Bar& bar) override { chart.push_back(read(bar)); }
};

Bar print_at(int minutes) {
    return {10, 10, 10, 10, 1, midnight + minutes * minute};
}

// F and L mark first and last, B both, and a dot neither. P and Q are
// pre- and post-market prints around the single regular bar R.
Reading expected(const Bar& bar, char edge) {
    const bool first = edge == 'F' || edge == 'B';
    const bool last = edge == 'L' || edge == 'B';
    const bool pre = edge == 'P', post = edge == 'Q';
    // Bar Q: expectation corrected: 1 -> 0, because the data stop inside the session. Recorded on TradingView:
    // a chart whose data stop inside a session has no last flag on its final bar.
    return {bar.timestamp, {first || pre, last, first || edge == 'R',
                            last || edge == 'R', !pre && !post, pre, post, !pre && !post}};
}

bool compare(const char* hours, const char* which, const std::vector<Reading>& got,
             const std::vector<Reading>& want) {
    if (got.size() != want.size() || got.empty()) {
        std::fprintf(stderr, "%s %s NOT COMPARED: got %zu bars, want %zu\n",
                     hours, which, got.size(), want.size());
        return false;
    }
    for (std::size_t i = 0; i < got.size(); ++i) {
        if (got[i].open != want[i].open) {
            std::fprintf(stderr, "%s %s NOT COMPARED: got %lld, want %lld\n", hours, which,
                         static_cast<long long>(got[i].open), static_cast<long long>(want[i].open));
            return false;
        }
        for (std::size_t j = 0; j < got[i].flags.size(); ++j) {
            if (got[i].flags[j] == want[i].flags[j]) continue;
            std::fprintf(stderr, "%s %s FAIL: bar %zu flag %zu got %d, want %d\n",
                         hours, which, i, j, got[i].flags[j], want[i].flags[j]);
            return false;
        }
    }
    return true;
}

bool check(const char* hours, int step, const std::vector<int>& opens,
           const std::string& edges, bool daily = false) {
    Reader host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("0900-1400");
    host.target = std::to_string(step);
    std::vector<Bar> feed, chart;
    std::vector<std::int64_t> ends;
    std::vector<Reading> request_flags, chart_flags;
    for (int open : opens) {
        feed.push_back(print_at(open));
        // A bar cut short by the opening ends where the next one opens.
        if (!ends.empty() && ends.back() > feed.back().timestamp) ends.back() = feed.back().timestamp;
        ends.push_back(feed.back().timestamp + step * minute);
        request_flags.push_back(expected(feed.back(), edges.at(request_flags.size())));
    }
    for (int open = 540; open < 840; open += daily ? 1440 : step) {
        chart.push_back(print_at(open));
        chart_flags.push_back(expected(chart.back(), daily ? 'B' : open == 540 ? 'F'
                                                        : open + step == 840 ? 'L' : '.'));
    }
    if (!host.set_syminfo_string("tickerid", "TEST:A")
        || !host.set_symbol_facts("TEST:B", "timezone", "UTC")
        || !host.set_symbol_facts("TEST:B", "session", "regular")
        || !host.set_symbol_facts("TEST:B", "trading_hours", hours)
        || !host.set_symbol_feed("TEST:B", host.target, feed.data(), ends.data(),
                                 static_cast<int>(feed.size()))) {
        std::fprintf(stderr, "%s NOT COMPARED: setup error '%s', want none\n",
                     hours, host.last_error().c_str());
        return false;
    }
    const std::string tf = daily ? "D" : host.target;
    host.run(chart.data(), static_cast<int>(chart.size()), tf, tf);
    if (!host.last_error().empty() || host.last_run_status() != 0) {
        std::fprintf(stderr, "%s NOT COMPARED: status %d error '%s', want 0 and none\n",
                     hours, host.last_run_status(), host.last_error().c_str());
        return false;
    }
    bool ok = compare(hours, "request", host.requested, request_flags);
    ok &= compare(hours, "chart", host.chart, chart_flags);
    // Read the intraday feed as the chart too.
    Reader direct;
    direct.set_syminfo_timezone("UTC");
    direct.set_syminfo_session(hours);
    direct.run(feed.data(), static_cast<int>(feed.size()), host.target, host.target);
    if (direct.last_run_status() || !direct.last_error().empty()) {
        std::fprintf(stderr, "%s feed as chart NOT COMPARED: status %d error '%s', want 0 and none\n",
                     hours, direct.last_run_status(), direct.last_error().c_str());
        return false;
    }
    ok &= compare(hours, "feed as chart", direct.chart, request_flags);
    return ok;
}

// Runs the chart's own bars, on hours from 09:00 to 14:00.
bool ran(Reader& host, const char* name, const std::vector<Bar>& bars, const std::string& tf) {
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("0900-1400");
    host.run(bars.data(), static_cast<int>(bars.size()), tf, tf);
    if (host.last_error().empty() && host.last_run_status() == 0) return true;
    std::fprintf(stderr, "%s NOT COMPARED: status %d error '%s', want 0 and none\n",
                 name, host.last_run_status(), host.last_error().c_str());
    return false;
}

// A request in the chart's own timeframe runs before the chart's new bar. It reads
// on every bar what the chart reads there, here with early and late bars: two days
// from 08:00 to 20:00, the end of the late trading.
bool request_reads_the_charts_flags() {
    constexpr const char* name = "extended hours";
    std::vector<Bar> bars;
    for (const int date : {0, 1440})
        for (int open = 480; open < 1200; open += 60) bars.push_back(print_at(date + open));
    Reader host;
    host.asks_itself = true;
    return host.set_syminfo_string("session_kind", "extended") && ran(host, name, bars, "60")
        && compare(name, "request", host.requested, host.chart);
}

// Without a timeframe nothing tells where a single bar ends. It is in market and
// opens its day all the same.
bool one_bar_without_a_timeframe() {
    constexpr const char* name = "one bar without a timeframe";
    const std::vector<Bar> bars{print_at(600)};
    Reader host;
    return ran(host, name, bars, "") && compare(name, "chart", host.chart, {expected(bars.front(), 'F')});
}
}  // namespace

int main() {
    // One hour, one print: no earlier print and it reaches 12:00.
    bool ok = check("1100-1200", 60, {660}, "B");
    // Two 15m slots per window. U makes 10:00 the first and 11:15
    // (ending at 11:30) the last. After the comma 12:00 opens and 12:15 closes.
    constexpr char hours[] = "1000-1030U1100-1130,1200-1230";
    ok &= check(hours, 15, {600, 615, 660, 675, 720, 735}, "F..LFL");
    // No middle: 10:15 cannot take the missing 11:15 close. Noon starts afresh.
    ok &= check(hours, 15, {600, 615, 720, 735}, "F.FL");
    // No first: 11:00 is now the first print. Both scheduled closes still print.
    ok &= check(hours, 15, {660, 675, 720, 735}, "FLFL");
    // No last: 11:15 still reaches the comma; there is no noon session to flag.
    ok &= check(hours, 15, {600, 615, 660, 675}, "F..L");
    // The comma comes first instead: 10:15 closes, 11:00 opens, but only
    // the absent 12:15 could close the joined session, even at the feed tail.
    ok &= check("1000-1030,1100-1130U1200-1230", 15, {600, 615, 660, 675}, "FLF.");
    // With two joins the empty middle leaves only the outer edges.
    ok &= check("1000-1030U1100-1130U1200-1230", 15, {600, 615, 720, 735}, "F..L");
    // With two commas each printed window has its own first and last.
    ok &= check("1000-1030,1100-1130,1200-1230", 15, {600, 615, 720, 735}, "FLFL");
    ok &= check("1000-1030,1100-1130", 15, {600, 615, 660, 675}, "FLFL");
    ok &= check("1000-1030U1100-1130", 15, {600, 615, 660, 675}, "F..L");
    // The hourly grid starts at 07:00, so the 07:30 opening bar ends at 08:00.
    // Opens 30 minutes apart share the first flag; U still joins the reopen.
    ok &= check("0730-1000A0700U1100-1400", 60, {450, 480, 540, 660, 720, 780}, "FF...L");
    ok &= check("0900-1400", 60, {540, 600, 660, 720, 780}, "F...L");
    ok &= check("1100-1200", 60, {600, 660, 720}, "PRQ", true);
    ok &= request_reads_the_charts_flags();
    ok &= one_bar_without_a_timeframe();
    return ok ? 0 : 1;
}
