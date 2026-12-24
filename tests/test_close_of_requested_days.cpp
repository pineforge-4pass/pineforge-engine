#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

// Inside a request of "2D" time_close is the end of that requested bar, and time_tradingday is its last
// trading day, also at the end of a year of 365 days, whose last day is a bar of its own. So it is on
// daily rows stamped at 00:00 UTC of a market in New York that trades round the clock. There this is
// 19:00 of a day that still trades, and that day decides which rows share a bar. Each row holds the
// prices of the date that its stamp names all the same, so the bar ends with the date of its last row.
// The same goes for a request that is written in the script and for one that it makes while it runs,
// over history and live. The dates and the prices are made up: the price of a row is its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day = 1440 * minute;
constexpr Stamp behind_utc = 300 * minute;  // New York in winter
constexpr Stamp first = native_calendar::native_civil_days(2030, 12, 21);
constexpr std::size_t count = 21, known = 5;  // the rows, and those that a live run begins with

struct Read {
    std::size_t last;     // the number of the last row in the requested bar
    Stamp closes, date;  // time_close and time_tradingday
};

struct Chart final : source::PineStrategyHost {
    std::vector<Read> written, made;  // the complete bars of the two requests

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "2D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override { take(written, bar, complete); }
    void on_source_bar(const Bar& bar) override {
        if (!cursor_) cursor_.emplace(make_runtime_security_cursor("2D", false, false, false, false));
        cursor_->feed({bar, index_, index_ + 1}, [&](const Bar& requested, bool complete) {
            source::PineRuntimeSecurityScope scope(*this, *cursor_);
            take(made, requested, complete);
        }, [] {});
        ++index_;
    }

private:
    std::optional<source::PineRuntimeSecurityCursor> cursor_;
    std::uint64_t index_ = 0;

    void take(std::vector<Read>& reads, const Bar& bar, bool complete) {
        if (complete)
            reads.push_back({static_cast<std::size_t>(bar.close), time_close(),
                             pine_time_tradingday_calendar(bar.timestamp)});
    }
};

bool check(bool live) {
    std::vector<Bar> rows;
    for (std::size_t i = 0; i < count; ++i) {
        const double price = static_cast<double>(i);
        rows.push_back({price, price, price, price, 1, (first + static_cast<Stamp>(i)) * day});
    }
    Chart chart;
    chart.set_syminfo_timezone("America/New_York");
    chart.set_syminfo_session("24x7");
    chart.set_syminfo_type("crypto");
    bool played = true;
    if (live) {
        played = chart.stream_begin(rows.data(), static_cast<int>(known), "1D", "1D");
        for (auto i = known; played && i < count; ++i) played = chart.stream_push_bar(rows[i]);
        played = played && chart.stream_end(false);
    } else {
        chart.run(rows.data(), static_cast<int>(count), "1D", "1D");
    }
    const std::string way = live ? "live" : "over history";
    bool ok = true;
    for (const bool made : {false, true}) {
        const auto& reads = made ? chart.made : chart.written;
        const auto name = way + (made ? ", made while the script runs" : ", written in the script");
        if (!played || chart.last_run_status() || !chart.last_error().empty() || reads.size() < 10) {
            std::cerr << "NOT COMPARED " << name << ": expected at least 10 requested bars without an error, got "
                      << reads.size() << " and '" << chart.last_error() << "'\n";
            return false;
        }
        for (const auto& read : reads) {
            // The row's stamp is its date, and that day ends at midnight in New York.
            const auto date = rows[read.last].timestamp, closes = date + day + behind_utc;
            if (read.closes == closes && read.date == date) continue;
            ok = false;
            std::cerr << "FAIL " << name << ", the bar up to row " << read.last << ": expected the close " << closes
                      << " and the date " << date << ", got " << read.closes << " and " << read.date << '\n';
        }
    }
    return ok;
}
}  // namespace

int main() {
    const bool history = check(false);
    return check(true) && history ? 0 : 1;
}
