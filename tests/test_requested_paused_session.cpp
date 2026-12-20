#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp at(int hour, int minute) {
    return (5 * 1440 + hour * 60 + minute) * Stamp{60'000};
}
constexpr char symbol[] = "TEST:AWAY";

struct Host final : source::PineStrategyHost {
    int reads = 0;
    Stamp next = 0, previous = 0, end = 0, next_end = 0;
    Stamp first_prior = 0, last_open = 0;
    std::size_t days = 0;
    struct Cell { Stamp open, close; };
    Cell back_one{}, back_three{}, ahead_three{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, symbol, "45", input_tf_, false, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (!complete) return;
        ++reads;
        const auto offset = [&](int bars, int slots, bool close) {
            return pine_time_offset(bar.timestamp, bars, "", "", "", slots, close);
        };
        next = offset(-1, 0, false);
        previous = offset(-1, 1, false);
        end = offset(0, 0, true);
        next_end = offset(-1, 0, true);
        days = symbol_calendar().size();
        last_open = bar.timestamp;
        back_one = {offset(1, 0, false), offset(1, 0, true)};
        if (reads == 1) first_prior = back_one.open;
        back_three = {offset(3, 0, false), offset(3, 0, true)};
        ahead_three = {offset(-3, 0, false), offset(-3, 0, true)};
    }
    void on_source_bar(const Bar&) override {}
};

bool undated_offsets() {
    Host host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    constexpr Stamp day = 86'400'000;
    std::vector<Bar> chart;
    for (Stamp t = at(8, 45); t <= at(10, 0) + day; t += 15 * 60'000)
        chart.push_back({1, 1, 1, 1, 1, t});
    // Monday precedes the chart's Tuesday UTC origin. Only Tuesday's three
    // 45-minute bars and Wednesday's first bar enter the requested history.
    const Bar feed[] = {{2, 2, 2, 2, 1, at(10, 30) - day}, {2, 2, 2, 2, 1, at(9, 0)},
                        {2, 2, 2, 2, 1, at(9, 45)}, {2, 2, 2, 2, 1, at(10, 30)},
                        {2, 2, 2, 2, 1, at(9, 0) + day}};
    const Stamp ends[] = {at(11, 15) - day, at(9, 45), at(10, 30), at(11, 15), at(9, 45) + day};
    if (!host.set_syminfo_string("tickerid", "TEST:HOME")
        || !host.set_symbol_calendar({{at(0, 0), at(0, 0) + day},
                                      {at(0, 0) + day, at(0, 0) + 2 * day}})
        || !host.set_symbol_facts(symbol, "timezone", "UTC")
        || !host.set_symbol_facts(symbol, "trading_hours", "0900-1115")
        || !host.set_symbol_feed(symbol, "45", feed, ends, 5)) {
        std::cerr << "NOT COMPARED: expected chart calendar and undated feed, got " << host.last_error() << '\n';
        return false;
    }
    host.run(chart.data(), static_cast<int>(chart.size()), "15", "15");
    if (host.last_run_status() || !host.last_error().empty() || host.reads != 4
        || host.last_open != at(9, 0) + day) {
        std::cerr << "NOT COMPARED: expected 0/no error/4 requests/last open " << at(9, 0) + day
                  << ", got " << host.last_run_status() << '/' << host.last_error() << '/'
                  << host.reads << '/' << host.last_open << '\n';
        return false;
    }
    const auto check = [](int bars, Host::Cell got, Stamp open, Stamp close) {
        if (got.open == open && got.close == close) return true;
        std::cerr << "FAIL: bars_back=" << bars << " expected " << open << '/' << close
                  << ", got " << got.open << '/' << got.close << '\n';
        return false;
    };
    // From Wednesday 09:00, walk back to Tuesday 10:30, 09:45, 09:00.
    // Each close is 45 minutes later. Tuesday's first bar has no predecessor.
    bool ok = check(1, host.back_one, at(10, 30), at(11, 15));
    ok &= check(3, host.back_three, at(9, 0), at(9, 45));
    if (host.days != 0) {
        std::cerr << "FAIL: expected no listed request days, got " << host.days << '\n';
        ok = false;
    }
    if (!is_na(host.first_prior)) {
        std::cerr << "FAIL: expected na before first request, got " << host.first_prior << '\n';
        ok = false;
    }
    // Forward: Wednesday 09:45, 10:30, then the 11:15 close skips to Thursday 09:00.
    ok &= check(-1, {host.next, host.next_end}, at(9, 45) + day, at(10, 30) + day);
    ok &= check(-3, host.ahead_three, at(9, 0) + 2 * day, at(9, 45) + 2 * day);
    return ok;
}
}  // namespace

int main() {
    Host host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    const pineforge::Bar chart[] = {{1, 1, 1, 1, 1, at(11, 0)}, {1, 1, 1, 1, 1, at(13, 0)}};
    const pineforge::Bar request{2, 2, 2, 2, 1, at(11, 0)};
    const Stamp end = at(13, 15);
    const auto dates = std::to_string(at(9, 30)) + "," + std::to_string(at(13, 45));
    if (!host.set_syminfo_string("tickerid", "TEST:HOME")
        || !host.set_symbol_facts(symbol, "timezone", "UTC")
        || !host.set_symbol_facts(symbol, "session", "0930-1130S1300-1500")
        || !host.set_symbol_facts(symbol, "session_calendar", dates)
        || !host.set_symbol_feed(symbol, "45", &request, &end, 1)) {
        std::cerr << "NOT COMPARED: expected accepted symbol, calendar and feed, got " << host.last_error() << '\n';
        return 1;
    }
    host.run(chart, 2, "15", "15");
    if (host.last_run_status() || !host.last_error().empty() || host.reads != 1) {
        std::cerr << "NOT COMPARED: expected status 0, one request and no error, got "
                  << host.last_run_status() << ", " << host.reads << ", " << host.last_error() << '\n';
        return 1;
    }
    // The unfinished bar uses 15 minutes after the break. The listed day cuts the next bar short.
    if (host.next != end || host.previous != request.timestamp || host.end != end || host.next_end != at(13, 45)) {
        std::cerr << "FAIL: expected next/previous/end/next end " << end << '/' << request.timestamp
                  << '/' << end << '/' << at(13, 45) << ", got " << host.next << '/' << host.previous
                  << '/' << host.end << '/' << host.next_end << '\n';
        return 1;
    }
    return undated_offsets() ? 0 : 1;
}
