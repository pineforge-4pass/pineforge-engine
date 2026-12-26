#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Two weeks end with a Saturday that trades by hours of its own. The Monday behind it is off, and the night of the
// Tuesday lies on the Saturday's evening. That evening counts for the Tuesday, so it is the first of the next two
// weeks. The run has been told all of this. A request for "2W" without a file goes on showing the close of the two
// weeks up to the Saturday then, until the next two are over: in the text of a script, and made while it runs.
//
// The k-th row trades at k. The hours and the dates are made up.

namespace {
using namespace pineforge;

constexpr const char* hours = "1800-1730:3456|1800F3-2300F3,0800-1730:2";
constexpr std::int64_t minute = 60'000;
constexpr std::int64_t january = native_calendar::native_civil_days(2035, 1, 1);  // day 0, a Monday, in UTC
constexpr int last_day = 130, saturday = 96, tuesday = saturday + 3;              // 7 and 10 April

struct Trading {
    std::vector<Bar> rows;
    std::vector<int> days;  // for which each of them counts

    // From one minute to another one of the date `on`.
    void add(int day, int on, int from, int until) {
        for (; from < until; from += 60) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, ((january + on) * 1440 + from) * minute});
            days.push_back(day);
        }
    }
};

Trading trade() {
    Trading made;
    for (int day = 0; day <= last_day; ++day) {
        if ((day % 7 > 4 && day != saturday) || day == tuesday - 1) continue;
        if (day % 7 && day != saturday && day != tuesday) {
            made.add(day, day - 1, 1080, 1440 + 1050);
            continue;
        }
        made.add(day, day - (day == saturday ? 1 : 3), 1080, 1380);
        made.add(day, day, 480, 1050);
    }
    return made;
}

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double close = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete) close = bar.close; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<std::pair<double, double>> shown;  // by the chart bar: the request in the text, and the other one
    bool taken;

    Script() {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_type("futures");
        taken = add_session_correction(20350407, "1800F-2300F,0800-1730") && add_session_holiday(20350409)
            && add_session_correction(20350410, "1800F3-2300F3,0800-1730");
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "2W", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) in_the_text_ = bar.close;
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, "2W", service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor("2W", false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        shown.emplace_back(in_the_text_, dynamic_cast<const Made&>(service.published(handle)).close);
    }

private:
    double in_the_text_ = 0;
};
}  // namespace

int main() {
    const auto made = trade();
    Script script;
    script.run(made.rows.data(), static_cast<int>(made.rows.size()), "60", "60");
    if (!script.taken || !script.last_error().empty() || script.shown.size() != made.rows.size()) {
        std::cerr << "FAIL: " << script.shown.size() << " chart bars of " << made.rows.size() << ", '"
                  << script.last_error() << "'\n";
        return 1;
    }
    double want = 0;  // the close of the last two weeks that are over
    bool ok = true;
    const auto hold = [&](const char* where, std::size_t row, double got) {
        if (got == want) return true;
        std::cerr << "FAIL \"2W\" " << where << " on row " << row + 1 << ", which counts for day " << made.days[row]
                  << ": expected the close " << want << ", got " << got << '\n';
        return false;
    };
    for (std::size_t row = 0; row + 1 < made.rows.size() && ok; ++row) {
        if (made.days[row] / 14 != made.days[row + 1] / 14) want = made.rows[row].close;
        const bool in_the_text = hold("in the text", row, script.shown[row].first);
        ok = hold("made while it runs", row, script.shown[row].second) && in_the_text;
    }
    if (ok) std::cout << "two weeks behind a told Saturday: green\n";
    return ok ? 0 : 1;
}
