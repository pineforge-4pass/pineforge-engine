// One closed trading date ends both a week and a month. Compare the first
// chart hour that sees each requested [time[1], time_close[1]] pair with
// the hour that changes the chart's own period.
// Measured on TradingView (2026-12-12): the timing on an overnight
// hourly chart across a holiday-closed Friday. The bars here are synthetic.
#include <pineforge/native_calendar.hpp>
#include <pineforge/series.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <vector>

namespace {
using namespace pineforge;
namespace nc = pineforge::native_calendar;
constexpr char zone[] = "America/New_York";
constexpr char session[] = "1700-1700";  // The first trade is an hour after the symbol opens.
constexpr std::int64_t hour = 3'600'000;
constexpr std::size_t W = 0, M = 1;
constexpr const char* frames[] = {"W", "M"};
constexpr CalendarPeriod periods[] = {CalendarPeriod::WEEK, CalendarPeriod::MONTH};

constexpr std::int64_t date(int month, int day) {
    return nc::native_civil_days(2024, month, day);
}

struct Feed {
    std::vector<Bar> hourly, daily;
    std::map<std::int64_t, std::size_t> last;

    bool build() {
        for (auto d = date(2, 26); d <= date(4, 3); ++d) {
            if ((d + 3) % 7 >= 5 || d == date(3, 29)) continue;
            const auto evening = nc::native_civil_date(d - 1);
            const auto open = nc::resolve_civil(zone, 2024, evening.month, evening.day, 18, 0);
            if (!open) {
                std::cerr << "NOT COMPARED: trading day " << d
                          << " expected one session open, got none\n";
                return false;
            }
            // Both feeds start at the first print. No earlier daily stamp
            // puts the partial first month outside the requested history.
            daily.push_back({10, 10, 10, 10, 23, open->epoch_ms});
            for (int i = 0; i < 23; ++i)
                hourly.push_back({10, 10, 10, 10, 1, open->epoch_ms + i * hour});
            last[d] = hourly.size() - 1;
        }
        return true;
    }
};

struct Stamps {
    std::int64_t open = 0, close = 0;
    bool operator==(const Stamps& other) const {
        return open == other.open && close == other.close;
    }
};

std::ostream& operator<<(std::ostream& out, Stamps s) {
    return out << '[' << s.open << ',' << s.close << ']';
}

struct Request {
    Series<std::int64_t> times{2}, closes{2};
    Stamps value;

    void complete(const Bar& bar, const char* tf) {
        // The first period starts before the chart. Its [1] slot (January
        // for M) comes from the symbol calendar, not another chart bar.
        if (times.size() == 0) {
            const auto prior = pine_time(bar.timestamp - 1, tf, "", "", tf, zone, session);
            times.push(prior);
            closes.push(pine_time_close(prior, tf, "", "", tf, zone, session));
        }
        times.push(bar.timestamp);
        closes.push(pine_time_close(bar.timestamp, tf, "", "", tf, zone, session));
        value = {times[1], closes[1]};
    }
};

struct Reading {
    std::int64_t time;
    std::array<Stamps, 2> request, chart;
    std::array<bool, 2> native{}, interval{};
};

struct Host final : source::PineStrategyHost {
    std::array<Request, 2> requests;
    std::vector<Reading> reads;

    Host() {
        set_syminfo_timezone(zone);
        set_syminfo_session(session);
        set_syminfo_type("cfd");
        set_chart_timezone("Etc/UTC");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "W", input_tf_, false, false);
        register_security_eval(1, "M", input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        const auto site = static_cast<std::size_t>(id);
        requests.at(site).complete(bar, frames[site]);
    }
    void on_source_bar(const Bar& bar) override {
        Reading r{};
        r.time = bar.timestamp;
        for (std::size_t i : {W, M}) {
            r.request[i] = requests[i].value;
            r.chart[i] = {pine_time(r.time, frames[i], "", "", script_tf_, zone, session),
                          session_period_last_traded_close_ms(r.time, zone, session, periods[i])};
            if (security_eval_states_.size() != 2) continue;
            const auto& site = security_eval_states_[i];
            const auto& agg = site.aggregator;
            r.native[i] = chart_day_partition_installed() && site.native_feed_index >= 0
                && agg.has_native_periods() && agg.calendar_period() == periods[i];
            // The fixed input and both bounds select the explicit interval
            // in TimeframeAggregator::feed. Check the live bucket's label too.
            const auto group = internal::TradingPeriod::at(r.time, zone, session, periods[i]);
            r.interval[i] = site.evaluator_input_tf == "60" && group && group->last_close
                && group->next_open && agg.current().timestamp == group->open
                && site.feed_count == static_cast<std::int64_t>(reads.size() + 1);
        }
        reads.push_back(r);
    }
};

bool ready(const Host& host, const Feed& feed) {
    if (!host.last_error().empty() || host.reads.size() != feed.hourly.size()
        || feed.daily.size() != 27 || feed.hourly.size() != 27 * 23) {
        std::cerr << "NOT COMPARED: expected 27 daily, 621 hourly and one read per hour, no error;"
                  << " got " << feed.daily.size() << ", " << feed.hourly.size() << ", "
                  << host.reads.size() << " error='" << host.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < host.reads.size(); ++i) {
        if (host.reads[i].time == feed.hourly[i].timestamp) continue;
        std::cerr << "NOT COMPARED: bar " << i << " expected " << feed.hourly[i].timestamp
                  << " got " << host.reads[i].time << '\n';
        return false;
    }
    for (const auto d : {date(2, 29), date(3, 22), date(3, 28)}) {
        const auto& r = host.reads[feed.last.at(d)];
        for (std::size_t i : {W, M}) {
            if (r.native[i] && r.interval[i]) continue;
            std::cerr << "NOT COMPARED: " << frames[i] << " bar=" << r.time
                      << " expected native=1 interval=1 got native=" << r.native[i]
                      << " interval=" << r.interval[i] << '\n';
            return false;
        }
    }
    return true;
}

bool check(const std::vector<Reading>& reads, const char* row, std::size_t site,
           std::size_t last, Stamps at_last, Stamps at_next) {
    const auto& l = reads[last];
    const auto& n = reads[last + 1];
    const auto first = std::find_if(reads.begin(), reads.end(), [&](const Reading& r) {
        return r.request[site].open == at_next.open || r.request[site].close == at_next.close;
    });
    const auto expected = at_last == at_next ? last : last + 1;
    const bool ok = first != reads.end() && first->time == reads[expected].time
        && l.request[site] == at_last
        && n.request[site] == at_next && reads[last - 1].chart[site].open == l.chart[site].open
        && l.chart[site].open != n.chart[site].open;
    std::cout << row << ' ' << frames[site] << (ok ? " PASS" : " FAIL")
              << " L bar=" << l.time << " request=" << l.request[site] << " chart=" << l.chart[site]
              << " N bar=" << n.time << " request=" << n.request[site] << " chart=" << n.chart[site]
              << " expected L=" << at_last << " N=" << at_next << " first=" << reads[expected].time
              << " actual first=";
    if (first == reads.end()) std::cout << "absent\n";
    else std::cout << first->time << '\n';
    return ok;
}
} // namespace

int main() {
    Feed feed;
    if (!feed.build()) return 1;
    Host host;
    if (!host.set_native_security_feed("D", feed.daily.data(), static_cast<int>(feed.daily.size()))) {
        std::cerr << "NOT COMPARED: expected daily feed accepted, got refusal: "
                  << host.last_error() << '\n';
        return 1;
    }
    host.run(feed.hourly.data(), static_cast<int>(feed.hourly.size()), "60", "60");
    if (!ready(host, feed)) return 1;

    const auto& reads = host.reads;
    const auto holiday = feed.last.at(date(3, 28));
    const auto friday = feed.last.at(date(3, 22));
    const auto feb_end = feed.last.at(date(2, 29));
    const auto week11 = reads[feed.last.at(date(3, 11))].chart[W];
    const auto week18 = reads[feed.last.at(date(3, 18))].chart[W];
    const auto january = date(1, 15) * 24 * hour;
    const Stamps jan{session_period_open_ms(january, zone, session, CalendarPeriod::MONTH),
                     session_period_last_traded_close_ms(january, zone, session, CalendarPeriod::MONTH)};
    const auto feb = reads[feb_end].chart[M];
    bool ok = check(reads, "(a)", W, holiday, week11, week18);
    ok &= check(reads, "(b)", M, holiday, jan, feb);
    ok &= check(reads, "(c)", W, friday, week11, week11);
    ok &= check(reads, "(d)", M, feb_end, jan, jan);
    return ok ? 0 : 1;
}
