#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

// "Date a week or a month by its first day" (docs/pages/mtf.md). That day can be off, and the run knows it. If the
// chart begins with the day behind it, the file's first bar has a date in front of all rows. It holds the first week or
// the first month all the same, and a request shows its prices from the end of that one up to the end of the next.
//
// The file has the prices of another seller, so none of them can come out of the chart's own rows. The dates and the
// prices are made up.

namespace {
using namespace pineforge;
namespace nc = native_calendar;
constexpr std::int64_t minute = 60'000, ahead_of_utc = -300;
constexpr int bars_of_day = 7;  // 09:30 to 15:30

struct Script final : source::PineStrategyHost {
    std::vector<double> shown;
    bool months = false;

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, months ? "1M" : "1W", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) now_ = bar.close;
    }
    void on_source_bar(const Bar&) override { shown.push_back(now_); }

    double now_ = 0;
};

bool check(bool months) {
    const auto off = months ? nc::native_civil_days(2030, 7, 1) : nc::native_civil_days(2030, 1, 7);  // both a Monday
    std::vector<Bar> rows, file;
    std::vector<std::size_t> ends;  // behind the last row of each week or month
    std::int64_t held = -1;
    for (auto date = off + 1; date < off + (months ? 150 : 40); ++date) {
        const int weekday = static_cast<int>((date + 3) % 7);  // Monday is 0
        if (weekday > 4) continue;
        const auto first = months ? date - (nc::native_civil_date(date).day - 1) : date - weekday;
        if (first != held) {
            file.push_back({0, 0, 1e9, 0, 0, first * 1440 * minute});
            ends.push_back(0);
        }
        held = first;
        for (int bar = 0; bar < bars_of_day; ++bar) {
            const double price = 200 + static_cast<double>(rows.size() * 37 % 101) / 10;
            const auto opens = (date * 1440 + 570 + 60 * bar - ahead_of_utc) * minute;
            rows.push_back({price, price + 1, price - 1, price + 0.5, 100, opens});
            auto& its = file.back();
            if (!its.volume) its.open = 3 * price;
            its.high = std::max(its.high, 3 * (price + 1));
            its.low = std::min(its.low, 3 * (price - 1));
            its.close = 3 * (price + 0.5);
            its.volume += 100;
        }
        ends.back() = rows.size();
    }
    Script script;
    script.months = months;
    script.set_syminfo_type("stock");
    script.set_syminfo_timezone("Etc/GMT+5");
    script.set_syminfo_session("0930-1600");
    script.add_session_holiday(months ? 20300701 : 20300107);
    const char* const name = months ? "[a month by its 1st, which is off] " : "[a week by its Monday, which is off] ";
    if (!script.set_native_security_feed(months ? "1M" : "1W", file.data(), static_cast<int>(file.size()))) {
        std::cerr << "NOT COMPARED " << name << script.last_error() << '\n';
        return false;
    }
    script.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
    if (!script.last_error().empty() || script.shown.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << script.last_error() << '\n';
        return false;
    }
    const auto first = script.shown.begin() + static_cast<std::ptrdiff_t>(ends[0]) - 1;
    const auto bars = static_cast<std::ptrdiff_t>(ends[1] - ends[0]);  // up to the end of the next one
    const auto right = std::count(first, first + bars, file[0].close);
    if (right == bars) return true;
    std::cerr << "FAIL " << name << right << " of " << bars << " chart bars show the file's first bar once it is over; "
              << "the first of them shows " << *first << " and not " << file[0].close << '\n';
    return false;
}
}  // namespace

int main() {
    const bool weeks = check(false);
    return check(true) && weeks ? 0 : 1;
}
