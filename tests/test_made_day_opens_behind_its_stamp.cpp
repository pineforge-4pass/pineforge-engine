#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Beside a chart of days that the run joins from shorter rows, a request of "D" shows the exchange's own daily bars
// where the run has them (strategy_set_native_security_feed). A date with hours of its own can open later than usual,
// and the exchange stamps its bar at the usual opening all the same. That bar is the later date's: the chart bar before
// it doesn't show it, which would be a price of the next day, and the date itself shows it. So it is for a request
// that the script makes during the run, as for one that is known before it. The dates, the hours and the prices are
// made up. The exchange's prices lie a thousand above those of the rows, so each value tells where it comes from.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
// The 7th of January 2030 is a Monday. A trading day opens at 18:00 on the evening before its date.
constexpr Stamp january(int day) { return native_calendar::native_civil_days(2030, 1, 1) + day - 1; }
constexpr int usual_opening = -360, closes = 1020;  // in minutes of the date
constexpr const char* hours = "1800-1700";

struct Late {
    int day;            // of January
    const char* hours;  // that this date has
    int opens;
};
constexpr Late late_days[]{{9, "1830-1700", -330}, {16, "1930-1700", -270}, {17, "1930-1700", -270}};

int opening_of(int day) {
    for (const Late& late : late_days)
        if (late.day == day) return late.opens;
    return usual_opening;
}

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Bar now{};

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) { now = bar; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<Bar> chart, known, made;  // the chart's bars, and what the two requests show on each of them

    explicit Script(bool lookahead) : lookahead_(lookahead) {
        runtime_contexts().enable_history();
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, lookahead_, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { now_ = bar; }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, "D", service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor("D", lookahead_, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        chart.push_back(bar);
        known.push_back(now_);
        made.push_back(dynamic_cast<Made&>(service.published(handle)).now);
    }

    const bool lookahead_;
    Bar now_{};
};

bool check(bool lookahead) {
    std::vector<Bar> rows, days;
    std::vector<int> dates;
    for (int day = 7; day <= 25; ++day) {
        const auto date = january(day);
        if ((date + 3) % 7 > 4) continue;
        const auto first = rows.size();
        for (int at = opening_of(day); at < closes; at += 30) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, (date * 1440 + at) * minute});
        }
        const double low = 1000 + rows[first].open, high = 1000 + rows.back().close;
        days.push_back({low, high, low, high, high - low + 1, (date * 1440 + usual_opening) * minute});
        dates.push_back(day);
    }
    const auto name = std::string("\"D\" ") + (lookahead ? "with" : "without") + " lookahead";
    Script script(lookahead);
    bool taken = script.set_native_security_feed("1D", days.data(), static_cast<int>(days.size()));
    for (const Late& late : late_days)
        taken = script.add_session_correction(20300100 + late.day, late.hours) && taken;
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "30", "1D");
    if (!taken || script.last_run_status() || !script.last_error().empty() || script.chart.size() != dates.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << dates.size() << " chart bars, got "
                  << script.chart.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < dates.size(); ++i) {
        const auto differs = [&](const char* way, const Bar& got) {
            const Bar& want = days[i];
            if (got.open == want.open && got.high == want.high && got.low == want.low && got.close == want.close)
                return;
            std::cerr << "FAIL " << name << ", " << way << ", on the chart bar of January " << dates[i]
                      << ": expected the open " << want.open << " and the close " << want.close << ", got " << got.open
                      << " and " << got.close << '\n';
            ok = false;
        };
        differs("known before the run", script.known[i]);
        differs("made during the run", script.made[i]);
    }
    return ok;
}
}  // namespace

int main() {
    const bool without = check(false), with = check(true);
    return without && with ? 0 : 1;
}
