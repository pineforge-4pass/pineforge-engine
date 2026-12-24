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

// The exchange's own months can be stamped at the last close in front of each of them, and the file can begin inside a
// month, as the data do. Then its first bar and its second one have a stamp of the same month: those of January stand
// at the closes of 3 and of 31 January. A month has one bar in such a file. The one with the stamp in front of the
// chart bar is the chart bar's own, and the next one is the next month's. So without lookahead a request of the chart's
// own timeframe shows on each chart bar the close of this bar's own last day and never a price of the next bar, whether
// the script's text names the request or the script makes it while it runs. It is the same with weeks, and with a file
// that stamps each bar at its opening. The dates and the prices are made up: the days count from 1 on, and each trades
// at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
int month_of(Stamp date) { return static_cast<int>(native_calendar::native_civil_date(date).month); }
constexpr Stamp last_date = on(5, 30);

struct Market {
    const char *hours, *zone;
    int behind_utc;     // in minutes
    int opens, closes;  // in minutes from midnight of the date; an evening opens ahead of it
    bool friday;        // whether a Monday opens on Friday's evening instead of Sunday's

    Stamp at(Stamp date, int minutes) const { return (date * 1440 + behind_utc + minutes) * 60'000; }
    Stamp opening(Stamp date) const { return at(friday && weekday(date) == 0 ? date - 2 : date, opens); }
};
constexpr Market markets[]{{"0930-1600", "Etc/GMT+5", 300, 570, 960, false},
                           {"1800-1700", "Etc/GMT+5", 300, -360, 1020, false},
                           {"1500-0500,0845-1345", "Etc/GMT-8", -480, -540, 825, true}};

struct Chart {
    const char* timeframe;
    Stamp begins;  // inside of its first bar
};
constexpr Chart charts[]{{"1M", on(1, 6)}, {"1W", on(1, 8)}};  // a Monday and a Wednesday

enum class Stamped { opening, last_close };
constexpr const char* stamp_names[]{"their openings", "the last closes before them"};

using Looks = std::array<double, 2>;  // of the request in the text and of the one that is made while the script runs

struct Script final : source::PineStrategyHost {
    std::vector<Looks> looks;  // by chart bar

    Script(const Market& market, std::string timeframe) : asked_(std::move(timeframe)) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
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

bool shows_own_closes(const Market& market, const Chart& chart, Stamped how) {
    const std::string timeframe = chart.timeframe;
    const bool weeks = timeframe == "1W";
    const auto period = [&](Stamp date) { return weeks ? (date + 3) / 7 : Stamp{month_of(date)}; };
    std::vector<Bar> rows, file;
    double number = 0;
    Stamp before = chart.begins - (weekday(chart.begins) == 0 ? 3 : 1);  // the last date that traded
    for (Stamp date = chart.begins; date <= last_date; ++date) {
        if (weekday(date) > 4) continue;
        ++number;
        if (rows.empty() || period(before) != period(date)) {
            rows.push_back({number, number, number, number, 0, market.opening(date)});
            file.push_back(rows.back());
            if (how == Stamped::last_close) file.back().timestamp = market.at(before, market.closes);
        }
        for (Bar* bar : {&rows.back(), &file.back()}) {
            bar->high = bar->close = number;
            bar->volume += 1;
        }
        before = date;
    }
    Script script(market, timeframe);
    if (script.set_native_security_feed(timeframe, file.data(), static_cast<int>(file.size())))
        script.run(rows.data(), static_cast<int>(rows.size()), timeframe, timeframe);
    const std::string name = std::string("[") + market.hours + ", a chart of \"" + timeframe
        + "\" beside its own file at " + stamp_names[static_cast<int>(how)] + "] ";
    if (!script.last_error().empty() || script.looks.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << script.looks.size() << " chart bars of " << rows.size() << ", '"
                  << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t bar = 0; bar < rows.size(); ++bar)
        for (const std::size_t way : {std::size_t{0}, std::size_t{1}}) {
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
    for (const Market& market : markets)
        for (const Chart& chart : charts)
            for (const Stamped how : {Stamped::opening, Stamped::last_close})
                ok &= shows_own_closes(market, chart, how);
    return ok ? 0 : 1;
}
