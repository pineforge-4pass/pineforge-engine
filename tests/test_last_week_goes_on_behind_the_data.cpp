#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

// A file of weeks or months that is cut at the midnight of another place can be made later than the chart's data. "Each
// of its bars lasts from its stamp to the next one" (docs/pages/mtf.md), so the last one goes on behind the data: over
// a weekend into Monday, or into the first session of the next month. Its close can lie above or below every price of
// the chart. Without lookahead no request shows it, for its last price isn't there yet. The last chart bar showed it
// all the same, up to 55 hours early here: such a close was taken for one that the exchange makes in an auction. Where
// a file has closes of its own, as its other bars show, and ends with the data, the last chart bar shows its last week.
//
// The dates and the prices are made up. The hours trade at their number, from 1 on or down from 10,000. All bars on
// file have one volume.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000, day_ms = 24 * hour;
constexpr Stamp first_date = native_calendar::native_civil_days(2029, 1, 1);  // a Monday
constexpr Stamp a_friday = native_calendar::native_civil_days(2029, 2, 9);
constexpr Stamp a_wednesday = native_calendar::native_civil_days(2029, 2, 28);  // the last date of its month

struct Market {
    const char *hours, *type;
    int opens, closes;  // in hours from the midnight of a day's own date, five hours behind UTC
    bool every_day;     // else the days are the weekdays
    int cut;            // the hour in UTC at which the file cuts its bars
};
constexpr Market markets[]{{"1800-1700", "futures", -6, 17, false, 0},
                           {"1700-1700", "forex", -7, 17, false, 5},
                           {"24x7", "crypto", 0, 24, true, 8}};
struct Scene {
    const Market& market;
    char unit;
    bool climbs;         // else the prices fall
    bool made_later;     // the last bar on file is whole, else it ends with the data
    double auction = 0;  // so far beyond its last price each bar on file closes
};

// The first date of the week or the month that holds a date.
Stamp first_of(char unit, Stamp date) {
    return unit == 'W' ? date - (date - first_date + 7) % 7 : date - native_calendar::native_civil_date(date).day + 1;
}

struct Data {
    std::vector<Bar> rows, file;
    std::vector<std::size_t> lasts;  // the last row of each bar on file, also one behind the data

    explicit Data(const Scene& scene) {
        const auto& market = scene.market;
        const Stamp ends = scene.unit == 'M' ? a_wednesday : a_friday + (market.every_day ? 2 : 0);
        std::optional<Stamp> held;  // the first date of the last bar on file
        std::size_t number = 0;
        for (Stamp date = first_date; date <= ends + (scene.made_later ? 4 : 0); ++date) {
            if (!market.every_day && (date - first_date) % 7 > 4) continue;
            for (int at = market.opens; at < market.closes; ++at) {
                const auto count = static_cast<double>(++number), price = scene.climbs ? count : 10'000 - count;
                const Bar row{price, price, price, price, 1, date * day_ms + (at + 5) * hour};
                if (date <= ends) rows.push_back(row);
                const auto first = first_of(scene.unit, (row.timestamp - market.cut * hour) / day_ms);
                if (held != first) {
                    // A later bar would tell where the last one ends.
                    if (date > ends) {
                        finish(scene);
                        return;
                    }
                    held = first;
                    file.push_back(row);
                    file.back().timestamp = first * day_ms + market.cut * hour;
                    file.back().volume = 7;
                    lasts.push_back(0);
                }
                Bar& bar = file.back();
                bar.high = std::max(bar.high, price);
                bar.low = std::min(bar.low, price);
                bar.close = price;
                lasts.back() = number - 1;
            }
        }
        finish(scene);
    }

private:
    void finish(const Scene& scene) {
        for (Bar& bar : file) {
            bar.close += scene.climbs ? scene.auction : -scene.auction;
            bar.high = std::max(bar.high, bar.close);
            bar.low = std::min(bar.low, bar.close);
        }
    }
};

struct Script final : source::PineStrategyHost {
    std::vector<double> shown;  // by chart bar: the close of the last week or month that is over

    explicit Script(const Scene& scene) : unit_(1, scene.unit) {
        set_syminfo_type(scene.market.type);
        set_syminfo_timezone("Etc/GMT+5");
        set_syminfo_session(scene.market.hours);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, unit_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) now_ = bar.close;
    }
    void on_source_bar(const Bar&) override { shown.push_back(now_); }

    const std::string unit_;
    double now_ = 0;
};

bool check(const Scene& scene) {
    const Data data(scene);
    const std::string name = std::string("[") + scene.market.hours + ", \"" + scene.unit + "\" cut at "
        + std::to_string(scene.market.cut) + ":00 UTC, the prices " + (scene.climbs ? "climb" : "fall")
        + (scene.made_later ? ", the last bar on file goes on behind the data" : ", the file ends with the data")
        + (scene.auction > 0 ? ", closes of its own" : "") + "]";
    Script script(scene);
    const auto count = [](const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); };
    if (script.set_native_security_feed(std::string(1, scene.unit), data.file.data(), count(data.file)))
        script.run(data.rows.data(), count(data.rows), "60", "60");
    if (!script.last_error().empty() || script.shown.size() != data.rows.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << data.rows.size() << " chart bars, got "
                  << script.shown.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    std::size_t wrong = 0;
    for (std::size_t row = 0; row < data.rows.size(); ++row) {
        const auto over = std::upper_bound(data.lasts.begin(), data.lasts.end(), row) - data.lasts.begin();
        if (over < 2) continue;  // the data begin inside the first bar on file
        const double right = data.file[static_cast<std::size_t>(over) - 1].close;
        if (script.shown[row] == right || wrong++) continue;
        std::cerr << "FAIL " << name << " on chart bar " << row + 1 << " of " << data.rows.size() << ": expected "
                  << right << ", got " << script.shown[row];
    }
    if (wrong) std::cerr << "; wrong on " << wrong << '\n';
    return !wrong;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const char unit : {'W', 'M'})
            for (const bool climbs : {true, false}) {
                for (const bool made_later : {true, false}) ok &= check({market, unit, climbs, made_later});
                // Two months are too few to show a cut beside such closes.
                if (unit == 'W') ok &= check({market, unit, climbs, false, 0.25});
            }
    return ok ? 0 : 1;
}
