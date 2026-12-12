// TradingView readings W1a and W1b. The chart reads the confirmed weekly
// bar and the four-hour bar's time and time_close with lookahead on.
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60'000, day = 1440 * minute;
constexpr auto monday = (4 + 4000 * 7) * day;
struct Read {
    std::int64_t stamp, week, open, end;
    int weeks;
    double close;
};
struct Requests final : source::PineStrategyHost {
    explicit Requests(bool input) : from_input(input) {}
    bool from_input;
    Read now{};
    std::vector<Read> reads;
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (from_input) {
            register_security_eval(0, get_input_string("Week", "W"), input_tf_, false, false);
            register_security_eval(1, get_input_string("Hours", "240"), input_tf_, true, false);
        } else {
            register_security_eval(0, "W", input_tf_, false, false);
            register_security_eval(1, "240", input_tf_, true, false);
        }
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        if (site == 0 && complete) {
            now.week = bar.timestamp;
            now.close = bar.close;
            ++now.weeks;
        } else if (site == 1) {
            now.open = bar.timestamp;
            now.end = time_close();
        }
    }
    void on_source_bar(const Bar& bar) override {
        now.stamp = bar.timestamp;
        reads.push_back(now);
    }
};

bool run(bool continuous, bool from_input) {
    Requests host(from_input);
    host.set_syminfo_string("tickerid", continuous ? "AAA:ALL" : "AAA:ONE");
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(continuous ? "24x7" : "0930-1600:23456");
    std::vector<std::pair<std::int64_t, std::int64_t>> sessions;
    std::vector<Bar> bars;
    std::vector<Read> expected;
    Read last{};
    for (int w = 0; w < 4; ++w) {
        const int days = continuous ? 7 : 5;
        for (int d = 0; d < days; ++d) {
            // A closed Wednesday does not move the final Friday. A listed
            // short Friday clips its only four-hour bar and the weekly bar.
            if (!continuous && w == 2 && d == 2) continue;
            const auto date = monday + (7 * w + d) * day;
            const auto open = date + (continuous ? 0 : 570) * minute;
            const auto close = date + (continuous ? 1440 : w == 1 && d == 4 ? 780 : 960) * minute;
            sessions.emplace_back(open, close);
            if (w == 3) continue;
            for (auto t = open; t < close; t += 15 * minute) {
                const double price = 211 + static_cast<double>(bars.size());
                bars.push_back({price, price, price, price, 1, t});
                if (d + 1 == days && t + 15 * minute == close) {
                    last.week = monday + 7 * w * day + (continuous ? 0 : 570) * minute;
                    last.close = price;
                    ++last.weeks;
                }
                const auto width = 240 * minute;
                last.open = open + (t - open) / width * width;
                last.end = std::min(close, last.open + width);
                last.stamp = t;
                expected.push_back(last);
            }
        }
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
    bool weeks_ok = true, grid_ok = true;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& a = host.reads[i];
        const auto& e = expected[i];
        if (a.stamp != e.stamp) {
            std::fprintf(stderr, "NOT COMPARED: chart bar expected %lld got %lld\n",
                         (long long)e.stamp, (long long)a.stamp);
            return false;
        }
        const bool week = a.week == e.week && a.weeks == e.weeks && a.close == e.close;
        const bool grid = a.open == e.open && a.end == e.end;
        if ((!week && weeks_ok) || (!grid && grid_ok)) {
            std::fprintf(stderr, "FAIL %s input=%d at %lld: week/count/close/open/end"
                         " expected %lld/%d/%g/%lld/%lld got %lld/%d/%g/%lld/%lld\n",
                         continuous ? "W1a" : "W1b", from_input, (long long)e.stamp,
                         (long long)e.week, e.weeks, e.close, (long long)e.open, (long long)e.end,
                         (long long)a.week, a.weeks, a.close, (long long)a.open, (long long)a.end);
        }
        weeks_ok &= week;
        grid_ok &= grid;
    }
    return weeks_ok && grid_ok;
}
}

int main() {
    bool ok = true;
    for (bool all_day : {true, false})
        for (bool input : {false, true})
            ok &= run(all_day, input);
    return ok ? 0 : 1;
}
