#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp hour = 3'600'000;
constexpr Stamp day = 24 * hour;
constexpr Stamp monday = native_calendar::native_civil_days(2037, 6, 1) * day;
constexpr Stamp moved = monday - 2 * hour;
constexpr Stamp next = monday + 2 * day - 2 * hour;
constexpr char key[] = "TEST:AWAY";

struct Read {
    Stamp open, date, clock_date, daily, weekly, monthly, end, previous_slot, next_slot;
    bool first, d, w, m;
    double average, implicit;
};

struct Host final : source::PineStrategyHost {
    std::array<std::vector<Read>, 3> rows;
    ta::VWAP average[3], implicit[3];

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, key, "15", input_tf_, false, false, false);
        register_security_lower_tf_eval(1, key, "5", input_tf_);
    }

    void read(int site, const Bar& bar) {
        auto& out = rows[site];
        const auto t = bar.timestamp;
        const auto& zone = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        const auto changed = [&](const char* tf) {
            return !out.empty() && tf_change(out.back().open, t, tf, zone, hours);
        };
        const auto open = [&](const char* tf) {
            return pine_time(t, tf, "", "", session_timeframe(), zone, hours);
        };
        out.push_back({t, pine_time_tradingday_calendar(t), session_trading_day_open_ms(t, hours, zone),
                       open("D"), open("W"), open("M"),
                       pine_time_close(t, "D", "", "", session_timeframe(), zone, hours),
                       symbol_calendar_open_before(t), pine_time_offset(t, -1, "", "", "", 0, false),
                       session_isfirstbar_, changed("D"), changed("W"), changed("M"),
                       average[site].compute(bar.close, bar.volume, t, zone, hours),
                       implicit[site].compute_bands(bar.close, bar.volume, t, 1.0).vwap});
    }

    void evaluate_security(int site, const Bar& bar, bool complete) override {
        if (complete) read(site, bar);
    }
    void on_source_bar(const Bar& bar) override { read(2, bar); }
};

std::string session(Stamp start, Stamp end) {
    return std::to_string(start) + "," + std::to_string(end) + "\n";
}

bool check(bool listed, Stamp daily_end) {
    Host host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    const Bar bars[] = {{10, 10, 10, 10, 1, moved - 2 * hour},
                        {30, 30, 30, 30, 3, moved},
                        {42, 42, 42, 42, 1, monday + day + hour},
                        {60, 60, 60, 60, 2, next}};
    Stamp ends[4], lower[4];
    for (int i = 0; i < 4; ++i) {
        ends[i] = bars[i].timestamp + 15 * 60'000;
        lower[i] = bars[i].timestamp + 5 * 60'000;
    }
    // When a trading day is omitted, the next one can start the previous evening.
    const auto dates = session(monday - day, moved - hour)
                     + session(moved, next - hour) + session(next, next + 23 * hour);
    const Bar daily{10, 42, 10, 42, 5, monday - day};
    const Stamp end = next - hour;
    if (!host.set_syminfo_string("tickerid", "TEST:HOME")
        || !host.set_symbol_calendar({{monday - day, monday}, {monday, monday + day},
                                     {monday + day, monday + 2 * day}})
        || !host.set_symbol_facts(key, "timezone", "UTC")
        || !host.set_symbol_facts(key, "session", "24x7")
        || (listed && !host.set_symbol_facts(key, "session_calendar", dates))
        || (daily_end && !host.set_symbol_feed(key, "D", &daily, &daily_end, 1))
        || !host.set_symbol_feed(key, "15", bars, ends, 4)
        || !host.set_symbol_feed(key, "5", bars, lower, 4)) {
        std::fprintf(stderr, "NOT COMPARED: expected accepted calendars and feeds, got '%s'\n",
                     host.last_error().c_str());
        return false;
    }
    host.run(bars, 4, "15", "15");
    for (int site = 0; site < 3; ++site) {
        const auto& rows = host.rows[site];
        if (host.last_run_status() || !host.last_error().empty() || rows.size() != 4) {
            std::fprintf(stderr, "NOT COMPARED site %d: want status 0, 4 bars, no error; got %d, %zu, '%s'\n",
                         site, host.last_run_status(), rows.size(), host.last_error().c_str());
            return false;
        }
        const bool own = site != 2 && listed;
        const bool merged = own && daily_end == end;
        // Ends behind the listed date, in the evening of the next one, which then belongs to the daily bar.
        const bool split = own && daily_end == monday - hour;
        const Stamp dates_wanted[] = {merged ? monday + day : monday - day,
                                      own && !split ? monday + day : monday - day, monday + day,
                                      own ? monday + 2 * day : monday + day};
        const double plain[] = {10, 25, 42, 54};
        const double shifted[] = {10, 30, 33, 60};
        const double joined[] = {10, 25, 142.0 / 5, 60};
        const double clipped[] = {10, 25, 42, 60};
        for (int i = 0; i < 4; ++i) {
            const auto& r = rows[i];
            if (r.open != bars[i].timestamp) {
                std::fprintf(stderr, "NOT COMPARED site %d: want open %lld, got %lld\n",
                             site, (long long)bars[i].timestamp, (long long)r.open);
                return false;
            }
            const bool reset = i && dates_wanted[i] != dates_wanted[i - 1];
            const bool turn = !merged && i == (own && !split ? 1 : 2);
            const double want = (merged ? joined : split ? clipped : own ? shifted : plain)[i];
            if (r.date != dates_wanted[i] || r.clock_date != r.date || r.first != (!i || reset) || r.d != reset
                || r.w != turn || r.m != turn || r.average != want || r.implicit != want) {
                std::fprintf(stderr, "FAIL site %d bar %d: want date/first/D/W/M/average %lld/%d/%d/%d/%d/%g,"
                             " got %lld/%d/%d/%d/%d/%g (implicit %g, clock date %lld)\n",
                             site, i, (long long)dates_wanted[i], !i || reset, reset, turn, turn, want,
                             (long long)r.date, r.first, r.d, r.w, r.m, r.average, r.implicit,
                             (long long)r.clock_date);
                return false;
            }
            if (own && !daily_end && (i == 1 || i == 2)
                && (r.daily != moved || r.weekly != moved || r.monthly != moved || r.end != end)) {
                std::fprintf(stderr, "FAIL site %d bar %d: want D/W/M open %lld and end %lld, got %lld/%lld/%lld/%lld\n",
                             site, i, (long long)moved, (long long)end, (long long)r.daily,
                             (long long)r.weekly, (long long)r.monthly, (long long)r.end);
                return false;
            }
            const Stamp step = (site == 1 ? 5 : 15) * 60'000;
            if (own && !daily_end && i == 1
                && (r.previous_slot != moved - hour - step || r.next_slot != moved + step)) {
                std::fprintf(stderr, "FAIL site %d: want slots %lld/%lld, got %lld/%lld\n", site,
                             (long long)(moved - hour - step), (long long)(moved + step),
                             (long long)r.previous_slot, (long long)r.next_slot);
                return false;
            }
        }
    }
    return true;
}
} // namespace

int main() {
    // expectation corrected: a daily bar until Monday, 00:00 took the evening behind its date -> it ends with its date,
    // as the list says, because a bar of exactly 24 hours is what a file of days without closes gives
    // (test_days_without_closes_end_with_their_hours). An hour less is a close of the file's own.
    return check(true, 0) && check(false, 0) && check(true, next - hour) && check(true, monday - hour)
        && check(true, monday) ? 0 : 1;
}
