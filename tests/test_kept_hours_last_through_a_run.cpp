#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/native_calendar_memo.hpp"

#include <cstdint>
#include <iostream>
#include <vector>

// The days that a run has worked out from its hours lie in one memo, which everybody in the run reads. It
// belongs to one calendar: asked with a copy of the same hours it forgets them all and begins anew. The
// chart here has bars outside its hours, and at each of them the run asks whether a day begins for the
// limits of the orders. On the last bar the memo still knows every day that the script has asked for.
// The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day = 1440 * minute;
constexpr Stamp monday = 1'901'232'000'000;  // 1 April 2030, 00:00 UTC
constexpr int dates = 5;

class Script final : public source::PineStrategyHost {
public:
    Script() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600");
        set_syminfo_type("stock");
    }
    std::uint64_t asked = 0;  // days
    std::uint64_t known = 0;  // days that the memo has worked out since it began

private:
    Stamp date_ = 0;

    void on_source_bar(const Bar& bar) override {
        if (bar.timestamp / day != date_) ++asked;
        date_ = bar.timestamp / day;
        const auto* hours = native_calendar::kept_calendar(syminfo_.session, syminfo_.timezone);
        if (!hours) return;
        auto& memo = native_calendar::window_calendar_memo(*hours);
        (void)native_calendar::in_session(*hours, bar.timestamp, memo);
        known = memo.day_resolutions();
    }
};
}  // namespace

int main() {
    std::vector<Bar> rows;
    for (int date = 0; date < dates; ++date)
        for (int at = 480; at < 1080; at += 30)  // from 08:00 to 18:00
            rows.push_back({100, 100, 100, 100, 1, monday + date * day + at * minute});
    Script script;
    script.run(rows.data(), static_cast<int>(rows.size()), "30", "60");
    if (script.last_error().empty() && script.asked == dates && script.known >= script.asked) return 0;
    std::cerr << "FAIL expected a memo that knows the " << dates << " days asked for, got " << script.known << " of "
              << script.asked << ' ' << script.last_error() << '\n';
    return 1;
}
