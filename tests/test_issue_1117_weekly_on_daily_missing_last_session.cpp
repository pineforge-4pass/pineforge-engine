// TradingView W3, December 11: a daily chart of a 24x5 quote stream waits for
// the next week's opening bar when its last scheduled session has no print.
// request.security on a daily chart: read close[1] in the confirmed weekly context.
#include <pineforge/na.hpp>
#include <pineforge/series.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>

using namespace pineforge;

namespace {

constexpr std::int64_t minute = 60'000;
constexpr std::int64_t day = 1440 * minute;
// Sunday evening labels Monday's session. Day zero of the Unix calendar is Thursday.
constexpr auto first = (3 + 3000 * 7) * day + 17 * 60 * minute;

struct Read {
    std::int64_t stamp;
    int weeks;
    double previous;
};

struct Weekly final : source::PineStrategyHost {
    Series<double> closes{2};
    int weeks = 0;
    std::vector<Read> reads;

    Weekly() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("1800-1700");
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

bool run(int short_week) {
    std::vector<Bar> chart, quarters;
    for (int w = 0; w < 3; ++w) {
        for (int d = 0; d < 5; ++d) {
            if (w == short_week && d == 4) continue;
            const auto stamp = first + (7 * w + d) * day;
            const double close = 31 + 10 * w + d;
            chart.push_back({close, close, close, close, 2, stamp});
            for (const int offset : {60, 1425}) {
                quarters.push_back({close, close, close, close, 1, stamp + offset * minute});
            }
        }
    }

    Weekly host;
    if (!host.set_aux_security_feed(quarters.data(), static_cast<int>(quarters.size()), "15")) {
        std::fprintf(stderr, "NOT COMPARED short week %d: expected feed accepted, got refused: %s\n",
                     short_week, host.last_error().c_str());
        return false;
    }
    host.run(chart.data(), static_cast<int>(chart.size()), "1D", "1D");
    if (!host.last_error().empty() || host.reads.size() != chart.size()) {
        std::fprintf(stderr, "NOT COMPARED short week %d: expected %zu reads and no error, "
                     "got %zu reads, error '%s'\n", short_week, chart.size(), host.reads.size(),
                     host.last_error().c_str());
        return false;
    }
    int weeks = 0;
    double last = na<double>(), previous = na<double>();
    for (std::size_t i = 0; i < chart.size(); ++i) {
        const auto& read = host.reads[i];
        if (read.stamp != chart[i].timestamp) {
            std::fprintf(stderr, "NOT COMPARED short week %d bar %zu: expected %lld, got %lld\n",
                         short_week, i, static_cast<long long>(chart[i].timestamp),
                         static_cast<long long>(read.stamp));
            return false;
        }
        const int d = static_cast<int>((read.stamp - first) / day);
        // A full week closes on Friday. With Friday missing, Monday confirms Thursday's
        // close. Monday's own price belongs to the next week.
        if (d % 7 == 4 || d == 7 * (short_week + 1)) {
            previous = last;
            last = d % 7 == 4 ? chart[i].close : chart[i - 1].close;
            ++weeks;
        }
        const bool same = (is_na(previous) && is_na(read.previous)) || previous == read.previous;
        std::fprintf(stderr, "short week %d day %d: weeks %d expected %d, prev %g expected %g\n",
                     short_week, d, read.weeks, weeks, read.previous, previous);
        assert(read.weeks == weeks && same);
    }
    return true;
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

    Periods() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("1800-1700");
        set_syminfo_metadata("day_starts_before_first_trade", 1.0);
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

    Periods host;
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

}  // namespace

int main() {
    bool ok = run(0);
    ok = run(1) && ok;
    ok = early_close_daily(true) && ok;
    ok = early_close_daily(false) && ok;
    return ok ? 0 : 1;
}
