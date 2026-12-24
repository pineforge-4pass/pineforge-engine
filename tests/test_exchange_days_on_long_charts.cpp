#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Beside the exchange's own daily bars a requested week has their prices. On a chart of two weeks or of months "a finer
// request with lookahead shows the last bar that isn't stamped behind the chart bar's own opening"
// (docs/pages/mtf.md). It is the same bar whether the request stands in the script's text or is made while the script
// runs. Here one Friday trades late alone, and the exchange has no bar for it. So the week is over with Thursday's bar
// and has its final prices. The late row of the Friday lies in the same week, but it changes none of them.
// Such a date can also be the Monday that opens the chart bar. Its week is stamped with the Tuesday, behind that
// opening. So the week before is shown, and the late row changes nothing of that one, either.
//
// The rows are of an hour, from 6 to 18 o'clock, and the exchange's bars hold those from 9 to 15. The k-th row trades
// at k. The dates, the hours and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr double exchange_volume = 1000;  // no bar of the run's rows has as much

// An hour of a date. Date 0 is a Monday, 6 January 2031.
constexpr Stamp at(int date, int hour) {
    return ((native_calendar::native_civil_days(2031, 1, 6) + date) * 24 + hour) * 3'600'000;
}

// The first and the last row of a bar, and a star for the exchange's prices.
std::string rows_of(const Bar& bar) {
    return std::to_string(static_cast<int>(bar.open)) + '-' + std::to_string(static_cast<int>(bar.close))
        + (bar.volume >= exchange_volume ? "*" : "");
}

struct Script final : source::PineStrategyHost {
    std::string written = "nothing";
    struct Read {
        Stamp opened;
        std::string written, made;
    };
    std::vector<Read> reads;

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        std::string shown = "nothing";

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool) { shown = rows_of(bar); }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script() {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0600-1800:23456");
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "W", input_tf_, true, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { written = rows_of(bar); }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, "W", service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor("W", true, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        reads.push_back({bar.timestamp, written, dynamic_cast<Made&>(service.published(handle)).shown});
    }
};

// The last week that isn't stamped behind this opening. A week has the stamp of its first day on file.
std::string expected(const std::vector<Bar>& days, Stamp opening) {
    const auto week = [](const Bar& day) { return (day.timestamp - at(0, 0)) / (7 * 24 * 3'600'000); };
    const Bar *first = nullptr, *last = nullptr;
    for (const Bar& day : days) {
        if (last && week(day) == week(*last)) {
            last = &day;
        } else if (day.timestamp <= opening) {
            first = last = &day;
        } else {
            break;
        }
    }
    return first ? rows_of({first->open, last->close, first->open, last->close, exchange_volume, 0}) : "nothing";
}

// `stamp`: the hour that the exchange's bars carry. `late`: the date that trades late alone, or none.
bool check(const char* chart, int stamp, bool listed, int late) {
    std::vector<Bar> rows, days;
    SessionDates list;
    for (int date = 0; date < 60; ++date) {
        if (date % 7 > 4) continue;
        const auto first = rows.size();
        for (int hour = date == late ? 17 : 6; hour < 18; ++hour) {
            const auto k = static_cast<double>(rows.size() + 1);
            rows.push_back({k, k, k, k, 1, at(date, hour)});
        }
        if (date != late)
            days.push_back({rows[first + 3].open, rows[first + 8].close, rows[first + 3].open, rows[first + 8].close,
                            exchange_volume, at(date, stamp)});
        list.emplace_back(at(date, 6), at(date, 18));
    }
    Script script;
    const bool ready = script.set_syminfo_string("session_kind", "extended")
        && script.set_syminfo_string("extended_hours", "0600-1800:23456")
        && script.set_syminfo_string("regular_hours", "0900-1500:23456")
        && (!listed || script.set_symbol_calendar(list))
        && script.set_native_security_feed("D", days.data(), static_cast<int>(days.size()));
    if (ready) script.run(rows.data(), static_cast<int>(rows.size()), "60", chart);
    const std::string name = std::string("chart ") + chart + ", the exchange's bars stamped at " + std::to_string(stamp)
        + (listed ? ", with a list of all trading days" : "")
        + (late < 0 ? "" : ", date " + std::to_string(late) + " trades late alone");
    if (!ready || !script.last_error().empty() || script.reads.size() < 2) {
        std::cerr << "NOT COMPARED [" << name << "]: expected at least 2 chart bars without an error, got "
                  << script.reads.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (const auto& read : script.reads) {
        // Without a list a month opens with its first weekday, and here the data begin later. That bar isn't asked.
        if (read.opened < rows.front().timestamp) continue;
        const auto week = expected(days, read.opened);
        for (const bool made : {false, true}) {
            const auto& shown = made ? read.made : read.written;
            if (shown == week) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "], " << (made ? "made while the script runs" : "in the script's text")
                      << ", chart bar of date " << (read.opened - at(0, 0)) / (24 * 3'600'000) << ": expected the rows "
                      << week << ", got " << shown << '\n';
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* const chart : {"2W", "1M"})
        for (const int stamp : {6, 9})
            for (const bool listed : {false, true})
                for (const int late : {-1, 25, 28, 32}) ok &= check(chart, stamp, listed, late);
    return ok ? 0 : 1;
}
