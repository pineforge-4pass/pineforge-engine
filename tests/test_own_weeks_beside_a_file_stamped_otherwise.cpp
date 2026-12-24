#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A chart of its own weekly or monthly bars and the exchange's bars of that length beside it, each with stamps of its
// own: at the opening, an hour ahead of it, or at midnight, by the exchange's clock or by UTC. "A daily, weekly or
// monthly bar stamped at midnight carries only a date" (docs/pages/timeframes.md), and between two sessions a stamp
// "counts for the session that opens next" (docs/pages/mtf.md). So a row of the chart and a bar on file belong together
// by their weeks, not by their stamps. A request for the chart's own timeframe that the script makes while it runs
// shows on each chart bar the exchange's prices of that very week, with lookahead and without, never those of the next
// one or of the one before, and it has each week once. A request that is written in the script shows the same week,
// with lookahead and without.
//
// The run can also join such weeks or months into a longer chart, as "1W" into "2W". A request for the single ones,
// made while it runs, has each of them once there, too. The first one on file is that of the first row, and none from
// before the chart, wherever its stamp lies. Twice in the request it would count twice in an average of its bars. On
// each chart bar it shows "with lookahead on the one at the chart bar's opening, with lookahead off the last"
// (docs/pages/mtf.md). So with lookahead the last chart bar has only the first of its own.
//
// The exchange's file can also stamp each week at the last close in front of it, Friday's at 17:00. By the hours that
// stamp lies in the week which ends there, and a file of weeks stamped at their own closes has the same stamps. In that
// one each closes nearer to the chart bar that ends there than it opens to the next one: "where the prices of the run's
// own bars show it, the bar is that of the day, the week or the month that ends there" (docs/pages/mtf.md). So it shows
// the exchange's prices of that week. In a file of last closes each opens nearer to the chart bar behind its stamp than
// it closes to the one before. By the hours the stamp is still of the week before, behind a weekend, and so the chart's
// bars alone tell it, if they stand at their openings or behind them. A request that is made during the run shows the
// exchange's prices there from the second chart bar on, for they "go first" (docs/pages/mtf.md). The first one has none
// in front of it that could tell, and it shows the chart's own bar: "each chart bar reads itself" (docs/pages/mtf.md).
// So does each where nothing tells it. A written one with lookahead reads the file up to the chart bar, and it shows no
// later week either. Where the hours never close, such a stamp can't be told from one inside the week in front, and
// there the written one without lookahead isn't asked.
//
// A market can open again on the date of its last close: a future at 18:00 on the last day of a month, and one whose
// night stands in front of the day at 15:00 on a Friday, for Monday. Then that close lies on the date with which the
// data of the chart begin. The bar on file with this stamp is the first chart bar's own, and none from before it: the
// request has each week or month once, from the first one on. In a file of own closes it is the bar before the chart's
// first one, and the request keeps it. The opening price tells the two apart.
//
// The dates and the prices are made up. A week trades at its number, and the exchange's bar closes a quarter higher.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day = 1440 * minute;

struct Market {
    const char *hours, *zone;
    int clock, opens, closes;  // in minutes: the winter's clock from UTC, the others from the date's midnight
    bool on_friday = false;    // whether a Monday opens on Friday's evening
};
constexpr Market markets[]{{"0930-1600:23456", "America/New_York", -300, 570, 960},
                           {"1700-1600:23456", "America/Chicago", -360, -420, 960},
                           {"1800-1700:23456", "America/New_York", -300, -360, 1020},
                           {"0845-1346:23456", "Asia/Taipei", 480, 525, 826}},
    never_closed{"24x7", "UTC", 0, 0, 1260}, without_break{"1700-1700", "America/New_York", -300, -420, 1020},
    night_in_front{"1500-0500,0845-1345", "Asia/Taipei", 480, -540, 825, true};

enum Stamped {
    at_the_opening, an_hour_ahead, at_midnight, at_midnight_by_utc, at_the_close_before, at_its_own_close,
    at_sundays_midnight, at_sundays_midnight_by_utc
};
constexpr const char* stamp_names[]{"at the opening", "an hour ahead of it", "at midnight", "at midnight by UTC",
                                    "at the last close in front", "at its own close", "at Sunday's midnight",
                                    "at Sunday's midnight by UTC"};

// The first dates of the bars on file. The chart has the ones from `first` to `last`, counted from 1.
struct Period {
    const char* timeframe;
    std::vector<Stamp> dates;
    int first, last;
};

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    std::vector<Bar> shown;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete) shown.push_back(bar); }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::string timeframe, wrong;  // the first wrong bar of each request
    int number;                    // of the chart bar
    Bar written[2]{};              // without lookahead and with it
    const bool from_first;         // whether the written ones have the first chart bar's week
    const bool own_closes;         // whether the file has the stamps of its own closes. Then these aren't asked
    const int from_file;           // the first chart bar whose ones made during the run have the exchange's prices
    const bool closes;             // whether the market does

    // expectation corrected: the chart's own price -> the exchange's in a file of own closes, because the closes of the
    // chart's bars show now which week such a bar is, and in one of last closes behind a weekend, because the openings
    // of these bars show it.
    Script(const Market& market, const Period& period, bool first_too, Stamped file, int on_file)
        : timeframe(period.timeframe), number(period.first), from_first(first_too),
          own_closes(file == at_its_own_close), from_file(on_file),
          closes(&market != &never_closed), bars(own_closes ? 1u : 0u) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }

private:
    bool said[4]{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const int id : {0, 1}) register_security_eval(id, timeframe, input_tf_, id == 1, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) written[id] = bar;
    }
    void note(int request, const char* name, const Bar& got, std::size_t shown, std::size_t wanted) {
        const double close = number + (request < 2 && number < from_file ? 0 : 0.25);
        if (said[request] || (got.open == number && got.close == close && shown == wanted)) return;
        said[request] = true;
        wrong += std::string("\n     the one ") + name + ", on the chart bar " + std::to_string(number)
            + ": expected this bar up to " + std::to_string(close) + " as number " + std::to_string(wanted) + ", got "
            + std::to_string(got.open) + " to " + std::to_string(got.close) + " as number " + std::to_string(shown);
    }
    void on_source_bar(const Bar& chart) override {
        number = static_cast<int>(chart.close);
        auto& service = runtime_contexts();
        const bool on_first = std::exchange(first, false);
        for (const bool ahead : {false, true}) {
            const auto handle = service.get_or_create({ahead ? 2u : 1u, timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe, ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            const auto& shown = dynamic_cast<Made&>(service.published(handle)).shown;
            note(ahead ? 1 : 0, ahead ? "made during the run with lookahead" : "made during the run",
                 shown.empty() ? Bar{} : shown.back(), shown.size(), bars + 1);
        }
        ++bars;
        if (own_closes || (on_first && !from_first)) return;
        if (closes) note(2, "written in the script", written[0], 0, 0);
        note(3, "written in the script with lookahead", written[1], 0, 0);
    }
    std::size_t bars;  // of the requests made during the run so far
    bool first = true;
};

Stamp stamp_of(const Market& market, Stamp date, Stamped stamped) {
    const Stamp by_utc = date * day, midnight = by_utc - market.clock * minute;
    // Each of these dates is a weekday, and Friday is the last one in front of a Monday. Day 0 is a Thursday.
    const Stamp weekend = (date + 3) % 7 == 0 ? 2 * day : 0;
    if (stamped == at_midnight_by_utc) return by_utc;
    if (stamped == at_sundays_midnight_by_utc) return by_utc - day;
    if (stamped == at_sundays_midnight) return midnight - day;
    if (stamped == at_the_close_before) return midnight - day - weekend + market.closes * minute;
    return stamped == at_midnight ? midnight : midnight - (market.on_friday ? weekend : 0)
        + (market.opens - (stamped == an_hour_ahead ? 60 : 0)) * minute;
}

bool check(const Market& market, const Period& period, Stamped rows_stamped, Stamped file_stamped) {
    const auto stamp = [&](std::size_t at, Stamped stamped) { return stamp_of(market, period.dates[at], stamped); };
    std::vector<Bar> rows, file;
    const bool own_closes = file_stamped == at_its_own_close;  // each is the last one in front of the next bar
    for (std::size_t at = 0; at < period.dates.size(); ++at) {
        const int number = static_cast<int>(at) + 1;
        const double price = number;
        if (!own_closes || at + 1 < period.dates.size())
            file.push_back({price, price + 0.5, price, price + 0.25, 10,
                            own_closes ? stamp(at + 1, at_the_close_before) : stamp(at, file_stamped)});
        if (number >= period.first && number <= period.last)
            rows.push_back({price, price, price, price, 1, stamp(at, rows_stamped)});
    }
    // The data of a written request begin with the first chart bar. A stamp on file can lie ahead of that.
    const auto first = static_cast<std::size_t>(period.first) - 1;
    // Whether the chart's bars tell whose a last close is. A night on Friday's evening is of the next week already.
    const bool monday = (period.dates[first + 1] + 3) % 7 == 0;
    const bool told = monday && !market.on_friday && &market != &never_closed
        && stamp(first, rows_stamped) >= stamp(first, at_the_opening);
    const int on_file = file_stamped != at_the_close_before ? period.first : period.first + (told ? 1 : 99);
    Script script(market, period, stamp(first, file_stamped) >= stamp(first, rows_stamped), file_stamped, on_file);
    const bool taken = script.set_native_security_feed(period.timeframe, file.data(), static_cast<int>(file.size()));
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), period.timeframe, period.timeframe);
    if (taken && script.last_error().empty() && script.wrong.empty() && script.number == period.last) return true;
    std::cerr << "FAIL [" << market.hours << ", the chart's \"" << period.timeframe << "\" "
              << stamp_names[rows_stamped] << ", the file's " << stamp_names[file_stamped] << "] '"
              << script.last_error() << "'" << script.wrong << '\n';
    return false;
}

struct Longer final : source::PineStrategyHost {
    std::vector<Bar> shown[2];  // all that the requests have had by the last chart bar, without lookahead and with it

    Longer(const Market& market, const char* asked) : timeframe(asked) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override { security_eval_states_.clear(); }
    void evaluate_security(int, const Bar&, bool) override {}
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (const bool ahead : {false, true}) {
            const auto handle = service.get_or_create({ahead ? 2u : 1u, timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe, ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown[ahead ? 1 : 0] = dynamic_cast<Made&>(service.published(handle)).shown;
        }
    }

    const std::string timeframe;
};

// On a chart whose bars hold `each` of these, and which ends with the bar `last`.
bool check_longer(const Market& market, const Period& period, int each, int last, Stamped rows_stamped,
                  Stamped file_stamped) {
    const auto chart = std::to_string(each) + period.timeframe;
    std::vector<Bar> rows, file;
    for (std::size_t at = 0; at < period.dates.size(); ++at) {
        const int number = static_cast<int>(at) + 1;
        const double price = number;
        file.push_back({price, price + 0.5, price, price + 0.25, 10, stamp_of(market, period.dates[at], file_stamped)});
        if (number >= period.first && number <= last)
            rows.push_back({price, price, price, price, 1, stamp_of(market, period.dates[at], rows_stamped)});
    }
    Longer script(market, period.timeframe);
    const bool taken = script.set_native_security_feed(period.timeframe, file.data(), static_cast<int>(file.size()));
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), period.timeframe, chart);
    std::string wrong;
    for (const bool ahead : {false, true}) {
        const auto& shown = script.shown[ahead ? 1 : 0];
        const auto wanted = rows.size() - (ahead ? static_cast<std::size_t>(each) - 1 : 0);
        bool right = shown.size() == wanted;
        std::string closes;
        for (std::size_t i = 0; i < shown.size(); ++i) {
            right = right && shown[i].close == rows[i].close + 0.25;
            closes += ' ' + std::to_string(shown[i].close);
        }
        if (!right) wrong += std::string("\n     the one made during the run") + (ahead ? " with lookahead" : "")
            + ": expected each of " + std::to_string(wanted) + " bars once, from "
            + std::to_string(rows.front().close + 0.25) + " on, got" + closes;
    }
    if (taken && script.last_error().empty() && wrong.empty()) return true;
    std::cerr << "FAIL [" << market.hours << ", a chart of \"" << chart << "\" of \"" << period.timeframe << "\" rows "
              << stamp_names[rows_stamped] << ", the file's " << stamp_names[file_stamped] << "] '"
              << script.last_error() << "'" << wrong << '\n';
    return false;
}
}  // namespace

int main() {
    Period weeks{"W", {}, 3, 7}, months{"M", {}, 2, 3};
    // Mondays, and the first weekdays of four months, all by the winter's clock.
    for (int week = 0; week < 9; ++week)
        weeks.dates.push_back(native_calendar::native_civil_days(2030, 1, 7) + 7 * week);
    months.dates = {native_calendar::native_civil_days(2029, 12, 3), native_calendar::native_civil_days(2030, 1, 1),
                    native_calendar::native_civil_days(2030, 2, 1), native_calendar::native_civil_days(2030, 3, 1)};
    bool ok = true;
    for (const Market& market : markets)
        for (const Stamped rows : {at_the_opening, an_hour_ahead, at_midnight, at_midnight_by_utc})
            for (const Stamped file :
                 {at_the_opening, an_hour_ahead, at_midnight, at_midnight_by_utc, at_the_close_before}) {
                ok &= check(market, weeks, rows, file);
                // An hour ahead of its opening another month can close, and then the row can be that one's.
                if (rows != an_hour_ahead && file != an_hour_ahead) ok &= check(market, months, rows, file);
                if (rows == an_hour_ahead || file == at_the_close_before) continue;
                // The data of a request begin at midnight by UTC. East of Greenwich that hour ahead can be the date
                // before, and then the first week keeps the prices of its rows.
                if (file != an_hour_ahead || market.clock < 0) ok &= check_longer(market, weeks, 2, 8, rows, file);
                if (file != an_hour_ahead) ok &= check_longer(market, months, 3, 4, rows, file);
            }
    for (const Period* const period : {&weeks, &months}) {
        ok &= check(never_closed, *period, at_the_opening, at_the_close_before);
        for (const Stamped rows : {at_the_opening, at_midnight, at_midnight_by_utc})
            for (const Stamped file :
                 {at_the_opening, at_midnight, at_midnight_by_utc, at_the_close_before, at_its_own_close})
                ok &= check(night_in_front, *period, rows, file);
    }
    // Without a break between two days a week that opens on Sunday's evening can carry that Sunday's date.
    for (const Stamped rows : {at_sundays_midnight, at_sundays_midnight_by_utc})
        ok &= check(without_break, weeks, rows, at_the_opening);
    return ok ? 0 : 1;
}
