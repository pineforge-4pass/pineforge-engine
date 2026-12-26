#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// A market can trade for its Monday on the Saturday and the Sunday before it, or on the evening of the Friday or the
// Sunday. Then the week opens there, and so does a month that begins with such a Monday. The text of the hours can say
// so, or it has the usual hours alone and the run is told these ones for each Monday by its date: "A date with hours of
// its own is a trading date with exactly these hours" (docs/pages/timeframes.md). A request shows the same both ways.
//
// By the usual hours alone that Saturday lies in the week before. This matters where the data begin: "A requested week,
// month [...] that began on a date before your data reads `na` until the first whole one has closed"
// (docs/pages/upgrading-2.0.md). Data that begin with the Saturday have the whole week, and so have those that begin
// with the Friday, but not those that begin with the Tuesday. A chart always has its own first bar, though, and by that
// one its data begin where the bar opens, ahead of the first row.
//
// The hours, the dates and the prices are made up: the k-th hour of the data trades at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
using Shown = std::pair<int, int>;  // the first and the last row of a bar; {0, 0} shows nothing

struct Piece {
    int ahead, from, until;  // so many days ahead of the Monday, in minutes of that date
};
struct Market {
    const char* name;
    const char* text;  // the hours with those of each Monday in them
    const char* told;  // those of a Monday alone
    std::vector<Piece> early;
};
const Market markets[]{
    {"on the weekend", "0700-2200:3456|1000F2-1800F2,1000F1-1800F1,0700-2200:2",
     "1000F2-1800F2,1000F1-1800F1,0700-2200", {{2, 600, 1080}, {1, 600, 1080}}},
    {"on Friday's evening", "0700-2200:3456|2300F3-0100F2,0700-2200:2", "2300F3-0100F2,0700-2200", {{3, 1380, 1500}}},
    {"on Sunday's evening", "0700-2200:3456|1800F1-2200F1,0700-2200:2", "1800F1-2200F1,0700-2200", {{1, 1080, 1320}}},
};
constexpr const char* usual = "0700-2200:23456";

// A date is a day of January 2029, whose first one is a Monday. The place is four hours ahead of UTC, all year.
constexpr Stamp before_january = native_calendar::native_civil_days(2028, 12, 31);
constexpr int christmas = -6, last_date = 37;  // a Monday and a Tuesday
constexpr Stamp hour = 3'600'000, whole_day = 24 * hour;
constexpr Stamp at(int date, int minute) {
    return (before_january + date) * whole_day + minute * Stamp{60'000} - 4 * hour;
}
constexpr int weekday(int date) { return (date + 6) % 7; }  // Monday is 0

struct Row {
    Stamp opens;
    int date;     // for which it trades
    bool begins;  // whether a piece of the hours begins with it
};
std::vector<Row> rows_of(const Market& market) {
    std::vector<Row> rows;
    const auto trade = [&](int on, const Piece& piece, int date) {
        for (int minute = piece.from; minute < piece.until; minute += 60)
            rows.push_back({at(on - piece.ahead, minute), date, minute == piece.from});
    };
    for (int date = christmas; date <= last_date; ++date) {
        if (weekday(date) > 4) continue;
        if (weekday(date) == 0)
            for (const Piece& piece : market.early) trade(date, piece, date);
        trade(date, {0, 420, 1320}, date);
    }
    return rows;
}

// Tells the days, the weeks and the months apart. December is month 0.
int period_of(const std::string& timeframe, int date) {
    if (timeframe == "1W") return (date - christmas) / 7;
    if (timeframe == "1M") return date < 1 ? 0 : date < 32 ? 1 : 2;
    return date;
}

const std::vector<std::string> asked{"1W", "1M"};
enum Way { ordinary, ahead, made, made_ahead };
constexpr const char* way_names[]{"", " with lookahead", ", made during the run",
                                  " with lookahead, made during the run"};
constexpr std::size_t ways = 4;

struct Script final : source::PineStrategyHost {
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Shown shown{};

        explicit Made(source::PineRuntimeSecurityCursor its) : cursor(std::move(its)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on)
                    shown = {static_cast<int>(bar.open), static_cast<int>(bar.close)};
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    std::vector<std::vector<Shown>> reads;  // by chart bar

    // Without a first told Monday the text has the hours of each one.
    Script(const Market& market, std::optional<int> first_told) {
        set_syminfo_type("futures");
        set_syminfo_timezone("Asia/Dubai");
        set_syminfo_session(first_told ? usual : market.text);
        runtime_contexts().enable_history();
        const auto handle = static_cast<pf_strategy_t>(static_cast<BacktestEngine*>(this));
        for (int monday = first_told.value_or(last_date + 1); monday <= last_date; monday += 7) {
            const auto date = native_calendar::native_civil_date(before_january + monday);
            strategy_add_syminfo_session_correction(
                handle, static_cast<std::int32_t>(date.year * 10'000 + date.month * 100 + date.day), market.told);
        }
    }

private:
    std::vector<Shown> now_ = std::vector<Shown>(asked.size() * ways);

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asked.size(); ++i)
            for (const Way way : {ordinary, ahead})
                register_security_eval(static_cast<int>(i * ways + way), asked[i], input_tf_, way == ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || place % ways == ahead) now_[place] = {static_cast<int>(bar.open), static_cast<int>(bar.close)};
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < asked.size(); ++i)
            for (const Way way : {made, made_ahead}) {
                const auto place = i * ways + way;
                const auto handle = service.get_or_create({place + 1, asked[i], service.active_context()}, [&] {
                    return std::make_unique<Made>(
                        make_runtime_security_cursor(asked[i], way == made_ahead, false, false));
                });
                service.advance(handle, runtime_security_frontier());
                now_[place] = dynamic_cast<const Made&>(service.published(handle)).shown;
            }
        reads.push_back(now_);
    }
};

struct Stretch {
    int period;
    std::size_t first, last;  // of the rows
};
// The bars of a timeframe. Those of four hours count from each piece of the hours on.
std::vector<Stretch> bars_of(const std::string& timeframe, const std::vector<Row>& rows) {
    std::vector<Stretch> found;
    int piece = 0;
    Stamp opens = 0;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].begins) ++piece, opens = rows[i].opens;
        const int its = timeframe == "240" ? 10 * piece + static_cast<int>((rows[i].opens - opens) / (4 * hour))
                                           : period_of(timeframe, rows[i].date);
        if (found.empty() || found.back().period != its) found.push_back({its, i, i});
        found.back().last = i;
    }
    return found;
}

bool check(const Market& market, const std::string& chart, const char* begins, Stamp first, std::optional<int> told) {
    const auto name = std::string("[Mondays trade ") + market.name
        + (!told ? ", in the text" : *told == christmas ? ", told by date" : ", told from this one on")
        + ", data from " + begins + ", a chart of " + chart + "] ";
    const auto all = rows_of(market);
    std::vector<Row> rows;
    std::copy_if(all.begin(), all.end(), std::back_inserter(rows), [&](const Row& row) { return row.opens >= first; });
    std::vector<Bar> bars;
    for (const Row& row : rows) {
        const auto price = static_cast<double>(bars.size() + 1);
        bars.push_back({price, price, price, price, 1, row.opens});
    }
    Script script(market, told);
    script.run(bars.data(), static_cast<int>(bars.size()), "60", chart);
    // The data end within a week and a month. A chart of these does not calculate on such a bar.
    auto on_chart = bars_of(chart, rows);
    if (chart == "1W" || chart == "1M") on_chart.pop_back();
    if (!script.last_error().empty() || script.reads.size() != on_chart.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << on_chart.size() << " chart bars, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    // When a period opens, by all rows of the market. December began long ago.
    const auto opening = [&](const std::string& timeframe, int period) {
        if (timeframe == "1M" && period == 0) return at(-30, 420);
        return std::find_if(all.begin(), all.end(),
                            [&](const Row& row) { return period_of(timeframe, row.date) == period; })->opens;
    };
    const Stamp from = chart == "240" ? first : opening(chart, on_chart.front().period);
    const Stamp data_begin = from - from % whole_day;
    bool ok = true;
    for (std::size_t i = 0; i < asked.size() * ways; ++i) {
        const auto& timeframe = asked[i / ways];
        if (chart == "1M" && timeframe != chart) continue;  // no week holds a chart bar of a month
        const auto way = static_cast<Way>(i % ways);
        const bool own = timeframe == chart, looks_ahead = way == ahead || way == made_ahead;
        const auto periods = bars_of(timeframe, rows);
        int wrong = 0;
        for (std::size_t bar = 0; bar < on_chart.size(); ++bar) {
            const Stretch* its = nullptr;
            for (const Stretch& one : periods) {
                const bool over = one.last <= on_chart[bar].last && &one != &periods.back();
                if (looks_ahead || own ? one.first <= on_chart[bar].first : over) its = &one;
            }
            const bool shows = its && (own || opening(timeframe, its->period) >= data_begin);
            const Shown want = shows ? Shown(its->first + 1, its->last + 1) : Shown();
            const auto got = script.reads[bar][i];
            if (got == want || wrong++) continue;
            std::cerr << "FAIL " << name << '"' << timeframe << '"' << way_names[way] << ", first on chart bar "
                      << bar + 1 << " of " << on_chart.size() << ": expected rows " << want.first << " to "
                      << want.second << ", got " << got.first << " to " << got.second << '\n';
        }
        ok = ok && !wrong;
    }
    return ok;
}
}  // namespace

int main() {
    // The month begins with the Monday of the 1st, and it is under way at that of the 8th.
    struct Begin {
        const char* name;
        int monday, date;  // the date of the first row, or 0 for the Monday's first piece
    };
    constexpr Begin begins[]{{"the Tuesday behind the 1st on", 1, 2}, {"the opening of the 1st on", 1, 0},
                             {"the Friday before the 1st on", 1, -2}, {"the opening of the 8th on", 8, 0},
                             {"the Tuesday behind the 8th on", 8, 9}};
    bool ok = true;
    for (const Market& market : markets)
        for (const char* chart : {"1W", "1M", "1D", "240"})
            for (const auto& [name, monday, date] : begins) {
                const Piece& opens = market.early.front();
                const Stamp first = date ? at(date, 420) : at(monday - opens.ahead, opens.from);
                for (const auto told : {std::optional<int>(), std::optional(monday), std::optional(christmas)})
                    ok = check(market, chart, name, first, told) && ok;
            }
    return ok ? 0 : 1;
}
