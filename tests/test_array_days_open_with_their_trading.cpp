#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// As recorded on TradingView, as an array of days on a chart of weeks: the `time` of each day is the opening of its
// trading and never midnight. With a night apart from the day, as in 1500-0500,0845-1345, that lies at 15:00 on the
// evening of the trading day before: the first day of a week opens on Friday's evening and the last one on Thursday's.
// So the array has it beside an auxiliary feed of days that are stamped there. And so has "1D" with lookahead for the
// first day and without it for the last one, beside the exchange's official days (strategy_set_native_security_feed),
// whether these are stamped there or at midnight, by the exchange's clock or by UTC. The chart's own weeks can be
// stamped at midnight, too.
//
// The dates and the prices are made up: every weekday trades, and the k-th one at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
using Days = std::vector<std::pair<Stamp, double>>;  // the time and the price of each

constexpr Stamp first = native_calendar::native_civil_days(2031, 3, 3);  // a Monday
constexpr int weeks = 4;
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 - 480 + minutes) * 60'000; }  // in Taiwan

enum class Stamped { opening, own_midnight, utc_midnight };
constexpr const char* names[]{"their opening", "midnight of the exchange", "midnight in UTC"};
Stamp stamp_of(Stamped stamped, Stamp date) {
    const bool monday = (date - first) % 7 == 0;
    return stamped == Stamped::opening ? at(date - (monday ? 3 : 1), 900)
        : stamped == Stamped::own_midnight ? at(date, 0) : date * 86'400'000;
}

struct Script final : source::PineStrategyHost {
    std::vector<Days> looks;  // by chart bar: the array, or the day with lookahead and the one without

    explicit Script(bool array) : array_(array) {
        set_syminfo_timezone("Asia/Taipei");
        set_syminfo_session("1500-0500,0845-1345");
        set_syminfo_type("futures");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (array_) return register_security_lower_tf_eval(0, "1D", input_tf_);
        for (const bool ahead : {true, false}) register_security_eval(ahead ? 0 : 1, "1D", input_tf_, ahead, false);
        now_.resize(2);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (array_) now_.emplace_back(bar.timestamp, bar.close);
        else if (complete || id == 0) now_[static_cast<std::size_t>(id)] = {bar.timestamp, bar.close};
    }
    void on_source_bar(const Bar&) override {
        looks.push_back(now_);
        if (array_) now_.clear();
    }

    const bool array_;
    Days now_;
};

std::string text(const Days& days) {
    std::string all;
    for (const auto& [time, price] : days) {
        const auto minutes = time / 60'000 + 480 - first * 1440;  // from the midnight of the first Monday
        const auto day = minutes >= 0 ? minutes / 1440 : (minutes - 1439) / 1440;
        const auto clock = minutes - day * 1440;
        all += " " + std::to_string(static_cast<int>(price)) + " on day " + std::to_string(day) + " at "
            + std::to_string(clock / 60) + ":" + (clock % 60 < 10 ? "0" : "") + std::to_string(clock % 60) + ",";
    }
    return all.empty() ? " nothing" : all;
}

bool opens_with_its_trading(bool array, Stamped chart, Stamped days_at) {
    std::vector<Bar> bars, days;
    std::vector<Days> right;
    double number = 0;
    for (Stamp date = first; date < first + 7 * weeks; ++date) {
        const auto weekday = (date - first) % 7;
        if (weekday > 4) continue;
        ++number;
        days.push_back({number, number, number, number, 1, stamp_of(days_at, date)});
        if (weekday == 0) {
            bars.push_back({number, number, number, number, 1, stamp_of(chart, date)});
            right.emplace_back();
        }
        bars.back().high = bars.back().close = number;
        if (array || weekday == 0 || weekday == 4)
            right.back().emplace_back(stamp_of(Stamped::opening, date), number);
    }
    Script script(array);
    const int count = static_cast<int>(days.size());
    if (array ? script.set_aux_security_feed(days.data(), count, "1D")
              : script.set_native_security_feed("1D", days.data(), count))
        script.run(bars.data(), static_cast<int>(bars.size()), "1W", "1W");
    const auto name = std::string(array ? "[an array beside a feed" : "[\"1D\" beside the exchange's days")
        + ", these at " + names[static_cast<int>(days_at)] + ", weeks at " + names[static_cast<int>(chart)] + "]";
    if (!script.last_error().empty() || script.looks.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t bar = 0; bar < bars.size(); ++bar) {
        if (script.looks[bar] == right[bar]) continue;
        ok = false;
        std::cerr << "FAIL " << name << " week " << bar + 1 << ": expected" << text(right[bar]) << " got"
                  << text(script.looks[bar]) << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Stamped chart : {Stamped::opening, Stamped::own_midnight, Stamped::utc_midnight}) {
        ok &= opens_with_its_trading(true, chart, Stamped::opening);
        for (const Stamped days_at : {Stamped::opening, Stamped::own_midnight, Stamped::utc_midnight})
            ok &= opens_with_its_trading(false, chart, days_at);
    }
    return ok ? 0 : 1;
}
