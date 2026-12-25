#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The run can join a chart of two weeks or two months from a file of weeks or months, beside an auxiliary feed of days.
// "A day counts as the date on which it trades, whether your file stamps it at its opening or at its close"
// (docs/pages/mtf.md), and the weeks and the months can be stamped where they end, too. With a list of all trading
// days the first of them that a chart bar holds is the one with which it begins, also where a Monday is off or where
// the data begin inside the bar. So with lookahead a request shows the whole week, month, half year or year in which
// that day lies, for files at their openings and for files at their closes, whether the script's text names the
// request or the script makes it while it runs, and with the exchange's own days beside it or without them. Without
// lookahead it shows the last of them that is over with the chart bar's last day, and nothing as long as none is.
//
// The dates and the prices are made up: the days count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
constexpr Stamp first_date = on(2031, 10, 20), last_date = on(2032, 12, 31);  // a Monday, and the last day of a year
constexpr Stamp off[]{on(2031, 11, 10), on(2031, 12, 15), on(2032, 3, 1)};    // Mondays, one the first of a month
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
bool trades(Stamp date) {
    return weekday(date) < 5 && std::find(std::begin(off), std::end(off), date) == std::end(off);
}

struct Market {
    const char *hours, *zone;
    int behind_utc;     // in minutes
    int opens, closes;  // in minutes from midnight of the date; an evening opens ahead of it
    bool behind_last;   // its night trades behind the last date that did, and not right in front of the date

    Stamp at(Stamp date, int minutes) const { return (date * 1440 + behind_utc + minutes) * 60'000; }
    Stamp opening(Stamp date) const {
        if (!behind_last) return at(date, opens);
        do --date; while (!trades(date));
        return at(date + 1, opens);
    }
};
constexpr Market markets[]{{"0930-1600", "Etc/GMT+5", 300, 570, 960, false},
                           {"1800-1700", "Etc/GMT+5", 300, -360, 1020, false},
                           {"1500-0500,0845-1345:23456", "Etc/GMT-8", -480, -540, 825, true},
                           {"1900-0745,0830-1320:23456", "Etc/GMT+5", 300, -300, 800, false}};

// Which week, month, half year or year holds a date.
int period(const std::string& timeframe, Stamp date) {
    if (timeframe == "1W") return static_cast<int>((date - first_date) / 7);
    const auto civil = native_calendar::native_civil_date(date);
    const int months = std::stoi(timeframe);
    return (static_cast<int>(civil.year) * 12 + static_cast<int>(civil.month) - 1) / months;
}

struct Chart {
    const char *rows, *timeframe;
    std::array<const char*, 3> requests;
    std::size_t bars;  // at least
};
constexpr Chart charts[]{{"1W", "2W", {"1W", "1M", "12M"}, 31}, {"1M", "2M", {"1M", "6M", "12M"}, 8}};

// By chart bar: its own first day and what each request shows, with lookahead and then without it, first all of them in
// the text and then made while the script runs.
constexpr std::size_t asked_twice = 6;
struct Look {
    int first_day;
    std::array<double, 2 * asked_twice> shown;
};

struct Script final : source::PineStrategyHost {
    std::vector<Look> looks;

    Script(const Market& market, const Chart& chart) : asks_(chart.requests) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type("futures");
        runtime_contexts().enable_history();
    }

private:
    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        double price = 0;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) price = bar.close;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    bool ahead(std::size_t place) const { return place < asks_.size(); }
    double made(std::size_t place) {
        const std::string timeframe = asks_[place % asks_.size()];
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({place + 1, timeframe, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(timeframe, ahead(place), false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).price;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t place = 0; place < asked_twice; ++place)
            register_security_eval(static_cast<int>(place), asks_[place % asks_.size()], input_tf_, ahead(place),
                                   false);
    }
    // A generated script keeps a second value of a request, and asks which one to read.
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || ahead(place)) current_[place] = bar.close;
        if (current_request_delivery(id).eligible) selected_[place] = current_[place];
    }
    void on_source_bar(const Bar& bar) override {
        Look look{static_cast<int>(bar.open), {}};
        for (std::size_t place = 0; place < asked_twice; ++place) {
            const bool selected = current_request_read(static_cast<int>(place)).action
                == source::PineRequestReadAction::Selected;
            look.shown[place] = selected ? selected_[place] : current_[place];
            look.shown[asked_twice + place] = made(place);
        }
        looks.push_back(look);
    }

    const std::array<const char*, 3> asks_;
    std::array<double, asked_twice> current_{}, selected_{};
};

bool check(const Market& market, const Chart& chart, bool at_closes, bool own_days) {
    std::vector<Stamp> dates;
    std::vector<std::pair<Stamp, Stamp>> list;
    std::vector<Bar> rows, days, exchange;
    for (Stamp date = first_date; date <= last_date + 28; ++date) {
        if (!trades(date)) continue;
        const Stamp opens = market.opening(date), closes = market.at(date, market.closes);
        list.emplace_back(opens, closes);
        if (date > last_date) continue;
        dates.push_back(date);
        const double number = static_cast<double>(dates.size());
        const bool begins = dates.size() == 1
            || period(chart.rows, date) != period(chart.rows, dates[dates.size() - 2]);
        if (begins) rows.push_back({number, number, number, number, 1, opens});
        rows.back().high = rows.back().close = number;
        if (at_closes) rows.back().timestamp = closes;
        days.push_back({number, number, number, number, 1, at_closes ? closes : opens});
        exchange.push_back({number, number, number, number, 1, opens});
    }
    const auto name = std::string("[") + market.hours + ", \"" + chart.timeframe + "\" from files at their "
        + (at_closes ? "closes" : "openings") + (own_days ? ", the exchange's days beside it] " : "] ");
    Script script(market, chart);
    if (script.set_symbol_calendar(list)
        && (!own_days || script.set_native_security_feed("1D", exchange.data(), static_cast<int>(exchange.size())))
        && script.set_aux_security_feed(days.data(), static_cast<int>(days.size()), "1D"))
        script.run(rows.data(), static_cast<int>(rows.size()), chart.rows, chart.timeframe);
    if (!script.last_error().empty() || script.looks.size() < chart.bars || script.looks.front().first_day != 1) {
        std::cerr << "NOT COMPARED " << name << "expected " << chart.bars
                  << " chart bars or more from the first day on, got " << script.looks.size() << " and '"
                  << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t bar = 0; bar < script.looks.size(); ++bar) {
        const Look& look = script.looks[bar];
        for (std::size_t place = 0; place < look.shown.size(); ++place) {
            const std::string asked = chart.requests[place % chart.requests.size()];
            const bool ahead = place % asked_twice < chart.requests.size(), last = bar + 1 == script.looks.size();
            // What is over with the newest day test_days_at_their_closes_beside_weeks.cpp asks.
            if (last && !ahead) continue;
            // Whether a week, a month or a year ends with the day of this number. The data end with a year.
            const auto ends = [&](std::size_t day) {
                return day == dates.size() || period(asked, dates[day]) != period(asked, dates[day - 1]);
            };
            auto right = static_cast<std::size_t>(ahead ? look.first_day : script.looks[bar + 1].first_day - 1);
            if (ahead) {
                while (!ends(right)) ++right;
            } else {
                while (right > 0 && !ends(right)) --right;
            }
            if (look.shown[place] == static_cast<double>(right)) continue;
            ok = false;
            std::cerr << "FAIL " << name << '"' << asked << (ahead ? "\" with lookahead" : "\" without it")
                      << (place < asked_twice ? "" : ", made while it runs") << ", chart bar " << bar + 1
                      << " from day " << look.first_day << " on: expected " << right << ", got " << look.shown[place]
                      << '\n';
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Chart& chart : charts)
            for (const bool at_closes : {false, true})
                for (const bool own_days : {false, true}) ok &= check(market, chart, at_closes, own_days);
    return ok ? 0 : 1;
}
