#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <optional>
#include <vector>

// A request whose time frame is known only during the run has the same first period as a
// registered one. The data and the list of trading days begin on a Tuesday. The list does not
// name the Wednesday, but bars trade on it, and they belong to the week and the month that
// hold them: a request that has begun takes them. The dates and prices are made up.

namespace {
using namespace pineforge;

constexpr std::int64_t hour = 3'600'000, day_ms = 24 * hour;
constexpr std::int64_t tuesday = 1'898'899'200'000;  // 5 March 2030, 00:00 UTC
constexpr int opens = 9, closes = 15, dates = 40;    // the hours of a weekday, up to 13 April
constexpr const char* timeframes[] = {"D", "2D", "W", "M"};
constexpr std::size_t requests = std::size(timeframes);

struct Host final : source::PineStrategyHost {
    Host() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1500:23456");
        cursors_.reserve(requests);
    }
    // The first period of each request once it is whole.
    std::optional<Bar> registered[requests], chosen[requests];

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests; ++i)
            register_security_eval(static_cast<int>(i), timeframes[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        auto& first = registered[static_cast<std::size_t>(id)];
        if (complete && !first) first = bar;
    }
    void on_source_bar(const Bar& bar) override {
        for (std::size_t i = 0; i < requests; ++i) {
            if (i == cursors_.size())
                cursors_.push_back(make_runtime_security_cursor(timeframes[i], false, false, false));
            cursors_[i].feed({bar, bars_, bars_ + 1}, [&](const Bar& requested, bool complete) {
                if (complete && !chosen[i]) chosen[i] = requested;
            }, [] {});
        }
        ++bars_;
    }

    std::vector<source::PineRuntimeSecurityCursor> cursors_;
    std::uint64_t bars_ = 0;
};

bool same(const Bar& a, const Bar& b) {
    return a.open == b.open && a.high == b.high && a.low == b.low && a.close == b.close
        && a.volume == b.volume && a.timestamp == b.timestamp;
}

std::ostream& operator<<(std::ostream& out, const std::optional<Bar>& bar) {
    if (!bar) return out << "none";
    return out << bar->open << ' ' << bar->high << ' ' << bar->low << ' ' << bar->close << ' ' << bar->volume
               << " at " << (bar->timestamp - tuesday) / hour << " h";
}
}  // namespace

int main() {
    std::vector<Bar> bars;
    SessionDates days;
    for (int date = 0; date < dates; ++date) {
        if ((date + 1) % 7 > 4) continue;  // a Saturday or a Sunday
        const auto midnight = tuesday + date * day_ms;
        const bool named = date != 1;
        for (int time = opens; time < closes; ++time) {
            // The Wednesday has the highest and the lowest price of all.
            const double price = 100 + static_cast<double>(bars.size());
            bars.push_back({price, named ? price + 2 : 1000, named ? price - 2 : 1, price + 1, 1, midnight + time * hour});
        }
        if (named) days.emplace_back(midnight + opens * hour, midnight + closes * hour);
    }
    Host host;
    const bool taken = host.set_symbol_calendar(days);
    if (taken) host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    if (!taken || host.last_run_status() != 0 || !host.last_error().empty()) {
        std::cerr << "NOT COMPARED: expected no error, got '" << host.last_error() << "'\n";
        return 1;
    }
    bool ok = true;
    for (std::size_t i = 0; i < requests; ++i) {
        const auto &expected = host.registered[i], &got = host.chosen[i];
        const bool well = expected && got && same(*expected, *got);
        (well ? std::cout : std::cerr)
            << (well ? "" : "FAIL ") << timeframes[i] << ": the first period, open, high, low, close, volume and time: "
            << "registered " << expected << ", chosen during the run " << got << ", expected the same\n";
        ok = ok && well;
    }
    return ok ? 0 : 1;
}
