#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A chart of weeks or months can be run from a file that stamps each of them at the last close before it: a week at the
// Friday's close in front of it. A file that stamps them where they end has the same stamps. "The exchange's own days
// tell it of the weeks and months of a chart, as those of an auxiliary feed do" (docs/pages/mtf.md): a bar that ends at
// its stamp closes with the day that ends there, and any other one with a later day. So beside the exchange's daily
// file such a chart is the same one as from bars at their openings. Each of its bars has its own days, also where the
// run joins two weeks or two months, and a request of a longer bar, or of a day, shows the same there. So it is for a
// file that stamps the ends, too, wherever the exchange's file stamps its days, for a request in the script's text and
// for one that the script makes while it runs. The dates and the prices are made up: the days count from 1 on, and each
// trades at its number.
//
// The exchange's days can close at prices of their own, a quarter point higher here. "Where the closing prices don't
// tell it, as with closes from an auction, the opening prices do: a week or a month opens with its first day." So the
// chart is the same one then, also beside an auxiliary feed of days or of half hours with such closes.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2029, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr Stamp monday = on(1, 1);  // the first one of the year, from which the calendar counts two weeks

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

enum class Stamped { opening, midnight, own_close, last_close };
constexpr const char* stamp_names[]{"at their openings", "at midnight", "at their own closes",
                                    "at the last closes before them"};
enum class Beside { own_days, second_days, half_hours };
constexpr const char* beside_names[]{"the exchange's days", "a second feed of days", "a second feed of half hours"};

// A chart of `timeframe`, from bars of `rows` on file. It ends with a Friday, and its last bar is over then. Up to
// June every pair of months begins on a weekday.
struct Chart {
    const char *rows, *timeframe, *longer;
    Stamp until;
};
constexpr Chart charts[]{{"1W", "2W", "4W", on(5, 4)},
                         {"1W", "1W", "2W", on(5, 4)},
                         {"1M", "2M", "6M", on(6, 29)},
                         {"1M", "1M", "3M", on(11, 30)}};

// Which bar of the timeframe has this date.
Stamp place_of(const std::string& timeframe, Stamp date) {
    const int count = std::stoi(timeframe);
    return timeframe.back() == 'W' ? (date - monday) / (7 * count)
                                   : (native_calendar::native_civil_date(date).month - 1) / count;
}

struct Files {
    std::vector<Bar> rows, days, halves;  // of each day the first half hour and the last one
    std::vector<Bar> bars;                // those that the chart has to show
};
Files files(const Market& market, const Chart& chart, Stamped rows, Stamped days, double apart) {
    Files made;
    Stamp row = -1, bar = -1;   // the places of the newest ones
    Stamp before = monday - 3;  // the last date that traded, at first a Friday
    double number = 0;
    const auto add = [&](std::vector<Bar>& bars, Stamp& held, Stamp place, Stamped kind, Stamp stamp) {
        if (std::exchange(held, place) != place) bars.push_back({number, number, number, number, 1, stamp});
        bars.back().high = bars.back().close = number;
        if (kind == Stamped::own_close) bars.back().timestamp = stamp;
    };
    for (Stamp date = monday; date <= chart.until; ++date) {
        if (weekday(date) > 4) continue;
        const auto stamp = [&](Stamped kind) {
            return kind == Stamped::opening ? market.opening(date) : kind == Stamped::midnight ? market.at(date, 0)
                : market.at(kind == Stamped::own_close ? date : before, market.closes);
        };
        ++number;
        const double closes = number + apart;
        made.days.push_back({number, closes, number, closes, 1, stamp(days)});
        for (const Stamp half : {market.opening(date), market.at(date, market.closes - 30)})
            made.halves.push_back({number, closes, number, closes, 1, half});
        add(made.rows, row, place_of(chart.rows, date), rows, stamp(rows));
        add(made.bars, bar, place_of(chart.timeframe, date), Stamped::opening, 0);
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

bool as_the_dates_say(const Market& market, const Chart& chart, Stamped rows, Stamped days, double apart = 0,
                      Beside beside = Beside::own_days) {
    const bool own_days = beside == Beside::own_days;
    const auto name = std::string("[") + market.hours + ", a chart of " + chart.timeframe + " from bars of "
        + chart.rows + ' ' + stamp_names[static_cast<int>(rows)] + ", " + beside_names[static_cast<int>(beside)] + ' '
        + stamp_names[static_cast<int>(days)] + (apart > 0 ? " with closes of their own" : "") + "] ";
    const auto given = files(market, chart, rows, days, apart);
    Script script(market, chart.longer);
    const auto& other = beside == Beside::half_hours ? given.halves : given.days;
    const int count = static_cast<int>(other.size());
    if (own_days ? script.set_native_security_feed("1D", other.data(), count)
                 : script.set_aux_security_feed(other.data(), count, beside == Beside::half_hours ? "30" : "1D"))
        script.run(given.rows.data(), static_cast<int>(given.rows.size()), chart.rows, chart.timeframe);
    if (!script.last_error().empty() || script.looks.size() != given.bars.size()) {
        std::cerr << "FAIL " << name << "expected " << given.bars.size() << " chart bars, got " << script.looks.size()
                  << " with '" << script.last_error() << "'\n";
        return false;
    }
    // Of each chart bar the longer one that holds it, and the last one that is over with it.
    std::vector<double> whole, over;
    for (std::size_t bar = 0; bar < given.bars.size(); ++bar) {
        const auto place = [&](std::size_t at) {
            return place_of(chart.longer, monday + static_cast<Stamp>(given.bars[at].open - 1) / 5 * 7
                                              + static_cast<Stamp>(given.bars[at].open - 1) % 5);
        };
        std::size_t last = bar;
        while (last + 1 < given.bars.size() && place(last + 1) == place(bar)) ++last;
        // The data can end inside a longer one.
        const Stamp next = chart.until + 3;
        const bool ends = last + 1 < given.bars.size() || place_of(chart.longer, next) != place(bar);
        whole.push_back(given.bars[last].close);
        over.push_back(bar == last && ends ? whole.back() : bar > 0 ? over.back() : 0);
    }
    bool ok = true;
    for (std::size_t bar = 0; bar < given.bars.size(); ++bar) {
        const auto check = [&](const std::string& what, double right, double shown) {
            if (right == std::floor(shown)) return;  // the day whose close it is, also where it is the exchange's
            ok = false;
            std::cerr << "FAIL " << name << "chart bar " << bar + 1 << ", " << what << ": expected " << right
                      << ", got " << shown << '\n';
        };
        const auto& own = given.bars[bar];
        const auto& look = script.looks[bar];
        check("its opening price", own.open, look.open);
        check("its closing price", own.close, look.close);
        for (std::size_t id = 0; own_days && id < 2 * Script::in_text; ++id) {
            const bool ahead = id % 2 == 0, day = id % Script::in_text < 2;
            const auto what = '"' + std::string(day ? "D" : chart.longer) + '"' + (ahead ? " with lookahead" : "")
                + (id < Script::in_text ? "" : ", made while it runs");
            check(what, day ? (ahead ? own.open : own.close) : ahead ? whole[bar] : over[bar], look.asked[id]);
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Chart& chart : charts)
            for (const Stamped rows : {Stamped::opening, Stamped::own_close, Stamped::last_close}) {
                for (const Stamped days : {Stamped::opening, Stamped::midnight, Stamped::own_close})
                    for (const double apart : {0.0, 0.25}) ok &= as_the_dates_say(market, chart, rows, days, apart);
                for (const Beside second : {Beside::second_days, Beside::half_hours})
                    ok &= as_the_dates_say(market, chart, rows, Stamped::opening, 0.25, second);
            }
    return ok ? 0 : 1;
}
