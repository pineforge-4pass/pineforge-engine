#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A chart can be made of the exchange's own weeks or months, with a file of its days, weeks or months beside it
// (strategy_set_native_security_feed), and the two can carry different stamps: the opening, midnight by the exchange's
// clock or by UTC, or the close in front of the opening. By its stamp a row can then lie in another week or month of
// the file than by its date, and a requested bar ends with a row that isn't its last one. Whatever the stamps are:
// "With lookahead off, a chart bar sees the last period that has ended by the chart bar's end" (docs/pages/mtf.md). So
// it never sees a price from behind that end. That goes for a request in the script's text and for one that the script
// makes while it runs, with and without a list of all trading days.
//
// The dates and the prices are made up: each day trades at its number, and the file's bars close half a point higher.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// From a Monday, the first day of a September, to a Friday, the last weekday of the November behind it. A bar of two
// weeks begins with that Monday, too: they count from the first one of the year, 34 weeks before.
constexpr Stamp first = native_calendar::native_civil_days(2031, 9, 1);
constexpr Stamp last = native_calendar::native_civil_days(2031, 11, 28);
constexpr bool trades(Stamp date) { return (date - first) % 7 < 5; }
constexpr double price_of(Stamp date) { return static_cast<double>((date - first) / 7 * 5 + (date - first) % 7 + 1); }

struct Market {
    const char *hours, *zone, *type;
    int behind_utc;      // in hours, all the year
    int opens, closes;   // in minutes from midnight of the date
    bool friday = false; // whether a Monday opens on Friday's evening instead of Sunday's

    Stamp at(Stamp date, int minutes) const { return (date * 1440 + minutes + behind_utc * 60) * 60'000; }
    Stamp opening(Stamp date) const { return at(date - (friday && (date - first) % 7 == 0 ? 2 : 0), opens); }
};
constexpr Market markets[]{{"1800-1700", "Etc/GMT+5", "futures", 5, -360, 1020},
                           {"0930-1600", "Etc/GMT+5", "stock", 5, 570, 960},
                           {"1500-0500,0845-1345", "Etc/GMT-8", "futures", -8, -540, 825, true}};

enum class Stamped { opening, own_midnight, utc_midnight, close_before };
constexpr const char* stamp_names[]{"their openings", "midnight of the exchange", "midnight in UTC",
                                    "the close in front of them"};
Stamp stamp_of(const Market& market, Stamped stamped, Stamp date) {
    switch (stamped) {
        case Stamped::own_midnight: return market.at(date, 0);
        case Stamped::utc_midnight: return date * 86'400'000;
        case Stamped::close_before: return market.at(date - 1, market.closes);
        default: return market.opening(date);
    }
}

struct Ask {
    const char *chart, *file, *asked;
};
constexpr Ask asks[]{{"1W", "1D", "D"}, {"1W", "1D", "W"}, {"1W", "1D", "2W"}, {"1W", "1D", "M"},
                     {"1W", "1W", "W"}, {"1W", "1W", "2W"}, {"1W", "1W", "M"}, {"1W", "1M", "M"},
                     {"1M", "1D", "D"}, {"1M", "1D", "M"}, {"1M", "1W", "W"}, {"1M", "1M", "M"}};

// The number of the bar that holds a date.
Stamp bar_of(const std::string& timeframe, Stamp date) {
    if (timeframe.back() == 'M') return native_calendar::native_civil_date(date).month;
    return timeframe.back() == 'D' ? date : (date - first) / 7;
}

// What a compiled script builds for a request that it makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double shown = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete) shown = bar.close;
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<std::array<double, 2>> looks;  // by chart bar: the close that each request shows, or 0

    Script(const Market& market, const char* timeframe) : asked_(timeframe) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type(market.type);
        runtime_contexts().enable_history();
    }

private:
    double made() {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, asked_, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(asked_, false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).shown;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, asked_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) written_ = bar.close;
    }
    void on_source_bar(const Bar&) override { looks.push_back({written_, made()}); }

    const std::string asked_;
    double written_ = 0;
};
constexpr const char* requests[]{"in the script's text", "made while it runs"};

// The bars of a timeframe, each closing `above` the price of its last date.
struct Bars {
    std::vector<Bar> rows;
    std::vector<Stamp> until;  // the last date of each

    Bars(const Market& market, const char* timeframe, Stamped stamped, double above) {
        for (Stamp date = first; date <= last; ++date) {
            if (!trades(date)) continue;
            const double price = price_of(date);
            if (until.empty() || bar_of(timeframe, until.back()) != bar_of(timeframe, date)) {
                rows.push_back({price, price, price, price, 1, stamp_of(market, stamped, date)});
                until.push_back(date);
            }
            rows.back().high = rows.back().close = price + above;
            until.back() = date;
        }
    }
};

bool check(const Market& market, const Ask& ask, Stamped stamped, Stamped filed, bool listed) {
    const Bars chart(market, ask.chart, stamped, 0), file(market, ask.file, filed, 0.5);
    std::vector<std::pair<Stamp, Stamp>> days;
    for (Stamp date = first; listed && date <= last; ++date)
        if (trades(date)) days.emplace_back(market.opening(date), market.at(date, market.closes));
    Script script(market, ask.asked);
    const auto name = std::string(market.hours) + ", a chart of " + ask.chart + " at "
        + stamp_names[static_cast<int>(stamped)] + ", a file of " + ask.file + " at "
        + stamp_names[static_cast<int>(filed)] + (listed ? ", all days are listed" : "");
    if (script.set_native_security_feed(ask.file, file.rows.data(), static_cast<int>(file.rows.size()))
        && (!listed || script.set_symbol_calendar(days)))
        script.run(chart.rows.data(), static_cast<int>(chart.rows.size()), ask.chart, ask.chart);
    if (!script.last_error().empty() || script.looks.size() != chart.rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << chart.rows.size() << " bars and no error, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < std::size(requests); ++request)
        for (std::size_t bar = 0; bar < script.looks.size(); ++bar) {
            const double known = price_of(chart.until[bar]) + 0.5, got = script.looks[bar][request];
            if (got <= known) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] \"" << ask.asked << "\" " << requests[request] << ", first on bar "
                      << bar + 1 << " of " << script.looks.size() << ": expected no price behind " << known << ", got "
                      << got << '\n';
            break;
        }
    return ok;
}
}  // namespace

int main() {
    constexpr Stamped all[]{Stamped::opening, Stamped::own_midnight, Stamped::utc_midnight, Stamped::close_before};
    bool ok = true;
    for (const Ask& ask : asks)
        for (const Market& market : markets)
            for (const Stamped stamped : all)
                for (const Stamped filed : all)
                    for (const bool listed : {false, true}) ok &= check(market, ask, stamped, filed, listed);
    return ok ? 0 : 1;
}
