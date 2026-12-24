#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A file can cut its days at midnight UTC. Then a Sunday has a short day, and data that go from a Monday on begin with
// it. The list of all trading days begins with that Monday, so this first row lies ahead of the whole list. Both are
// days of one January, and the exchange's bar for this month begins with the row. "With lookahead off, a chart bar sees
// the last period that has ended by the chart bar's end. With lookahead on, it sees the period that holds the chart
// bar's start" (docs/pages/mtf.md). So on a chart of weeks nothing shows without lookahead until January is over, and
// then each month is over once. It is the same for a request in the text of a script and for one that is made while the
// script runs.
// The dates and the prices are made up: an hour opens at its number and closes half a point above it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp in_2029(int month, int day) { return native_calendar::native_civil_days(2029, month, day); }
// From a Monday to a Friday. The clocks go forward on a Sunday.
constexpr Stamp first_date = in_2029(1, 8), last_date = in_2029(6, 15), forward = in_2029(3, 11);

struct Market {
    const char *zone, *hours;
    int opens, closes;  // in hours of the date: the opening on the evening before it, and the close
    int behind_utc;     // in winter
};
constexpr Market markets[]{{"America/Chicago", "1700-1600", -7, 16, 6}, {"America/New_York", "1800-1700", -6, 17, 5}};

struct Data {
    std::vector<Bar> days, months;
    std::vector<std::pair<Stamp, Stamp>> list;
};
Data data_of(const Market& market) {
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
            const Stamp its = utc / 24;
            ++number;
            add(out.days, day, its, its * 24 * hour);
            add(out.months, month, native_calendar::native_civil_date(its).month, its * 24 * hour);
            if (at == market.opens) out.list.emplace_back(utc * hour, 0);
            out.list.back().second = (utc + 1) * hour;
        }
    }
    return out;
}

struct Shown {
    std::pair<double, double> now;  // close and close[1]
    std::vector<double> over;       // the closes of the finished months
    void take(const Bar& bar, bool complete, bool ahead) {
        if (complete || ahead) now = {bar.close, over.empty() ? 0 : over.back()};
        if (complete) over.push_back(bar.close);
    }
};

struct Script final : source::PineStrategyHost {
    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Shown shown;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) { shown.take(bar, complete, cursor.lookahead_on); },
                        [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    std::vector<std::pair<double, double>> chart;  // the opening and the close of each bar
    // Without lookahead and with it, in the script's text and then made while it runs: what each chart bar shows.
    std::vector<std::pair<double, double>> reads[4];
    Shown shown[4];

    explicit Script(const Market& market) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const int ahead : {0, 1}) register_security_eval(ahead, "M", input_tf_, ahead != 0, false);
    }
    void evaluate_security(int ahead, const Bar& bar, bool complete) override {
        shown[ahead].take(bar, complete, ahead != 0);
    }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (const std::uint64_t ahead : {0, 1}) {
            const auto handle = service.get_or_create({ahead + 1, "M", service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor("M", ahead != 0, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown[2 + ahead] = dynamic_cast<const Made&>(service.published(handle)).shown;
        }
        chart.emplace_back(bar.open, bar.close);
        for (std::size_t way = 0; way < 4; ++way) reads[way].push_back(shown[way].now);
    }
};

bool check(const Market& market, const std::string& timeframe, bool listed) {
    const auto data = data_of(market);
    const auto name = std::string(market.hours) + ", a chart of " + timeframe + (listed ? " with the list" : "");
    Script script(market);
    if (script.set_native_security_feed("M", data.months.data(), static_cast<int>(data.months.size()))
        && (!listed || script.set_symbol_calendar(data.list)))
        script.run(data.days.data(), static_cast<int>(data.days.size()), "1D", timeframe);
    if (!script.last_error().empty() || script.chart.size() < 10) {
        std::cerr << "NOT COMPARED [" << name << "]: expected chart bars and no error, got " << script.chart.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t way = 0; way < 4; ++way) {
        const bool ahead = way % 2 != 0;
        const auto place = "FAIL [" + name + "] " + (ahead ? "with lookahead" : "without lookahead")
            + (way < 2 ? "" : ", made while the script runs");
        // Nothing tells whether the bars with which the data end go on.
        for (std::size_t bar = 0; bar + 1 < script.chart.size(); ++bar) {
            const auto& [opens, closes] = script.chart[bar];
            std::pair<double, double> want;
            for (const Bar& month : data.months)
                if (ahead ? month.open <= opens : month.close <= closes) want = {month.close, want.first};
            const auto& got = script.reads[way][bar];
            if (got == want) continue;
            ok = false;
            std::cerr << place << " on the chart bar from " << opens << " to " << closes << ": expected " << want.first
                      << " behind " << want.second << ", got " << got.first << " behind " << got.second << '\n';
            break;
        }
        const auto& over = script.shown[way].over;
        for (std::size_t month = 0; month < over.size(); ++month) {
            if (month < data.months.size() && over[month] == data.months[month].close) continue;
            ok = false;
            std::cerr << place << ", finished month " << month + 1 << ": expected the close "
                      << (month < data.months.size() ? data.months[month].close : 0) << ", got " << over[month] << '\n';
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const char* const timeframe : {"1W", "2W"})
            for (const bool listed : {false, true}) ok &= check(market, timeframe, listed);
    return ok ? 0 : 1;
}
