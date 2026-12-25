#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A chart of its own daily bars can have a finer second feed beside it (strategy_set_aux_security_feed). The last
// bar of that feed often closes at another price than the day does. A request for several days, such as
//
//   request.security(syminfo.tickerid, "2D", close)
//
// has the prices of the chart's own days then, as a week and a month have them. Recorded on TradingView for "2D" on
// a chart of days of a US share. So it reads the same whether the script writes it down or makes it while it runs.
// That goes for days stamped at midnight, too, with a list of all trading days, and where one of the days is
// missing and nobody has told the run why. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Time = std::int64_t;

constexpr Time hour = 3'600'000, day = 24 * hour;
constexpr Time monday = native_calendar::native_civil_days(2030, 3, 4) * day;
constexpr int dates = 40, opens = 9, closes = 15, missing = 10;  // a Thursday
constexpr const char* asked[]{"2D", "3D"};
constexpr std::size_t requests = 2;

struct Form {
    const char* name;
    int stamped;    // the hour of the chart's stamps
    bool without;   // a day is missing
    bool listed;    // the run has the list of all trading days
};
constexpr Form forms[]{{"stamped at the opening", opens, false, false},
                       {"stamped at midnight", 0, false, false},
                       {"without a day", opens, true, false},
                       {"without a day, stamped at midnight", 0, true, false},
                       {"without a day, all others listed", opens, true, true}};

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Bar now{};

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete) now = bar; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Shown {
    Bar written[requests]{}, made[requests]{};
};

struct Chart final : source::PineStrategyHost {
    std::vector<Shown> shown;

    Chart() { runtime_contexts().enable_history(); }

private:
    Shown now_;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t id = 0; id < requests; ++id)
            register_security_eval(static_cast<int>(id), asked[id], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) now_.written[static_cast<std::size_t>(id)] = bar;
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t id = 0; id < requests; ++id) {
            const auto handle = service.get_or_create({id, asked[id], service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(asked[id], false, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_.made[id] = dynamic_cast<Made&>(service.published(handle)).now;
        }
        shown.push_back(now_);
    }
};

std::ostream& operator<<(std::ostream& out, const Bar& bar) {
    return out << bar.open << '/' << bar.high << '/' << bar.low << '/' << bar.close << '/' << bar.volume;
}
bool same(const Bar& a, const Bar& b) {
    return a.open == b.open && a.high == b.high && a.low == b.low && a.close == b.close && a.volume == b.volume;
}

// The day `date` has the open 500 and the close 700 more than its number, a finer bar prices below 200.
bool check(const Form& form) {
    std::vector<Bar> days, finer;
    std::vector<std::pair<Time, Time>> list;
    for (int date = 0; date < dates; ++date) {
        if (date % 7 > 4 || (form.without && date == missing)) continue;
        const Time midnight = monday + date * day;
        days.push_back({500.0 + date, 900.0 + date, 300.0 + date, 700.0 + date, 1000, midnight + form.stamped * hour});
        list.emplace_back(midnight + opens * hour, midnight + closes * hour);
        for (int at = opens; at < closes; ++at) finer.push_back({100, 101, 99, 100, 1, midnight + at * hour});
    }
    Chart chart;
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session("0900-1500:23456");
    const bool ready = (!form.listed || chart.set_symbol_calendar(list))
        && chart.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), "60");
    if (ready) chart.run(days.data(), static_cast<int>(days.size()), "1D", "1D");
    if (!ready || chart.last_run_status() != 0 || !chart.last_error().empty() || chart.shown.size() != days.size()) {
        std::cerr << "NOT COMPARED " << form.name << ": expected " << days.size() << " chart bars without an error, got "
                  << chart.shown.size() << ", '" << chart.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t id = 0; id < requests; ++id) {
        int bars = 0;
        bool right = true;
        for (std::size_t i = 0; i < chart.shown.size() && right; ++i) {
            const Bar &written = chart.shown[i].written[id], &made = chart.shown[i].made[id];
            if (i && !same(made, chart.shown[i - 1].made[id])) ++bars;
            right = same(written, made) && (made.close == 0 || made.close >= 700);
            if (right) continue;
            std::cerr << "FAIL " << form.name << ", \"" << asked[id] << "\" on chart bar " << i + 1 << " of " << days.size()
                      << ": expected open/high/low/close/volume " << made << " of the chart's own days, as the request"
                      << " made during the run has it, got " << written << '\n';
        }
        if (right && bars < 8) {
            std::cerr << "NOT COMPARED " << form.name << ", \"" << asked[id] << "\": expected at least 8 bars, got "
                      << bars << '\n';
            right = false;
        }
        ok &= right;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& form : forms) ok &= check(form);
    return ok ? 0 : 1;
}
