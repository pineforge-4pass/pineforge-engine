#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A date can trade behind its hours alone, as India's exchanges do for an hour in the evening of Diwali. "Such an
// evening is that date's own trading: a requested day, week or month takes it, and is over with the last of its
// bars" (docs/pages/mtf.md). So a request that the script makes while it runs needs the rows of that evening
// together with the chart bar that ends with them. Beside the exchange's own bars of days, which can lack that date
// or stamp it when the evening opens, it had those of a Saturday or a Sunday one chart bar later.
//
// Here the evening is that of each day of the week, listed as a day off or not, with the exchange's bars and without.
// On every chart bar the last row that the request has is the last one of the bar. So it is where a live run goes on
// behind the evening; the exchange's own bars are for history alone.
//
// The k-th row trades at k, so the close of a chart bar is the number of its last row. The dates and the hours are
// made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int length = 30;  // of a row, in minutes
constexpr int opening = 540, closing = 900, evening_from = 1080, night = 1200;  // in minutes of the date
constexpr int first_evening = 9, all_dates = 24;  // date 0 is Monday, 10 March 2031
constexpr const char* weekdays[]{"Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"};

constexpr Stamp day_of(int date) { return native_calendar::native_civil_days(2031, 3, 10) + date; }
constexpr Stamp instant(int date, int at) { return (day_of(date) * 1440 + at) * minute; }

// The bars of days that the exchange gives itself.
struct File {
    const char* name;
    bool given, holds;  // whether there are any, and whether that date is among them,
    int stamp;          // with this stamp, in minutes of the date
};
const std::vector<File> files{{"no bars of the exchange", false, false, 0},
                              {"the exchange's bars without that date", true, false, 0},
                              {"the exchange's bars, stamped at the opening", true, true, opening},
                              {"the exchange's bars, stamped at midnight", true, true, 0},
                              {"the exchange's bars, stamped when the evening opens", true, true, evening_from}};

struct Rows {
    std::vector<Bar> input;
    std::vector<int> dates;   // of each
    double evening_ends = 0;  // the number of the last one of the evening
};
Rows rows_of(int evening) {
    Rows rows;
    for (int date = 0; date < all_dates; ++date) {
        const bool alone = date == evening;
        if (date % 7 > 4 && !alone) continue;
        for (int at = alone ? evening_from : opening; at < (alone ? night : closing); at += length) {
            const auto price = static_cast<double>(rows.input.size() + 1);
            rows.input.push_back({price, price, price, price, 1, instant(date, at)});
            rows.dates.push_back(date);
            if (alone) rows.evening_ends = price;
        }
    }
    return rows;
}

// The exchange's bars of these rows.
std::vector<Bar> own_bars(const Rows& rows, int evening, const File& file) {
    std::vector<Bar> bars;
    int before = -1;
    for (std::size_t i = 0; i < rows.input.size(); ++i) {
        const int date = rows.dates[i];
        if (date == evening && !file.holds) continue;
        if (date != before) {
            bars.push_back(rows.input[i]);
            bars.back().timestamp = instant(date, date == evening ? file.stamp : opening);
        } else {
            bars.back().high = bars.back().close = rows.input[i].close;
            bars.back().volume += 1;
        }
        before = date;
    }
    return bars;
}

// The part of a request that keeps the number of the last row that it was given.
struct Reader final : RuntimeContextEvaluator {
    double newest = 0;

    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        if (event.has_row) newest = event.bar.close;
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<std::pair<double, double>> reads;  // of each chart bar its last row, and that of the request

    Script() {
        runtime_contexts().enable_history();
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1500:23456");
    }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, "D", service.active_context()},
                                                  [] { return std::make_unique<Reader>(); });
        service.advance(handle, runtime_security_frontier());
        reads.emplace_back(bar.close, dynamic_cast<Reader&>(service.published(handle)).newest);
    }
};

// `live`: the rows behind the evening come one by one, else the run gets all of them at once.
bool check(int evening, bool listed, const File& file, const std::string& chart, bool live) {
    const auto rows = rows_of(evening);
    const auto& input = rows.input;
    Script script;
    const auto date = native_calendar::native_civil_date(day_of(evening));
    bool ok = !listed || script.add_session_holiday(date.year * 10000 + date.month * 100 + date.day);
    if (file.given) {
        const auto days = own_bars(rows, evening, file);
        ok = script.set_native_security_feed("D", days.data(), static_cast<int>(days.size())) && ok;
    }
    if (live) {
        const auto known = static_cast<std::size_t>(rows.evening_ends);
        ok = ok && script.stream_begin(input.data(), static_cast<int>(known), std::to_string(length), chart);
        for (auto i = known; ok && i < input.size(); ++i) ok = script.stream_push_bar(input[i]);
        ok = ok && script.stream_end(false);
    } else {
        script.run(input.data(), static_cast<int>(input.size()), std::to_string(length), chart);
        ok = ok && !script.last_run_status();
    }
    const std::string name = std::string("the evening of a ") + weekdays[evening % 7]
        + (listed ? ", listed as a day off, " : ", ") + file.name + ", chart " + chart
        + (live ? ", live behind it" : "");
    // A chart of days has a bar that ends with the evening.
    const bool its_bar = std::any_of(script.reads.begin(), script.reads.end(),
        [&](const auto& read) { return read.first == rows.evening_ends; });
    if (!ok || !script.last_error().empty() || script.reads.empty() || (chart == "D" && !its_bar)) {
        std::cerr << "NOT COMPARED [" << name << "]: expected a run with a bar of the evening, got "
                  << script.reads.size() << " chart bars" << (its_bar ? "" : " without one") << ", error '"
                  << script.last_error() << "'\n";
        return false;
    }
    for (const auto& [last, newest] : script.reads) {
        if (last == newest) continue;
        const auto its = rows.dates[static_cast<std::size_t>(last) - 1];
        std::cerr << "FAIL [" << name << "] on the chart bar that ends with row " << last << ", of a "
                  << weekdays[its % 7] << ": expected the request to have the rows up to that one, got up to "
                  << newest << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (int evening = first_evening; evening < first_evening + 7; ++evening)
        for (const bool listed : {false, true})
            for (const char* chart : {"60", "240", "D", "2D", "W", "M"}) {
                for (const File& file : files) ok &= check(evening, listed, file, chart, false);
                ok &= check(evening, listed, files.front(), chart, true);
            }
    return ok ? 0 : 1;
}
