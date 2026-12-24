#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// Hours without a break between two days open a day at the very time at which the one in front of it ends. So a month
// of the exchange's own (strategy_set_native_security_feed) that is stamped at its opening can have the stamp of the
// last day of the month before, where the run's days are stamped at their closes. It belongs to its first date all
// the same, "whatever stamp it carries" (docs/pages/mtf.md). With lookahead each day shows the month that holds it:
// the last day of March shows March, and nothing of April. Three of the five months here begin with a Monday, which
// opens at the time of a Sunday's close, though nothing trades on a Sunday. The dates and the prices are made up: the
// days count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr Stamp first = on(2, 3), last = on(6, 27);  // a Monday and a Friday
constexpr Stamp at_five(Stamp date) { return (date * 1440 + 1020) * 60'000; }  // in the afternoon, in UTC

struct Script final : source::PineStrategyHost {
    std::vector<double> shown;  // by chart bar, the close of the requested month

    Script() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("1700-1700");
        set_syminfo_type("futures");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "M", input_tf_, true, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { month_ = bar.close; }
    void on_source_bar(const Bar&) override { shown.push_back(month_); }

    double month_ = 0;
};
}  // namespace

int main() {
    std::vector<Bar> days, months;
    std::vector<std::size_t> month_of;  // by day, the place of its month
    int held = 0;
    for (Stamp date = first; date <= last; ++date) {
        if ((date - first) % 7 > 4) continue;
        const double price = static_cast<double>(days.size() + 1);
        days.push_back({price, price, price, price, 1, at_five(date)});
        const int month = native_calendar::native_civil_date(date).month;
        if (std::exchange(held, month) != month) months.push_back({price, price, price, price, 1, at_five(date - 1)});
        months.back().high = months.back().close = price;
        month_of.push_back(months.size() - 1);
    }
    Script script;
    if (script.set_native_security_feed("1M", months.data(), static_cast<int>(months.size())))
        script.run(days.data(), static_cast<int>(days.size()), "1D", "1D");
    if (!script.last_error().empty() || script.shown.size() != days.size()) {
        std::cerr << "NOT COMPARED: expected " << days.size() << " chart bars without an error, got "
                  << script.shown.size() << " and '" << script.last_error() << "'\n";
        return 1;
    }
    bool ok = true;
    for (std::size_t day = 0; day < days.size(); ++day) {
        const double want = months[month_of[day]].close;
        if (script.shown[day] == want) continue;
        ok = false;
        std::cerr << "FAIL day " << day + 1 << ": expected its own month's close " << want << ", got "
                  << script.shown[day] << '\n';
    }
    return ok ? 0 : 1;
}
