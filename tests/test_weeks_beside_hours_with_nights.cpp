#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// In hours with a night in front of the day, the night ahead of a day off counts for the next day that trades: if a
// Friday is off, Thursday's evening opens Monday, and so the next week. A file of weeks or months doesn't show that a
// day was off, and the run may not have been told of it. But the bars of an hour beside it show it: no bar came by day.
// So a request beside such a chart has the days that it has on a chart of these hours, and each week or month begins
// with the first night of its first day: "No request shows a price from behind the chart bar's end"
// (docs/pages/mtf.md).
//
// Each request stands in the script's text once, and is made once more while the script runs. The numbers of the bars
// of an hour are the prices, so a price tells its bar. The dates are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
int month_of(Stamp date) { return native_calendar::native_civil_date(date).month; }
constexpr Stamp first_date = on(2, 3), last_date = on(5, 23);

struct Market {
    const char *hours, *zone;
    int ahead_of_utc;        // in minutes, as all that follows, which is in minutes of a date
    int evening, night;      // when the night opens, and how long it lasts
    int opens, closes;       // the day part
    bool on_friday;          // whether a Monday opens on Friday's evening, or on Sunday's
};
constexpr Market markets[]{{"1500-0500,0845-1345", "Etc/GMT-8", 480, 900, 840, 525, 825, true},
                           {"1700-0100,0900-1500:23456", "UTC", 0, 1020, 480, 540, 900, true},
                           {"1900-0745,0830-1320:23456", "Etc/GMT+6", -360, 1140, 765, 510, 800, false}};

enum class Stamped { first_weekday, first_traded, opening };
constexpr const char* stamped_names[]{"at midnight of the first weekday", "at midnight of the first day that traded",
                                      "at the opening"};

struct Case {
    const Market& market;
    std::vector<Stamp> off;
    bool told, weeks;  // weeks, or months
    Stamped stamped;
};

struct Request {
    const char *name, *timeframe;
    bool ahead;
};
constexpr Request requests[]{{"D", "1D", false}, {"D with lookahead", "1D", true}, {"M with lookahead", "1M", true}};

// What a request shows: the first and the last bar of an hour of its bar, and how many bars it has had.
struct Shown {
    Stamp first = 0, last = 0;
    int bars = 0;
    bool operator==(const Shown& other) const {
        return first == other.first && last == other.last && bars == other.bars;
    }
};

struct Script final : source::PineStrategyHost {
    std::vector<std::vector<Shown>> reads;  // by the chart bar

    explicit Script(const Market& market) : current_(std::size(requests)), selected_(std::size(requests)) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }

private:
    // One bar of the request comes several times while it goes on. It has its opening for a time.
    struct Counted {
        Shown shown;
        Stamp opened = -1;
        void take(const Bar& bar) {
            if (std::exchange(opened, bar.timestamp) != bar.timestamp) ++shown.bars;
            shown.first = static_cast<Stamp>(bar.open);
            shown.last = static_cast<Stamp>(bar.close);
        }
    };
    struct Made final : RuntimeContextEvaluator {
        Script& script;
        source::PineRuntimeSecurityCursor cursor;
        Counted counted;

        Made(Script& host, source::PineRuntimeSecurityCursor made) : script(host), cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool) {
                const source::PineRuntimeSecurityScope body(script, cursor);
                counted.take(bar);
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };
    // A generated script keeps a second value of a request, and asks which one to read.
    std::vector<Counted> current_;
    std::vector<Shown> selected_;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        int id = 0;
        for (const Request& request : requests)
            register_security_eval(id++, request.timeframe, input_tf_, request.ahead);
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        const auto place = static_cast<std::size_t>(id);
        current_[place].take(bar);
        if (current_request_delivery(id).eligible) selected_[place] = current_[place].shown;
    }
    void on_source_bar(const Bar&) override {
        std::vector<Shown> shown;
        for (std::size_t i = 0; i < current_.size(); ++i)
            shown.push_back(current_request_read(static_cast<int>(i)).action == source::PineRequestReadAction::Selected
                            ? selected_[i] : current_[i].shown);
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < std::size(requests); ++i) {
            const Request& request = requests[i];
            const auto handle = service.get_or_create({i + 1, request.timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(
                    *this, make_runtime_security_cursor(request.timeframe, request.ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown.push_back(dynamic_cast<Made&>(service.published(handle)).counted.shown);
        }
        reads.push_back(std::move(shown));
    }
};

std::string text(const std::vector<Stamp>& dates) {
    std::string all;
    for (const auto one : dates) {
        const auto date = native_calendar::native_civil_date(one);
        all += ' ' + std::to_string(date.day) + '.' + std::to_string(date.month) + '.';
    }
    return all.empty() ? " none" : all;
}

std::string text(const Shown& shown, bool counted) {
    return "bars " + std::to_string(shown.first) + " to " + std::to_string(shown.last)
        + (counted ? ", its bar number " + std::to_string(shown.bars) : "");
}

bool check(const Case& run) {
    const auto& market = run.market;
    const auto at = [&](Stamp date, int minutes) { return (date * 1440 - market.ahead_of_utc + minutes) * 60'000; };
    const auto trades = [&](Stamp date) {
        return weekday(date) < 5 && std::find(run.off.begin(), run.off.end(), date) == run.off.end();
    };
    // The first weekday of the week or the month that holds a date.
    const auto first_weekday = [&](Stamp date) {
        const int month = month_of(date);
        while (run.weeks ? weekday(date) > 0 : month_of(date - 1) == month) --date;
        while (weekday(date) > 4) ++date;
        return date;
    };
    std::vector<Bar> hours, bars;
    struct Day {
        Stamp date, first, last;  // the numbers of its first bar of an hour and of its last one
        std::size_t chart_bar;
    };
    std::vector<Day> days;
    const Stamp chart_ends = run.weeks ? on(4, 25) : on(4, 30);
    for (auto date = first_date, held = Stamp{-1}; date <= last_date; ++date) {
        if (!trades(date)) continue;
        auto evening = date - 1;
        while (market.on_friday && !trades(evening)) --evening;
        const auto row = [&](Stamp ms) {
            const auto number = static_cast<double>(hours.size() + 1);
            hours.push_back({number, number, number, number, 1, ms});
        };
        const auto first = static_cast<Stamp>(hours.size() + 1);
        for (int minute = 0; minute < market.night; minute += 60) row(at(evening, market.evening + minute));
        for (int minute = market.opens; minute < market.closes; minute += 60) row(at(date, minute));
        const auto last = static_cast<Stamp>(hours.size());
        const auto begins = first_weekday(date);
        if (date <= chart_ends && std::exchange(held, begins) != begins) {
            const auto price = static_cast<double>(first);
            bars.push_back({price, price, price, price, 1,
                            run.stamped == Stamped::opening ? at(evening, market.evening)
                                : at(run.stamped == Stamped::first_traded ? date : begins, 0)});
        }
        if (date <= chart_ends) bars.back().high = bars.back().close = static_cast<double>(last);
        days.push_back({date, first, last, date <= chart_ends ? bars.size() - 1 : bars.size()});
    }

    const std::string chart = run.weeks ? "1W" : "1M";
    const auto name = std::string("[") + market.hours + ", " + chart + " stamped "
        + stamped_names[static_cast<int>(run.stamped)] + ", off:" + text(run.off)
        + (run.off.empty() ? "" : run.told ? ", told" : ", nobody told") + "] ";
    Script script(market);
    bool ready = script.set_aux_security_feed(hours.data(), static_cast<int>(hours.size()), "60");
    for (const auto one : run.told ? run.off : std::vector<Stamp>{}) {
        const auto date = native_calendar::native_civil_date(one);
        ready = ready && script.add_session_holiday(static_cast<int>(date.year * 10000 + date.month * 100 + date.day));
    }
    if (ready) script.run(bars.data(), static_cast<int>(bars.size()), chart, chart);
    if (!ready || !script.last_error().empty() || script.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << bars.size() << " chart bars without an error, got "
                  << script.reads.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t bar = 0; bar < bars.size(); ++bar) {
        const auto opening = std::find_if(days.begin(), days.end(),
                                          [&](const Day& day) { return day.chart_bar == bar; });
        auto behind = opening;
        while (behind != days.end() && behind->chart_bar == bar) ++behind;
        const auto& closing = behind[-1];
        // The month in which the chart bar opens, as far as the chart goes.
        const auto same_month = [&](const Day& day) {
            return month_of(day.date) == month_of(opening->date) && day.chart_bar < bars.size();
        };
        auto month_first = opening, month_last = opening;
        while (month_first != days.begin() && same_month(month_first[-1])) --month_first;
        while (month_last + 1 != days.end() && same_month(month_last[1])) ++month_last;
        // A week opens on the weekday that it is stamped with, also without a bar on it. If nobody told the run that
        // this was a day off, the newest day at that opening is the one before. If it opens on Friday's evening, the
        // next day has begun by then.
        const bool opens_on_day_off = run.stamped == Stamped::first_weekday && !run.told && !market.on_friday
            && !trades(first_weekday(opening->date));
        const auto& ahead = opens_on_day_off ? opening[-1] : *opening;
        const Shown right[]{{closing.first, closing.last, static_cast<int>(behind - days.begin())},
                            {ahead.first, ahead.last, 0},
                            {month_first->first, month_last->last, 0}};
        for (std::size_t i = 0; i < 2 * std::size(requests); ++i) {
            const auto place = i % std::size(requests);
            if (!run.weeks && place == 2) continue;  // months on a chart of months are its own bars
            auto got = script.reads[bar][i];
            if (place) got.bars = 0;  // with lookahead a bar comes ahead of the chart bar that opens in it
            if (got == right[place]) continue;
            ok = false;
            std::cerr << "FAIL " << name << requests[place].name << (i < std::size(requests) ? "" : ", made in the run")
                      << ", chart bar " << bar + 1 << ": expected " << text(right[place], !place) << ", got "
                      << text(got, !place) << '\n';
        }
    }
    return ok;
}
}  // namespace

int main() {
    // Days off at the end of a week, of a month and of both, at the beginning of a week, two in a row over a weekend,
    // inside a week, and none.
    const std::vector<std::vector<Stamp>> days_off{{on(3, 14)}, {on(3, 31)}, {on(2, 28)}, {on(3, 17)},
                                                   {on(3, 14), on(3, 17)}, {on(3, 12)}, {}};
    bool ok = true;
    for (const auto& market : markets)
        for (const auto& off : days_off)
            for (const bool told : {false, true})
                for (const bool weeks : {true, false})
                    for (const Stamped stamped : {Stamped::first_weekday, Stamped::first_traded, Stamped::opening})
                        if (!told || !off.empty()) ok &= check({market, off, told, weeks, stamped});
    return ok ? 0 : 1;
}
