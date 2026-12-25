#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// An exchange can join a holiday's short session with the next trading date, in one daily bar that is stamped where the
// holiday opens. "On a chart of days the holiday's session has a bar of its own, and without lookahead the exchange's
// day shows with the chart bar that ends it" (docs/pages/timeframes.md). So it is over with the second of the two chart
// bars. The file can also leave the holiday's trading out. Then the day in front of it is over with its own chart bar,
// and the holiday's, "a chart bar between two of them", "still reads itself" (docs/pages/mtf.md). Both files lack a bar
// for one trading date.
//
// It has to be so for a file from another source, too. Its prices lie some ticks beside those of the rows, or all of
// them by about one distance or one factor, and "the shape of each bar says it" (the same page). The dates and the
// prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp first_monday = native_calendar::native_civil_days(2029, 1, 8);
constexpr Stamp wednesday_off = first_monday + 9, monday_off = first_monday + 14, last_date = first_monday + 25;
constexpr int opens = -420, closes = 960, closes_early = 720;  // in minutes from the midnight of a date
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + minutes + 300) * 60'000; }

enum class Prices { own, ticks, factor, distance };
struct Scene {
    Prices prices;
    bool joined;  // whether the file joins the holidays with the next date, or else leaves them out
};

double priced(double price, Prices prices, int ticks) {
    const double cents = std::round(price * 100);
    if (prices == Prices::ticks) return (cents + ticks) / 100;
    if (prices == Prices::factor) return std::round(cents * 0.97) / 100;
    return prices == Prices::distance ? (cents - 300) / 100 : price;
}

struct Script final : source::PineStrategyHost {
    std::vector<Bar> reads;  // what "D" shows on each chart bar

    Script() {
        set_syminfo_type("futures");
        set_syminfo_timezone("Etc/GMT+5");
        set_syminfo_session("1700-1600");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) now_ = bar;
    }
    void on_source_bar(const Bar&) override { reads.push_back(now_); }

    Bar now_;
};

bool check(const Scene& scene) {
    constexpr const char* kinds[]{"the rows' own prices", "some ticks beside the rows", "times 0.97", "all lower"};
    const auto name = std::string(kinds[static_cast<std::size_t>(scene.prices)])
        + (scene.joined ? ", the holidays joined" : ", the holidays left out");
    std::vector<Bar> rows, file;
    std::vector<std::size_t> over;    // with which chart bar each bar on file is over
    std::vector<std::size_t> itself;  // the chart bars of the days that the file leaves out
    std::uint32_t seed = 7;
    const auto random = [&seed](int below) {
        seed = seed * 1103515245u + 12345u;
        return static_cast<int>((seed >> 16) % static_cast<std::uint32_t>(below));
    };
    int price = 30'000;  // in ticks
    std::size_t days = 0;
    bool goes_on = false;  // whether the last bar on file holds this day as well
    for (Stamp date = first_monday; date < last_date; ++date) {
        if ((date - first_monday) % 7 >= 5) continue;
        const bool off = date == wednesday_off || date == monday_off;
        const bool filed = scene.joined || !off;
        for (int minutes = opens; minutes < (off ? closes_early : closes); minutes += 30) {
            const int open = price + random(21) - 10, close = open + random(61) - 30;
            const int high = std::max(open, close) + random(10), low = std::min(open, close) - random(10);
            price = close;
            rows.push_back({open / 100.0, high / 100.0, low / 100.0, close / 100.0, 1, at(date, minutes)});
            if (!filed) continue;
            const Bar& row = rows.back();
            if (minutes == opens && !goes_on) {
                file.push_back(row);
                over.push_back(days);
                continue;
            }
            Bar& bar = file.back();
            bar.high = std::max(bar.high, row.high);
            bar.low = std::min(bar.low, row.low);
            bar.close = row.close;
            bar.volume += row.volume;
        }
        if (filed) over.back() = days;
        else itself.push_back(days);
        goes_on = scene.joined && off;
        ++days;
    }
    for (Bar& bar : file) {
        bar.open = priced(bar.open, scene.prices, 2);
        bar.close = priced(bar.close, scene.prices, -2);
        bar.high = std::max({priced(bar.high, scene.prices, -1), bar.open, bar.close});
        bar.low = std::min({priced(bar.low, scene.prices, 1), bar.open, bar.close});
        if (scene.prices != Prices::own) bar.volume = 0;
    }
    Script script;
    if (script.set_native_security_feed("D", file.data(), static_cast<int>(file.size())))
        script.run(rows.data(), static_cast<int>(rows.size()), "30", "1D");
    if (!script.last_error().empty() || script.reads.size() != days) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << days << " chart bars and no error, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t bar = 1; bar < days; ++bar) {
        if (std::find(itself.begin(), itself.end(), bar) != itself.end()) continue;
        const auto behind = std::upper_bound(over.begin(), over.end(), bar);
        const auto expected = static_cast<std::size_t>(behind - over.begin()) - 1;
        const Bar& got = script.reads[bar];
        if (got.open == file[expected].open && got.close == file[expected].close) continue;
        const auto shown = std::find_if(file.begin(), file.end(), [&](const Bar& one) {
            return one.open == got.open && one.close == got.close;
        });
        std::cerr << "FAIL [" << name << "] on chart bar " << bar << ": expected bar " << expected
                  << " of the file, got "
                  << (shown == file.end() ? "none of them" : "bar " + std::to_string(shown - file.begin())) << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Prices prices : {Prices::own, Prices::ticks, Prices::factor, Prices::distance})
        for (const bool joined : {true, false}) ok &= check({prices, joined});
    return ok ? 0 : 1;
}
