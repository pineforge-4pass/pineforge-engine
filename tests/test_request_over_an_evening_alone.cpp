#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// A date can trade behind its hours alone, as India's exchanges do for an hour in the evening of Diwali.
// "Such an evening is that date's own trading: a requested day, week or month takes it, and is over with the
// last of its bars" (docs/pages/mtf.md), whether the date is a Saturday that the hours leave out, a weekday of
// which nobody tells the run, or a listed day off. TradingView's daily chart of an Indian share has a bar of
// its own for that evening. The week came with the last bar before it, and with the exchange's own bars it
// had the prices of the evening already. A requested day never came, or came with the first bar of two. And
// one that is known before the run had the prices of the rows, not those of the exchange's own day.
//
// A chart of days with early and late trading "takes every bar" (docs/pages/mtf.md), so it has that evening,
// too. There a week ended with the day before it and lacked its bars, but with lookahead it had them.
//
// The late bars of every other date are in no day. That holds for a listed day off with one bar inside its
// hours, too: this bar "belongs to the next trading date" (docs/pages/timeframes.md).
//
// A day asked for in minutes holds the evening whole, too: "a bar of 1440 minutes is one part of a trading
// day" (docs/pages/timeframes.md), and that date has no other. It came with the first bar of the evening, and
// the later ones were in no bar of the request.
//
// The k-th row of a run trades at k. So the close of a chart bar is the number of the newest row that the
// chart has, and a requested bar shows the number of its last row. The exchange's own days close a quarter
// above theirs. The dates and the hours are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int length = 30;  // of a row, in minutes

// Days since 1970, and the place of such a day in its week: Monday is 1.
constexpr Stamp on(int month, int date) { return native_calendar::native_civil_days(2026, month, date); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7) + 1; }

constexpr Stamp first = on(3, 2), last = on(3, 24);  // a Monday and a Tuesday
constexpr Stamp friday = on(3, 13), saturday = on(3, 14);

struct Piece {
    int from, until;  // in minutes of the date
};
struct Market {
    const char* hours;
    std::vector<Piece> trading;
};
const std::vector<Market> markets{{"0900-1500:23456", {{540, 900}}},
                                  {"0900-1130,1230-1500:23456", {{540, 690}, {750, 900}}}};
const std::vector<Piece> evenings{{1080, 1200}, {900, 1020}};  // the second one begins at the close

enum Kind { Saturday, Untold, DayOff, DayOffThatOpens };
constexpr const char* kinds[]{"a Saturday", "a Friday that nobody lists", "a Friday listed as a day off",
                              "a Friday listed as a day off, with a bar inside its hours"};

struct Row {
    Stamp at, date;  // the trading date for which it counts,
    bool counts;     // if it does
};
// `extended`: on a chart with early and late trading, where the late bars of a usual date would count for it.
std::vector<Row> rows_of(const Market& market, const Piece& evening, Kind kind, bool extended) {
    std::vector<Row> rows;
    const Stamp alone = kind == Saturday ? saturday : friday;
    const auto add = [&](Stamp date, const Piece& piece, Stamp counted, bool counts) {
        for (int at = piece.from; at < piece.until; at += length)
            rows.push_back({(date * 1440 + at) * minute, counted, counts});
    };
    for (Stamp date = first; date <= last; ++date) {
        if (date == alone) {
            const bool opens = kind == DayOffThatOpens;
            if (opens) add(date, {840, 870}, date + 3, true);
            add(date, evening, date, !opens);
        } else if (weekday(date) <= 5) {
            for (const Piece& piece : market.trading) add(date, piece, date, true);
            // The day before it trades late as well, as a share can on any day.
            if (date == alone - 1 && !extended) add(date, evenings.front(), date, false);
        }
    }
    return rows;
}

// The first date of the period that holds `date`.
Stamp period(const std::string& timeframe, Stamp date) {
    if (timeframe == "D" || timeframe == "1440") return date;
    return timeframe == "W" ? date - weekday(date) + 1 : on(3, 1);
}

// The bars that the exchange gives itself hold the rows that count.
constexpr double quarter = 0.25;
std::vector<Bar> own_bars(const std::vector<Row>& rows, const std::string& timeframe) {
    std::vector<Bar> bars;
    std::optional<Stamp> name;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (!rows[i].counts) continue;
        const auto price = static_cast<double>(i + 1);
        if (period(timeframe, rows[i].date) != name) bars.push_back({price, price, price, price, 0, rows[i].at});
        name = period(timeframe, rows[i].date);
        bars.back().high = bars.back().close = price + (timeframe == "D" ? quarter : 0);
        bars.back().volume += 1;
    }
    return bars;
}

struct Ask {
    const char* timeframe;
    bool ahead, made;  // with lookahead; by the script while it runs, else it is known before
};
// Those that are known before the run come first.
const std::vector<Ask> asks{{"D", false, false}, {"W", false, false}, {"D", true, false}, {"W", true, false},
                            {"1440", false, false},
                            {"D", false, true}, {"W", false, true}, {"D", true, true}, {"W", true, true}};

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double value = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event,
                    [&](const Bar& bar, bool complete) { if (complete || cursor.lookahead_on) value = bar.close; },
                    [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// Keeps the close that each request shows on each chart bar, 0 where it shows nothing.
struct Chart final : source::PineStrategyHost {
    std::vector<double> shown = std::vector<double>(asks.size(), 0);
    std::vector<std::pair<double, std::vector<double>>> reads;  // with the chart bar's close

    Chart() { runtime_contexts().enable_history(); }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asks.size() && !asks[i].made; ++i)
            register_security_eval(static_cast<int>(i), asks[i].timeframe, input_tf_, asks[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto at = static_cast<std::size_t>(id);
        if (complete || asks[at].ahead) shown[at] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            const Ask& ask = asks[i];
            if (!ask.made) continue;
            const auto handle = service.get_or_create({100 + i, ask.timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(ask.timeframe, ask.ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown[i] = dynamic_cast<Made&>(service.published(handle)).value;
        }
        reads.emplace_back(bar.close, shown);
    }
};

bool check(const Market& market, const Piece& evening, Kind kind, const std::string& own,
           const std::string& timeframe, bool extended = false) {
    const auto rows = rows_of(market, evening, kind, extended);
    std::vector<Bar> input;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto price = static_cast<double>(i + 1);
        input.push_back({price, price, price, price, 1, rows[i].at});
    }
    Chart chart;
    chart.set_syminfo_type("stock");
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session(market.hours);
    bool ready = kind < DayOff || chart.add_session_holiday(20260313);
    if (extended) ready = chart.set_syminfo_string("session_kind", "extended") && ready;
    if (!own.empty()) {
        const auto official = own_bars(rows, own);
        ready = chart.set_native_security_feed(own, official.data(), static_cast<int>(official.size())) && ready;
    }
    chart.run(input.data(), static_cast<int>(input.size()), std::to_string(length), timeframe);
    const std::string name = std::string("the evening of ") + kinds[kind] + ", from "
        + std::to_string(evening.from / 60) + ":00 on, hours " + market.hours + ", own bars "
        + (own.empty() ? "none" : own) + ", chart " + timeframe + (extended ? " with early and late trading" : "");
    if (!ready || chart.last_run_status() || !chart.last_error().empty() || chart.reads.empty()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected a run, got " << chart.reads.size()
                  << " chart bars, error '" << chart.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    for (std::size_t request = 0; request < asks.size(); ++request) {
        const Ask& ask = asks[request];
        // On a chart of days beside the exchange's own ones a requested day can show the day before on the evening's
        // bar, as before. So it isn't asked.
        const bool day = std::string(ask.timeframe) == "D";
        if (timeframe == "D" && own == "D" && day) continue;
        // In minutes a day off that opens is a bar of its own, with its evening.
        const bool minutes = std::string(ask.timeframe) == "1440";
        if (minutes && kind == DayOffThatOpens) continue;
        const auto of = [&](std::size_t row) {
            const auto date = period(ask.timeframe, rows[row].date);
            if (!minutes) return date;
            // A comma parts the hours, and each part is a bar.
            Stamp part = 0;
            for (const Piece& piece : market.trading)
                if (rows[row].at / minute % 1440 >= piece.from) part = piece.from;
            return date * 1440 + part;
        };
        // The number of the last row that counts for the same period, and that of the next one behind it.
        const auto ends = [&](std::size_t row) {
            std::pair<std::size_t, std::size_t> found{row, rows.size()};
            for (std::size_t i = row + 1; i < rows.size(); ++i) {
                if (!rows[i].counts) continue;
                if (of(i) != of(row)) return std::pair{found.first, i};
                found.first = i;
            }
            return found;
        };
        std::size_t begin = 0;
        double expected = 0;
        for (const auto& [close, shown] : chart.reads) {
            const auto end = static_cast<std::size_t>(close);
            // With lookahead the first row that counts tells the period. Without it each one that is over does.
            for (std::size_t i = begin; i < end; ++i) {
                if (!rows[i].counts) continue;
                const auto [over, next] = ends(i);
                if (ask.ahead || (over == i && next < rows.size())) expected = static_cast<double>(over + 1);
                if (ask.ahead) break;
            }
            begin = end;
            // What the last week brings depends on rows that aren't there.
            if (rows[end - 1].date > last - 2) break;
            // Beside the exchange's own days a day has their price. A week can also have that of its last row.
            const double price = own == "D" && day && expected > 0 ? expected + quarter : expected;
            if ((own == "D" && !day ? std::floor(shown[request]) : shown[request]) == price) continue;
            const auto date = native_calendar::native_civil_date(rows[end - 1].at / (1440 * minute));
            std::cerr << "FAIL [" << name << "] " << ask.timeframe << (ask.ahead ? " with lookahead" : "")
                      << (ask.made ? ", made while it runs" : "") << ", on the chart bar that ends with row " << close
                      << ", of " << date.month << '-' << date.day << ": expected the period up to row " << price
                      << ", got " << shown[request] << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets) {
        for (const char* timeframe : {"30", "60", "240", "D"}) {
            for (const Piece& evening : evenings)
                for (const Kind kind : {Saturday, Untold, DayOff})
                    for (const char* own : {"", "D", "W"}) ok &= check(market, evening, kind, own, timeframe);
            ok &= check(market, evenings.front(), DayOffThatOpens, "", timeframe);
        }
        for (const Piece& evening : evenings)
            for (const Kind kind : {Saturday, Untold, DayOff}) ok &= check(market, evening, kind, "", "D", true);
    }
    return ok ? 0 : 1;
}
