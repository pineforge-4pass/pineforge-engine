#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// At UTC+8 a trading day can begin with a night that ends hours ahead of the day, as with 1500-0500,0845-1345. A file
// that cuts its weeks and months at 0:00 UTC cuts them between the two then. On the chart a Friday's night is a part of
// Monday's day, but such a week still has it. "Each of them then goes on into the next session", and on a chart of days
// "each week or month comes with the day in which it ends" (docs/pages/mtf.md). Such weeks came with Friday's day and
// showed the price with which the night ended hours later, and so did a month in front of its last night. With
// lookahead Monday's day, which opens on Friday's evening, showed the week behind its night.
//
// Nobody tells the run of the days off here. The night in front of a single one is part of the next day on the chart.
// The week or the month that has it is over with that day. In front of a long break the night is a day of its own on
// the chart, and the first day behind the break has none. So this stamp cuts nothing: the week before is over with that
// night, and with lookahead the next one shows on its own first day.
//
// A file at the same stamps can have whole weeks and months all the same, each with its own dates. It comes with the
// last of them, also if its prices are those of another source, or its openings and closes are the exchange's own. Its
// highs and lows don't have to be those of the days then, but no stamp divides the high of a day from its low.
//
// The prices are made up. They rise for three months and fall for three, to and fro from hour to hour, and jump over
// each pause. No two hours have the same one. A bar on file is right if it is the last one that is over with the chart
// bar, or with lookahead the one in which the chart bar opens.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp day_ms = 86'400'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2029, month, day); }
constexpr Stamp first_date = on(1, 1), last_date = on(12, 28);  // a Monday and a Friday
constexpr int weekday(Stamp date) { return static_cast<int>((date - first_date + 7) % 7); }  // Monday is 0

constexpr const char *night_and_day = "1500-0500,0845-1345", *utc_8 = "Etc/GMT-8";
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + minutes - 480) * 60'000; }

// Those of the chart's days, or all 0.02 higher, or the opening and the close 0.01 beside those of the days.
enum class Prices { days, higher, own_ends };
constexpr const char* price_names[]{"", ", prices 0.02 higher", ", openings and closes of its own"};

struct Scene {
    bool cut;       // each week and month lasts from its stamp to the next one, else it has its own dates
    bool days_off;
    Prices prices;  // on file
    bool by_date;   // the chart's days are stamped at 0:00 UTC of their dates, else where they open
};

// A Monday, the first day of a month, and one that is both. And a break, up to the first Monday of a month.
bool is_off(Stamp date) {
    return date == on(3, 5) || date == on(5, 1) || date == on(10, 1) || (on(8, 23) <= date && date <= on(8, 31));
}

struct Hour {
    Stamp opens, date;  // the date is that of its day on the chart
    double price;
};

std::vector<Hour> trade(const Scene& scene) {
    std::vector<Hour> hours;
    int k = 0;
    const auto go_on = [&](Stamp date, int from, int count, int jump, Stamp of) {
        k += jump;
        for (int i = 0; i < count; ++i, ++k)
            hours.push_back({at(date, from + 60 * i), of, 1000 + std::abs((k + k % 2 * 8) % 8000 - 4000) + k / 1e5});
    };
    Stamp before = first_date - 3;  // the last date that traded
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (weekday(date) > 4 || (scene.days_off && is_off(date))) continue;
        // The night from 15:00 on, in front of the break a Wednesday's, and the day from 8:45 on.
        go_on(before, 900, 14, 3, date - before > 7 ? before + 1 : date);
        go_on(date, 525, 5, 40, date);
        before = date;
    }
    return hours;
}

// Hours that are joined into bars, and by hour the bar that holds it.
struct Joined {
    std::vector<Bar> bars;
    std::vector<std::size_t> holds;
};
template<class DateOf, class StampOf>
Joined join(const std::vector<Hour>& hours, const DateOf& date_of, const StampOf& stamp_of) {
    Joined made;
    std::optional<Stamp> last;
    for (const Hour& hour : hours) {
        const auto price = hour.price;
        const auto date = date_of(hour);
        if (last != date) made.bars.push_back({price, price, price, price, 0, stamp_of(hour, date)});
        last = date;
        Bar& bar = made.bars.back();
        bar.high = std::max(bar.high, price);
        bar.low = std::min(bar.low, price);
        bar.close = price;
        bar.volume += 1;
        made.holds.push_back(made.bars.size() - 1);
    }
    return made;
}

Joined on_file(char unit, const std::vector<Hour>& hours, const Scene& scene) {
    const auto first_of = [&](const Hour& hour) {
        const Stamp date = scene.cut ? hour.opens / day_ms : hour.date;
        return unit == 'W' ? date - weekday(date) : date - native_calendar::native_civil_date(date).day + 1;
    };
    auto file = join(hours, first_of, [](const Hour&, Stamp first) { return first * day_ms; });
    for (Bar& bar : file.bars) {
        if (scene.prices == Prices::higher)
            for (double* const price : {&bar.open, &bar.high, &bar.low, &bar.close}) *price += 0.02;
        if (scene.prices != Prices::own_ends) continue;
        // Such a price can lie above or below all others of the bar.
        bar.open -= 0.01;
        bar.close += 0.01;
        bar.high = std::max(bar.high, bar.close);
        bar.low = std::min(bar.low, bar.open);
    }
    return file;
}

constexpr std::size_t requests = 8;
constexpr char unit_of(std::size_t request) { return request % 2 ? 'M' : 'W'; }
constexpr bool ahead(std::size_t request) { return request % 4 > 1; }
constexpr bool made(std::size_t request) { return request > 3; }

struct Script final : source::PineStrategyHost {
    std::vector<std::array<double, requests>> shown;  // by chart bar the closes that it reads

    Script() {
        set_syminfo_type("futures");
        set_syminfo_timezone(utc_8);
        set_syminfo_session(night_and_day);
        runtime_contexts().enable_history();
    }

private:
    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        double shown = 0;
        explicit Made(source::PineRuntimeSecurityCursor given) : cursor(std::move(given)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) shown = bar.close;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !made(i); ++i)
            register_security_eval(static_cast<int>(i), std::string(1, unit_of(i)), input_tf_, ahead(i), false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto i = static_cast<std::size_t>(id);
        if (complete || ahead(i)) now_[i] = bar.close;
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < requests; ++i) {
            if (!made(i)) continue;
            const std::string timeframe(1, unit_of(i));
            const auto handle = service.get_or_create({i, timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe, ahead(i), false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[i] = dynamic_cast<const Made&>(service.published(handle)).shown;
        }
        shown.push_back(now_);
    }

    std::array<double, requests> now_{};
};

bool check(const Scene& scene) {
    const auto hours = trade(scene);
    const auto chart = join(hours, [](const Hour& hour) { return hour.date; }, [&](const Hour& hour, Stamp date) {
        return scene.by_date ? date * day_ms : hour.opens;
    });
    const auto weeks = on_file('W', hours, scene), months = on_file('M', hours, scene);
    const auto name = std::string(scene.cut ? "cut" : "with their own dates")
        + (scene.days_off ? ", days off that nobody told" : "") + price_names[static_cast<int>(scene.prices)]
        + (scene.by_date ? ", days stamped at 0:00 UTC" : ", days stamped where they open");
    Script script;
    const auto count = [](const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); };
    if (script.set_native_security_feed("W", weeks.bars.data(), count(weeks.bars))
        && script.set_native_security_feed("M", months.bars.data(), count(months.bars)))
        script.run(chart.bars.data(), count(chart.bars), "1D", "1D");
    if (!script.last_error().empty() || script.shown.size() != chart.bars.size()) {
        std::cerr << "NOT PLAYED [" << name << "]: " << script.shown.size() << " chart bars of " << chart.bars.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < requests; ++i) {
        const auto& file = unit_of(i) == 'W' ? weeks : months;
        std::size_t wrong = 0;
        for (std::size_t first = 0, last = 0; first < hours.size(); first = last + 1) {
            const auto day = chart.holds[first];
            for (last = first; last + 1 < hours.size() && chart.holds[last + 1] == day;) ++last;
            if (last + 1 == hours.size()) break;  // nothing tells whether the bar goes on with which the data end
            const bool over = file.holds[last] != file.holds[last + 1];
            const auto its = ahead(i) ? file.holds[first] : file.holds[last] + over;  // one too many without lookahead
            // The data begin inside the first bar on file and end inside the last one.
            if (its < (ahead(i) ? 1u : 2u) || its + 1 == file.bars.size() + !ahead(i)) continue;
            const Bar& right = file.bars[its - !ahead(i)];
            const auto got = script.shown[day][i];
            if (got == right.close || wrong++) continue;
            std::cerr << "FAIL [" << name << "] \"" << unit_of(i) << '"' << (ahead(i) ? " with lookahead" : "")
                      << (made(i) ? ", made while it runs," : "") << " on chart bar " << day + 1
                      << ": expected the bar that closes at " << right.close << ", got " << got;
        }
        if (wrong) std::cerr << "; wrong on " << wrong << " chart bars\n";
        ok &= !wrong;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool by_date : {true, false}) {
        ok &= check({true, true, Prices::days, by_date});
        for (const bool cut : {true, false})
            for (const Prices prices : {Prices::days, Prices::higher, Prices::own_ends})
                ok &= check({cut, false, prices, by_date});
    }
    return ok ? 0 : 1;
}
