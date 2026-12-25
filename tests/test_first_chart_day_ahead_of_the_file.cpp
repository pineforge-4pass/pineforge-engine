#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A share's chart that is run from its own daily bars, stamped at midnight of their dates, beside the exchange's daily
// bars. A requested week or month is made of these. The first of them can count for the chart's second day: where the
// file begins with that date, and where it stamps each bar at its close, for between two sessions a stamp stands for
// the one that opens next. Then the chart's first bar lies ahead of the file. "With lookahead off, a chart bar sees the
// last period that has ended by the chart bar's end" (docs/pages/mtf.md), and the file's first week and month have only
// begun there. So no chart bar shows a price of a later day, in a request that the script is written with and in one
// that it makes while it runs. The dates and the prices are made up: each price is the number of its day.

namespace {
using namespace pineforge;

constexpr int days = 30;                       // six weeks
constexpr double exchange_volume = 1'000'000;  // no bar of the chart has as much
const std::vector<std::string> asked{"W", "M"};

// A minute of a day. Day 0 is Monday, 1 January 2029, and the days are the weekdays from it on.
constexpr std::int64_t at(int day, int minutes) {
    return ((native_calendar::native_civil_days(2029, 1, 1) + day / 5 * 7 + day % 5) * 1440 + minutes) * 60'000;
}

struct Script final : source::PineStrategyHost {
    const bool during;                    // whether the script makes its requests while it runs
    std::vector<std::vector<Bar>> reads;  // what the requests show on each chart bar

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Bar value{};

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete) value = bar;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    explicit Script(bool made) : during(made), now_(asked.size()) {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600");
        runtime_contexts().enable_history();
    }

private:
    Bar make(std::size_t place) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({place + 1, asked[place], service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(asked[place], false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Made&>(service.published(handle)).value;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !during && i < asked.size(); ++i)
            register_security_eval(static_cast<int>(i), asked[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) now_[static_cast<std::size_t>(id)] = bar;
    }
    void on_source_bar(const Bar&) override {
        for (std::size_t i = 0; during && i < asked.size(); ++i) now_[i] = make(i);
        reads.push_back(now_);
    }

    std::vector<Bar> now_;
};

// `at_close`: the exchange's file has every date and stamps its bar at 16:00. Else it begins with the second date and
// has the stamps of the chart's bars.
bool check(bool at_close, bool during) {
    std::vector<Bar> chart, official;
    for (int day = 0; day < days; ++day) {
        const double price = day + 1;
        chart.push_back({price, price, price, price, 1, at(day, 0)});
        if (at_close || day > 0)
            official.push_back({price, price, price, price, exchange_volume, at(day, at_close ? 16 * 60 : 0)});
    }
    Script script(during);
    const bool taken = script.set_native_security_feed("D", official.data(), static_cast<int>(official.size()));
    if (taken) script.run(chart.data(), days, "1D", "1D");
    const auto name = std::string("the exchange's bars ") + (at_close ? "at 16:00" : "from the second day on")
        + (during ? ", made while the script runs" : ", written in the script");
    if (!taken || !script.last_error().empty() || script.reads.size() != chart.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << days << " chart bars and no error, got "
                  << script.reads.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < asked.size(); ++i) {
        for (std::size_t bar = 0; bar < chart.size(); ++bar) {
            const double shown = script.reads[bar][i].close, day = chart[bar].close;
            if (shown <= day) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] \"" << asked[i] << "\" on day " << day
                      << ": expected a close of this day or an earlier one, got that of day " << shown << '\n';
            break;
        }
        // The later ones have the exchange's prices.
        if (const double volume = script.reads.back()[i].volume; volume < exchange_volume) {
            ok = false;
            std::cerr << "FAIL [" << name << "] \"" << asked[i]
                      << "\" on the last day: expected the exchange's bar, got one with a volume of " << volume << '\n';
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool at_close : {true, false})
        for (const bool during : {false, true}) ok &= check(at_close, during);
    return ok ? 0 : 1;
}
