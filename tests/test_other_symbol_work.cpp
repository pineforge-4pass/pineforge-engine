#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/timezone.hpp"

#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

// The daily bars of another symbol give their trading day to its bars. The date of such a day
// is worked out when a request's expression first asks for it, and all requests for one symbol
// share it: six of them look the calendar up for these days no more often than one does, for
// every day that a run goes on, and those that don't ask not at all. The symbol trades an hour
// longer than the chart. So the first bar of a chart's day takes the symbol's last bar of the
// day before, too, and every request takes both. The dates and prices are made up.

namespace {
using namespace pineforge;
using Scope = tz_util::ZoneRestoreScope;

constexpr std::int64_t hour = 3'600'000, day_ms = 24 * hour;
constexpr std::int64_t monday = 1'904'256'000'000;  // 6 May 2030, 00:00 UTC
constexpr const char* symbol = "TEST:OTHER";

// The hours of the symbol's trading days from Monday to Friday, or one bar for each of them.
struct Feed {
    std::vector<Bar> bars;
    std::vector<std::int64_t> closes;
    void add(std::int64_t open, std::int64_t close) {
        const double price = 100 + static_cast<double>(bars.size());
        bars.push_back({price, price, price, price, 1, open});
        closes.push_back(close);
    }
};
Feed feed(int weeks, int opens, int closes, int width) {
    Feed out;
    for (int date = 0; date < weeks * 7; ++date) {
        if (date % 7 > 4) continue;
        for (int at = opens; at < closes; at += width)
            out.add(monday + date * day_ms + at * hour, monday + date * day_ms + (at + width) * hour);
    }
    return out;
}

class Host final : public source::PineStrategyHost {
public:
    Host(int requests, bool asks) : requests_(requests), asks_(asks) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1500:23456");
    }
    int read = 0;   // bars, by all requests
    int dated = 0;  // of them those whose day in force has their own date
    double sum = 0;

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int i = 0; i < requests_; ++i) register_security_eval(i, symbol, "60", input_tf_, false, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override {
        ++read;
        sum += bar.close;
        const auto* const day = asks_ ? active_native_day_partition() : nullptr;
        if (day && day->trade_day[0] == bar.timestamp / day_ms) ++dated;
    }
    void on_source_bar(const Bar&) override {}

    const int requests_;
    const bool asks_;
};

struct Played {
    std::int64_t lookups, texts;
    int read, dated;
    double sum;
};
std::optional<Played> play(int requests, bool asks, int weeks, bool daily) {
    const auto chart = feed(weeks, 9, 15, 1), hours = feed(weeks, 9, 16, 1), days = feed(weeks, 9, 16, 7);
    Host host(requests, asks);
    if (!host.set_symbol_facts(symbol, "timezone", "UTC") || !host.set_symbol_facts(symbol, "session", "0900-1600:23456")
        || !host.set_symbol_feed(symbol, "60", hours.bars.data(), hours.closes.data(), static_cast<int>(hours.bars.size()))
        || (daily
            && !host.set_symbol_feed(symbol, "1D", days.bars.data(), days.closes.data(), static_cast<int>(days.bars.size())))) {
        std::cerr << "NOT COMPARED: refused, " << host.last_error() << '\n';
        return std::nullopt;
    }
    const auto before = Scope::calendar_lookups_for_test, texts = Scope::timeframes_read_for_test;
    host.run(chart.bars.data(), static_cast<int>(chart.bars.size()), "60", "60");
    if (host.last_run_status() == 0 && host.last_error().empty())
        return Played{static_cast<std::int64_t>(Scope::calendar_lookups_for_test - before),
                      static_cast<std::int64_t>(Scope::timeframes_read_for_test - texts), host.read, host.dated,
                      host.sum};
    std::cerr << "NOT COMPARED: expected no error, got '" << host.last_error() << "'\n";
    return std::nullopt;
}

// The lookups for the symbol's days in ten more of them: those of a run that has its daily
// bars, without those of a run that hasn't. And the longer run.
struct Grown {
    std::int64_t lookups = 0;
    Played longer{};
};
std::optional<Grown> grow(int requests, bool asks) {
    Grown out;
    for (const bool daily : {false, true}) {
        const auto two = play(requests, asks, 2, daily), four = play(requests, asks, 4, daily);
        if (!two || !four) return std::nullopt;
        const auto more = four->lookups - two->lookups;
        out.lookups += daily ? more : -more;
        out.longer = *four;
    }
    return out;
}

// A chart bar shows what has closed by its end. The hours tell that end, and the bar's usual
// length counts only where they don't hold it. That takes a search which reads the timeframe
// for each bar, and here no bar needs it.
bool check_ends() {
    const auto two = play(1, false, 2, false), four = play(1, false, 4, false);
    if (!two || !four) return false;
    const auto texts = four->texts - two->texts;
    const bool few = texts < 60;
    (few ? std::cout : std::cerr) << (few ? "" : "FAIL ") << "timeframes read for sixty more chart bars: " << texts
                                  << ", expected fewer than one for each\n";
    return few;
}
}  // namespace

int main() {
    bool ok = check_ends();
    for (const bool asks : {true, false}) {
        const auto one = grow(1, asks), six = grow(6, asks);
        if (!one || !six) return 1;
        // The chart shows the hours that close by 15:00. The one behind that comes with the
        // next day, so the last one never does.
        const auto &a = one->longer, &b = six->longer;
        const bool read = a.read == 4 * 5 * 7 - 1 && b.read == 6 * a.read && b.sum == 6 * a.sum
            && a.dated == (asks ? a.read : 0) && b.dated == (asks ? b.read : 0);
        const bool same = asks ? one->lookups > 0 && six->lookups <= one->lookups : !one->lookups && !six->lookups;
        ok = ok && read && same;
        (read && same ? std::cout : std::cerr)
            << (read && same ? "" : "FAIL ") << "calendars looked up for ten more days of the symbol, "
            << (asks ? "whose date is asked for: " : "whose date nobody asks for: ") << one->lookups
            << " with one request, " << six->lookups << " with six, expected "
            << (asks ? "some and no more" : "none") << "; bars read " << a.read << " and " << b.read
            << ", expected 139 and 834, with their own date " << a.dated << " and " << b.dated << ", expected "
            << (asks ? "all" : "none") << "; sums " << a.sum << " and " << b.sum << '\n';
    }
    return ok ? 0 : 1;
}
