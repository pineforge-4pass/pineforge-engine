#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// A run lists a date as off, and one row trades there at 12:30 all the same. The chart bar of four
// hours that holds it opens at 9:00, as on every other date. With lookahead a finer request reads
// "the one at the chart bar's opening", and where no requested bar holds that opening it "keeps the
// last one before it" (docs/pages/mtf.md). That is the last one of the day before here. It is the same
// where the hours have a break and open again at 12:30: no list opens the day there. This holds over
// history and live, written in the script or made while it runs. The dates, the hours and the prices
// are made up.

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000;
constexpr int before = 4, off = 5, behind = 6;  // January 2034, Wednesday to Friday

constexpr const char* timeframes[]{"15", "60"};
constexpr std::size_t requests = std::size(timeframes);
using Values = std::array<double, 2 * requests>;  // the written requests, then the made ones

struct Reader final : source::PineStrategyHost {
    std::vector<Values> bars;

    Reader() { runtime_contexts().enable_history(); }

private:
    Values now_{};
    std::vector<source::PineRuntimeSecurityCursor> made_;
    std::uint64_t fed_ = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests; ++i)
            register_security_eval(static_cast<int>(i), timeframes[i], input_tf_, true, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override { now_[static_cast<std::size_t>(id)] = bar.close; }
    void on_source_bar(const Bar&) override {
        if (made_.empty())
            for (const char* timeframe : timeframes)
                made_.push_back(make_runtime_security_cursor(timeframe, true, false, false));
        // As in a compiled script, its own requests take the rows up to the chart bar's end.
        for (const auto end = runtime_security_frontier(); fed_ < end; ++fed_)
            for (std::size_t i = 0; i < requests; ++i)
                made_[i].feed({runtime_contexts().row(fed_).value(), fed_, fed_ + 1},
                              [&](const Bar& bar, bool) { now_[requests + i] = bar.close; }, [] {});
        bars.push_back(now_);
    }
};

// The price names the row: 51230 is that of the 5th at 12:30.
constexpr double price(int date, int time) { return date * 10000 + time / 60 * 100 + time % 60; }

struct Hours {
    const char* text;
    bool noon_break;  // from 11:30 to 12:30
};

bool check(const Hours& hours, bool live) {
    std::vector<Bar> rows;
    for (const int date : {before, off, behind})
        for (int time = 9 * 60; time < 15 * 60; time += 15) {
            if (date == off ? time != 750 : hours.noon_break && time >= 690 && time < 750) continue;
            const double paid = price(date, time);
            rows.push_back({paid, paid, paid, paid, 1,
                            (native_calendar::native_civil_days(2034, 1, date) * 1440 + time) * minute});
        }
    // The first quarter and the first hour of each chart bar, with the close of their last row.
    const struct {
        const char* name;
        std::array<double, requests> shows;
    } expected[]{
        {"the 4th at 9:00", {price(before, 540), price(before, 585)}},
        {"the 4th at 13:00", {price(before, 780), price(before, 825)}},
        {"the 5th at 9:00", {price(before, 885), price(before, 885)}},
        {"the 6th at 9:00", {price(behind, 540), price(behind, 585)}},
        {"the 6th at 13:00", {price(behind, 780), price(behind, 825)}},
    };

    Reader reader;
    reader.set_syminfo_timezone("UTC");
    reader.set_syminfo_session(hours.text);
    bool ok = reader.add_session_holiday(20340100 + off);
    if (ok && live) {
        // The run begins behind the 4th.
        std::size_t known = 0;
        while (rows[known].close < off * 10000) ++known;
        ok = reader.stream_begin(rows.data(), static_cast<int>(known), "15", "240");
        for (auto row = known; ok && row < rows.size(); ++row) ok = reader.stream_push_bar(rows[row]);
        ok = ok && reader.stream_end(false);
    } else if (ok) {
        reader.run(rows.data(), static_cast<int>(rows.size()), "15", "240");
    }
    const auto way = std::string(hours.text) + (live ? ", live" : ", over history");
    if (!ok || reader.last_run_status() != 0 || !reader.last_error().empty()
        || reader.bars.size() != std::size(expected)) {
        std::cerr << "NOT COMPARED " << way << ": expected " << std::size(expected)
                  << " chart bars without an error, got " << reader.bars.size() << ", '" << reader.last_error() << "'\n";
        return false;
    }
    for (std::size_t bar = 0; bar < std::size(expected); ++bar)
        for (std::size_t i = 0; i < 2 * requests; ++i) {
            const double want = expected[bar].shows[i % requests], got = reader.bars[bar][i];
            if (got == want) continue;
            std::cerr << "FAIL " << way << ", \"" << timeframes[i % requests] << '"'
                      << (i < requests ? "" : ", made during the run") << ", on " << expected[bar].name
                      << ": expected the close " << want << ", got " << got << '\n';
            ok = false;
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Hours& hours : {Hours{"0900-1500", false}, Hours{"0900-1130U1230-1500", true}})
        for (const bool live : {false, true}) ok &= check(hours, live);
    return ok ? 0 : 1;
}
