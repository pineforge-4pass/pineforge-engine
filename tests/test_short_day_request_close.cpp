#include <pineforge/series.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60'000, day = 1440 * minute;
constexpr auto first_open = (4 + 3200 * 7) * day + 480 * minute;

struct Daily final : source::PineStrategyHost {
    struct Read { std::int64_t stamp; double previous; };
    Series<double> closes{2};
    std::vector<Read> reads;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) closes.push(bar.close);
    }
    void on_source_bar(const Bar& bar) override {
        reads.push_back({bar.timestamp, closes[1]});
    }
    std::size_t listed_days() const { return symbol_calendar().size(); }
};

// another_date: a holiday after the feed, so the list says nothing about the short day.
enum class Schedule { absent, another_date, early, regular };
constexpr std::int32_t later_holiday = 20310901;

bool run(const char* name, const char* type, Schedule schedule, double on_last) {
    Daily host;
    host.set_syminfo_string("tickerid", "paper:spindle");
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("0800-1000");
    host.set_syminfo_type(type);
    SessionDates dates;
    std::vector<Bar> chart;
    std::size_t last = 0;
    for (int d = 0; d < 4; ++d) {
        const auto open = first_open + d * day;
        const auto end = open + (d == 2 ? 60 : 120) * minute;
        if (schedule == Schedule::early || schedule == Schedule::regular)
            dates.emplace_back(open, schedule == Schedule::early ? end : open + 120 * minute);
        for (auto t = open; t < end; t += 20 * minute) {
            const double price = 401 + chart.size();
            chart.push_back({price, price, price, price, 1, t});
        }
        if (d == 2) last = chart.size() - 1;
    }
    if ((!dates.empty() && !host.set_symbol_calendar(dates))
        || (schedule == Schedule::another_date && !host.add_session_holiday(later_holiday))) {
        std::fprintf(stderr, "NOT COMPARED %s: expected %zu days or the holiday, list rejected\n",
                     name, dates.size());
        return false;
    }
    host.run(chart.data(), static_cast<int>(chart.size()), "20", "20");
    if (!host.last_error().empty() || host.reads.size() != chart.size()
        || host.listed_days() != dates.size()) {
        std::fprintf(stderr, "NOT COMPARED %s: expected %zu bars/%zu days and no error,"
                     " got %zu/%zu '%s'\n", name, chart.size(), dates.size(),
                     host.reads.size(), host.listed_days(), host.last_error().c_str());
        return false;
    }
    for (std::size_t i = 0; i < chart.size(); ++i) {
        if (host.reads[i].stamp != chart[i].timestamp) {
            std::fprintf(stderr, "NOT COMPARED %s: expected chart bar %lld, got %lld\n", name,
                         (long long)chart[i].timestamp, (long long)host.reads[i].stamp);
            return false;
        }
    }
    // Before the last bar, the last confirmed day is day two, so close[1] is day one's close.
    const double before = chart[5].close;
    // Both recorded rules have confirmed the short day by the next open, so close[1] is day two's close.
    const double after = chart[11].close;
    if (host.reads[last - 1].previous != before || host.reads[last].previous != on_last
        || host.reads[last + 1].previous != after) {
        std::fprintf(stderr, "FAIL %s: daily close[1] before/last/next expected %g/%g/%g,"
                     " got %g/%g/%g\n", name, before, on_last, after,
                     host.reads[last - 1].previous, host.reads[last].previous,
                     host.reads[last + 1].previous);
        return false;
    }
    return true;
}

struct Weekly final : source::PineStrategyHost {
    struct Read { std::int64_t stamp; int weeks; double close; };
    std::vector<Read> reads;
    int weeks = 0;
    double latest = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "W", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) {
            ++weeks;
            latest = bar.close;
        }
    }
    void on_source_bar(const Bar& bar) override {
        reads.push_back({bar.timestamp, weeks, latest});
    }
};

bool short_week(const char* tf, std::int64_t step) {
    // A full week, a week ending on Thursday, then the following Monday.
    std::vector<Bar> chart;
    const auto session = [&](int d) {
        const auto open = first_open + d * day;
        for (auto t = open; t < open + 120 * minute; t += step) {
            const double price = 701 + chart.size();
            chart.push_back({price, price, price, price, 1, t});
        }
    };
    for (int d = 0; d < 5; ++d) session(d);
    const auto full_week = chart.back().close;
    for (int d = 7; d < 11; ++d) session(d);
    const auto last = chart.size() - 1;
    session(14);

    // holiday: the only date in the run's list. 0: no list.
    const auto check = [&](const char* type, std::int32_t holiday, std::size_t confirmed_on) {
        Weekly host;
        host.set_syminfo_string("tickerid", "paper:shuttle");
        host.set_syminfo_timezone("UTC");
        host.set_syminfo_session("0800-1000:23456");
        host.set_syminfo_type(type);
        const bool listed = holiday == 0 || host.add_session_holiday(holiday);
        if (listed) host.run(chart.data(), static_cast<int>(chart.size()), tf, tf);
        if (!listed || !host.last_error().empty() || host.reads.size() != chart.size()
            || !host.symbol_calendar().empty()) {
            std::fprintf(stderr, "NOT COMPARED %s %s: expected %zu bars/0 dates and no error,"
                         " got %zu/%zu '%s'\n", tf, type, chart.size(), host.reads.size(),
                         host.symbol_calendar().size(), host.last_error().c_str());
            return false;
        }
        for (std::size_t i = 0; i < chart.size(); ++i) {
            if (host.reads[i].stamp != chart[i].timestamp) {
                std::fprintf(stderr, "NOT COMPARED %s %s: expected chart bar %lld, got %lld\n",
                             tf, type, (long long)chart[i].timestamp, (long long)host.reads[i].stamp);
                return false;
            }
        }
        // Where a list names the Friday, or a listed feed has no list, the week confirms on
        // Thursday and holds that close on Monday. Otherwise it waits until Monday. Neither
        // may count the same week twice.
        for (std::size_t i = last - 1; i <= last + 1; ++i) {
            const auto& got = host.reads[i];
            const auto want = i < confirmed_on ? Weekly::Read{chart[i].timestamp, 1, full_week}
                                               : Weekly::Read{chart[i].timestamp, 2, chart[last].close};
            if (got.weeks == want.weeks && got.close == want.close) continue;
            std::fprintf(stderr, "FAIL %s %s bar %zu: expected weeks/close %d/%g, got %d/%g\n",
                         tf, type, i, want.weeks, want.close, got.weeks, got.close);
            return false;
        }
        return true;
    };
    // The listed feed establishes Thursday as the last session before the next week.
    bool ok = check("stock", 0, last);
    // The recorded weekly request after a week whose last weekday was closed completes at the next week's first bar.
    ok &= check("cfd", 0, last + 1);
    // docs/pages/timeframes.md: a list that doesn't name the Friday leaves the week its usual end, for every type.
    ok &= check("stock", later_holiday, last + 1);
    // timeframe.hpp: "when the calendar closes Friday, Thursday completes the week".
    ok &= check("stock", 20310516, last);
    return ok;
}
}  // namespace

int main() {
    // The recorded daily request on a short day (2025-12-24) completes on the last bar.
    bool ok = run("listed without dates", "stock", Schedule::absent, 412);
    // Recorded in c2032d12: an over-the-counter stream completes a short day's period with the next session's first bar.
    ok &= run("stream without dates", "cfd", Schedule::absent, 406);
    // docs/pages/timeframes.md: a list that doesn't name the day leaves it its usual close, for every type.
    ok &= run("another date listed", "stock", Schedule::another_date, 406);
    // The recorded daily request on a short day (2025-12-24) completes on the last bar.
    ok &= run("early close listed", "stock", Schedule::early, 412);
    // The recorded intraday stream waits when the calendar still lists the regular close.
    ok &= run("regular close listed", "stock", Schedule::regular, 406);
    ok &= short_week("1D", day);
    ok &= short_week("20", 20 * minute);
    return ok ? 0 : 1;
}
