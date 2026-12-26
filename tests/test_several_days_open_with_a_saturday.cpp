#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// With lookahead on, a chart bar reads of finer requested bars "the one at the chart bar's opening", and a request
// inside another one "shows the bar in which the outer bar opens" (docs/pages/mtf.md). A bar of two days can open
// with a Saturday that trades: by the list of all trading days, or because its rows show it and nobody has told the
// run. The usual hours leave that date out. Beside the exchange's daily bars that are stamped at midnight, the bar
// still opens with the Saturday and not with the Monday, whose prices lie ahead of it. The dates and the prices are
// made up: a row trades at its number, and no row has the close of an official bar.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp first = native_calendar::native_civil_days(2030, 1, 1);  // a Tuesday
constexpr int trades_until = 11, listed_until = 25;                      // of January

constexpr double official_close(int date) { return 5000 + date; }

// Two days are the 1st and the 2nd, the 3rd and the 4th, the Saturday and the 7th, the 8th and the 9th, and the 10th
// and the 11th. Five of them end with the Saturday and with the 11th.
// expectation corrected: five days close with their last row, 30 and 60 -> with the official close of their last date,
// because a run of days is made of the exchange's days on file, as a week is.
constexpr const char* requests[]{"D", "D in 2D", "5D in 2D"};
using Closes = std::array<double, std::size(requests)>;
const std::vector<Closes> expected{{official_close(1), official_close(1), official_close(5)},
                                   {official_close(3), official_close(3), official_close(5)},
                                   {official_close(5), official_close(5), official_close(5)},
                                   {official_close(8), official_close(8), official_close(11)},
                                   {official_close(10), official_close(10), official_close(11)}};

struct Script final : source::PineStrategyHost {
    const bool during;          // whether the requests are made while the script runs
    std::vector<Closes> shown;  // by chart bar

    explicit Script(bool made) : during(made) { runtime_contexts().enable_history(); }
    void inside() {
        now_[1] = ask(3, "D");
        now_[2] = ask(4, "5D");
    }

private:
    // What generated code builds for a request that a script makes while it runs.
    struct Request final : RuntimeContextEvaluator {
        Script& script;
        source::PineRuntimeSecurityCursor cursor;
        const bool outer;
        double close = 0;

        Request(Script& owner, source::PineRuntimeSecurityCursor made, bool asks)
            : script(owner), cursor(std::move(made)), outer(asks) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool) {
                close = bar.close;
                if (!outer) return;
                const source::PineRuntimeSecurityScope body(script, cursor);
                script.inside();
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    double ask(std::uint64_t place, const char* timeframe, bool outer = false) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({place, timeframe, service.active_context()}, [&] {
            return std::make_unique<Request>(*this, make_runtime_security_cursor(timeframe, true, false, false), outer);
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Request&>(service.published(handle)).close;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (during) return;
        register_security_eval(0, "D", input_tf_, true, false);
        register_security_eval(1, "2D", input_tf_, true, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        if (id == 0) now_[0] = bar.close;
        else inside();
    }
    void on_source_bar(const Bar&) override {
        if (during) {
            now_[0] = ask(1, "D");
            (void)ask(2, "2D", true);
        }
        shown.push_back(now_);
    }

    Closes now_{};
};

bool check(bool told, bool during) {
    const auto name = std::string(told ? "a listed Saturday" : "a Saturday that nobody told")
        + (during ? ", requests made during the run" : ", registered requests");
    std::vector<SessionDates::value_type> list;
    std::vector<Bar> rows, official;
    for (int date = 1; date <= listed_until; ++date) {
        const bool saturday = date == 5;
        if (!saturday && (first + date - 1 + 3) % 7 > 4) continue;
        const Stamp midnight = (first + date - 1) * 24 * hour;
        list.emplace_back(midnight + 9 * hour, midnight + 15 * hour);
        if (date > trades_until) continue;
        for (int at = 9; at < 15; ++at) {
            const auto number = static_cast<double>(rows.size() + 1);
            rows.push_back({number, number, number, number, 1, midnight + at * hour});
        }
        const double close = official_close(date);
        official.push_back({close, close, close, close, 6, midnight});
    }
    Script script(during);
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session("0900-1500");
    script.set_syminfo_type("stock");
    const bool taken = (!told || script.set_symbol_calendar(list))
        && script.set_native_security_feed("1D", official.data(), static_cast<int>(official.size()));
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "60", "2D");
    if (!taken || script.last_run_status() || !script.last_error().empty()
        || script.shown.size() != expected.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << expected.size() << " chart bars, got "
                  << script.shown.size() << "; '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < std::size(requests); ++request)
        for (std::size_t bar = 0; bar < expected.size(); ++bar) {
            if (script.shown[bar][request] == expected[bar][request]) continue;
            std::cerr << "FAIL [" << name << "] " << requests[request] << " with lookahead on chart bar " << bar + 1
                      << " of " << expected.size() << ": expected " << expected[bar][request] << ", got "
                      << script.shown[bar][request] << '\n';
            ok = false;
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool told : {true, false})
        for (const bool during : {false, true}) ok &= check(told, during);
    return ok ? 0 : 1;
}
