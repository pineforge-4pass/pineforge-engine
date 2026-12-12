#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
using namespace pineforge;

struct DailyReads final : source::PineStrategyHost {
    struct Read {
        std::int64_t stamp;
        double prepared;
        double added;
    };
    std::vector<Read> reads;
    const char* period = "D";
    double prepared = 0;
    double added = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, period, input_tf_, false, false);
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        if (complete) (site == 0 ? prepared : added) = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        // The second request joins after feed preparation, before the short day.
        // It takes the same minute slices without a native daily replacement.
        if (reads.empty()) register_security_eval(1, period, input_tf_, false, false);
        reads.push_back({bar.timestamp, prepared, added});
    }
};

constexpr std::int64_t minute = 60'000;
constexpr auto first = native_calendar::native_civil_days(2035, 2, 5) * kMsPerDay + 8 * 60 * minute;

struct SessionFeed {
    SessionDates dates;
    std::vector<Bar> minutes, quarters, days;

    SessionFeed() {
        for (int d = 0; d < 3; ++d) {
            const auto open = first + d * kMsPerDay;
            const int length = d == 1 ? 30 : 60;
            dates.emplace_back(open, open + length * minute);
            for (int m = 0; m < length; ++m) {
                const double price = 311 + d * 100 + m;
                minutes.push_back({price, price, price, price, 1, open + m * minute});
                if (m % 15 == 0)
                    quarters.push_back({price, price + 14, price, price + 14, 15, open + m * minute});
            }
            const double close = minutes.back().close;
            const double start = close - length + 1;
            days.push_back({start, close, start, close, double(length), open});
        }
    }
};

bool check(const SessionFeed& feed, const char* type, const SessionDates& dates,
           const char* tf, const std::vector<Bar>& chart, std::int64_t expected,
           const char* period) {
    DailyReads host;
    host.period = period;
    host.set_syminfo_string("tickerid", "paper:spindle");
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("0800-0900:23456");
    host.set_syminfo_type(type);
    if ((!dates.empty() && !host.set_symbol_calendar(dates))
        || !host.set_native_security_feed("D", feed.days.data(), static_cast<int>(feed.days.size()))
        || !host.set_aux_security_feed(feed.minutes.data(), static_cast<int>(feed.minutes.size()), "1")) {
        std::fprintf(stderr, "NOT COMPARED %s %s: expected %zu dates and both feeds, got %zu dates and setup error '%s'\n",
                     type, tf, dates.size(), host.symbol_calendar().size(), host.last_error().c_str());
        return false;
    }
    host.run(chart.data(), static_cast<int>(chart.size()), tf, tf);
    if (!host.last_error().empty() || host.reads.size() != chart.size()
        || host.symbol_calendar().size() != dates.size()) {
        std::fprintf(stderr, "NOT COMPARED %s %s: expected %zu bars, %zu dates and no error, got %zu, %zu and '%s'\n",
                     type, tf, chart.size(), dates.size(), host.reads.size(),
                     host.symbol_calendar().size(), host.last_error().c_str());
        return false;
    }
    const double short_close = feed.days[1].close;
    std::int64_t prepared = 0, added = 0;
    for (std::size_t i = 0; i < chart.size(); ++i) {
        const auto& read = host.reads[i];
        if (read.stamp != chart[i].timestamp) {
            std::fprintf(stderr, "NOT COMPARED %s %s: expected chart open %lld, got %lld\n",
                         type, tf, (long long)chart[i].timestamp, (long long)read.stamp);
            return false;
        }
        if (!prepared && read.prepared == short_close) prepared = read.stamp;
        if (!added && read.added == short_close) added = read.stamp;
    }
    if (prepared == expected && added == expected) return true;
    std::fprintf(stderr, "FAIL %s %s period %s %zu dates: expected first %g at %lld, got prepared %lld and added %lld\n",
                 type, tf, period, dates.size(), short_close, (long long)expected, (long long)prepared, (long long)added);
    return false;
}
}  // namespace

int main() {
    const SessionFeed feed;
    const auto short_day = feed.days[1].timestamp;
    const auto last_bar = feed.dates[1].second - 15 * minute;
    const auto next_open = feed.days[2].timestamp;
    const auto both = [&](const char* type, const SessionDates& dates,
                          std::int64_t intraday, std::int64_t daily, const char* period = "D") {
        bool ok = check(feed, type, dates, "15", feed.quarters, intraday, period);
        ok &= check(feed, type, dates, "D", feed.days, daily, period);
        return ok;
    };
    // recorded: on a quote stream a day the feed ends early completes on the next session's first bar; a daily chart bar keeps its nominal close and completes it
    bool ok = both("cfd", {}, next_open, short_day);
    // recorded: a listed session completes the day on its short day's last bar
    ok &= both("stock", {}, last_bar, short_day);
    // Derived, not measured: a listed early close decides for a quote stream too
    ok &= both("cfd", feed.dates, last_bar, short_day);
    // recorded: a listed early close completes the day at that close
    ok &= both("stock", feed.dates, last_bar, short_day);
    // Derived, not measured: 1440 minutes are the same whole day
    ok &= both("cfd", {}, next_open, short_day, "1440");
    ok &= both("stock", {}, last_bar, short_day, "1440");
    return ok ? 0 : 1;
}
