#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A chart that is run from its own daily bars, beside the exchange's daily bars. "On a chart that is run from daily
// bars it belongs to the same date" (docs/pages/mtf.md): so a request for "D" that the script makes while it runs shows
// on each chart bar the exchange's bar of this very day, with lookahead and without it, and never the one of the day
// before. Both files are stamped at midnight of the date, which carries only a date and lies ahead of the hours, or
// both at the opening. The exchange can lack the last days: there the request shows the chart's own bar. The dates and
// the prices are made up. The k-th day trades at k, and the exchange's bar of it at 1000 + k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

struct Market {
    const char *hours, *type;
    int opens;  // in minutes from the midnight of a day's own date
};
constexpr Market markets[]{{"0930-1600", "stock", 570}, {"1800-1700", "futures", -360}, {"0400-2000", "stock", 240}};
constexpr int days = 30, on_file = 25;  // six weeks, and the exchange's file has the first five

// A minute of a day. Day 0 is Monday, 7 January 2030, and the days are the weekdays from it on.
constexpr Stamp at(int day, int minutes) {
    return ((native_calendar::native_civil_days(2030, 1, 7) + day / 5 * 7 + day % 5) * 1440 + minutes) * 60'000;
}

struct Script final : source::PineStrategyHost {
    std::vector<double> plain, ahead;  // the close that each request shows on each chart bar

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        double close = 0;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool) { close = bar.close; }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    explicit Script(const Market& market) {
        set_syminfo_type(market.type);
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }

private:
    double made(bool lookahead) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({lookahead ? 1u : 2u, "D", service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor("D", lookahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Made&>(service.published(handle)).close;
    }
    void on_source_bar(const Bar&) override {
        plain.push_back(made(false));
        ahead.push_back(made(true));
    }
};

bool check(const Market& market, bool midnight) {
    std::vector<Bar> chart, official;
    for (int day = 0; day < days; ++day) {
        const double own = day + 1, exchange = 1000 + own;
        const Stamp stamp = at(day, midnight ? 0 : market.opens);
        chart.push_back({own, own, own, own, 1, stamp});
        if (day < on_file) official.push_back({exchange, exchange, exchange, exchange, 1, stamp});
    }
    Script script(market);
    const bool taken = script.set_native_security_feed("D", official.data(), on_file);
    if (taken) script.run(chart.data(), days, "1D", "1D");
    const auto name = std::string(market.hours) + ", both files stamped at " + (midnight ? "midnight" : "the opening");
    if (!taken || !script.last_error().empty() || script.plain.size() != chart.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << days << " chart bars and no error, got "
                  << script.plain.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (const bool lookahead : {false, true})
        for (std::size_t bar = 0; bar < chart.size(); ++bar) {
            const double want = bar < official.size() ? official[bar].close : chart[bar].close;
            const double got = (lookahead ? script.ahead : script.plain)[bar];
            if (got == want) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] \"D\" " << (lookahead ? "with" : "without") << " lookahead on day "
                      << bar + 1 << ": expected the close " << want << ", got " << got << '\n';
            break;
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const bool midnight : {true, false}) ok &= check(market, midnight);
    return ok ? 0 : 1;
}
