#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// The run joins a chart of weeks or months from the exchange's days, and the chart's own bars are handed in beside
// them. "A chart bar that opens at the time of one of them has its open, high, low, close and volume; the input gives
// only the path of the prices inside it. A week or a month can have the stamp of its first day in the input, too"
// (strategy_set_chart_bars in pineforge.h). Files often stamp both alike: where the market opens, or with a date alone,
// at midnight on the exchange's clock or in UTC, while the market opens on the evening before.
// Where the days are stamped at their closes and a week at its own, the week has the stamp of its last day. It opens
// no chart bar then. "A chart bar without one is built from the input" (the same text), and no later week takes the
// prices of this one.
// The prices handed in lie a quarter above those of the days, so a chart bar shows whose it has. That is so with the
// bar magnifier on, too, and beside a feed of hours for the requests. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
// From a Monday, the first weekday of its month, to a Friday, the last one of its month.
constexpr Stamp first_date = on(2, 3), last_date = on(5, 30);

struct Market {
    const char *hours, *zone;
    int behind_utc;  // in minutes
    int opens;       // in minutes from midnight of the evening before the date
    int closes;      // in minutes from midnight of the date, and so the opening of its last bar of an hour
    int last_hour;
    bool friday = false;  // whether a Monday opens on Friday's evening instead of Sunday's

    Stamp at(Stamp date, int minutes) const { return (date * 1440 + behind_utc + minutes) * 60'000; }
    Stamp opening(Stamp date) const { return at(date - (friday && weekday(date) == 0 ? 3 : 1), opens); }
};
constexpr Market markets[]{{"0930-1600", "Etc/GMT+5", 300, 1440 + 570, 960, 930},
                           {"1000-1600", "Etc/GMT-11", -660, 1440 + 600, 960, 900},
                           {"1800-1700", "Etc/GMT+5", 300, 1080, 1020, 960},
                           {"1700-1700", "Etc/GMT+5", 300, 1020, 1020, 960},
                           {"1900-0745,0830-1320:23456", "Etc/GMT+6", 360, 1140, 800, 750},
                           {"1500-0500,0845-1345:23456", "Etc/GMT-8", -480, 900, 825, 765, true}};

enum class Stamped { opening, midnight, utc, own_close };
constexpr const char* stamp_names[]{"their openings", "midnight", "midnight in UTC", "their own closes"};

struct Script final : source::PineStrategyHost {
    std::vector<Bar> chart;

    Script(const Market& market, bool beside) : beside_(beside) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type("futures");
    }

private:
    const bool beside_;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, std::string(beside_ ? "60" : "D"), input_tf_, false, false);
    }
    void evaluate_security(int, const Bar&, bool) override {}
    void on_source_bar(const Bar& bar) override { chart.push_back(bar); }
};

struct Files {
    std::vector<Bar> chart, days, hours;  // the chart's bars with the prices of the days
};
// The n-th day trades at n, and each has its first hour and its last one.
Files files(const Market& market, Stamped stamped, bool months) {
    Files made;
    Stamp held = -1;  // the week or the month of the newest chart bar
    double price = 0;
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (weekday(date) > 4) continue;
        const Stamp stamp = stamped == Stamped::opening ? market.opening(date)
            : stamped == Stamped::midnight ? market.at(date, 0)
            : stamped == Stamped::utc ? date * 1440 * 60'000 : market.at(date, market.closes);
        ++price;
        made.days.push_back({price, price, price, price, 1, stamp});
        for (const Stamp opens : {market.opening(date), market.at(date, market.last_hour)})
            made.hours.push_back({price, price, price, price, 1, opens});
        const Stamp period = months ? native_calendar::native_civil_date(date).month : (date - first_date) / 7;
        if (std::exchange(held, period) != period) made.chart.push_back({price, price, price, price, 0, stamp});
        Bar& bar = made.chart.back();
        bar.high = bar.close = price;
        ++bar.volume;
        if (stamped == Stamped::own_close) bar.timestamp = stamp;
    }
    return made;
}

std::string text(const Bar& bar) {
    std::string out;
    for (const double value : {bar.open, bar.high, bar.low, bar.close, bar.volume})
        out += (out.empty() ? "" : " ") + std::to_string(value);
    return out;
}

bool check(const Market& market, Stamped stamped, bool months, bool magnified, bool beside) {
    const auto given = files(market, stamped, months);
    auto own = given.chart;
    for (Bar& bar : own) {
        for (double* const price : {&bar.open, &bar.high, &bar.low, &bar.close}) *price += 0.25;
        bar.volume *= 1000;
    }
    const auto count = [](const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); };
    Script script(market, beside);
    const bool taken = script.set_chart_bars(own.data(), count(own))
        && (!beside || script.set_aux_security_feed(given.hours.data(), count(given.hours), "60"));
    if (taken) script.run(given.days.data(), count(given.days), "1D", months ? "1M" : "1W", magnified);
    const std::string name = std::string("[") + market.hours + ", " + (months ? "months" : "weeks")
        + " and days stamped at " + stamp_names[static_cast<int>(stamped)] + (magnified ? ", magnified" : "")
        + (beside ? ", beside hours] " : "] ");
    if (!taken || !script.last_error().empty() || script.chart.size() != own.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << own.size() << " chart bars without an error, got "
                  << script.chart.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    const auto& want = stamped == Stamped::own_close ? given.chart : own;
    for (std::size_t i = 0; i < want.size(); ++i) {
        if (text(script.chart[i]) == text(want[i])) continue;
        std::cerr << "FAIL " << name << "chart bar " << i + 1 << ": expected " << text(want[i]) << ", got "
                  << text(script.chart[i]) << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Stamped stamped : {Stamped::opening, Stamped::midnight, Stamped::utc, Stamped::own_close})
            for (const bool months : {false, true})
                for (const bool magnified : {false, true})
                    for (const bool beside : {false, true})
                        // Beside a feed each week has to be laid on its days, and one at its own close isn't.
                        if (!beside || stamped != Stamped::own_close)
                            ok = check(market, stamped, months, magnified, beside) && ok;
    return ok ? 0 : 1;
}
