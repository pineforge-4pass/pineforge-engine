// TradingView reading D1: the night leg and the following day leg have the
// same trading date, but each has its own first and last regular bar.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60'000, day = 1440 * minute;
constexpr auto monday = (4 + 4100 * 7) * day;
struct Read {
    std::int64_t stamp, date;
    bool first, first_regular, last, last_regular, market;
};
struct Legs final : source::PineStrategyHost {
    std::vector<Read> reads;
    void on_source_bar(const Bar& bar) override {
        reads.push_back({bar.timestamp, pine_time_tradingday_calendar(bar.timestamp),
                         session_isfirstbar_, session_isfirstbar_regular_, session_islastbar_,
                         session_islastbar_regular_, session_ismarket_});
    }
};

bool run(bool risk_legs) {
    Legs host;
    host.set_syminfo_string("tickerid", "AAA:LEG");
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("1500-0500,0845-1345:23456");
    host.set_syminfo_metadata("session_legs", risk_legs ? 1.0 : 0.0);
    std::vector<Bar> bars;
    std::vector<Read> expected;
    std::vector<std::pair<std::int64_t, std::int64_t>> sessions;
    const auto leg = [&](std::int64_t open, std::int64_t close, std::int64_t date) {
        for (auto t = open; t < close; t += 15 * minute) {
            bars.push_back({211, 213, 210, 212, 1, t});
            const bool first = t == open, last = t + 15 * minute == close;
            expected.push_back({t, date, first, first, last, last, true});
        }
    };
    // Thursday night dates to Friday. Friday night, on both sides of
    // midnight, dates to Monday. Both day legs date to their own day.
    for (int opening_day : {3, 4}) {
        const auto night = monday + opening_day * day;
        const auto date = monday + (opening_day == 3 ? 4 : 7) * day;
        const auto open = night + 900 * minute, close = date + 825 * minute;
        sessions.emplace_back(open, close);
        leg(open, night + day + 300 * minute, date);
        leg(date + 525 * minute, close, date);
    }
    if (!host.set_symbol_calendar(sessions)) {
        std::fprintf(stderr, "NOT COMPARED: expected calendar accepted, got rejected\n");
        return false;
    }
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (!host.last_error().empty() || host.reads.size() != expected.size()) {
        std::fprintf(stderr, "NOT COMPARED: expected %zu bars and no error, got %zu '%s'\n",
                     expected.size(), host.reads.size(), host.last_error().c_str());
        return false;
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& a = host.reads[i];
        const auto& e = expected[i];
        if (a.stamp != e.stamp) {
            std::fprintf(stderr, "NOT COMPARED: chart bar expected %lld got %lld\n",
                         (long long)e.stamp, (long long)a.stamp);
            return false;
        }
        if (a.date != e.date || a.first != e.first || a.first_regular != e.first_regular ||
            a.last != e.last || a.last_regular != e.last_regular || !a.market) {
            std::fprintf(stderr, "FAIL D1 metadata=%d at %lld: date/first/first regular/last/"
                         "last regular/market expected %lld/%d/%d/%d/%d/1 got %lld/%d/%d/%d/%d/%d\n",
                         risk_legs, (long long)e.stamp, (long long)e.date, e.first, e.first_regular,
                         e.last, e.last_regular, (long long)a.date, a.first, a.first_regular,
                         a.last, a.last_regular, a.market);
            return false;
        }
    }
    return true;
}
}

int main() {
    const bool off = run(false);
    const bool on = run(true);
    return off && on ? 0 : 1;
}
