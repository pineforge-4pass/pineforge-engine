// Measured on TradingView on December 11, on a daily chart of a market that quotes
// around the clock from Monday to Friday: a week whose last session has no print
// shows on the next week's first bar. So it does for every kind of symbol in a run
// whose list of trading days doesn't name the missing Friday. Where the list names it,
// the week ends with Thursday's bar. Without a list Monday's bar shows it on the hours of
// that market, 1700-1700, for every kind. On hours with a close between two days
// Thursday's bar ends it, but not for forex, cfd and crypto, where Monday's shows it.
// request.security on a daily chart: read close[1] in the confirmed weekly context.
//
// expectation corrected: with 1700-1700 and no list the week of a stock, a future, an index
// and a fund showed on Thursday's bar -> on Monday's, because a recorded market of another
// kind, a bond, waits on these hours as well, and docs/pages/timeframes.md says it for all.
#include <pineforge/na.hpp>
#include <pineforge/series.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

using namespace pineforge;

namespace {

constexpr std::int64_t minute = 60'000;
constexpr std::int64_t day = 1440 * minute;
// Sunday evening, 4 July 2027, labels Monday's session. Day zero of the Unix calendar is Thursday.
constexpr auto first = (3 + 3000 * 7) * day + 17 * 60 * minute;

// Every kind of symbol. The last one isn't given, and pineforge.h says: default "crypto".
constexpr const char* kinds[]{"stock", "futures", "index", "fund", "forex", "cfd", "crypto", ""};

// What a run knows about its trading days: a holiday after its bars, the missing day, or nothing.
enum class List { other_date, missing_day, none };
constexpr const char* list_names[]{"a list of another date", "a list of the missing day", "no list"};

bool give(source::PineStrategyHost& host, const char* kind, List list, int missing) {
    host.set_syminfo_type(kind);
    return list == List::none
        || host.add_session_holiday(list == List::other_date ? 20270901 : missing);
}

// The trading hours, and where the last quarter of an hour of a day begins, in minutes from its
// opening.
struct Hours {
    const char* text;
    int last_quarter;
    bool close;          // whether they leave one between two days
    bool night = false;  // whether a day opens with one apart, on the evening of the trading date before
};
constexpr Hours without_close{"1700-1700", 1425, false}, with_close{"1700-1600", 1365, true};
constexpr Hours with_nights[]{{"1700-0100,0900-1500:23456", 1305, true, true},
                              {"1700-0100,0900-1500", 1305, true, true}};

// Whether Thursday's bar ends a period whose Friday has no bar.
bool ends_on_thursday(const std::string& kind, List list, const Hours& hours) {
    const bool waits = kind.empty() || kind == "forex" || kind == "cfd" || kind == "crypto";
    return list == List::missing_day || (list == List::none && !waits && hours.close);
}

struct Read {
    std::int64_t stamp;
    int weeks;
    double previous;
};

struct Weekly final : source::PineStrategyHost {
    Series<double> closes{2};
    int weeks = 0;
    std::vector<Read> reads;

    explicit Weekly(const Hours& hours) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours.text);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "W", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) {
            closes.push(bar.close);
            ++weeks;
        }
    }
    void on_source_bar(const Bar& bar) override {
        reads.push_back({bar.timestamp, weeks, closes[1]});
    }
};

bool run(const char* kind, List list, const Hours& hours, int short_week) {
    const auto name = std::string(list_names[static_cast<int>(list)]) + ", " + hours.text;
    const char* const given = name.c_str();
    std::vector<Bar> chart, quarters;
    for (int w = 0; w < 3; ++w) {
        for (int d = 0; d < 5; ++d) {
            if (w == short_week && d == 4) continue;
            const auto stamp = first + (7 * w + d) * day;
            const double close = 31 + 10 * w + d;
            chart.push_back({close, close, close, close, 2, stamp});
            for (const int offset : {60, hours.last_quarter}) {
                quarters.push_back({close, close, close, close, 1, stamp + offset * minute});
            }
        }
    }

    Weekly host(hours);
    if (!give(host, kind, list, 20270709 + 7 * short_week)
        || !host.set_aux_security_feed(quarters.data(), static_cast<int>(quarters.size()), "15")) {
        std::fprintf(stderr, "NOT COMPARED '%s', %s, short week %d: expected list and feed accepted, got refused: %s\n",
                     kind, given, short_week, host.last_error().c_str());
        return false;
    }
    host.run(chart.data(), static_cast<int>(chart.size()), "1D", "1D");
    if (!host.last_error().empty() || host.reads.size() != chart.size()) {
        std::fprintf(stderr, "NOT COMPARED '%s', %s, short week %d: expected %zu reads and no error, "
                     "got %zu reads, error '%s'\n", kind, given, short_week, chart.size(), host.reads.size(),
                     host.last_error().c_str());
        return false;
    }
    // Monday's own price belongs to the next week: there Thursday's close is confirmed.
    const int thursday = 7 * short_week + 3, monday = thursday + 4;
    const int shown = ends_on_thursday(kind, list, hours) ? thursday : monday;
    bool ok = true;
    int weeks = 0;
    double last = na<double>(), previous = na<double>();
    for (std::size_t i = 0; i < chart.size(); ++i) {
        const auto& read = host.reads[i];
        if (read.stamp != chart[i].timestamp) {
            std::fprintf(stderr, "NOT COMPARED '%s', %s, short week %d bar %zu: expected %lld, got %lld\n",
                         kind, given, short_week, i, static_cast<long long>(chart[i].timestamp),
                         static_cast<long long>(read.stamp));
            return false;
        }
        const int d = static_cast<int>((read.stamp - first) / day);
        // A full week closes on Friday.
        if (d % 7 == 4 || d == shown) {
            previous = last;
            last = d == monday ? chart[i - 1].close : chart[i].close;
            ++weeks;
        }
        const bool same = (is_na(previous) && is_na(read.previous)) || previous == read.previous;
        if (read.weeks == weeks && same) continue;
        std::fprintf(stderr, "FAIL '%s', %s, short week %d day %d: weeks %d expected %d, prev %g expected %g\n",
                     kind, given, short_week, d, read.weeks, weeks, read.previous, previous);
        ok = false;
    }
    return ok;
}

// Lazy-close rows on a daily chart (TradingView, measured; the relation only,
// on invented bars): a session whose prints stop early still closes its daily
// bar at the session's close, so that daily bar completes the day, the week
// ending that day and the month whose last session it is. No calendar is
// supplied; the same chart runs with and without the finer feed.
struct Periods final : source::PineStrategyHost {
    struct Read {
        std::int64_t stamp;
        int completions[3];
        double completed_close[3];
    };
    int completions[3] = {0, 0, 0};
    double completed_close[3] = {0, 0, 0};
    std::vector<Read> reads;

    explicit Periods(const Hours& hours) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours.text);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
        register_security_eval(1, "W", input_tf_, false, false);
        register_security_eval(2, "M", input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete || id < 0 || id > 2) return;
        ++completions[id];
        completed_close[id] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        reads.push_back({bar.timestamp, {completions[0], completions[1], completions[2]},
                         {completed_close[0], completed_close[1], completed_close[2]}});
    }
};

bool early_close_daily(bool finer_feed) {
    const char* row = finer_feed ? "daily early close, finer feed" : "daily early close";
    // `first` - 4 days labels the session of a month's first weekday, a
    // Thursday; stamp 29 labels that month's last weekday, a Friday, whose
    // prints stop at 12:45. Stamps 32 and 33 label the next month's Monday
    // and Tuesday.
    const auto eve = first - 4 * day;
    std::vector<Bar> chart, quarters;
    std::size_t short_bar = 0;
    for (int k = 0; k < 34; ++k) {
        const auto stamp = eve + k * day;
        const int weekday = static_cast<int>((stamp / day + 1 + 4) % 7);  // its trading date
        if (weekday == 0 || weekday == 6) continue;
        const bool short_day = k == 29;
        if (short_day) short_bar = chart.size();
        const double close = 41 + k;
        chart.push_back({close, close, close, close, 2, stamp});
        for (const int offset : {60, short_day ? 1185 : 1425}) {
            quarters.push_back({close, close, close, close, 1, stamp + offset * minute});
        }
    }

    Periods host(without_close);
    if (finer_feed
        && !host.set_aux_security_feed(quarters.data(), static_cast<int>(quarters.size()), "15")) {
        std::fprintf(stderr, "NOT COMPARED %s: expected feed accepted, got refused: %s\n",
                     row, host.last_error().c_str());
        return false;
    }
    host.run(chart.data(), static_cast<int>(chart.size()), "1D", "1D");
    if (!host.last_error().empty() || host.reads.size() != chart.size() || short_bar < 2
        || short_bar + 1 >= chart.size()) {
        std::fprintf(stderr, "NOT COMPARED %s: expected %zu reads and no error, got %zu reads,"
                     " error '%s'\n", row, chart.size(), host.reads.size(),
                     host.last_error().c_str());
        return false;
    }
    for (std::size_t i = 0; i < chart.size(); ++i) {
        if (host.reads[i].stamp != chart[i].timestamp) {
            std::fprintf(stderr, "NOT COMPARED %s bar %zu: expected %lld, got %lld\n", row, i,
                         static_cast<long long>(chart[i].timestamp),
                         static_cast<long long>(host.reads[i].stamp));
            return false;
        }
    }
    const char* names[3] = {"day", "week", "month"};
    const auto& earlier = host.reads[short_bar - 2];
    const auto& before = host.reads[short_bar - 1];
    const auto& own = host.reads[short_bar];
    const auto& next = host.reads[short_bar + 1];
    const double price = chart[short_bar].close;
    bool ok = true;
    for (int p = 0; p < 3; ++p) {
        // Thursday's bar ends its day only; the short Friday's bar completes
        // every period it ends, once; the next month's Monday opens new ones.
        const int thursday = before.completions[p] - earlier.completions[p];
        const int friday = own.completions[p] - before.completions[p];
        const int monday = next.completions[p] - own.completions[p];
        const bool good = thursday == (p == 0 ? 1 : 0) && friday == 1
            && own.completed_close[p] == price && monday == (p == 0 ? 1 : 0);
        std::fprintf(stderr, "%s %s: completions Thursday %d Friday %d Monday %d"
                     " (expected %d 1 %d), Friday close %g expected %g\n", row, names[p],
                     thursday, friday, monday, p == 0 ? 1 : 0, p == 0 ? 1 : 0,
                     own.completed_close[p], price);
        ok = ok && good;
    }
    return ok;
}

// The same July without its last session: no bar of Friday the 30th. Its week and its
// month show on the first bar of August, a Monday, or on Thursday's bar where that one
// ends them. Derived from the week above, not measured. A night that opens a day "opens on
// the trading date before its own" (docs/pages/timeframes.md): Monday's on Friday's evening,
// and behind the Friday off on Thursday's. The finer rows show for which day it counts.
bool month_without_last_session(const char* kind, List list, const Hours& hours, bool finer_feed) {
    const auto name = std::string(list_names[static_cast<int>(list)]) + ", " + hours.text;
    const char* const given = name.c_str();
    const auto eve = first - 4 * day;
    std::vector<Bar> chart, quarters;
    std::vector<int> weekdays;  // of the trading date of each bar
    std::size_t monday = 0, whole = 0;  // the first bar of August, and that of the first whole week
    auto evening = eve;         // of the trading date before
    for (int k = 0; k < 34; ++k) {
        const auto usual = eve + k * day;
        const int weekday = static_cast<int>((usual / day + 1 + 4) % 7);
        if (weekday == 0 || weekday == 6 || k == 29) continue;
        if (k == 4) whole = chart.size();
        if (k == 32) monday = chart.size();
        const auto stamp = hours.night ? std::exchange(evening, usual + day) : usual;
        const double close = 41 + k;
        chart.push_back({close, close, close, close, 2, stamp});
        weekdays.push_back(weekday);
        for (const auto at : {stamp + 60 * minute, usual + hours.last_quarter * minute})
            quarters.push_back({close, close, close, close, 1, at});
    }

    Periods host(hours);
    bool ok = give(host, kind, list, 20270730)
        && (!finer_feed
            || host.set_aux_security_feed(quarters.data(), static_cast<int>(quarters.size()), "15"));
    if (ok) host.run(chart.data(), static_cast<int>(chart.size()), "1D", "1D");
    if (!ok || !host.last_error().empty() || host.reads.size() != chart.size()
        || host.reads[monday].stamp != chart[monday].timestamp) {
        std::fprintf(stderr, "NOT COMPARED month, '%s', %s: expected %zu reads and no error, got %zu, error '%s'\n",
                     kind, given, chart.size(), host.reads.size(), host.last_error().c_str());
        return false;
    }
    const char* names[3] = {"day", "week", "month"};
    const auto& before = host.reads[monday - 2];
    const auto& own = host.reads[monday - 1];
    const auto& next = host.reads[monday];
    const double price = chart[monday - 1].close;
    // Each whole week before ends with its Friday's bar.
    for (auto i = whole + 1; i < monday; ++i) {
        const int ended = host.reads[i].completions[1] - host.reads[i - 1].completions[1];
        if (i + 1 == monday || ended == (weekdays[i] == 5)) continue;
        std::fprintf(stderr, "FAIL '%s', %s, week%s: on weekday %d, bar %zu, expected %d completions, got %d\n",
                     kind, given, finer_feed ? ", finer feed" : "", weekdays[i], i, weekdays[i] == 5, ended);
        ok = false;
        break;
    }
    for (int p = 1; p < 3; ++p) {
        const bool waits = !ends_on_thursday(kind, list, hours);
        const int on_thursday = own.completions[p] - before.completions[p];
        const int on_monday = next.completions[p] - own.completions[p];
        if (on_thursday == (waits ? 0 : 1) && on_monday == (waits ? 1 : 0)
            && next.completed_close[p] == price) continue;
        std::fprintf(stderr, "FAIL '%s', %s, %s%s: completions Thursday %d Monday %d (expected %d %d),"
                     " close %g expected %g\n", kind, given, names[p], finer_feed ? ", finer feed" : "",
                     on_thursday, on_monday, waits ? 0 : 1, waits ? 1 : 0, next.completed_close[p], price);
        ok = false;
    }
    return ok;
}

}  // namespace

int main() {
    bool ok = true;
    for (const char* kind : kinds)
        for (const List list : {List::other_date, List::missing_day, List::none})
            for (const auto* hours : {&without_close, &with_close}) {
                for (const int short_week : {0, 1}) ok = run(kind, list, *hours, short_week) && ok;
                for (const bool finer_feed : {true, false})
                    ok = month_without_last_session(kind, list, *hours, finer_feed) && ok;
            }
    for (const char* kind : kinds)
        for (const List list : {List::other_date, List::missing_day, List::none})
            for (const auto& hours : with_nights) ok = month_without_last_session(kind, list, hours, true) && ok;
    ok = early_close_daily(true) && ok;
    ok = early_close_daily(false) && ok;
    return ok ? 0 : 1;
}
