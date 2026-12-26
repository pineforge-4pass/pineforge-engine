#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// The night of a trading day can be written behind its day part and cut at midnight, as in
// 0900-1400,1600-0000,0000-0600. Such a day begins with the evening before its date, and so does the exchange's own
// month on file, which carries the date of its first day. If that is a Monday, its evening lies on the Sunday. None of
// this ends the month: as long as the last one on file isn't over, a chart of hours shows the month before.
//
// The hours, the dates and the prices are made up. Each row trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr const char* hours = "0900-1400,1600-0000,0000-0600";
constexpr const char* zone = "Etc/GMT-8";  // always eight hours ahead of UTC
constexpr Stamp minute = 60'000;
constexpr Stamp august = native_calendar::native_civil_days(2035, 8, 6);  // day 0, a Monday
constexpr int first_of_october = 56, last_day = 74;                       // a Monday and a Friday

struct Row {
    Bar bar;
    int day;  // for which it counts
};

std::vector<Row> rows() {
    std::vector<Row> all;
    for (int day = 0; day <= last_day; ++day) {
        if (day % 7 > 4) continue;
        // The evening before, the hours behind midnight, and the day part.
        const int parts[][2]{{-480, 0}, {0, 360}, {540, 840}};
        for (const auto& [from, until] : parts)
            for (int time = from; time < until; time += 60) {
                const auto price = static_cast<double>(all.size() + 1);
                all.push_back({{price, price, price, price, 1, ((august + day) * 1440 + time - 480) * minute}, day});
            }
    }
    return all;
}

// The exchange's months, each stamped at midnight UTC of its first trading date.
std::vector<Bar> months_on_file(const std::vector<Row>& of) {
    std::vector<Bar> months;
    int before = -1;
    for (const Row& row : of) {
        const int month = native_calendar::native_civil_date(august + row.day).month;
        if (month != before) {
            months.push_back(row.bar);
            months.back().timestamp = (august + row.day) * 1440 * minute;
            months.back().volume = 0;
        }
        before = month;
        months.back().close = months.back().high = row.bar.close;
        months.back().volume += 1;
    }
    return months;
}

struct Script final : source::PineStrategyHost {
    std::vector<double> shown;  // by the request for months on each chart bar

    Script() {
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
        set_syminfo_type("futures");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "1M", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) known_ = bar.close;
    }
    void on_source_bar(const Bar&) override { shown.push_back(known_); }

private:
    double known_ = 0;
};
}  // namespace

int main() {
    const auto all = rows();
    const auto file = months_on_file(all);
    std::vector<Bar> bars;
    for (const Row& row : all) bars.push_back(row.bar);
    Script script;
    const bool taken = script.set_native_security_feed("1M", file.data(), static_cast<int>(file.size()));
    script.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    if (!taken || !script.last_error().empty() || script.shown.size() != all.size()) {
        std::cerr << "FAIL: " << script.shown.size() << " chart bars of " << all.size() << ", '" << script.last_error()
                  << "'\n";
        return 1;
    }
    double september = 0;  // its close
    int wrong = 0;
    // What is over with the last row depends on the ones that aren't there.
    for (std::size_t i = 0; i + 1 < all.size(); ++i) {
        if (all[i].day < first_of_october) {
            september = all[i].bar.close;
            continue;
        }
        if (script.shown[i] == september) continue;
        if (!wrong++)
            std::cerr << "FAIL: on row " << i + 1 << ", which counts for day " << all[i].day
                      << ", the request shows the close " << script.shown[i] << ", expected " << september << '\n';
    }
    if (wrong) std::cerr << "FAIL: wrong on " << wrong << " rows of October\n";
    return wrong ? 1 : 0;
}
