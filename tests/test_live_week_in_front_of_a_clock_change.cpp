#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// The exchange's own weeks, stamped at midnight UTC, on a chart of weeks, and the run gets the list of all trading
// days. A request in the chart's own timeframe has the chart's bars. So behind each week it shows this very week: in a
// finished run, among the weeks with which a live run begins, and behind each one that comes live. The script can
// write that timeframe out or leave it empty, and it can ask while it runs.
//
// These hours are open from 4:00 to 20:00 in New York. Midnight UTC is 19:00 there on a Sunday of the winter, and
// 20:00 once the clocks have changed. So in the week in front of the change the stamp of the next one lies later by
// the clock than its own, and by these hours still in the same week. The prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000, whole_day = 24 * hour;
constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
constexpr Stamp first_week = on(2023, 1, 2), clocks_change = on(2023, 3, 12);  // a Monday and a Sunday
constexpr int weeks = 22, warmup = 15;  // the live run begins behind the week of 10 April
constexpr double price_of(int week) { return 100.0 + 3 * week; }

std::vector<Bar> rows() {
    std::vector<Bar> all;
    for (int week = 0; week < weeks; ++week) {
        const double price = price_of(week);
        all.push_back({price, price + 1, price - 1, price, 10, (first_week + 7 * week) * whole_day});
    }
    return all;
}

SessionDates trading_days() {
    SessionDates days;
    for (Stamp date = first_week; date < first_week + 7 * weeks; ++date) {
        if ((date - first_week) % 7 > 4) continue;
        const int behind_utc = date < clocks_change ? 5 : 4;
        days.emplace_back(date * whole_day + (4 + behind_utc) * hour, date * whole_day + (20 + behind_utc) * hour);
    }
    return days;
}

const std::vector<std::string> asked{"1W", ""};

struct Script final : source::PineStrategyHost {
    // Behind each chart bar its close, then that of the last whole bar of each request, first those written out.
    std::vector<std::vector<double>> reads;

    Script() : shown_(2 * asked.size()) {
        set_syminfo_timezone("America/New_York");
        set_syminfo_session("0400-2000");
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asked.size(); ++i)
            register_security_eval(static_cast<int>(i), asked[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool whole) override {
        if (whole) shown_[static_cast<std::size_t>(id)] = bar.close;
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar& bar) override {
        ask_during_the_run();
        std::vector<double> read{bar.close};
        read.insert(read.end(), shown_.begin(), shown_.end());
        reads.push_back(std::move(read));
    }

private:
    void ask_during_the_run() {
        if (made_.empty())
            for (const auto& timeframe : asked)
                made_.push_back(make_runtime_security_cursor(timeframe, false, false, false));
        const std::uint64_t given = runtime_security_frontier();
        for (std::size_t i = 0; i < made_.size(); ++i) {
            const auto take = [&](const Bar& bar, bool whole) {
                if (whole) shown_[asked.size() + i] = bar.close;
            };
            const auto begin = [] {};
            for (std::uint64_t row = next_row_; row < given; ++row)
                made_[i].feed({runtime_contexts().row(row).value(), row, row + 1}, take, begin);
            made_[i].feed({{}, given, given, false}, take, begin);
        }
        next_row_ = given;
    }

    std::vector<double> shown_;
    std::vector<source::PineRuntimeSecurityCursor> made_;
    std::uint64_t next_row_ = 0;
};

bool check(bool listed, bool live) {
    const std::string name = std::string(live ? "[live" : "[finished") + (listed ? ", with the list]" : "]");
    const auto bars = rows();
    Script script;
    bool taken = !listed || script.set_symbol_calendar(trading_days());
    if (taken && live) {
        taken = script.stream_begin(bars.data(), warmup, "1W", "1W");
        for (std::size_t i = warmup; taken && i < bars.size(); ++i) taken = script.stream_push_bar(bars[i]);
        taken = taken && script.stream_end(false);
    } else if (taken) {
        script.run(bars.data(), static_cast<int>(bars.size()), "1W", "1W");
    }
    if (!taken || !script.last_error().empty() || script.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": " << script.reads.size() << " of " << bars.size() << " weeks, '"
                  << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t week = 0; week < bars.size(); ++week) {
        const auto& read = script.reads[week];
        for (std::size_t i = 0; i < read.size(); ++i) {
            if (read[i] == price_of(static_cast<int>(week))) continue;
            ok = false;
            const auto request = i == 0 ? std::string("the chart")
                : '"' + asked[(i - 1) % asked.size()] + (i > asked.size() ? "\", asked during the run," : "\"");
            std::cerr << "FAIL " << name << " behind week " << week << ": " << request << " shows a close of "
                      << read[i] << ", expected " << price_of(static_cast<int>(week)) << '\n';
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool listed : {false, true})
        for (const bool live : {false, true}) ok &= check(listed, live);
    return ok ? 0 : 1;
}
