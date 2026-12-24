#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A file can cut its days and its months at one time by UTC, such as 21:00 all year. In New York that is the close in
// summer and an hour ahead of it in winter. A day that begins there on a winter's Friday has the last hour of the week
// alone, and the file counts it for the Saturday. Where a month ends on that Friday, the next one on file begins with
// this hour, inside the last day of the chart's month. "With lookahead off, a chart bar sees the last period that has
// ended by the chart bar's end" (docs/pages/mtf.md). So on a chart of months that the run joins from these days January
// shows January, and not yet the close of February. It is the same with the list of all trading days, and for a request
// that is made while the script runs. So it is where the days are whole sessions and the months alone are cut there.
// January and February end on a Friday here. The dates and the prices are made up: an hour opens at its number and
// closes half a point above it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr int cut = 21;  // when each month of the file begins, and each day that isn't a whole one, in hours of UTC
constexpr Stamp in_2031(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
// From a Monday to a Friday. The clocks go forward on a Sunday.
constexpr Stamp first_date = in_2031(1, 6), last_date = in_2031(7, 25), forward = in_2031(3, 9);

struct Market {
    const char *zone, *hours;
    int opens, closes;  // in hours of the date: the opening on the evening before it, and the close
    int behind_utc;     // in winter
};
constexpr Market markets[]{{"America/Chicago", "1700-1600", -7, 16, 6},
                           {"America/New_York", "1800-1700", -6, 17, 5},
                           {"America/New_York", "1700-1700:23456", -7, 17, 5}};

struct Data {
    std::vector<Bar> days, months;
    std::vector<std::pair<Stamp, Stamp>> list;
};
Data data_of(const Market& market, bool whole_days) {
    Data out;
    Stamp day = -1, month = -1;
    int number = 0;
    const auto add = [&](std::vector<Bar>& bars, Stamp& before, Stamp its, Stamp stamp) {
        const double opens = number, closes = number + 0.5;
        if (its != before) bars.push_back({opens, closes, opens, closes, 0, stamp});
        before = its;
        bars.back().high = bars.back().close = closes;
        bars.back().volume += 1;
    };
    for (Stamp date = first_date; date <= last_date; ++date) {
        if ((date - first_date) % 7 > 4) continue;
        for (int at = market.opens; at < market.closes; ++at) {
            const Stamp utc = date * 24 + at + market.behind_utc - ((at < 0 ? date - 1 : date) < forward ? 0 : 1);
            const Stamp begins = (utc - cut) / 24;
            // The first month begins with the first day.
            const Stamp stamp = whole_days && out.months.empty() ? utc * hour : (begins * 24 + cut) * hour;
            ++number;
            if (whole_days) add(out.days, day, date, utc * hour);
            else add(out.days, day, begins, stamp);
            // Most of such a day lies on the next date, and the file counts it for that.
            add(out.months, month, native_calendar::native_civil_date(begins + 1).month, stamp);
            if (at == market.opens) out.list.emplace_back(utc * hour, 0);
            out.list.back().second = (utc + 1) * hour;
        }
    }
    return out;
}

struct Shown {
    std::pair<double, double> now;  // close and close[1]
    double last = 0;                // the close of the last month that was over
    void take(const Bar& bar, bool complete) {
        if (!complete) return;
        now = {bar.close, last};
        last = bar.close;
    }
};

struct Script final : source::PineStrategyHost {
    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Shown shown;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) { shown.take(bar, complete); }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    std::vector<double> closes;                       // of the chart's own bars
    std::vector<std::pair<double, double>> reads[2];  // of the request in the script's text, and of the made one

    explicit Script(const Market& market) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }

private:
    Shown written_;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "M", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override { written_.take(bar, complete); }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, "M", service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor("M", false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        closes.push_back(bar.close);
        reads[0].push_back(written_.now);
        reads[1].push_back(dynamic_cast<const Made&>(service.published(handle)).shown.now);
    }
};

bool check(const Market& market, bool whole_days, bool listed) {
    const auto data = data_of(market, whole_days);
    const auto name = std::string(market.hours) + (whole_days ? ", whole days" : "") + (listed ? " with the list" : "");
    Script script(market);
    if (script.set_native_security_feed("M", data.months.data(), static_cast<int>(data.months.size()))
        && (!listed || script.set_symbol_calendar(data.list)))
        script.run(data.days.data(), static_cast<int>(data.days.size()), "1D", "1M");
    if (!script.last_error().empty() || script.closes.size() < 6) {
        std::cerr << "NOT COMPARED [" << name << "]: expected chart bars and no error, got " << script.closes.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t way = 0; way < 2; ++way) {
        // Nothing tells whether the bars with which the data end go on.
        for (std::size_t bar = 0; bar + 1 < script.closes.size(); ++bar) {
            std::pair<double, double> want;
            for (const Bar& month : data.months)
                if (month.close <= script.closes[bar]) want = {month.close, want.first};
            const auto& got = script.reads[way][bar];
            if (got == want) continue;
            ok = false;
            std::cerr << "FAIL [" << name << (way ? "] made while the script runs" : "] in the script's text")
                      << ", on the chart bar that closes at " << script.closes[bar] << ": expected " << want.first
                      << " behind " << want.second << ", got " << got.first << " behind " << got.second << '\n';
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const bool whole_days : {false, true})
            for (const bool listed : {false, true}) ok &= check(market, whole_days, listed);
    return ok ? 0 : 1;
}
