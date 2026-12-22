// Periods of several days count the trading dates from each 1 January, and the
// year's last one ends with the year, even after a single day. Without lookahead
// a request gives a period's close on its last day; timeframe.change() is true on
// its first. Every year of a run goes by that count, whether all bars are there
// at once or come one by one. All prices are made up.
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr int kinds = 3;
constexpr int lengths[kinds] = {2, 3, 5};

Stamp midnight(int year, int month, int date) {
    return native_calendar::native_civil_days(year, month, date) * kMsPerDay;
}
std::string written(Stamp at) {
    const auto date = native_calendar::native_civil_date(at / kMsPerDay);
    return std::to_string(date.year) + '-' + std::to_string(date.month) + '-' + std::to_string(date.day);
}

struct Reading {
    Stamp at = 0;
    double closed[kinds] = {};  // The last closed period of each length, 0 before the first.
    bool opens[kinds] = {};     // Whether a period of each length opens with this bar.
};

// The rule, on a market that trades on every date. No bar before the chart's
// first one tells that a period opens there.
std::vector<Reading> count(const std::vector<Bar>& bars) {
    std::vector<Reading> rows;
    Reading row;
    for (const Bar& bar : bars) {
        row.at = bar.timestamp;
        const auto date = row.at / kMsPerDay;
        const auto year = native_calendar::native_civil_date(date).year;
        const auto before = date - native_calendar::native_civil_days(year, 1, 1);
        const bool year_ends = date + 1 == native_calendar::native_civil_days(year + 1, 1, 1);
        for (int k = 0; k < kinds; ++k) {
            row.opens[k] = !rows.empty() && before % lengths[k] == 0;
            if ((before + 1) % lengths[k] == 0 || year_ends) row.closed[k] = bar.close;
        }
        rows.push_back(row);
    }
    return rows;
}

// Either requests the periods or asks for their changes, never both.
struct Script final : source::PineStrategyHost {
    bool requests = false;
    Reading now;
    std::vector<Reading> rows;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int k = 0; requests && k < kinds; ++k)
            register_security_eval(k, std::to_string(lengths[k]) + "D", input_tf_, false);
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        if (complete) now.closed[site] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        now.at = bar.timestamp;
        for (int k = 0; !requests && k < kinds; ++k)
            now.opens[k] = tf_change(prev_bar_timestamp_, bar.timestamp, std::to_string(lengths[k]) + "D",
                                     syminfo_.timezone, syminfo_.session);
        rows.push_back(now);
    }
};

// `held` bars are there when the run begins, the others come one by one.
bool run(Script& script, const std::vector<Bar>& bars, std::size_t held) {
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session("24x7");
    script.set_syminfo_type("crypto");
    bool ok = script.set_syminfo_string("tickerid", "TEST:YEARS");
    if (ok && held == bars.size()) {
        script.run(bars.data(), static_cast<int>(held), "1D", "1D");
    } else if (ok) {
        ok = script.stream_begin(bars.data(), static_cast<int>(held), "1D", "1D");
        for (std::size_t i = held; ok && i < bars.size(); ++i) ok = script.stream_push_bar(bars[i]);
        ok = ok && script.stream_end(false);
    }
    ok = ok && !script.last_run_status() && script.last_error().empty() && script.rows.size() == bars.size();
    for (std::size_t i = 0; ok && i < bars.size(); ++i) ok = script.rows[i].at == bars[i].timestamp;
    if (ok) return true;
    std::cerr << "NOT COMPARED, " << (script.requests ? "requests" : "changes") << " with " << held
              << " bars at the start: expected the " << bars.size() << " bars, status 0 and no error; got "
              << script.rows.size() << ", " << script.last_run_status() << " and '" << script.last_error() << "'\n";
    return false;
}

// Reports the first wrong bar of each length.
bool compare(const char* name, bool closes, const std::vector<Reading>& rows, const std::vector<Reading>& wanted) {
    bool ok = true;
    for (int k = 0; k < kinds; ++k) {
        for (std::size_t i = 0; i < wanted.size(); ++i) {
            const double want = closes ? wanted[i].closed[k] : wanted[i].opens[k];
            const double got = closes ? rows[i].closed[k] : rows[i].opens[k];
            if (got == want) continue;
            std::cerr << name << ", " << lengths[k] << "D FAIL on " << written(wanted[i].at) << ": expected "
                      << want << ", got " << got << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    // 27 November is the 331st date of 2031 and opens a period of each length. A
    // single day is left at the end of 2031 and 2033 in the count of two, and at
    // the end of 2032, a leap year, in the count of five.
    const Stamp first = midnight(2031, 11, 27), live = midnight(2031, 12, 10), last = midnight(2034, 1, 12);
    std::vector<Bar> bars;
    for (Stamp at = first; at <= last; at += kMsPerDay) {
        const double price = 100 + static_cast<double>(bars.size());
        bars.push_back({price, price, price, price, 1, at});
    }
    const auto held = static_cast<std::size_t>((live - first) / kMsPerDay);
    Script requests, live_requests, changes, live_changes;
    requests.requests = live_requests.requests = true;
    bool ready = run(requests, bars, bars.size());
    ready &= run(live_requests, bars, held);
    ready &= run(changes, bars, bars.size());
    ready &= run(live_changes, bars, held);
    if (!ready) return 1;

    const auto wanted = count(bars);
    bool ok = compare("request, all bars at once", true, requests.rows, wanted);
    ok &= compare("request, live", true, live_requests.rows, wanted);
    ok &= compare("change, all bars at once", false, changes.rows, wanted);
    ok &= compare("change, live", false, live_changes.rows, wanted);
    ok &= compare("request, live against all bars at once", true, live_requests.rows, requests.rows);
    ok &= compare("change, live against all bars at once", false, live_changes.rows, changes.rows);
    return ok ? 0 : 1;
}
