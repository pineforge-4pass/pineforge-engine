#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>

#include "../src/source/multi_day_periods.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <optional>
#include <vector>

namespace {
using namespace pineforge;
using native_calendar::native_civil_days;

constexpr char hours[] = "0930-1600:1234567";
constexpr std::int64_t minute = 60'000;
constexpr auto morning = (9 * 60 + 30) * minute;

// Each date has its own two prices, independent of the start of the feed.
void add_day(std::vector<Bar>& bars, std::int64_t open) {
    for (int slot : {0, 1}) {
        const auto at = open + slot * 30 * minute;
        const double price = static_cast<double>(at / minute);
        bars.push_back({price, price, price, price, 1, at});
    }
}

std::vector<Bar> feed(std::int64_t first, std::int64_t last) {
    std::vector<Bar> bars;
    for (auto day = first; day <= last; ++day) add_day(bars, day * kMsPerDay + morning);
    return bars;
}

using Opens = std::vector<std::int64_t>;

Opens dates(int year, int month, std::initializer_list<int> days) {
    Opens result;
    for (int day : days) result.push_back(native_civil_days(year, month, day) * kMsPerDay + morning);
    return result;
}

auto plan(const std::vector<Bar>& bars, const char* session, int days) {
    source::MultiDayFeeds input;
    input.chart = bars.data();
    input.n_chart = static_cast<int>(bars.size());
    input.tz = "UTC";
    input.session = session;
    input.days = days;
    input.daily_chart = false;
    input.exchange_calendar = false;
    return source::make_multi_day_period_source(input);
}

bool plans(const std::vector<Bar>& bars) {
    bool ok = true;
    for (int days : {2, 3}) {
        if (!plan(bars, hours, days)) {
            std::cerr << "FAIL case 1 " << days << "D: expected a plan, got none\n";
            ok = false;
        }
    }
    return ok;
}

struct Request final : source::PineStrategyHost {
    struct Read {
        std::int64_t at;
        std::optional<std::int64_t> planned;
        std::optional<Bar> period;
    };
    std::vector<Read> reads;
    std::optional<Bar> current;
    const char* timeframe;

    explicit Request(const char* tf) : timeframe(tf) {}

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        // Read each period's open from its first child, including a partial last period.
        register_security_eval(0, timeframe, input_tf_, true, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { current = bar; }
    void on_source_bar(const Bar& bar) override {
        // Calendar grouping can give the right price even if no plan was installed.
        std::optional<std::int64_t> stamp;
        if (security_eval_states_.size() == 1) {
            const auto& agg = security_eval_states_.front().aggregator;
            if (agg.has_native_periods()) stamp = agg.bucket_open_ms(bar.timestamp);
        }
        reads.push_back({bar.timestamp, stamp, current});
    }
};

bool check(int number, Request& host, const std::vector<Bar>& bars, const Opens& opens) {
    host.set_syminfo_timezone("UTC");
    host.run(bars.data(), static_cast<int>(bars.size()), "30", "30");
    const char* tf = host.timeframe;
    if (host.last_run_status() || !host.last_error().empty() || !host.symbol_calendar().empty()
        || host.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED case " << number << ' ' << tf
                  << ": expected status 0, no error, 0 dates, " << bars.size()
                  << " reads; got " << host.last_run_status() << " '" << host.last_error()
                  << "' " << host.symbol_calendar().size() << ' ' << host.reads.size() << '\n';
        return false;
    }
    std::size_t group = 0;
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto& row = host.reads[i];
        const auto at = bars[i].timestamp;
        if (row.at != at) {
            std::cerr << "NOT COMPARED case " << number << ' ' << tf << ": expected input "
                      << at << ", got " << row.at << '\n';
            return false;
        }
        while (group + 1 < opens.size() && opens[group + 1] <= at) ++group;
        const auto stamp = opens[group];
        if (!row.planned || *row.planned != stamp) {
            std::cerr << "FAIL case " << number << ' ' << tf << " at " << at
                      << ": expected plan open " << stamp << ", got ";
            if (row.planned) std::cerr << *row.planned;
            else std::cerr << "no plan";
            std::cerr << '\n';
            return false;
        }
        // Request history starts on the first supplied date. An older opening
        // is still in the plan but cannot publish a price into that history.
        if (stamp < bars.front().timestamp) {
            if (!row.period) continue;
            std::cerr << "FAIL case " << number << ' ' << tf << " at " << at
                      << ": expected no request, got " << row.period->timestamp << '\n';
            return false;
        }
        const auto first = std::lower_bound(bars.begin(), bars.end(), stamp,
            [](const Bar& bar, std::int64_t when) { return bar.timestamp < when; });
        if (!row.period || row.period->timestamp != stamp || row.period->open != first->open) {
            std::cerr << "FAIL case " << number << ' ' << tf << " at " << at
                      << ": expected period/open " << stamp << '/' << first->open << ", got ";
            if (row.period) std::cerr << row.period->timestamp << '/' << row.period->open;
            else std::cerr << "no request";
            std::cerr << '\n';
            return false;
        }
    }
    return true;
}

bool request(int number, const std::vector<Bar>& bars, const char* tf, const Opens& opens) {
    Request host(tf);
    host.set_syminfo_session(hours);
    host.set_syminfo_type("cfd");
    return check(number, host, bars, opens);
}

bool bounds(int number, const std::vector<Bar>& bars, const char* session,
            int days, const Opens& expected) {
    const auto periods = plan(bars, session, days);
    if (!periods) {
        std::cerr << "FAIL case " << number << ' ' << session << ' ' << days
                  << "D: expected plan, got none\n";
        return false;
    }
    for (std::size_t i = 0; i + 1 < expected.size(); ++i) {
        const auto at = i == 0 ? bars.front().timestamp : expected[i];
        std::int64_t open = 0, next = 0;
        const bool found = periods->period_bounds(at, open, next);
        if (!found || open != expected[i] || next != expected[i + 1]) {
            std::cerr << "FAIL case " << number << ' ' << session << ' ' << days
                      << "D at " << at << ": expected bounds " << expected[i] << '/'
                      << expected[i + 1] << ", got " << (found ? "" : "missing ")
                      << open << '/' << next << '\n';
            return false;
        }
    }
    return true;
}

bool sunday_to_thursday() {
    std::vector<Bar> bars;
    for (auto at : dates(2010, 12, {26, 27, 28, 29, 30})) add_day(bars, at);
    for (auto at : dates(2011, 1, {2, 3, 4})) add_day(bars, at);

    // First Sunday in 2010: Jan 3. Dec 26 is 51 weeks later, day 256.
    // Its pair started Thursday Dec 23 (255); days 257 and 259 are Dec 27, 29.
    auto opens = dates(2010, 12, {23, 27, 29});
    // Jan 1 is Saturday. Count 2 3 | 4 5 | 6 9 | 10 11 | 12 13 | 16 ...
    // Only the first three January dates have bars; the rest test projection.
    const auto january = dates(2011, 1, {2, 4, 6, 10, 12, 16});
    opens.insert(opens.end(), january.begin(), january.end());
    return bounds(7, bars, "0930-1600:12345", 2, opens);
}

bool weekdays() {
    // Jan 3-7 and 10-14 are weekdays 1-10. The next five are Jan 17-21.
    // Pairs start on 1,3,5,7,9,11; triples on 1,4,7,10,13.
    const auto pairs = dates(2011, 1, {3, 5, 7, 11, 13, 17});
    const auto triples = dates(2011, 1, {3, 6, 11, 14, 19});
    const auto days = dates(2011, 1, {3, 4, 5, 6, 7, 10, 11, 12, 13, 14});
    // The Monday session opens on Sunday at 17:00, 16h30 before Monday
    // at 09:30. Move the stamps, not the counted dates.
    const auto night = [](Opens times) {
        for (auto& t : times) t -= (16 * 60 + 30) * minute;
        return times;
    };
    std::vector<Bar> regular, overnight;
    for (auto at : days) add_day(regular, at);
    for (auto at : night(days)) add_day(overnight, at);
    bool ok = bounds(8, regular, "0930-1600", 2, pairs);
    ok &= bounds(8, regular, "0930-1600", 3, triples);
    ok &= bounds(8, overnight, "1700-1700:23456", 2, night(pairs));
    ok &= bounds(8, overnight, "1700-1700:23456", 3, night(triples));
    return ok;
}

bool short_daily_break() {
    std::vector<Bar> bars;
    for (auto monday = native_civil_days(2022, 12, 19); monday <= native_civil_days(2023, 1, 16);
         monday += 7) {
        for (int offset = 0; offset < 5; ++offset)
            add_day(bars, (monday + offset) * kMsPerDay + morning);
    }
    const auto check_stamps = [&](int count, Opens december, const Opens& january) {
        const auto periods = plan(bars, "1705-1659:1234567", count);
        if (!periods) {
            std::cerr << "FAIL MD1: missing " << count << "D plan\n";
            return false;
        }
        december.insert(december.end(), january.begin(), january.end());
        // The stamp is 17:05 the previous evening, 16h25 before the 09:30 print.
        for (auto& stamp : december) stamp -= (16 * 60 + 25) * minute;
        std::size_t group = 0;
        for (const auto& bar : bars) {
            while (group + 1 < december.size() && december[group + 1] <= bar.timestamp) ++group;
            std::int64_t stamp = 0;
            bool last = false;
            if (!periods->stamp_at(bar.timestamp, stamp, last) || stamp != december[group]) {
                std::cerr << "FAIL MD1 " << count << "D at " << bar.timestamp
                          << ": expected " << december[group] << ", got " << stamp << '\n';
                return false;
            }
        }
        return true;
    };
    // Measured, case MD1: all seven dates count through a daily break; Dec 18 is day 352 and Jan 1 restarts at 1.
    const bool pairs = check_stamps(2, dates(2022, 12, {19, 21, 23, 25, 27, 29, 31}),
        dates(2023, 1, {1, 3, 5, 7, 9, 11, 13, 15, 17, 19}));
    const bool triples = check_stamps(3, dates(2022, 12, {18, 21, 24, 27, 30}),
        dates(2023, 1, {1, 4, 7, 10, 13, 16, 19}));
    return pairs && triples;
}

bool holiday_pair() {
    Request host("2D");
    host.set_syminfo_session("0900-1000:23456");
    if (!host.add_session_holiday(20240103)) {
        std::cerr << "NOT COMPARED: expected the holiday to be accepted\n";
        return false;
    }
    std::vector<Bar> bars;
    for (int date : {1, 2, 3, 4, 5, 8}) {
        const auto at = native_civil_days(2024, 1, date) * kMsPerDay + 540 * minute;
        const double p = 10 * date;
        bars.push_back({p, p, p, p, 1, at});
    }
    host.set_syminfo_timezone("UTC");
    host.run(bars.data(), static_cast<int>(bars.size()), "30", "30");
    if (host.last_run_status() || !host.last_error().empty() || host.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED: expected six holiday pair readings, got " << host.reads.size()
                  << " and '" << host.last_error() << "'\n";
        return false;
    }
    // Derived, not measured: Jan 1/2 form one pair; Jan 3 joins Jan 4, so Jan 4/5 form the next and Jan 8 starts another.
    // Derived from the recorded rule that a trading day opens with its first piece that has bars: Jan 4 opens on Jan 3.
    const int first[] = {0, 0, 2, 2, 2, 5};
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto expected = bars[first[i]].timestamp;
        const auto& row = host.reads[i];
        if (row.at != bars[i].timestamp || row.planned != expected) {
            std::cerr << "FAIL holiday pair bar " << i << ": expected " << expected
                      << ", got " << row.planned.value_or(-1) << '\n';
            return false;
        }
    }
    return true;
}

bool missing_day_and_holiday() {
    std::vector<Bar> bars;
    for (auto at : dates(2011, 1, {3, 4, 6, 10, 11, 12})) add_day(bars, at);
    bool ok = true;
    for (bool listed : {false, true}) {
        Request host("2D");
        host.set_syminfo_session("0930-1600:23456");
        host.set_syminfo_type("stock");
        if (listed && !host.add_session_holiday(20110107)) {
            std::cerr << "NOT COMPARED case 9: expected Jan 7 accepted, got rejection: "
                      << host.last_error() << '\n';
            return false;
        }
        // No list: count observed dates 3 4 | 6 10 | 11 12.
        // Jan 7 listed: count 3 4 | 5 6 | 10 11 | 12. Jan 5 has no bar;
        // Jan 6 supplies its price but the pair keeps Jan 5 at 09:30.
        const auto expected = listed ? dates(2011, 1, {3, 5, 10, 12})
                                     : dates(2011, 1, {3, 6, 11});
        ok &= check(9, host, bars, expected);
    }
    return ok;
}

struct RequestedPairs final : source::PineStrategyHost {
    static constexpr char other[] = "2";
    Opens daily, starts, pairs;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, other, "1D", input_tf_, false, false, false);
        register_security_eval(1, other, "2D", input_tf_, true, false, false);
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        if (!complete) return;
        if (site == 1) {
            pairs.push_back(bar.timestamp);
            return;
        }
        // Calculate the pair boundaries inside the requested daily context.
        if (daily.empty() || tf_change(daily.back(), bar.timestamp, "2D",
                                       syminfo_.timezone, syminfo_.session))
            starts.push_back(bar.timestamp);
        daily.push_back(bar.timestamp);
    }
    void on_source_bar(const Bar&) override {}
};

bool requested_holidays() {
    RequestedPairs host;
    const auto* key = RequestedPairs::other;
    constexpr char session[] = "0930-1600:23456";
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(session);
    host.set_syminfo_type("stock");

    // Derived, not measured. Jan 7 is closed only on the chart. The other
    // schedule excludes Jan 17, so Jan 10 counts even without a bar:
    // 3 4 | 5 6 | 7 10 | 11 12 | 13 14. The feed ends on the 13th.
    const auto chart = dates(2011, 1, {3, 4, 6, 10, 11, 12, 13});
    const auto daily = dates(2011, 1, {3, 4, 5, 6, 7, 11, 12, 13});
    const auto expected = dates(2011, 1, {3, 5, 7, 11, 13});
    const auto bars = [](const Opens& times) {
        std::vector<Bar> rows;
        for (auto at : times) rows.push_back({100, 100, 100, 100, 1, at});
        return rows;
    };
    const auto install = [&](const char* tf, const Opens& times, Opens ends) {
        const auto rows = bars(times);
        for (auto& end : ends) end += 390 * minute;  // 09:30 to 16:00
        return host.set_symbol_feed(key, tf, rows.data(), ends.data(), static_cast<int>(rows.size()));
    };
    // Read the 2D bars by opening time, including the last pair before it closes.
    if (!host.add_session_holiday(20110107)
        || !host.set_symbol_facts(key, "timezone", "UTC")
        || !host.set_symbol_facts(key, "session", session)
        || !host.set_symbol_facts(key, "type", "stock")
        || !host.set_symbol_facts(key, "session_holidays", "20110117")
        || !install("1D", daily, daily)
        || !install("2D", expected, dates(2011, 1, {4, 6, 10, 12, 14}))) {
        std::cerr << "NOT COMPARED case 10: expected accepted facts and feeds, got rejection '"
                  << host.last_error() << "'\n";
        return false;
    }
    const auto input = bars(chart);
    host.run(input.data(), static_cast<int>(input.size()), "1D", "1D");
    if (host.last_run_status() || !host.last_error().empty()) {
        std::cerr << "NOT COMPARED case 10: expected status 0 and no error, got "
                  << host.last_run_status() << " '" << host.last_error() << "'\n";
        return false;
    }
    const auto compare = [](const char* label, const Opens& want, const Opens& got) {
        if (want == got) return true;
        std::cerr << label << ": expected";
        for (auto at : want) std::cerr << ' ' << at;
        std::cerr << ", got";
        for (auto at : got) std::cerr << ' ' << at;
        std::cerr << '\n';
        return false;
    };
    if (!compare("NOT COMPARED case 10 daily input", daily, host.daily)
        || !compare("NOT COMPARED case 10 pair input", expected, host.pairs)) return false;
    return compare("FAIL case 10 requested 2D openings", expected, host.starts);
}
}  // namespace

int main() {
    const auto end = native_civil_days(2011, 1, 14);
    const auto saturday = feed(native_civil_days(2011, 1, 1), end);
    bool ok = plans(saturday);
    // Every date has hours, so Jan 1 is day 1 even on Saturday. Add two
    // or three dates at a time; the last triple here has just Jan 13-14.
    const auto pairs = dates(2011, 1, {1, 3, 5, 7, 9, 11, 13});
    const auto triples = dates(2011, 1, {1, 4, 7, 10, 13});
    ok &= request(2, saturday, "2D", pairs);
    ok &= request(3, saturday, "3D", triples);

    // Jan 3 opens pair two. Triple one started Jan 1 before the feed:
    // its stamp is Jan 1, but the first visible triple starts Jan 4.
    const auto monday = feed(native_civil_days(2011, 1, 3), end);
    ok &= request(4, monday, "2D", dates(2011, 1, {3, 5, 7, 9, 11, 13}));
    ok &= request(4, monday, "3D", triples);

    // Dec 25 is day 359 of 365. Pairs start on days 359,361,363,365;
    // triples on 358,361,364 (358 precedes the feed). Both reset on Jan 1.
    const auto december = feed(native_civil_days(2010, 12, 25), end);
    auto earlier_pairs = dates(2010, 12, {25, 27, 29, 31});
    auto earlier_triples = dates(2010, 12, {24, 27, 30});
    earlier_pairs.insert(earlier_pairs.end(), pairs.begin(), pairs.end());
    earlier_triples.insert(earlier_triples.end(), triples.begin(), triples.end());
    ok &= request(5, december, "2D", earlier_pairs);
    ok &= request(5, december, "3D", earlier_triples);

    // Sunday Jan 1 also counts: each odd January date opens a pair.
    const auto sunday = feed(native_civil_days(2017, 1, 1), native_civil_days(2017, 1, 14));
    ok &= request(6, sunday, "2D", dates(2017, 1, {1, 3, 5, 7, 9, 11, 13}));
    ok &= sunday_to_thursday();
    ok &= weekdays();
    ok &= short_daily_break();
    ok &= holiday_pair();
    ok &= missing_day_and_holiday();
    ok &= requested_holidays();
    return ok ? 0 : 1;
}
