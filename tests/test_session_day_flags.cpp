#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000;
constexpr std::int64_t monday = 1'893'974'400'000LL;

constexpr std::int64_t at(int day, int hhmm) {
    return monday + (day * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

struct Window {
    std::int64_t open, last_open;
    bool first, last;
};

struct Reading {
    std::int64_t time;
    bool first, first_regular, last, last_regular, market;
};

struct Chart final : source::PineStrategyHost {
    std::vector<Reading> seen;
    std::vector<std::int64_t> dates, daily_opens;
    std::string mask;
    std::vector<std::int64_t> mask_opens;
    void on_source_bar(const Bar& bar) override {
        if (!mask.empty())
            mask_opens.push_back(pine_time(bar.timestamp, script_tf_, mask, "UTC", script_tf_,
                                           syminfo_.timezone, syminfo_.session));
        seen.push_back({bar.timestamp, session_isfirstbar_, session_isfirstbar_regular_,
                        session_islastbar_, session_islastbar_regular_, session_ismarket_});
        dates.push_back(pine_time_tradingday_calendar(bar.timestamp));
        daily_opens.push_back(pine_time(bar.timestamp, "D", "", "", script_tf_,
                                        syminfo_.timezone, syminfo_.session));
    }
};

bool check(const char* session, int minutes, std::initializer_list<Window> windows,
           std::int64_t trading_date = 0, const char* mask = "") {
    const auto step = minutes * minute;
    std::vector<Bar> bars;
    std::vector<Reading> expected;
    for (const auto& w : windows) {
        if (w.last_open < w.open || (w.last_open - w.open) % step != 0) {
            std::fprintf(stderr, "NOT COMPARED %s: expected aligned chart opens, got "
                         "%lld to %lld at %dm\n", session, (long long)w.open,
                         (long long)w.last_open, minutes);
            return false;
        }
        for (auto t = w.open; t <= w.last_open; t += step) {
            bars.push_back({100, 101, 99, 100, 1, t});
            const bool first = w.first && t == w.open;
            const bool last = w.last && t == w.last_open;
            expected.push_back({t, first, first, last, last, true});
        }
    }
    for (int legacy : {0, 1}) {
        Chart chart;
        chart.mask = mask;
        chart.set_syminfo_session(session);
        chart.set_syminfo_timezone("UTC");
        chart.set_syminfo_metadata("session_legs", legacy);
        const auto tf = std::to_string(minutes);
        chart.run(bars.data(), static_cast<int>(bars.size()), tf, tf);
        if (bars.empty() || chart.last_run_status() != 0 || !chart.last_error().empty()
            || chart.seen.size() != expected.size()) {
            std::fprintf(stderr, "NOT COMPARED %s %dm key=%d: expected status=0 error='' "
                         "bars=%zu (>0), got %d '%s' %zu\n", session, minutes, legacy,
                         expected.size(), chart.last_run_status(), chart.last_error().c_str(),
                         chart.seen.size());
            return false;
        }
        for (std::size_t i = 0; i < expected.size(); ++i) {
            const auto& e = expected[i];
            const auto& a = chart.seen[i];
            if (a.time != e.time) {
                std::fprintf(stderr, "NOT COMPARED %s %dm key=%d bar=%zu expected %lld got %lld\n",
                             session, minutes, legacy, i, (long long)e.time, (long long)a.time);
                return false;
            }
            if (!chart.mask.empty() && is_na(chart.mask_opens[i]) != (a.time == at(0, 0))) {
                std::fprintf(stderr, "FAIL %s %dm at %lld: mask excludes expected=%d got=%d\n",
                             mask, minutes, (long long)a.time, a.time == at(0, 0),
                             is_na(chart.mask_opens[i]));
                return false;
            }
            if (a.first != e.first || a.first_regular != e.first_regular ||
                a.last != e.last || a.last_regular != e.last_regular || a.market != e.market) {
                std::fprintf(stderr, "FAIL %s %dm key=%d at %lld: first/regular last/regular "
                             "market expected %d/%d %d/%d 1 got %d/%d %d/%d %d\n",
                             session, minutes, legacy, (long long)a.time, e.first, e.first_regular,
                             e.last, e.last_regular, a.first, a.first_regular, a.last,
                             a.last_regular, a.market);
                return false;
            }
            if (trading_date && (chart.dates[i] != trading_date ||
                                 chart.daily_opens[i] != bars.front().timestamp)) {
                std::fprintf(stderr, "FAIL %s %dm key=%d at %lld: trading date/daily open "
                             "expected %lld/%lld got %lld/%lld\n", session, minutes, legacy,
                             (long long)a.time, (long long)trading_date,
                             (long long)bars.front().timestamp, (long long)chart.dates[i],
                             (long long)chart.daily_opens[i]);
                return false;
            }
        }
    }
    return true;
}

bool custom_clock(const char* mask, int label, int open, int close) {
    const auto start = pine_time(at(0, label), "60", mask, "UTC", "60", "UTC", "24x7");
    const auto end = pine_time_close(at(0, label), "60", mask, "UTC", "60", "UTC", "24x7");
    if (start == at(0, open) && end == at(0, close)) return true;
    std::fprintf(stderr, "FAIL %s at %04d: mask expected %lld/%lld got %lld/%lld\n",
                 mask, label, (long long)at(0, open), (long long)at(0, close),
                 (long long)start, (long long)end);
    return false;
}
}  // namespace

int main() {
    // Recorded on TradingView: the exchange session's comma splits legs, U joins them.
    // Synthetic split control, then the recorded joined lunch with identical bars.
    if (!check("0930-1200,1300-1600:23456", 15,
               {{at(0, 930), at(0, 1145), true, true},
                {at(0, 1300), at(0, 1545), true, true}})) return 1;
    if (!check("0930-1200U1300-1600:23456", 15,
               {{at(0, 930), at(0, 1145), true, false},
                {at(0, 1300), at(0, 1545), false, true}})) return 1;
    // CDF's chart bars, including the one trading date and daily open across the split.
    if (!check("1725-0500,0845-1345:23456", 15,
               {{at(0, 1725), at(1, 455), true, true},
                {at(1, 845), at(1, 1330), true, true}}, at(1, 0))) return 1;
    // Recorded on TradingView: the one-minute split also holds on a weekday.
    if (!check("1725-0500,0845-1345:23456", 1,
               {{at(0, 1725), at(1, 459), true, true},
                {at(1, 845), at(1, 1344), true, true}})) return 1;
    if (!check("1725-0500,0845-1345:23456", 1,
               {{at(4, 1725), at(5, 459), true, true},
                {at(7, 845), at(7, 1344), true, true}})) return 1;
    // Recorded on TradingView: 08:45 is first even at the start of the chart.
    // When the night close is missing, neither last flag moves to the earlier
    // print (18:10 on 15m, 04:55 and 04:57 on 1m).
    if (!check("1725-0500,0845-1345:23456", 15,
               {{at(0, 845), at(0, 1330), true, true},
                {at(0, 1725), at(0, 1810), true, false},
                {at(1, 845), at(1, 1330), true, true}})) return 1;
    for (int last : {455, 457}) {
        if (!check("1725-0500,0845-1345:23456", 1,
                   {{at(0, 1725), at(1, last), true, false},
                    {at(1, 845), at(1, 1344), true, true}})) return 1;
    }
    // Friday's opening hour and Monday's closing hour bound one session.
    if (!check("2000-0400U0900-1500:23456", 60,
               {{at(4, 2000), at(4, 2000), true, false},
                {at(5, 300), at(5, 300), false, false},
                {at(7, 900), at(7, 900), false, false},
                {at(7, 1400), at(7, 1400), false, true}})) return 1;
    // The 06:00 and 08:45 bars are internal even over the weekend.
    // Supply the endpoints directly; the chart need not print every grid slot.
    if (!check("1700-0612U0845-1558:23456", 15,
               {{at(3, 1700), at(3, 1700), true, false},
                {at(4, 600), at(4, 600), false, false},
                {at(4, 845), at(4, 845), false, false},
                {at(4, 1545), at(4, 1545), false, true},
                {at(4, 1700), at(4, 1700), true, false},
                {at(5, 600), at(5, 600), false, false},
                {at(7, 845), at(7, 845), false, false},
                {at(7, 1545), at(7, 1545), false, true}})) return 1;
    // The holiday schedule joins 15:45 to 17:00.
    if (!check("0845-1558U1700-0612:23456", 15,
               {{at(0, 845), at(0, 845), true, false},
                {at(0, 1545), at(0, 1545), false, false},
                {at(0, 1700), at(0, 1700), false, false},
                {at(1, 600), at(1, 600), false, true}})) return 1;
    // The resolved lunch windows: neither 11:00 nor 12:30 carries an edge.
    if (!check("0900-1137U1230-1531:23456", 15,
               {{at(0, 900), at(0, 1130), true, false},
                {at(0, 1230), at(0, 1530), false, true}})) return 1;
    // Recorded on TradingView: custom clocks clip at their own closes.
    // On the continuous chart even a mask excluding midnight leaves it first.
    if (!custom_clock("0230-0453,0600-0852:1234567", 300, 230, 330)
        || !custom_clock("0230-0453,0600-0852:1234567", 400, 330, 430)
        || !custom_clock("0230-0453,0600-0852:1234567", 430, 430, 453)
        || !custom_clock("0100-0330,0430-0737:1234567", 300, 300, 330)) return 1;
    if (!check("24x7", 60, {{at(0, 0), at(0, 2300), true, true}}, 0, "0030-2330"))
        return 1;
    if (!check("24x7", 15, {{at(0, 0), at(0, 2345), true, true}})) return 1;
    // A clipped opening cell and the adjacent closing cell share both day edges.
    if (!check("0800-1000A0700U1100-1400", 240,
               {{at(0, 800), at(0, 800), true, true},
                {at(0, 1100), at(0, 1100), true, true}})) return 1;
    // A full opening hour leaves the joined reopen inside the day.
    if (!check("0800-1000A0700U1100-1400", 60,
               {{at(0, 800), at(0, 900), true, false},
                {at(0, 1100), at(0, 1300), false, true}})) return 1;
    // A join and a split in one day, including a one-minute final chart bar.
    return check("0900-1000U1100-1201,1300-1400", 15,
                 {{at(0, 900), at(0, 945), true, false},
                  {at(0, 1100), at(0, 1200), false, true},
                  {at(0, 1300), at(0, 1345), true, true}}) ? 0 : 1;
}
