#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A market that never rests opens in the minute in which it closes. A file can stamp each month at the last close in
// front of it. If a month begins inside a week, this stamp is its opening, too, and the first one of the next month,
// behind a weekend, lies ahead of the opening with which that month trades. Then the stamps of both lie in one chart
// bar, if the chart has the same months. But a month has one bar in such a file. So without lookahead a request that
// the script makes while it runs shows on each chart bar the close of this bar's own last day and never a price of the
// next month, whether the run has the list of all trading days or not. The dates and the prices are made up: the days
// count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
int month_of(Stamp date) { return static_cast<int>(native_calendar::native_civil_date(date).month); }
// January begins on a Wednesday and May on a Thursday. The month behind each of them begins behind a weekend.
constexpr Stamp first_date = on(1, 1), last_date = on(6, 13);
// Where a date ends and the next one begins, at 17:00 in New York's winter time, all the year.
constexpr Stamp end_of(Stamp date) { return (date * 24 + 22) * 3'600'000; }

struct Script final : source::PineStrategyHost {
    std::vector<double> looks;  // by chart bar

    Script() {
        set_syminfo_timezone("Etc/GMT+5");
        set_syminfo_session("1700-1700");
        set_syminfo_type("forex");
        runtime_contexts().enable_history();
    }

private:
    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        double price = 0;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete) price = bar.close;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, "1M", service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor("1M", false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        looks.push_back(dynamic_cast<const Made&>(service.published(handle)).price);
    }
};

bool shows_own_closes(bool listed, bool at_last_closes) {
    std::vector<Bar> rows, file;
    double number = 0;
    Stamp before = first_date - 1;  // the last date that traded
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (weekday(date) > 4) continue;
        ++number;
        if (rows.empty() || month_of(before) != month_of(date)) {
            rows.push_back({number, number, number, number, 0, end_of(date - 1)});
            file.push_back(rows.back());
            if (at_last_closes) file.back().timestamp = end_of(before);
        }
        for (Bar* bar : {&rows.back(), &file.back()}) {
            bar->high = bar->close = number;
            bar->volume += 1;
        }
        before = date;
    }
    std::vector<std::pair<Stamp, Stamp>> days;  // the list goes on for weeks behind the chart
    for (Stamp date = first_date; listed && date <= on(7, 31); ++date)
        if (weekday(date) < 5) days.emplace_back(end_of(date - 1), end_of(date));
    Script script;
    if ((!listed || script.set_symbol_calendar(days))
        && script.set_native_security_feed("1M", file.data(), static_cast<int>(file.size())))
        script.run(rows.data(), static_cast<int>(rows.size()), "1M", "1M");
    const std::string name = std::string("[months on file at ")
        + (at_last_closes ? "the last closes before them" : "their openings")
        + (listed ? ", all trading days listed] " : ", nothing told] ");
    if (!script.last_error().empty() || script.looks.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << script.looks.size() << " chart bars of " << rows.size() << ", '"
                  << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t bar = 0; bar < rows.size(); ++bar) {
        if (script.looks[bar] == rows[bar].close) continue;
        ok = false;
        std::cerr << "FAIL " << name << "month " << bar + 1 << ": expected its own close, " << rows[bar].close
                  << ", got " << script.looks[bar] << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool listed : {false, true})
        for (const bool at_last_closes : {false, true}) ok &= shows_own_closes(listed, at_last_closes);
    return ok ? 0 : 1;
}
