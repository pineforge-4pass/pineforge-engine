#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// A chart can be run from its own monthly bars. A request for two months, a quarter or a year holds each of them,
// wherever its stamp lies: at the opening of the month's first day, or at midnight of its date, by the exchange's clock
// or by UTC. In winter midnight in UTC can lie an hour ahead of the opening and in summer at it, as for a market in New
// York that opens at 20:00 on the evening before, or one in London that opens at 01:00. "With lookahead off, a chart
// bar sees the last period that has ended by the chart bar's end" (docs/pages/mtf.md), so a quarter shows on its third
// month, with the prices of all three. That is so for a request in the script's text and for one that is made while the
// script runs, and also where the first weekday of a month is told as a day off. A night apart from the day trades
// behind the last date that did, so there the month behind that day off opens on the evening that the hours count for
// it. A chart of quarters that the run joins from these bars has all three months in each, also in the one with which
// the data end. The dates and the prices are made up: the months count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

struct Market {
    const char *hours, *zone;
    int behind_utc;   // in minutes, in winter
    int opens;        // in minutes from the midnight of a day's own date
    int last_summer;  // the last month that begins with the summer's clock. April is the first one
    bool night = false;  // whether a day opens on the evening of the last date that traded
};
constexpr Market markets[]{{"2000-0745,0830-1320:23456", "America/New_York", 300, -240, 11},
                           {"0100-2300", "Europe/London", 0, 60, 10},
                           {"0930-1600", "America/New_York", 300, 570, 11},
                           {"1500-0500,0845-1345", "Asia/Taipei", -480, -540, 0, true}};

enum Stamped { AtTheOpening, AtMidnight, AtMidnightUtc };
constexpr const char* stamp_names[]{"stamped at the opening", "stamped at midnight", "stamped at midnight UTC"};

constexpr int months = 24;  // from January 2028 on
// A Tuesday, with which the second month of a quarter begins, and a Thursday, with which the third one of another does.
constexpr Stamp told_off[]{native_calendar::native_civil_days(2028, 2, 1),
                           native_calendar::native_civil_days(2028, 6, 1)};
bool trades(Stamp date, bool off) {
    return (date + 3) % 7 < 5 && !(off && (date == told_off[0] || date == told_off[1]));
}

// The first date of a month that trades: a weekday that isn't told as a day off.
Stamp first_date(int month, bool off) {
    auto date = native_calendar::native_civil_days(2028 + month / 12, month % 12 + 1, 1);
    while (!trades(date, off)) ++date;
    return date;
}
Stamp stamp(const Market& market, Stamped stamped, int month, bool off) {
    auto date = first_date(month, off);
    if (stamped == AtMidnightUtc) return date * 1440 * 60'000;
    if (market.night && stamped == AtTheOpening)
        while (!trades(date - 1, off)) --date;
    const bool summer = month % 12 >= 3 && month % 12 < market.last_summer;
    const int behind = market.behind_utc - (summer ? 60 : 0);
    return (date * 1440 + behind + (stamped == AtMidnight ? 0 : market.opens)) * 60'000;
}

constexpr const char* timeframes[]{"2M", "3M", "12M"};
constexpr int lengths[]{2, 3, 12};
constexpr std::size_t requests = std::size(timeframes);

// The numbers of the first and the last month of what a request shows. Zeros stand for nothing.
using Shown = std::array<double, 2>;
Shown expected(std::size_t request, int bar) {
    const int length = lengths[request], last = (bar + 1) / length * length;
    if (last == 0) return {};
    return {static_cast<double>(last - length + 1), static_cast<double>(last)};
}

struct Host : source::PineStrategyHost {
    Host(const Market& market, bool off) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        if (off)
            for (const int date : {20280201, 20280601}) add_session_holiday(date);
    }
};

// The chart of quarters.
struct Quarters final : Host {
    using Host::Host;
    std::vector<Shown> bars;

private:
    void on_source_bar(const Bar& bar) override { bars.push_back({bar.open, bar.close}); }
};

struct Script final : Host {
    // On each bar: the requests in the script's text, then the same ones made while it runs.
    std::vector<std::array<Shown, 2 * requests>> reads;

    Script(const Market& market, bool off) : Host(market, off) { runtime_contexts().enable_history(); }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests; ++i)
            register_security_eval(static_cast<int>(i), timeframes[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        show(static_cast<std::size_t>(id), bar, complete);
    }
    void on_source_bar(const Bar&) override {
        if (made_.empty()) {
            made_.reserve(requests);
            for (const char* timeframe : timeframes)
                made_.push_back(make_runtime_security_cursor(timeframe, false, false, false));
        }
        // As in a compiled script, they take the rows that the run keeps for them, up to the chart bar's end.
        for (const auto end = runtime_security_frontier(); fed_ < end; ++fed_) {
            const auto row = runtime_contexts().row(fed_).value();
            for (std::size_t i = 0; i < requests; ++i)
                made_[i].feed({row, fed_, fed_ + 1},
                              [&](const Bar& bar, bool complete) { show(requests + i, bar, complete); }, [] {});
        }
        reads.push_back(now_);
    }
    void show(std::size_t at, const Bar& bar, bool complete) {
        if (complete) now_[at] = {bar.open, bar.close};
    }

    std::uint64_t fed_ = 0;
    std::vector<source::PineRuntimeSecurityCursor> made_;
    std::array<Shown, 2 * requests> now_{};
};

bool check(const Market& market, Stamped stamped, bool off) {
    std::vector<Bar> rows;
    for (int month = 0; month < months; ++month) {
        const double price = month + 1;
        rows.push_back({price, price, price, price, 1, stamp(market, stamped, month, off)});
    }
    const auto name = std::string(market.hours) + ", " + stamp_names[stamped] + (off ? ", a day off told" : "");
    Script script(market, off);
    script.run(rows.data(), months, "1M", "1M");
    if (script.reads.size() != rows.size() || !script.last_error().empty()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << months << " chart bars, got " << script.reads.size()
                  << ", '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < 2 * requests; ++i)
        for (int bar = 0; bar < months; ++bar) {
            const auto want = expected(i % requests, bar), got = script.reads[static_cast<std::size_t>(bar)][i];
            if (got == want) continue;
            std::cerr << "FAIL " << name << ", \"" << timeframes[i % requests] << '"'
                      << (i < requests ? "" : " made while the script runs") << ", month " << bar + 1
                      << ": expected the months " << want[0] << " to " << want[1] << ", got " << got[0] << " to "
                      << got[1] << '\n';
            ok = false;
            break;
        }
    Quarters quarters(market, off);
    quarters.run(rows.data(), 6, "1M", "3M");
    if (quarters.bars != std::vector<Shown>{Shown{1, 3}, Shown{4, 6}} || !quarters.last_error().empty()) {
        std::cerr << "FAIL " << name << ", a chart of quarters: expected the months 1 to 3 and 4 to 6, got";
        for (const auto& bar : quarters.bars) std::cerr << " and " << bar[0] << " to " << bar[1];
        std::cerr << ", '" << quarters.last_error() << "'\n";
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Stamped stamped : {AtTheOpening, AtMidnight, AtMidnightUtc})
            for (const bool off : {false, true}) ok &= check(market, stamped, off);
    return ok ? 0 : 1;
}
