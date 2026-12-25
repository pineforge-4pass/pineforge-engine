#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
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

// In a market with a night apart from its day the night behind the last day that traded opens the next one, also in
// front of a day off. So behind a Friday that was off the next week begins on Thursday's evening. By the hours that
// evening is the Friday's, and if nobody told the run of the day off, the week before goes on up to Friday's close. A
// file that stamps each week or month at the last close in front of it has Thursday's close for the next one, ahead of
// that evening and inside the chart bar of the week before. But it has one bar for a week or a month. So without
// lookahead a request of the chart's own timeframe shows on each chart bar the close of this bar's own last day and
// never a price of the next one, whether the script's text names the request or the script makes it while it runs. With
// the days as a second feed their prices tell what the stamps of the file are, and the request in the text shows the
// same. The dates and the prices are made up: the days that trade count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
int month_of(Stamp date) { return static_cast<int>(native_calendar::native_civil_date(date).month); }
// The first of these Fridays ends a week, and the second one ends February, too.
constexpr bool trades(Stamp date) { return weekday(date) < 5 && date != on(1, 17) && date != on(2, 28); }
constexpr Stamp last_date = on(4, 11);
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 - 480 + minutes) * 60'000; }  // eight hours ahead

struct Chart {
    const char* timeframe;
    Stamp begins;  // inside its first bar, whose stamp on file lies in the data
};
constexpr Chart charts[]{{"1M", on(1, 6)}, {"1W", on(1, 8)}};  // a Monday and a Wednesday

using Looks = std::array<double, 2>;  // of the request in the text and of the one that is made while the script runs

struct Script final : source::PineStrategyHost {
    std::vector<Looks> looks;  // by chart bar

    explicit Script(std::string timeframe) : asked_(std::move(timeframe)) {
        set_syminfo_timezone("Etc/GMT-8");
        set_syminfo_session("1500-0500,0845-1345");
        set_syminfo_type("futures");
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

    double made() {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, asked_, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(asked_, false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).price;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, asked_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) known_ = bar.close;
    }
    void on_source_bar(const Bar&) override { looks.push_back({known_, made()}); }

    const std::string asked_;
    double known_ = 0;
};

bool shows_own_closes(const Chart& chart, bool beside_days) {
    const std::string timeframe = chart.timeframe;
    const bool weeks = timeframe == "1W";
    const auto period = [&](Stamp date) { return weeks ? (date + 3) / 7 : Stamp{month_of(date)}; };
    std::vector<Bar> rows, file, days;
    double number = 0;
    Stamp before = chart.begins - (weekday(chart.begins) == 0 ? 3 : 1);  // the last date that traded
    for (Stamp date = chart.begins; date <= last_date; ++date) {
        if (!trades(date)) continue;
        ++number;
        days.push_back({number, number, number, number, 1, at(before, 900)});
        if (rows.empty() || period(before) != period(date)) {
            rows.push_back({number, number, number, number, 0, at(before, 900)});
            file.push_back(rows.back());
            file.back().timestamp = at(before, 825);
        }
        for (Bar* bar : {&rows.back(), &file.back()}) {
            bar->high = bar->close = number;
            bar->volume += 1;
        }
        before = date;
    }
    Script script(timeframe);
    if (script.set_native_security_feed(timeframe, file.data(), static_cast<int>(file.size()))
        && (!beside_days || script.set_aux_security_feed(days.data(), static_cast<int>(days.size()), "1D")))
        script.run(rows.data(), static_cast<int>(rows.size()), timeframe, timeframe);
    const std::string name = "[a chart of \"" + timeframe + "\" beside its own file at the last closes before them"
        + (beside_days ? " and the days as a second feed] " : "] ");
    if (!script.last_error().empty() || script.looks.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << script.looks.size() << " chart bars of " << rows.size() << ", '"
                  << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const std::size_t ways = beside_days ? 1 : 2;
    for (std::size_t bar = 0; bar < rows.size(); ++bar)
        for (std::size_t way = 0; way < ways; ++way) {
            if (script.looks[bar][way] == rows[bar].close) continue;
            ok = false;
            std::cerr << "FAIL " << name << (way ? "made while it runs" : "in the text") << ", chart bar " << bar + 1
                      << ": expected its own close, " << rows[bar].close << ", got " << script.looks[bar][way] << '\n';
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool beside_days : {false, true})
        for (const Chart& chart : charts) ok &= shows_own_closes(chart, beside_days);
    return ok ? 0 : 1;
}
