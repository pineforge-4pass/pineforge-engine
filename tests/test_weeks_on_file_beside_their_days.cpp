#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A chart of weeks or months can be run from the exchange's own weekly or monthly bars, with its daily ones beside them
// as an auxiliary feed. A file stamps its bars at the opening of the first day, or at midnight of its date, by the
// exchange's clock or by UTC, and the two files can differ in that. Where a day opens on the evening before, such a
// date lies behind that opening, for a week as for its first day. Midnight can lie ahead of it, too, as that of a
// share's day from 9:30 on, or in UTC as at 18:00 where a list of all trading days opens a Monday on Sunday at 19:00.
// The days can also be stamped at their own closes, and the weeks at the last one before them, as at Friday's. Of the
// requested bars that lie in a chart bar the script sees "with lookahead on the one at the chart bar's opening, with
// lookahead off the last" (docs/pages/mtf.md). So a requested day is the first one of the week or the month with
// lookahead and its last one without, whether the script's text names it or the script makes the request while it
// runs. Two openings go by their times: "one that opens at 04:00 shows the last day before it", if the days are
// stamped at 9:30. But a day stamped at 4:00 is of the week that is stamped at 9:30 on the same date. Beside a chart
// of weeks the daily file goes on for one week more, and none of its days show. The dates and the prices are made up:
// the days count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp first_monday = native_calendar::native_civil_days(2031, 3, 3);  // the first weekday of its month
constexpr int weeks = 14;

struct Market {
    const char *hours, *zone;
    int behind_utc;  // in hours
    int opens;       // in minutes from midnight of the evening before the date
    bool friday;     // whether a Monday opens on Friday's evening instead of Sunday's
    int closes = 0;  // where a list names all trading days, in minutes from midnight of the date
    bool summer_time = false;  // whether the clock goes an hour ahead on the first Sunday, at two in the morning

    Stamp at(Stamp date, int minutes) const {
        const Stamp clock = date * 1440 + minutes, change = (first_monday + 6) * 1440 + 120;
        return (clock + (behind_utc - (summer_time && clock >= change ? 1 : 0)) * 60) * 60'000;
    }
    Stamp opening(Stamp date) const {
        const bool monday = (date - first_monday) % 7 == 0;
        return at(date - (friday && monday ? 3 : 1), opens);
    }
};
constexpr Market markets[]{{"1800-1700", "Etc/GMT+5", 5, 1080, false},
                           {"1700-1700", "Etc/GMT+5", 5, 1020, false},
                           {"1700-0100,0900-1500:23456", "UTC", 0, 1020, true},
                           {"1500-0500,0845-1345", "Etc/GMT-8", -8, 900, true},
                           {"1900-0745,0830-1320:23456", "Etc/GMT+6", 6, 1140, false, 800},
                           {"1900-0745,0830-1320:23456", "America/Chicago", 6, 1140, false, 0, true},
                           {"0930-1600", "Etc/GMT+5", 5, 1440 + 570, false}};

constexpr Market early{"0400-2000", "Etc/GMT+5", 5, 1440 + 240, false};

enum class Stamped { opening, own_midnight, utc_midnight, own_close, last_close, half_past_nine };
constexpr const char* stamp_names[]{"their opening", "midnight of the exchange", "midnight in UTC", "their own close",
                                    "the last close before them", "9:30"};
constexpr int five_in_the_afternoon = 1020;  // where the days of the first two markets end
Stamp stamp_of(const Market& market, Stamped stamped, Stamp date) {
    if (stamped == Stamped::half_past_nine) return market.at(date, 570);
    if (stamped == Stamped::own_close) return market.at(date, five_in_the_afternoon);
    if (stamped == Stamped::last_close)
        return market.at(date - ((date - first_monday) % 7 == 0 ? 3 : 1), five_in_the_afternoon);
    return stamped == Stamped::opening ? market.opening(date)
        : stamped == Stamped::own_midnight ? market.at(date, 0) : date * 86'400'000;
}

constexpr const char* requests[]{"in the script's text, lookahead", "in the script's text",
                                 "made while it runs, lookahead", "made while it runs"};

// What a compiled script builds for a request that is made while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    int day = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) day = static_cast<int>(bar.close);
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<std::array<int, 4>> looks;  // by chart bar: the day that each request shows

    explicit Script(const Market& market) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type("futures");
        runtime_contexts().enable_history();
    }

private:
    int made(bool ahead) {
        auto& service = runtime_contexts();
        const std::uint64_t place = ahead ? 2 : 3;
        const auto handle = service.get_or_create({place, "D", service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor("D", ahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).day;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const bool ahead : {true, false}) register_security_eval(ahead ? 0 : 1, "D", input_tf_, ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 0) known_[static_cast<std::size_t>(id)] = static_cast<int>(bar.close);
    }
    void on_source_bar(const Bar&) override { looks.push_back({known_[0], known_[1], made(true), made(false)}); }

    std::array<int, 2> known_{};
};

bool check(const Market& market, Stamped stamped, Stamped days_stamped, bool months) {
    std::vector<Bar> on_file, days;
    std::vector<SessionDates::value_type> list;
    Stamp held = -1;  // the week or the month of the newest bar on file
    const Stamp behind = first_monday + weeks * 7;  // the first date behind the chart
    for (Stamp date = first_monday; date < behind + (months ? 0 : 7); ++date) {
        if ((date - first_monday) % 7 > 4) continue;
        const Stamp period = months ? native_calendar::native_civil_date(date).month : (date - first_monday) / 7;
        const double price = static_cast<double>(days.size() + 1);
        days.push_back({price, price, price, price, 1, stamp_of(market, days_stamped, date)});
        list.emplace_back(market.opening(date), market.at(date, market.closes));
        if (date >= behind) continue;
        if (std::exchange(held, period) != period)
            on_file.push_back({price, price, price, price, 1, stamp_of(market, stamped, date)});
        on_file.back().high = on_file.back().close = price;
    }
    Script script(market);
    const std::string chart = months ? "1M" : "1W";
    const auto name = std::string(market.hours) + ", a chart of " + chart + ", stamped at "
        + stamp_names[static_cast<int>(stamped)] + ", days at " + stamp_names[static_cast<int>(days_stamped)];
    if ((!market.closes || script.set_symbol_calendar(list))
        && script.set_aux_security_feed(days.data(), static_cast<int>(days.size()), "1D"))
        script.run(on_file.data(), static_cast<int>(on_file.size()), chart, chart);
    if (!script.last_error().empty() || script.looks.size() != on_file.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << on_file.size() << " bars and no error, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const int shown = days_stamped == Stamped::half_past_nine ? -1 : 0;  // from the first day on, with lookahead
    for (std::size_t bar = 0; bar < script.looks.size(); ++bar)
        for (std::size_t request = 0; request < std::size(requests); ++request) {
            const int want = static_cast<int>(request % 2 == 0 ? on_file[bar].open + shown : on_file[bar].close);
            const int got = script.looks[bar][request];
            if (got == want) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] " << requests[request] << ", bar " << bar + 1 << ": expected day "
                      << want << ", got " << got << '\n';
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    const auto kinds = {Stamped::opening, Stamped::own_midnight, Stamped::utc_midnight};
    for (const Market& market : markets)
        for (const Stamped stamped : kinds)
            for (const Stamped days_stamped : kinds)
                for (const bool months : {false, true}) ok &= check(market, stamped, days_stamped, months);
    for (const Market& market : {markets[0], markets[1]})
        for (const Stamped days_stamped : {Stamped::own_close, Stamped::last_close})
            ok &= check(market, Stamped::last_close, days_stamped, false);
    for (const bool months : {false, true}) {
        ok &= check(early, Stamped::opening, Stamped::half_past_nine, months);
        ok &= check(early, Stamped::half_past_nine, Stamped::opening, months);
    }
    return ok ? 0 : 1;
}
