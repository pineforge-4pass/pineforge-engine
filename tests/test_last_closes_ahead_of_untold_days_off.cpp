#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A file can stamp each week or month at the last close before it, and the prices of an auxiliary feed tell the run so.
// "The run needn't know a day off or an early close for that" (docs/pages/mtf.md). If the last day of a week was off,
// the next one is stamped a day earlier. By the hours the day behind this stamp is the one that was off, a day of the
// week in front. But each bar on file is a week or a month of its own. So the run joins them into the same chart bars
// as if the file had stamped their openings, each with its own days, and a request makes the same longer bars of them.
//
// Between two bars a whole week can be off as well, right behind a Friday off. The stamp behind a bar shows then which
// week it is. The newest bar on file has none behind it, and here it lies right behind a day off, too.
//
// The dates and the prices are made up: the days count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2028, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr Stamp monday = on(1, 3);  // the first one of the year, from which the calendar counts two weeks

// The last day of two weeks, the last one of a quarter, and a Friday with the whole week behind it, the second of two.
// Then the day in front of the last week that is played, and that in front of the last month.
constexpr bool off(Stamp date) {
    return date == on(3, 10) || date == on(3, 31) || (on(4, 14) <= date && date <= on(4, 21)) || date == on(4, 28)
        || date == on(8, 31);
}

struct Market {
    const char *hours, *zone;
    int behind_utc;  // in minutes
    int opens;       // in minutes from midnight of the evening before the date
    int closes;      // in minutes from midnight of the date
    bool friday;     // whether a Monday opens on Friday's evening instead of Sunday's

    Stamp at(Stamp date, int minutes) const { return (date * 1440 + behind_utc + minutes) * 60'000; }
    Stamp opening(Stamp date) const { return at(date - (friday && weekday(date) == 0 ? 3 : 1), opens); }
};
constexpr Market markets[]{{"1800-1700", "Etc/GMT+5", 300, 1080, 1020, false},
                           {"1700-1700", "Etc/GMT+5", 300, 1020, 1020, false},
                           {"1500-0500,0845-1345", "Etc/GMT-8", -480, 900, 825, true},
                           {"0930-1600", "Etc/GMT+5", 300, 1440 + 570, 960, false}};

enum class Stamped { opening, own_close, last_close };
constexpr const char* stamp_names[]{"at their openings", "at their own closes", "at the last closes before them"};

// A chart of `timeframe`, from bars of `rows` on file. It ends with a Friday, and its last bar is over then.
struct Chart {
    const char *rows, *timeframe, *longer;
    Stamp until;
};
constexpr Chart charts[]{{"1W", "2W", "4W", on(5, 5)},
                         {"1W", "1W", "2W", on(5, 5)},
                         {"1M", "3M", "6M", on(9, 29)},
                         {"1M", "1M", "3M", on(9, 29)}};

// Which bar of the timeframe has this date.
Stamp place_of(const std::string& timeframe, Stamp date) {
    const int count = timeframe[0] - '0';
    return timeframe[1] == 'W' ? (date - monday) / (7 * count)
                               : (native_calendar::native_civil_date(date).month - 1) / count;
}

struct Files {
    std::vector<Bar> rows, days;
    std::vector<Bar> bars;  // those that the chart has to show
};
// The days go on behind the chart.
Files files(const Market& market, const Chart& chart, Stamped weeks, Stamped days) {
    Files made;
    Stamp row = -1, bar = -1;   // the places of the newest ones
    Stamp before = monday - 3;  // the last date that traded, at first a Friday
    double number = 0;
    const auto add = [&](std::vector<Bar>& bars, Stamp& held, Stamp place, Stamp stamp) {
        if (std::exchange(held, place) != place) bars.push_back({number, number, number, number, 1, stamp});
        bars.back().high = bars.back().close = number;
    };
    for (Stamp date = monday; date <= chart.until + 14; ++date) {
        if (weekday(date) > 4 || off(date)) continue;
        const auto stamp = [&](Stamped kind) {
            return kind == Stamped::opening ? market.opening(date)
                : market.at(kind == Stamped::own_close ? date : before, market.closes);
        };
        ++number;
        made.days.push_back({number, number, number, number, 1, stamp(days)});
        if (date <= chart.until) {
            add(made.rows, row, place_of(chart.rows, date), stamp(weeks));
            add(made.bars, bar, place_of(chart.timeframe, date), 0);
        }
        before = date;
    }
    return made;
}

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

// Asks for the day and for a bar longer than the chart's, with lookahead on the even places and without it: first in
// its text, then while it runs.
struct Script final : source::PineStrategyHost {
    static constexpr std::size_t in_text = 4;
    struct Look {
        double open, close, asked[2 * in_text];
    };
    std::vector<Look> looks;  // by chart bar

    Script(const Market& market, const char* longer) : requested_{"D", longer} {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type("futures");
        runtime_contexts().enable_history();
    }

private:
    double made(std::size_t id) {
        const std::string timeframe = requested_[id / 2];
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({in_text + id, timeframe, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(timeframe, id % 2 == 0, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).price;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t id = 0; id < in_text; ++id)
            register_security_eval(static_cast<int>(id), requested_[id / 2], input_tf_, id % 2 == 0, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id % 2 == 0) now_.asked[id] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        now_.open = bar.open;
        now_.close = bar.close;
        for (std::size_t id = 0; id < in_text; ++id) now_.asked[in_text + id] = made(id);
        looks.push_back(now_);
    }

    const char* const requested_[2];
    Look now_{};
};

struct Result {
    std::vector<Script::Look> looks;
    std::string error;
};
Result run(const Market& market, const Chart& chart, const Files& given) {
    Script script(market, chart.longer);
    if (script.set_aux_security_feed(given.days.data(), static_cast<int>(given.days.size()), "1D"))
        script.run(given.rows.data(), static_cast<int>(given.rows.size()), chart.rows, chart.timeframe);
    return {script.looks, script.last_error()};
}

bool as_at_openings(const Market& market, const Chart& chart, Stamped days) {
    const auto name = std::string("[") + market.hours + ", a chart of " + chart.timeframe + " from bars of "
        + chart.rows + ", days " + stamp_names[static_cast<int>(days)] + "] ";
    const auto want = run(market, chart, files(market, chart, Stamped::opening, days));
    const auto given = files(market, chart, Stamped::last_close, days);
    const auto got = run(market, chart, given);
    if (!want.error.empty() || !got.error.empty() || got.looks.size() != given.bars.size()
        || want.looks.size() != given.bars.size()) {
        std::cerr << "FAIL " << name << "expected " << given.bars.size() << " chart bars, got " << got.looks.size()
                  << " with '" << got.error << "', and from bars at their openings " << want.looks.size() << " with '"
                  << want.error << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t bar = 0; bar < given.bars.size(); ++bar) {
        const auto& own = given.bars[bar];
        const auto check = [&](const std::string& what, double right, double shown) {
            if (right == shown) return;
            ok = false;
            std::cerr << "FAIL " << name << "chart bar " << bar + 1 << ", " << what << ": expected " << right
                      << ", got " << shown << '\n';
        };
        const auto& look = got.looks[bar];
        check("its opening price", own.open, look.open);
        check("its closing price", own.close, look.close);
        for (std::size_t id = 0; id < 2 * Script::in_text; ++id) {
            const bool ahead = id % 2 == 0, day = id % Script::in_text < 2;
            const auto what = '"' + std::string(day ? "D" : chart.longer) + '"' + (ahead ? " with lookahead" : "")
                + (id < Script::in_text ? "" : ", made while it runs");
            check(what, !day ? want.looks[bar].asked[id] : ahead ? own.open : own.close, look.asked[id]);
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Chart& chart : charts)
            for (const Stamped days : {Stamped::opening, Stamped::own_close, Stamped::last_close})
                ok &= as_at_openings(market, chart, days);
    return ok ? 0 : 1;
}
