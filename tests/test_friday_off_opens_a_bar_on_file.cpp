#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A market can trade on a holiday as on any other day. The exchange's own file has no day for it then: "the bar of the
// next trading day holds that trading" (docs/pages/mtf.md). Here the holiday is Friday, 30 March 2029. What trades on
// it and on the weekend counts for the Monday, 2 April, so it opens a day, a week and a month on file, each at once.
// Nobody tells the run of the holiday. "With lookahead off, a chart bar sees the last period that has ended by the
// chart bar's end": the day shows its close on that Monday's evening, the week on its Friday, and April with its last
// trading.
//
// The prices are made up: the k-th hour opens at k and closes half a point above it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp first_monday = native_calendar::native_civil_days(2029, 1, 1);
constexpr Stamp holiday = native_calendar::native_civil_days(2029, 3, 30);
constexpr Stamp last_date = native_calendar::native_civil_days(2029, 6, 29);

bool on_weekend(Stamp date) { return (date - first_monday + 7) % 7 > 4; }

// The trading date for which a date's trading counts.
Stamp counts_for(Stamp date) {
    while (on_weekend(date) || date == holiday) ++date;
    return date;
}

// Of the day, the week or the month in which a trading date lies.
Stamp number_of(char unit, Stamp date) {
    if (unit == 'W') return (date - first_monday) / 7;
    if (unit == 'D') return date;
    const auto civil = native_calendar::native_civil_date(date);
    return civil.year * 12 + civil.month;
}

struct Script final : source::PineStrategyHost {
    struct Read {
        Bar chart;
        double shown;  // the close of the requested bar, 0 for none
    };
    std::vector<Read> reads;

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
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) shown_ = bar.close;
    }
    void on_source_bar(const Bar& bar) override { reads.push_back({bar, shown_}); }
};

std::string date_of(Stamp ms) {
    const auto civil = native_calendar::native_civil_date(ms / 86'400'000);
    return std::to_string(civil.year) + '-' + std::to_string(civil.month) + '-' + std::to_string(civil.day);
}

// A chart that the run makes of the hours, beside the exchange's own bars of the requested length.
bool check(const std::vector<Bar>& hours, const std::string& chart, char unit) {
    std::vector<Bar> file;  // each bar is stamped where it opens
    Stamp held = 0;
    for (const Bar& hour : hours) {
        const Stamp number = number_of(unit, counts_for(hour.timestamp / 86'400'000));
        if (file.empty() || number != held) {
            held = number;
            file.push_back(hour);
            continue;
        }
        file.back().high = file.back().close = hour.close;
        file.back().volume += hour.volume;
    }
    const std::string requested(1, unit), name = '`' + requested + "` on a `" + chart + "` chart: ";
    Script script(requested);
    const bool given = script.set_native_security_feed('1' + requested, file.data(), static_cast<int>(file.size()));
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
        std::cerr << "FAIL " << name << "on the chart bar from " << date_of(bar.timestamp) << " that closes at "
                  << bar.close << ": expected the close " << right << ", got " << shown << '\n';
    }
    if (wrong) std::cerr << "     " << name << wrong << " of " << script.reads.size() << " chart bars are wrong\n";
    return !wrong;
}
}  // namespace

int main() {
    std::vector<Bar> hours;
    for (Stamp date = first_monday - 2; date <= last_date; ++date) {
        const bool short_one = on_weekend(date);
        for (int hour = short_one ? 10 : 9; hour < (short_one ? 19 : 23); ++hour) {
            const auto opens = static_cast<double>(hours.size() + 1);
            hours.push_back({opens, opens + 0.5, opens, opens + 0.5, 1, (date * 24 + hour) * 3'600'000});
        }
    }
    const bool day = check(hours, "1D", 'D'), week = check(hours, "60", 'W'), month = check(hours, "60", 'M');
    return day && week && month ? 0 : 1;
}
