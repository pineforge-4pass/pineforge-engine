#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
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
    std::string asks_itself;  // the timeframe of a request for the chart's own symbol
    std::vector<Reading> requested, chart;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!asks_itself.empty()) register_security_eval(0, asks_itself, input_tf_, false);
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
        || !host.set_symbol_facts("TEST:B", "session", hours)
        || !host.set_symbol_facts("TEST:B", "session_kind", "regular")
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
    // Read the intraday feed as the chart too. Nobody calls that chart an extended one, and bars P and Q only join on
    // to its hours, so over history its date ends with its last bar. Bar Q: expectation corrected: 0 -> 1, because
    // release 1.16.0 has it so (update_extended_session_day there: a late bar at the end of the run is the last one),
    // and no recording says otherwise for such a chart.
    if (edges.back() == 'Q') request_flags.back().flags[1] = true;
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

// Runs the chart's own bars.
bool ran(Reader& host, const char* name, const std::vector<Bar>& bars, const std::string& tf,
         const char* hours = "0900-1400") {
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(hours);
    host.run(bars.data(), static_cast<int>(bars.size()), tf, tf);
    if (host.last_error().empty() && host.last_run_status() == 0) return true;
    std::fprintf(stderr, "%s NOT COMPARED: status %d error '%s', want 0 and none\n",
                 name, host.last_run_status(), host.last_error().c_str());
    return false;
}

// A request in the chart's own timeframe runs before the chart's new bar. It reads
// on every bar what the chart reads there, here with early and late bars: two days
// from 08:00 to 20:00, the told end of the late trading.
bool request_reads_the_charts_flags() {
    constexpr const char* name = "extended hours";
    std::vector<Bar> bars;
    for (const int date : {0, 1440})
        for (int open = 480; open < 1200; open += 60) bars.push_back(print_at(date + open));
    Reader host;
    host.asks_itself = "60";
    return host.set_syminfo_string("session_kind", "extended")
        && host.set_syminfo_string("extended_hours", "0400-2000") && ran(host, name, bars, "60")
        && compare(name, "request", host.requested, host.chart);
}

// The market trades from 09:30 to 16:00, the second day has hours of its own, and the chart
// has bars of 15 minutes. The first flag of a requested bar goes by the hours of its date.
// Its market flag goes by the usual hours, as the chart's does, also behind an early close.
bool a_day_with_hours_of_its_own() {
    constexpr int next_day = 1440, no_bar = -1;
    const struct {
        const char *name, *own, *asked;
        std::vector<std::pair<int, int>> held;  // from the first bar to the last one of a stretch
        int flag;                               // its place in Reading
        std::vector<int> set;                   // the asked bars of the second day that have it
    } rows[]{
        {"the first hour of a day that opens late", "1100-1600", "60", {{660, 945}}, 0, {660}},
        // expectation corrected: bars of 30 minutes at 14:00 and 14:30 -> those of an hour at 13:30 and
        // 14:30, because behind an early close TradingView has none of 30 (docs/pages/timeframes.md).
        {"a late bar of a short day is in the market", "0930-1300", "60", {{570, 765}, {840, 885}}, 7,
         {570, 630, 690, 750, 810, 870}},
    };
    bool ok = true;
    for (const auto& row : rows) {
        std::vector<Bar> bars;
        for (int open = 570; open < 960; open += 15) bars.push_back(print_at(open));
        for (const auto& [from, to] : row.held)
            for (int open = from; open <= to; open += 15) bars.push_back(print_at(next_day + open));
        bars.push_back(print_at(2 * next_day + 570));
        Reader host;
        host.asks_itself = row.asked;
        if (!host.add_session_correction(20300108, row.own) || !ran(host, row.name, bars, "15", "0930-1600"))
            return false;
        std::vector<int> set;
        for (const auto& bar : host.requested) {
            const int open = static_cast<int>((bar.open - midnight) / minute) - next_day;
            const int last = set.empty() ? no_bar : set.back();
            if (open >= 0 && open < next_day && bar.flags[row.flag] && open != last) set.push_back(open);
        }
        if (set == row.set) continue;
        const auto text = [](const std::vector<int>& opens) {
            std::string all;
            for (const int open : opens) all += ' ' + std::to_string(open);
            return all;
        };
        std::fprintf(stderr, "%s FAIL: expected the flag on the bars of minute%s, got%s\n", row.name,
                     text(row.set).c_str(), text(set).c_str());
        ok = false;
    }
    return ok;
}

// Without a timeframe nothing tells where a single bar ends. It is in market and
// opens its day all the same.
bool one_bar_without_a_timeframe() {
    constexpr const char* name = "one bar without a timeframe";
    const std::vector<Bar> bars{print_at(600)};
    Reader host;
    return ran(host, name, bars, "") && compare(name, "chart", host.chart, {expected(bars.front(), 'F')});
}

// Reads one session flag on each bar of a requested symbol whose record gives no
// hours, or its price alone.
class OneFlag final : public source::PineStrategyHost {
public:
    std::string target;
    std::size_t flag = 0;
    double sum = 0;  // of the prices read

    static constexpr std::array<const char*, 9> names{
        "close", "session.ismarket", "session.ismarket through its call", "session.ispremarket",
        "session.ispostmarket", "session.isfirstbar", "session.islastbar",
        "session.isfirstbar_regular", "session.islastbar_regular"};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "TEST:B", target, input_tf_, false, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override {
        (void)says(bar.timestamp);
        sum += bar.close;
    }
    void on_source_bar(const Bar&) override {}

private:
    bool says(std::int64_t open) const {
        const auto& hours = syminfo_.session;
        const auto& zone = syminfo_.timezone;
        switch (flag) {
            case 1: return session_ismarket_;
            case 2: return pine_session_ismarket(hours, zone, open);
            case 3: return pine_session_ispremarket(hours, zone, open);
            case 4: return pine_session_ispostmarket(hours, zone, open);
            case 5: return session_isfirstbar_;
            case 6: return session_islastbar_;
            case 7: return session_isfirstbar_regular_;
            case 8: return session_islastbar_regular_;
            default: return false;
        }
    }
};

// Only the hours of a market tell when it is open. A record without them stops a
// run that asks for it on bars of an hour. A price needs no hours, and neither
// does a bar of a whole day.
bool flags_need_hours() {
    bool ok = true;
    // Three days of the chart. Both requested bars end before its last day opens.
    std::vector<Bar> chart;
    for (const int date : {0, 1440, 2880})
        for (int open = 540; open < 840; open += 60) chart.push_back(print_at(date + open));
    for (const char* const target : {"60", "1D"}) {
        const bool hourly = target[0] == '6';
        const int first = hourly ? 540 : 0, length = hourly ? 60 : 1440;
        const std::vector<Bar> feed{print_at(first), print_at(first + length)};
        const std::vector<std::int64_t> ends{feed[1].timestamp, feed[1].timestamp + length * minute};
        for (std::size_t flag = 0; flag < OneFlag::names.size(); ++flag) {
            OneFlag host;
            host.target = target;
            host.flag = flag;
            host.set_syminfo_timezone("UTC");
            host.set_syminfo_session("0900-1400");
            const bool ready = host.set_syminfo_string("tickerid", "TEST:A")
                && host.set_symbol_facts("TEST:B", "timezone", "UTC")
                && host.set_symbol_facts("TEST:B", "session_kind", "regular")
                && host.set_symbol_feed("TEST:B", target, feed.data(), ends.data(), 2);
            if (!ready) {
                std::fprintf(stderr, "%s in \"%s\" NOT COMPARED: setup error '%s', want none\n",
                             OneFlag::names[flag], target, host.last_error().c_str());
                return false;
            }
            host.run(chart.data(), static_cast<int>(chart.size()), "60", "60");
            const std::string error = host.last_error(), code = run_failure_code_of(host);
            const bool stops = hourly && flag > 0;
            // Both prices are 10.
            const bool right = stops
                ? code == "symbol_metadata_rejected" && error.find("TEST:B") != std::string::npos
                    && error.find("\"session\"") != std::string::npos
                : error.empty() && host.last_run_status() == 0 && host.sum == 20;
            if (right) continue;
            std::fprintf(stderr, "%s in \"%s\" FAIL: want %s; got error '%s', code '%s', prices %g\n",
                         OneFlag::names[flag], target,
                         stops ? "a stop that names TEST:B and its \"session\", code symbol_metadata_rejected"
                               : "no error and prices of 20",
                         error.c_str(), code.c_str(), host.sum);
            ok = false;
        }
    }
    return ok;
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
    ok &= a_day_with_hours_of_its_own();
    ok &= one_bar_without_a_timeframe();
    ok &= flags_need_hours();
    return ok ? 0 : 1;
}
