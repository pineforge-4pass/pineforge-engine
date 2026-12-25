#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

// "The bar magnifier walks smaller bars inside each chart bar. Orders can fill along the price path of those smaller
// bars" (docs/pages/magnifier.md). A market such as that of corn trades the night of its Monday on Sunday's evening,
// while hours that name their days put it on Friday's. The chart bar of that Monday opens with this evening, as it is
// recorded on TradingView (test_chart_monday_opens_on_sunday). So the orders of a Monday find the prices of the
// evening, too, whether the hours name their days or not, and also behind the night in which the clock goes forward.
// Each day falls and rises in its first half hour, and the rest of it lies higher. So a stop and a limit for the next
// day fill in that half hour, each at its own price. A walk without it fills the stop later at a worse price, and the
// limit never. A stop for the day behind the next chart bar, which the script takes back at that bar's close, never
// fills. The magnifier changes neither the chart's bars nor what the requests of the script read.
// Beside it stand a market that trades that night on Friday's evening, and a share with a pause at noon. The dates and
// the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

struct Market {
    const char *hours, *zone;
    int offset;                             // of its clock from UTC in winter, in hours
    int evening, night_end, opens, closes;  // in minutes: the night from the date before on, and the day
    bool sunday;                            // the evening of a Monday's night, else Friday's
    int pause = 0, pause_end = 0;
};
constexpr Market markets[]{
    {"1900-0745,0830-1320:23456", "America/Chicago", -6, 1140, 1905, 510, 800, true},
    {"1900-0745,0830-1320", "America/Chicago", -6, 1140, 1905, 510, 800, true},
    {"1500-0500,0845-1345:23456", "Asia/Taipei", 8, 900, 1740, 525, 825, false},
    {"0930-1200,1300-1600:23456", "Asia/Hong_Kong", 8, 0, 0, 570, 960, false, 720, 780}};

// The weekdays from Monday, 25 February 2030 on, for ten weeks.
constexpr int days = 50;
constexpr Stamp date_of(int day) { return native_calendar::native_civil_days(2030, 2, 25) + day / 5 * 7 + day % 5; }
// Chicago's clock goes forward on Sunday, 10 March, at two.
constexpr Stamp forward = native_calendar::native_civil_days(2030, 3, 10) * 1440 + 120;
constexpr Stamp at(const Market& market, Stamp date, int minutes) {
    const Stamp local = date * 1440 + minutes;
    return (local - (market.offset + (market.offset < 0 && local >= forward)) * 60) * 60'000;
}
constexpr double price_of(int day) { return 10.0 * (day + 1); }

// Rows of half an hour.
std::vector<Bar> rows_of(const Market& market) {
    std::vector<Bar> rows;
    for (int day = 0; day < days; ++day) {
        std::vector<Stamp> opens;
        const Stamp before = date_of(day) - (day % 5 || market.sunday ? 1 : 3);
        for (int minutes = market.evening; minutes < market.night_end; minutes += 30)
            opens.push_back(at(market, before, minutes));
        for (int minutes = market.opens; minutes < market.closes; minutes += 30)
            if (minutes < market.pause || minutes >= market.pause_end)
                opens.push_back(at(market, date_of(day), minutes));
        const double price = price_of(day);
        for (const Stamp open : opens) rows.push_back({price + 3.5, price + 4, price + 3.4, price + 3.5, 1, open});
        Bar &first = rows[rows.size() - opens.size()], &last = rows.back();
        first.open = price;
        first.low = price - 1;
        last.high = price + 6;
        last.close = price + 5;
    }
    return rows;
}

enum class Kind { none, stop, limit, taken_back };
constexpr const char* kinds[]{"no orders", "stops", "limits", "stops that are taken back"};
constexpr const char* requests[]{"30", "60", "1D"};

struct Seen {
    Bar bar;
    double asked[std::size(requests)];
};

class Script final : public source::PineStrategyHost {
public:
    std::vector<Seen> seen;
    std::vector<int> ends;       // the days with which chart bars end
    std::vector<double> placed;

    // `known` are the ends of a run without orders. Every second one gets an order, from `first` on.
    Script(const Market& market, Kind kind, std::vector<int> known, std::size_t first)
        : kind_(kind), known_(std::move(known)), first_(first) {
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_mintick(0.01);
    }

private:
    const Kind kind_;
    const std::vector<int> known_;
    const std::size_t first_;
    double asked_[std::size(requests)]{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        int id = 0;
        for (const char* const timeframe : requests) register_security_eval(id++, timeframe, input_tf_, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override { asked_[id] = bar.close; }
    void on_source_bar(const Bar& bar) override {
        Seen now{bar, {}};
        for (std::size_t i = 0; i < std::size(requests); ++i) now.asked[i] = asked_[i];
        seen.push_back(now);
        const double day = (bar.close - price_of(0) - 5) / 10;
        if (std::fabs(day - std::round(day)) > 1e-9) return;  // a bar within a day
        const std::size_t place = ends.size();
        ends.push_back(static_cast<int>(std::lround(day)));
        if (kind_ == Kind::none) return;
        if (place % 2 != first_) {
            strategy_cancel("order");
            strategy_close("order");
        } else if (place + 1 < known_.size()) {
            constexpr double unset = std::numeric_limits<double>::quiet_NaN();
            const int next = kind_ == Kind::taken_back ? known_[place + 1] + 1 : ends.back() + 1;
            placed.push_back(price_of(next) + (kind_ == Kind::limit ? -0.5 : 3));
            if (kind_ == Kind::limit) strategy_entry("order", true, placed.back(), unset, 1);
            else strategy_entry("order", true, unset, placed.back(), 1);
        }
    }
};

bool ran(Script& script, const std::vector<Bar>& rows, const std::string& chart, bool magnifier,
         const std::string& name) {
    script.run(rows.data(), static_cast<int>(rows.size()), "30", chart, magnifier);
    if (script.last_error().empty() && !script.ends.empty()) return true;
    std::cerr << "NOT COMPARED " << name << ": " << script.seen.size() << " chart bars, '" << script.last_error()
              << "'\n";
    return false;
}

std::string text(const Seen& one) {
    std::string out;
    for (const double value : {one.bar.open, one.bar.high, one.bar.low, one.bar.close, one.bar.volume, one.asked[0],
                               one.asked[1], one.asked[2]}) out += (out.empty() ? "" : " ") + std::to_string(value);
    return out;
}

bool check(const Market& market, const std::string& chart) {
    const auto rows = rows_of(market);
    const std::string name = std::string("[") + market.hours + ", chart " + chart + "] ";
    Script plain(market, Kind::none, {}, 0), magnified(market, Kind::none, {}, 0);
    if (!ran(plain, rows, chart, false, name) || !ran(magnified, rows, chart, true, name + "magnified ")) return false;
    bool right = plain.seen.size() == magnified.seen.size();
    if (!right) std::cerr << "FAIL " << name << plain.seen.size() << " chart bars, and " << magnified.seen.size()
                          << " with the magnifier\n";
    for (std::size_t i = 0; right && i < plain.seen.size(); ++i) {
        const auto want = text(plain.seen[i]), got = text(magnified.seen[i]);
        if (got == want) continue;
        right = false;
        std::cerr << "FAIL " << name << "bar " << i << " and its requests: " << want << ", with the magnifier " << got
                  << '\n';
    }
    for (const Kind kind : {Kind::stop, Kind::limit, Kind::taken_back})
        for (const bool magnifier : {false, true})
            for (const std::size_t first : {0u, 1u}) {
                Script script(market, kind, plain.ends, first);
                const std::string way = name + kinds[static_cast<int>(kind)] + (magnifier ? ", magnified" : "");
                if (!ran(script, rows, chart, magnifier, way)) return false;
                ReportC report{};
                script.fill_report(&report);
                std::vector<double> filled;
                for (int i = 0; i < report.trades_len; ++i) filled.push_back(report.trades[i].entry_price);
                BacktestEngine::free_report(&report);
                const auto expected = kind == Kind::taken_back ? std::vector<double>{} : script.placed;
                bool same = !script.placed.empty() && filled.size() == expected.size();
                for (std::size_t i = 0; same && i < filled.size(); ++i)
                    same = std::fabs(filled[i] - expected[i]) < 1e-9;
                if (same) continue;
                right = false;
                std::cerr << "FAIL " << way << ": placed at";
                for (const double price : script.placed) std::cerr << ' ' << price;
                std::cerr << ", filled at";
                for (const double price : filled) std::cerr << ' ' << price;
                std::cerr << '\n';
            }
    return right;
}
}  // namespace

int main() {
    bool right = true;
    for (const Market& market : markets)
        for (const char* const chart : {"240", "1D", "2D", "3D", "4D", "1W", "2W", "1M"})
            right = check(market, chart) && right;
    return right ? 0 : 1;
}
