#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A market can trade on a holiday for a few hours, later than on other days, and count them for the next trading day.
// The exchange's bar of the next week or month opens with them then, inside the usual hours of that date. Here the
// holiday is Friday, 30 March 2029. It and the weekend count for the Monday, 2 April, and nobody tells the run of it.
// "With lookahead off, a chart bar sees the last period that has ended by the chart bar's end" (docs/pages/mtf.md): the
// week and April show their close when they are over and not from the end of March on. That is so for a file whose
// opening prices are those of the rows, and for one of another seller, which tells no opening by its price.
//
// The hours have several entries, and the Monday opens on the Saturday ahead of it. All of it is made up: the k-th hour
// opens at k and closes half a point above it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp first_monday = native_calendar::native_civil_days(2029, 1, 1);
constexpr Stamp holiday = native_calendar::native_civil_days(2029, 3, 30);
constexpr Stamp last_date = native_calendar::native_civil_days(2029, 6, 29);

bool on_weekend(Stamp date) { return (date - first_monday + 7) % 7 > 4; }

// Of the week or the month for which the exchange counts the trading of a date.
Stamp number_of(char unit, Stamp date) {
    while (on_weekend(date) || date == holiday) ++date;
    if (unit == 'W') return (date - first_monday) / 7;
    const auto civil = native_calendar::native_civil_date(date);
    return civil.year * 12 + civil.month;
}

struct Script final : source::PineStrategyHost {
    std::vector<std::pair<Bar, double>> reads;  // each chart bar and the close that the request shows there, 0 for none

    explicit Script(std::string timeframe) : requested_(std::move(timeframe)) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-2300:3456|1000F2-1900F2,1000F1-1900F1,0900-2300:2");
    }

private:
    const std::string requested_;
    double shown_ = 0;
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, requested_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool whole) override {
        if (whole) shown_ = bar.close;
    }
    void on_source_bar(const Bar& bar) override { reads.emplace_back(bar, shown_); }
};

bool check(const std::vector<Bar>& hours, const std::string& chart, char unit, bool other_prices) {
    std::vector<Bar> file;  // each bar is stamped where it opens
    Stamp held = 0;
    for (const Bar& hour : hours) {
        const Stamp number = number_of(unit, hour.timestamp / 86'400'000);
        if (file.empty() || number != held) {
            held = number;
            file.push_back(hour);
            if (other_prices) file.back().open -= 0.25, file.back().low -= 0.25;
            continue;
        }
        file.back().high = file.back().close = hour.close;
        file.back().volume += hour.volume;
    }
    const std::string length = std::string("1") + unit;
    const std::string name = length + " on a chart of " + chart + (other_prices ? ", another seller's prices: " : ": ");
    Script script(length);
    const bool given = script.set_native_security_feed(length, file.data(), static_cast<int>(file.size()));
    script.run(hours.data(), static_cast<int>(hours.size()), "60", chart);
    if (!given || script.last_run_status() || !script.last_error().empty() || script.reads.empty()) {
        std::cerr << "NOT COMPARED " << name << script.reads.size() << " chart bars, error '" << script.last_error()
                  << "'\n";
        return false;
    }
    int wrong = 0;
    for (const auto& [bar, shown] : script.reads) {
        double right = 0;
        for (const Bar& one : file)
            if (one.close <= bar.close) right = one.close;  // the prices rise, so it has ended by then
        if (shown == right || ++wrong > 2) continue;
        const auto civil = native_calendar::native_civil_date(bar.timestamp / 86'400'000);
        std::cerr << "FAIL " << name << "the chart bar of " << civil.month << '-' << civil.day << " that closes at "
                  << bar.close << ": expected the close " << right << ", got " << shown << '\n';
    }
    if (wrong) std::cerr << "     " << wrong << " of " << script.reads.size() << " chart bars are wrong\n";
    return !wrong;
}
}  // namespace

int main() {
    std::vector<Bar> hours;
    for (Stamp date = first_monday - 2; date <= last_date; ++date) {
        const bool short_one = on_weekend(date) || date == holiday;
        for (int hour = short_one ? 10 : 9; hour < (short_one ? 19 : 23); ++hour) {
            const auto opens = static_cast<double>(hours.size() + 1);
            hours.push_back({opens, opens + 0.5, opens, opens + 0.5, 1, (date * 24 + hour) * 3'600'000});
        }
    }
    bool same = true;
    for (const char* const chart : {"60", "240"})
        for (const char unit : {'W', 'M'})
            for (const bool other_prices : {false, true}) same = check(hours, chart, unit, other_prices) && same;
    return same ? 0 : 1;
}
