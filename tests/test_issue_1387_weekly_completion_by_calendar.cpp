// TradingView daily readings W2 and W3: the rule is derived from W2 + W3.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60'000, day = 1440 * minute;
constexpr auto monday = (4 + 4200 * 7) * day;

struct Weekly final : source::PineStrategyHost {
    struct Read { std::int64_t chart, start; double close; int count; };
    Bar latest{};
    int count = 0;
    std::vector<Read> reads;
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "W", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) { latest = bar; ++count; }
    }
    void on_source_bar(const Bar& bar) override {
        reads.push_back({bar.timestamp, latest.timestamp, latest.close, count});
    }
    std::size_t listed_days() const { return symbol_calendar().size(); }
};

bool run(bool two_legs, const char* type) {
    Weekly host;
    host.set_syminfo_string("tickerid", two_legs ? "AAA:LEG" : "AAA:DAY");
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(two_legs ? "1500-0500,0845-1345:23456" : "1700-1700:23456");
    host.set_syminfo_type(type);
    std::vector<std::pair<std::int64_t, std::int64_t>> sessions;
    std::vector<Bar> chart;
    std::vector<Weekly::Read> expected;
    std::int64_t previous_day = monday - 3 * day;
    std::int64_t week_start = 0;
    Weekly::Read last{};
    for (int w = 0; w < 4; ++w) {
        for (int d = 0; d < 5; ++d) {
            const auto morning = monday + (7 * w + d) * day;
            // W2 omits a closed day from its roster. W3 still schedules the
            // unprinted Friday. W2 also omits a Wednesday inside a later week.
            const bool missing_friday = w == 1 && d == 4;
            if (two_legs && (missing_friday || (w == 2 && d == 2))) continue;
            const auto open = two_legs ? previous_day + 900 * minute : morning - 420 * minute;
            const auto end = morning + (two_legs ? 825 : 1020) * minute;
            sessions.emplace_back(open, end);
            previous_day = morning;
            if (missing_friday) continue;
            if (d == 0) week_start = open;
            const double price = 211 + 7 * w + d;
            chart.push_back({price, price, price, price, 1, open});
            // W3: the first print of the next week confirms the preceding
            // Thursday, without adding its own price to that week.
            if (!two_legs && w == 2 && d == 0) {
                const auto& prior = chart[chart.size() - 2];
                last = {open, monday + 7 * day - 420 * minute, prior.close, last.count + 1};
            }
            // Both readings: a full last session closes its week. W2: the
            // listed Thursday is the final session when Friday is closed;
            // a midweek closure does not change the final session.
            if (d == 4 || (two_legs && w == 1 && d == 3))
                last = {open, week_start, price, last.count + 1};
            last.chart = open;
            expected.push_back(last);
        }
    }
    // The next scheduled day bounds the final week even at the end of input.
    const auto after = monday + 28 * day;
    sessions.emplace_back(two_legs ? previous_day + 900 * minute : after - 420 * minute,
                          after + (two_legs ? 825 : 1020) * minute);
    // Use the same metadata door as a daily chart run. The W3 Friday
    // exists here even though no chart bar carries its timestamp.
    host.set_syminfo_metadata("symbol_calendar_days", static_cast<double>(sessions.size()));
    for (std::size_t i = 0; i < sessions.size(); ++i) {
        const auto index = std::to_string(i);
        host.set_syminfo_metadata("symbol_calendar_open:" + index, static_cast<double>(sessions[i].first));
        host.set_syminfo_metadata("symbol_calendar_close:" + index, static_cast<double>(sessions[i].second));
    }
    host.run(chart.data(), static_cast<int>(chart.size()), "1D", "1D");
    if (!host.last_error().empty() || host.reads.size() != expected.size()
        || host.listed_days() != sessions.size()) {
        std::fprintf(stderr, "NOT COMPARED %s: expected %zu bars/%zu days and no error,"
                     " got %zu/%zu '%s'\n", type, expected.size(), sessions.size(),
                     host.reads.size(), host.listed_days(), host.last_error().c_str());
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& got = host.reads[i];
        const auto& want = expected[i];
        if (got.chart != want.chart) {
            std::fprintf(stderr, "NOT COMPARED %s: chart bar expected %lld got %lld\n", type,
                         (long long)want.chart, (long long)got.chart);
            return false;
        }
        if (got.start != want.start || got.close != want.close || got.count != want.count) {
            std::fprintf(stderr, "FAIL %s %s at %lld: expected start/close/count %lld/%g/%d,"
                         " got %lld/%g/%d\n", two_legs ? "W2" : "W3", type, (long long)got.chart,
                         (long long)want.start, want.close, want.count,
                         (long long)got.start, got.close, got.count);
            ok = false;
        }
    }
    return ok;
}
}

namespace {
// Lazy-close rows on a 15-minute chart (TradingView, measured; the relation
// only, on invented bars): a session whose prints stop at 13:00 completes its
// day, and the week ending that day, on its own last bar only where the
// calendar lists that early close. Listed at the regular close, or with no
// calendar at all, the day and the week wait for the next session's first bar.
enum class Listing { none, regular_close, early_close };

struct Daily final : source::PineStrategyHost {
    struct Read { std::int64_t chart; int days, weeks; double day_close, week_close; };
    int days = 0, weeks = 0;
    double day_close = 0, week_close = 0;
    std::vector<Read> reads;
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
        register_security_eval(1, "W", input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        if (id == 0) { ++days; day_close = bar.close; }
        if (id == 1) { ++weeks; week_close = bar.close; }
    }
    void on_source_bar(const Bar& bar) override {
        reads.push_back({bar.timestamp, days, weeks, day_close, week_close});
    }
    std::size_t listed_days() const { return symbol_calendar().size(); }
};

bool early_close_intraday(Listing listing) {
    const char* name = listing == Listing::none ? "4a no calendar"
        : listing == Listing::regular_close ? "4a regular close listed" : "4b early close listed";
    Daily host;
    host.set_syminfo_string("tickerid", "AAA:XXX");
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("1800-1700");
    struct Want { int days, weeks; double day_close, week_close; };
    std::vector<std::pair<std::int64_t, std::int64_t>> sessions;
    std::vector<Bar> chart;
    std::vector<Want> expected;
    Want now{0, 0, 0, 0};
    double short_close = 0;
    for (int w = 0; w < 2; ++w) {
        for (int d = 0; d < 5; ++d) {
            const auto morning = monday + (7 * w + d) * day;
            // The first week's Friday stops printing at 13:00.
            const bool short_day = w == 0 && d == 4;
            const auto open = morning - 360 * minute;  // 18:00 the evening before
            const bool early = short_day && listing == Listing::early_close;
            sessions.emplace_back(open, morning + (early ? 780 : 1020) * minute);
            const double price = 501 + 10 * w + 2 * d;
            chart.push_back({price, price, price, price, 1, open});
            // Nothing closed the short day before the next session's first
            // bar: it completes that day and the week ending that day.
            if (w == 1 && d == 0 && listing != Listing::early_close)
                now = {now.days + 1, now.weeks + 1, short_close, short_close};
            expected.push_back(now);
            // The last print opens at 12:45 on the short day, 16:45 otherwise.
            const double last = price + 1;
            chart.push_back({last, last, last, last, 1, morning + (short_day ? 765 : 1005) * minute});
            if (short_day) {
                short_close = last;
                if (early) now = {now.days + 1, now.weeks + 1, last, last};
            } else {
                // A bar whose close reaches the session's close ends the day,
                // and on Friday the week.
                now.days += 1;
                now.day_close = last;
                if (d == 4) {
                    now.weeks += 1;
                    now.week_close = last;
                }
            }
            expected.push_back(now);
        }
    }
    // One more listed session bounds the second week.
    const auto after = monday + 14 * day;
    sessions.emplace_back(after - 360 * minute, after + 1020 * minute);
    if (listing != Listing::none) {
        host.set_syminfo_metadata("symbol_calendar_days", static_cast<double>(sessions.size()));
        for (std::size_t i = 0; i < sessions.size(); ++i) {
            const auto index = std::to_string(i);
            host.set_syminfo_metadata("symbol_calendar_open:" + index,
                                      static_cast<double>(sessions[i].first));
            host.set_syminfo_metadata("symbol_calendar_close:" + index,
                                      static_cast<double>(sessions[i].second));
        }
    }
    host.run(chart.data(), static_cast<int>(chart.size()), "15", "15");
    const std::size_t listed = listing == Listing::none ? 0 : sessions.size();
    if (!host.last_error().empty() || host.reads.size() != chart.size()
        || host.listed_days() != listed) {
        std::fprintf(stderr, "NOT COMPARED %s: expected %zu bars/%zu days and no error,"
                     " got %zu/%zu '%s'\n", name, chart.size(), listed, host.reads.size(),
                     host.listed_days(), host.last_error().c_str());
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < chart.size(); ++i) {
        const auto& got = host.reads[i];
        const auto& want = expected[i];
        if (got.chart != chart[i].timestamp) {
            std::fprintf(stderr, "NOT COMPARED %s: chart bar expected %lld got %lld\n", name,
                         (long long)chart[i].timestamp, (long long)got.chart);
            return false;
        }
        if (got.days != want.days || got.weeks != want.weeks
            || got.day_close != want.day_close || got.week_close != want.week_close) {
            std::fprintf(stderr, "FAIL %s at %lld: expected days/weeks %d/%d closes %g/%g,"
                         " got %d/%d closes %g/%g\n", name, (long long)got.chart,
                         want.days, want.weeks, want.day_close, want.week_close,
                         got.days, got.weeks, got.day_close, got.week_close);
            ok = false;
        }
    }
    return ok;
}
}

int main() {
    bool ok = true;
    for (const char* type : {"stock", "futures", "index", "fund", "forex", "cfd", "crypto"}) {
        ok &= run(true, type);
        ok &= run(false, type);
    }
    for (const Listing listing : {Listing::none, Listing::regular_close, Listing::early_close})
        ok &= early_close_intraday(listing);
    return ok ? 0 : 1;
}
