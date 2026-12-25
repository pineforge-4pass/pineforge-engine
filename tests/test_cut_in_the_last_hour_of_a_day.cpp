#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The exchange's weeks and months can be cut at the midnight of another place, inside the last hour of a trading day.
// On a chart of hours no row of that day opens behind the cut, so there are none on both sides of it. "Where the prices
// of the run's own bars show it, each of its bars lasts from its stamp to the next one, and no hours and no list end it
// sooner" (docs/pages/mtf.md): a bar closes with the last row ahead of the next stamp, and the next bar opens with the
// row behind it. So the month that ends with a cut at 13:00 on the first of the next one still holds that day, and it
// isn't over before. The exchange's own weeks and months, stamped there as well, open with the evening behind their
// stamp. Without lookahead a request shows the last bar that is over, and with it the one that holds the chart bar,
// also the first and the last one on file. The dates and the prices are made up: the k-th hour trades at k.
// Release 1.16.0 shows none of the months that are cut (0 for 399 on hour 399), and with lookahead the hour's own price
// or none (400 or 0 for 836 on hour 400). Main makes its own month in place of the one on file (380 for 0 on hour 380),
// and with lookahead it has the bars of a listed file too early: a week on hour 96 (209 for 114) and a month on hour
// 818 (1235 for 836). Beside days on file main never shows the exchange's own first month (0 for 380 on hour 380), and
// release 1.16.0 can show the second one in its place, a month early (817 for 380 on hour 394).

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2033, month, day); }
constexpr Stamp first = on(7, 4);  // a Monday, and so is the first of August
constexpr int weekday(Stamp date) { return static_cast<int>(((date - first) % 7 + 7) % 7); }
constexpr Stamp whole_day = 1440, cut = 780;  // in minutes, as every time of the day here
// The exchange's clock is eight hours ahead of UTC.
constexpr Stamp local(Stamp minutes) { return (minutes - 480) * 60'000; }

struct Piece {
    Stamp time, date;  // when the hour begins, and the trading day for which it counts
};
struct Held {
    Stamp stamp;
    int first_piece, last_piece;
};

struct Case {
    bool own;     // the weeks and months have the trading of their own dates, else that between two cuts
    bool listed;  // the run has the list of all trading days
    bool days;    // and the exchange's days, which are cut there, too
    Stamp until;  // the last date with data
};

struct Script final : source::PineStrategyHost {
    const bool during;  // whether the requests are made while the script runs
    std::vector<std::vector<int>> looks;

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        int close = 0;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) close = static_cast<int>(bar.close);
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    explicit Script(bool made) : during(made), now_(4) {
        set_syminfo_type("futures");
        set_syminfo_timezone("Etc/GMT-8");
        set_syminfo_session("1500-0500,0845-1345:23456");
        runtime_contexts().enable_history();
    }
    static const char* unit(std::size_t request) { return request < 2 ? "W" : "M"; }
    static bool ahead(std::size_t request) { return request % 2 != 0; }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t id = 0; !during && id < now_.size(); ++id)
            register_security_eval(static_cast<int>(id), unit(id), input_tf_, ahead(id), false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto request = static_cast<std::size_t>(id);
        if (complete || ahead(request)) now_[request] = static_cast<int>(bar.close);
    }
    void on_source_bar(const Bar&) override {
        for (std::size_t id = 0; during && id < now_.size(); ++id) {
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({id, unit(id), service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(unit(id), ahead(id), false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[id] = dynamic_cast<const Made&>(service.published(handle)).close;
        }
        looks.push_back(now_);
    }

    std::vector<int> now_;
};

bool check(const Case& run, bool during) {
    std::vector<Piece> pieces;
    std::vector<std::pair<Stamp, Stamp>> list;
    // A night opens at 15:00 on the last date that traded and ends at 5:00, and the day follows from 8:45 to 13:45.
    for (auto date = first, evening = first - 3; date <= run.until + 14; ++date) {
        if (weekday(date) > 4) continue;
        const Stamp night = evening * whole_day + 900, day = date * whole_day + 525;
        list.emplace_back(local(night), local(day + 300));
        evening = date;
        if (date > run.until) continue;
        for (int hour = 0; hour < 14; ++hour) pieces.push_back({night + hour * 60, date});
        for (int hour = 0; hour < 5; ++hour) pieces.push_back({day + hour * 60, date});
    }
    // The day on file that holds a piece, by the date of its stamp.
    const auto day_of = [](const Piece& piece) { return (piece.time - cut) / whole_day; };
    const auto month_of = [](Stamp date) { return Stamp{native_calendar::native_civil_date(date).month}; };
    const auto file_of = [&](const auto& period) {
        std::vector<Held> bars;
        for (std::size_t at = 0; at < pieces.size(); ++at) {
            const int number = static_cast<int>(at) + 1;
            if (!at || period(pieces[at]) != period(pieces[at - 1]))
                bars.push_back({local(day_of(pieces[at]) * whole_day + cut), number, 0});
            bars.back().last_piece = number;
        }
        return bars;
    };
    const auto date_of = [&](const Piece& piece) { return run.own ? piece.date : day_of(piece); };
    const auto weeks = file_of([&](const Piece& piece) { return date_of(piece) - weekday(date_of(piece)); });
    const auto months = file_of([&](const Piece& piece) { return month_of(date_of(piece)); });
    const auto bars_of = [](const std::vector<Held>& all) {
        std::vector<Bar> bars;
        for (const Held& one : all) {
            const double open = one.first_piece, close = one.last_piece;
            bars.push_back({open, close, open, close, close - open + 1, one.stamp});
        }
        return bars;
    };
    std::vector<Bar> rows;
    for (std::size_t at = 0; at < pieces.size(); ++at) {
        const auto number = static_cast<double>(at + 1);
        rows.push_back({number, number, number, number, 1, local(pieces[at].time)});
    }
    const auto name = std::string(run.own ? "the exchange's own weeks and months" : "weeks and months cut at 13:00")
        + (run.listed ? ", all days listed" : "") + (run.days ? ", days on file" : "")
        + (run.until == on(8, 31) ? ", up to 31 August" : ", up to 30 September")
        + (during ? ", made while it runs" : "");
    Script script(during);
    const auto hand_in = [&](const char* timeframe, const std::vector<Held>& held) {
        const auto bars = bars_of(held);
        return script.set_native_security_feed(timeframe, bars.data(), static_cast<int>(bars.size()));
    };
    if ((!run.listed || script.set_symbol_calendar(list)) && (!run.days || hand_in("D", file_of(day_of)))
        && hand_in("W", weeks) && hand_in("M", months))
        script.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
    if (!script.last_error().empty() || script.looks.size() != rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << rows.size() << " chart bars and no error, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < 4; ++request) {
        const bool ahead = Script::ahead(request);
        std::size_t wrong = 0;
        // Nothing tells whether the last hour of the data ends its week and its month.
        for (std::size_t at = 0; at + 1 < rows.size(); ++at) {
            const int number = static_cast<int>(at) + 1;
            int want = 0, bars = 0;
            for (const Held& one : request < 2 ? weeks : months) {
                if ((ahead ? one.first_piece : one.last_piece) > number) break;
                want = one.last_piece;
                ++bars;
            }
            // The data begin inside a bar that is cut. What is shown of that one with lookahead isn't asked here.
            if ((ahead && bars == 1 && !run.own) || script.looks[at][request] == want || wrong++) continue;
            std::cerr << "FAIL [" << name << "] \"" << Script::unit(request) << '"' << (ahead ? " with lookahead" : "")
                      << " on hour " << number << ": expected " << want << ", got " << script.looks[at][request];
        }
        if (wrong) std::cerr << "; wrong on " << wrong << " of " << rows.size() - 1 << " hours\n";
        ok &= !wrong;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool own : {false, true})
        for (const bool listed : {false, true})
            for (const bool days : {false, true})
                for (const Stamp until : {on(8, 31), on(9, 30)})
                    for (const bool during : {false, true}) ok &= check({own, listed, days, until}, during);
    return ok ? 0 : 1;
}
