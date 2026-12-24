#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "A request for several days on a chart of such days", which are stamped at the end of their day, counts "each bar for
// the next date that trades, Friday's for Monday" (docs/pages/mtf.md). So a "2D" of Monday and Tuesday begins with
// Friday's row. A request with lookahead inside of it shows "the period that holds the chart bar's start" (the same
// page), and that is the week, or the month, of its first row: as in 1.16.0, and not the week of Monday, whose last
// rows are still to come. So it is where the run is told all trading days, and where it is told the day off alone.
// TradingView has no such stamps. The dates and the prices are made up: a day trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }

// The rows begin with a Monday, the first trading date of February. Its bar counts for the 25th date of the year,
// with which 2 and 3 days begin.
constexpr Stamp first = on(2, 3), last = on(4, 16), day_off = on(2, 20);
constexpr Stamp weekday(Stamp date) { return (date + 3) % 7; }  // Monday is 0
constexpr bool trades(Stamp date) { return weekday(date) < 5 && date != day_off; }

constexpr const char* inner[]{"W", "M"};
Stamp period(std::size_t request, Stamp date) {
    return request ? native_calendar::native_civil_date(date).month : date - weekday(date);
}

// The numbers of a bar's first and last row, from 1 on. Zeros stand for no bar.
struct Shown {
    double first = 0, last = 0;
    bool operator!=(const Shown& other) const { return first != other.first || last != other.last; }
};
std::string words(const Shown& bar) {
    return bar.last > 0 ? "the rows " + std::to_string(static_cast<int>(bar.first)) + " to "
        + std::to_string(static_cast<int>(bar.last)) : "nothing";
}

// What a chart bar shows: the bar of several days, and the requests inside of it.
struct Look {
    Shown outer;
    std::array<Shown, 2> inside;
};

// What generated code builds for a request that is made while the script runs.
struct Inner final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Shown shown;

    explicit Inner(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) { shown = {bar.open, bar.close}; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Reader final : source::PineStrategyHost {
    std::vector<Look> looks;

    explicit Reader(int count) : outer_(std::to_string(count) + "D") {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600:23456");
        set_syminfo_type("stock");
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, outer_, input_tf_, true, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override {
        now_.outer = {bar.open, bar.close};
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < now_.inside.size(); ++i) {
            const auto handle = service.get_or_create({100 + i, inner[i], service.active_context()}, [&] {
                return std::make_unique<Inner>(make_runtime_security_cursor(inner[i], true, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_.inside[i] = dynamic_cast<Inner&>(service.published(handle)).shown;
        }
    }
    void on_source_bar(const Bar&) override { looks.push_back(now_); }

    std::string outer_;
    Look now_{};
};

bool check(int count, bool listed) {
    std::vector<std::pair<Stamp, Stamp>> list;
    std::vector<Stamp> dates;
    std::vector<Bar> rows;
    std::size_t begins = 0;  // how many dates of the year trade before the first row's
    for (Stamp date = on(1, 1); date < on(7, 1); ++date) {
        if (!trades(date)) continue;
        const Stamp midnight = date * 24 * hour;
        list.emplace_back(midnight + 19 * hour / 2, midnight + 16 * hour);
        if (date < first) ++begins;
        if (date < first || date > last) continue;
        dates.push_back(date);
        const auto number = static_cast<double>(dates.size());
        rows.push_back({number, number, number, number, 1, midnight + 16 * hour});
    }
    Reader reader(count);
    if (!listed) reader.add_session_holiday(20310220);
    const bool told = !listed || reader.set_symbol_calendar(list);
    if (told) reader.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    const auto name = '"' + std::to_string(count) + "D\", " + (listed ? "all days listed" : "the day off told");
    if (!told || !reader.last_error().empty() || reader.looks.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << rows.size() << " bars and no error, got "
                  << reader.looks.size() << " and '" << reader.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    const auto compare = [&](std::size_t row, const std::string& what, const Shown& want, const Shown& got) {
        if (!(want != got)) return;
        ok = false;
        std::cerr << "FAIL " << name << ", " << what << " on row " << row + 1 << " of " << rows.size()
                  << ": expected " << words(want) << ", got " << words(got) << '\n';
    };
    const auto days = static_cast<std::size_t>(count);
    for (std::size_t row = 0; row < rows.size(); ++row) {
        // The row's bar counts for the date behind its own one.
        const auto from = row - (begins + row + 1) % days, until = std::min(from + days, rows.size());
        compare(row, "the outer bar", {static_cast<double>(from + 1), static_cast<double>(until)},
                reader.looks[row].outer);
        for (std::size_t i = 0; i < std::size(inner); ++i) {
            const auto holds = [&](std::size_t at) { return period(i, dates[at]) == period(i, dates[from]); };
            auto a = from, b = from;
            while (a > 0 && holds(a - 1)) --a;
            while (b + 1 < rows.size() && holds(b + 1)) ++b;
            compare(row, std::string("\"") + inner[i] + "\" inside of it",
                    {static_cast<double>(a + 1), static_cast<double>(b + 1)}, reader.looks[row].inside[i]);
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const int count : {2, 3})
        for (const bool listed : {true, false}) ok &= check(count, listed);
    return ok ? 0 : 1;
}
