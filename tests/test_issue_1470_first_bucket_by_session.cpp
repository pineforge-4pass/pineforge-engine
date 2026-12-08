#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <vector>

namespace {

using pineforge::Bar;

constexpr std::int64_t kHour = 3'600'000;
constexpr std::int64_t kDay = 24 * kHour;
constexpr std::int64_t kStep = kHour / 4;
constexpr std::int64_t kOpen = 4 * kDay + 16 * kHour;
constexpr std::array<const char*, 2> kRequests{"60", "D"};

struct Session {
    const char* hours;
    std::int64_t length;
    bool needs_whole_first_bucket;
};

// The first confirmed request.security result for time on each timeframe.
class RequestedTime final : public pineforge::source::PineStrategyHost {
public:
    std::array<std::optional<std::int64_t>, kRequests.size()> first_open{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < kRequests.size(); ++i) {
            register_security_eval(static_cast<int>(i), kRequests[i], "15", false, false);
        }
    }

    void evaluate_security(int id, const Bar& bar, bool complete) override {
        auto& open = first_open.at(static_cast<std::size_t>(id));
        if (complete && !open) open = bar.timestamp;
    }

    void on_source_bar(const Bar&) override {}
};

bool check(const std::vector<Bar>& bars, const Session& session,
           const char* type, bool missing_first_bar) {
    RequestedTime request;
    request.set_syminfo_timezone("UTC");
    request.set_syminfo_session(session.hours);
    request.set_syminfo_type(type);
    const int skip = missing_first_bar ? 1 : 0;
    request.run(bars.data() + skip, static_cast<int>(bars.size()) - skip, "15", "15");
    if (!request.last_error().empty()) {
        std::fprintf(stderr, "%s: %s\n", type, request.last_error().c_str());
        return false;
    }
    const bool omit = missing_first_bar && session.needs_whole_first_bucket;
    const std::array<std::int64_t, kRequests.size()> expected{
        kOpen + (omit ? kHour : 0), kOpen + (omit ? kDay : 0)};
    bool matches = true;
    for (std::size_t i = 0; i < kRequests.size(); ++i) {
        if (request.first_open[i] == expected[i]) continue;
        std::fprintf(stderr, "%s, %s, %s, %s start: first open %lld, expected %lld\n",
                     session.hours, type, kRequests[i], missing_first_bar ? "partial" : "aligned",
                     static_cast<long long>(request.first_open[i].value_or(-1)),
                     static_cast<long long>(expected[i]));
        matches = false;
    }
    return matches;
}

}  // namespace

int main() {
    constexpr Session sessions[] = {{"1600-1600", kDay, true}, {"1600-2000", 4 * kHour, false}};
    bool matches = true;
    for (const auto& session : sessions) {
        std::vector<Bar> bars;
        for (auto open = kOpen; open < kOpen + 3 * kDay; open += kDay) {
            for (auto t = open; t < open + session.length; t += kStep) {
                bars.push_back({10, 10, 10, 10, 1, t});
            }
        }
        for (const char* type : {"forex", "futures"}) {
            matches = check(bars, session, type, false) && matches;
            matches = check(bars, session, type, true) && matches;
        }
    }
    return matches ? 0 : 1;
}
