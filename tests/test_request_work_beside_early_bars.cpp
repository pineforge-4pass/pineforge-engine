#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/source/pine_host_reads.hpp"
#include "../src/timezone.hpp"

#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// On a chart with early and late bars a requested day or week holds the regular hours alone.
// The request asks at the edges of these hours which bars they hold. The bars between the edges
// are only added, or only counted: one-minute bars need no more questions and no more whole
// steps than five-minute bars of the same hours. So it is for a request that stands in the
// script, from the chart's bars and from finer ones, and for one that the script makes while it
// runs, with lookahead and without it.
//
// The evening on which a listed day off begins to trade is such an edge, too: "What trades in them
// on a listed day off belongs to the next trading day, which opens there" (docs/pages/mtf.md).
// There each bar is asked for, so only the prices and volumes are compared. The dates and prices
// are made up.

namespace {
using namespace pineforge;
using Scope = tz_util::ZoneRestoreScope;

constexpr std::int64_t minute = 60'000, day_ms = 1440 * minute;
constexpr std::int64_t monday = 1'901'232'000'000;  // 1 April 2030, 00:00 UTC
constexpr int weeks = 2, days_a_week = 5;

struct Market {
    const char *name, *session, *regular;
    // In minutes from the midnight that begins the trading date.
    int first_early, opens, closes, last_late;
    int day_off;  // that trades all the same, as a date behind the first Monday; -1 for none
};
constexpr Market share{"", "0600-1800", "0900-1500", 360, 540, 900, 1080, -1};
constexpr Market evening{", from the evening on, with a day off that trades", "1700-1630", "1800-1600",
                         -420, -360, 960, 990, 2};

enum class Way { written, finer, made };
struct Request {
    const char* timeframe;
    int days;  // in one requested bar
    Way way;
    bool ahead;
};

struct Asked {
    std::int64_t searches = 0, lookups = 0, buckets = 0, steps = 0;
};
Asked asked_so_far() {
    const auto number = [](auto count) { return static_cast<std::int64_t>(count); };
    return {number(Scope::days_searched_for_test), number(Scope::calendar_lookups_for_test),
            number(Scope::buckets_asked_for_test), number(source::detail::request_steps_for_test)};
}
Asked operator-(const Asked& a, const Asked& b) {
    return {a.searches - b.searches, a.lookups - b.lookups, a.buckets - b.buckets, a.steps - b.steps};
}

class Host;

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Host& host;
    Made(source::PineRuntimeSecurityCursor reads, Host& of) : cursor(std::move(reads)), host(of) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override;
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

class Host final : public source::PineStrategyHost {
public:
    // Without a request for what the chart alone asks.
    Host(const Market& market, const Request* request) : request_(request) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.session);
        set_syminfo_string("session_kind", "extended");
        set_syminfo_string("extended_hours", market.session);
        set_syminfo_string("regular_hours", market.regular);
        if (market.day_off >= 0) add_session_holiday(20300401 + market.day_off);
        if (made()) runtime_contexts().enable_history();
    }

    Asked first, last;     // as the first and the last bar of the chart begin their calculation
    std::size_t bars = 0;  // of the chart
    int periods = 0;       // that the request has read
    double volume = 0;     // of all of them
    bool beside = false;   // one of them has a price from beside the regular hours

    void take(const Bar& bar, bool complete) {
        if (!complete) return;
        ++periods;
        volume += bar.volume;
        beside = beside || bar.high != 100 || bar.low != 100;
    }

private:
    bool made() const { return request_ && request_->way == Way::made; }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (request_ && !made()) register_security_eval(0, request_->timeframe, input_tf_, request_->ahead, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override { take(bar, complete); }
    void on_source_bar(const Bar&) override {
        last = asked_so_far();
        if (!bars++) first = last;
        if (!made()) return;
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, request_->timeframe, service.active_context()}, [&] {
            return std::make_unique<Made>(
                make_runtime_security_cursor(request_->timeframe, request_->ahead, false, false), *this);
        });
        service.advance(handle, runtime_security_frontier());
    }

    const Request* const request_;
};

void Made::consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) {
    cursor.feed(event, [&](const Bar& bar, bool complete) { host.take(bar, complete); }, [] {});
}

// Bars of so many minutes. In the regular hours each has as much volume, and a price of 100.
std::vector<Bar> bars_of(const Market& market, int minutes) {
    std::vector<Bar> bars;
    for (int date = 0; date < weeks * 7; ++date) {
        if (date % 7 >= days_a_week) continue;
        for (int time = market.first_early; time < market.last_late; time += minutes) {
            const bool regular = market.opens <= time && time < market.closes;
            const double price = regular ? 100 : time < market.opens ? 1 : 900;
            bars.push_back({price, price, price, price, regular ? 1.0 * minutes : 1e6,
                            monday + date * day_ms + time * minute});
        }
    }
    return bars;
}

// The volume of so many requested bars from the first one on: a day behind a day off that trades
// has that of both.
double volume_of(const Market& market, const Request& request, int periods) {
    const bool holds_both = market.day_off >= 0 && (request.days == days_a_week ? false : periods > market.day_off);
    return 1.0 * (periods * request.days + holds_both) * (market.closes - market.opens);
}

struct Played {
    Asked asked;  // by the request
    int periods;
};

// From bars of so many minutes, the chart's own or beside a chart of 60.
std::optional<Played> play(const Market& market, const Request& request, int minutes) {
    const bool finer = request.way == Way::finer;
    const auto rows = bars_of(market, minutes), chart = finer ? bars_of(market, 60) : rows;
    const auto name = std::to_string(finer ? 60 : minutes);
    std::optional<Played> out;
    Asked alone;
    for (const bool with : {false, true}) {
        Host host(market, with ? &request : nullptr);
        const bool taken = !finer
            || host.set_aux_security_feed(rows.data(), static_cast<int>(rows.size()), std::to_string(minutes));
        if (taken) host.run(chart.data(), static_cast<int>(chart.size()), name, name);
        const double held = volume_of(market, request, host.periods);
        // At least the first week is over.
        const int fewest = !with ? 0 : market.day_off < 0 ? 1 : request.days == 1 ? days_a_week - 1 : 1;
        if (!taken || host.last_run_status() != 0 || !host.last_error().empty() || host.bars != chart.size()
            || host.beside || host.volume != held || host.periods < fewest) {
            std::cerr << "FAIL " << request.timeframe << market.name << " from bars of " << minutes << ": expected "
                      << chart.size() << " bars, " << fewest << " periods or more, prices of the regular hours alone, "
                      << "a volume of " << held << " and no error, got " << host.bars << " bars, " << host.periods
                      << " periods, " << (host.beside ? "others" : "these") << ", " << host.volume << ", '"
                      << host.last_error() << "'\n";
            return std::nullopt;
        }
        const auto asked = host.last - host.first;
        if (with) out = Played{asked - alone, host.periods};
        else alone = asked;
    }
    return out;
}
}  // namespace

int main() {
    constexpr struct { const char* timeframe; int days; } timeframes[] = {{"D", 1}, {"2D", 2}, {"W", days_a_week}};
    constexpr struct { const char* name; Way way; } ways[] = {
        {"", Way::written}, {", from finer bars", Way::finer}, {", made while the script runs", Way::made}};
    bool ok = true;
    for (const Market* market : {&share, &evening}) {
        const bool trades_off = market->day_off >= 0;
        // The days of a market stay from run to run, so nothing is counted in the runs that look them up.
        (void)play(*market, {"D", 1, Way::written, false}, 5);
        for (const auto& [name, way] : ways) {
            for (const bool ahead : {false, true}) {
                for (const auto& [timeframe, days] : timeframes) {
                    if (trades_off && days == 2) continue;  // the pairs are counted from 1 January on
                    const Request request{timeframe, days, way, ahead};
                    const auto five = play(*market, request, 5), one = play(*market, request, 1);
                    if (!five || !one) {
                        std::cerr << "FAIL " << timeframe << name << market->name << (ahead ? ", with lookahead" : "")
                                  << ": see above\n";
                        ok = false;
                        continue;
                    }
                    const auto &a = five->asked, &b = one->asked;
                    const bool same = five->periods == one->periods
                        && (trades_off || (b.searches <= a.searches && b.lookups <= a.lookups
                                           && b.buckets <= a.buckets && b.steps <= a.steps));
                    (same ? std::cout : std::cerr)
                        << (same ? "" : "FAIL ") << timeframe << name << market->name
                        << (ahead ? ", with lookahead" : "")
                        << ": days searched, calendars looked up, buckets asked for and whole steps: "
                        << a.searches << ", " << a.lookups << ", " << a.buckets << ", " << a.steps
                        << " with bars of five minutes, " << b.searches << ", " << b.lookups << ", " << b.buckets
                        << ", " << b.steps << " with bars of one, expected " << (trades_off ? "any number" : "no more")
                        << "; periods " << five->periods << " and " << one->periods << ", expected the same\n";
                    ok = ok && same;
                }
            }
        }
    }
    return ok ? 0 : 1;
}
