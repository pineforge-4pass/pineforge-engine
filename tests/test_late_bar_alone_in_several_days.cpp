#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Beside early and late trading a date can have a late bar alone. The exchange's own daily bars have the regular
// hours, so none of them is that date's. A requested week or month is made of these bars and doesn't have the late
// one. Neither do several days, "2D" or "3D", unless none of their dates has such a bar. But where nobody tells the run
// the regular hours, every row counts for the time at which they are over.
//
// So with lookahead a request shows the very bar that it shows without it once this one is over: not one that begins
// a row later or ends a row earlier. That holds for several days, weeks and months, whether the request is known
// before the run or made by the script while it runs, whether the regular hours are told or not, and with a list of
// all trading days. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr int opens = 6, regular_opens = 10, closes = 18, step = 2;  // in hours
// Date 0 is Monday, 3 March 2031. The data end in July, so that three months are over in between.
constexpr int dates = 130;
constexpr Stamp at(int date, int hour) {
    return ((native_calendar::native_civil_days(2031, 3, 3) + date) * 24 + hour) * 3'600'000;
}
// On each day of the week one, next to each other as well, and two at the end of a week.
constexpr int late_alone[]{2, 14, 15, 24, 36, 46, 57, 60, 77, 91, 101};
bool is_late_alone(int date) { return std::count(std::begin(late_alone), std::end(late_alone), date) != 0; }

struct Data {
    std::vector<Bar> rows, official;
    std::vector<std::pair<Stamp, Stamp>> list;
};
Data data(int stamped) {
    Data all;
    for (int date = 0; date < dates; ++date) {
        if (date % 7 > 4) continue;
        const bool late = is_late_alone(date);
        for (int hour = late ? closes - step : opens; hour < closes; hour += step) {
            const double price = 100 + static_cast<double>(all.rows.size());
            all.rows.push_back({price, price, price, price, 1, at(date, hour)});
        }
        all.list.emplace_back(at(date, opens), at(date, closes));
        if (!late) all.official.push_back({5000, 6000, 4000, 5000.0 + date, 1000.0 + date, at(date, stamped)});
    }
    return all;
}

constexpr const char* asked[]{"2D", "3D", "2W", "3M"};
constexpr std::size_t timeframes = std::size(asked);
constexpr const char* ways[]{"known before the run", "made while it runs"};

struct Shown {
    double open = 0, close = 0, volume = 0;
};
bool same(const Shown& one, const Shown& other) {
    return one.open == other.open && one.close == other.close && one.volume == other.volume;
}
std::ostream& operator<<(std::ostream& out, const Shown& shown) {
    return out << shown.open << '/' << shown.close << '/' << shown.volume;
}
// Of each timeframe without lookahead, then with it.
using AllShown = std::array<Shown, 2 * timeframes>;

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Shown now;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event,
                    [&](const Bar& bar, bool complete) {
                        if (complete || cursor.lookahead_on) now = {bar.open, bar.close, bar.volume};
                    },
                    [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<AllShown> shown[std::size(ways)];  // on each chart bar

    Script() { runtime_contexts().enable_history(); }

private:
    AllShown known_{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t id = 0; id < known_.size(); ++id)
            register_security_eval(static_cast<int>(id), asked[id / 2], input_tf_, id % 2 != 0, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id % 2 != 0) known_[static_cast<std::size_t>(id)] = {bar.open, bar.close, bar.volume};
    }
    void on_source_bar(const Bar&) override {
        AllShown made{};
        auto& service = runtime_contexts();
        for (std::size_t id = 0; id < made.size(); ++id) {
            const auto handle = service.get_or_create({100 + id, asked[id / 2], service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(asked[id / 2], id % 2 != 0, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            made[id] = dynamic_cast<Made&>(service.published(handle)).now;
        }
        shown[0].push_back(known_);
        shown[1].push_back(made);
    }
};

// The exchange stamps its bars at midnight, or where the regular hours open.
bool check(const std::string& chart, int stamped, bool told, bool listed) {
    const auto all = data(stamped);
    const auto name = "on a chart of " + chart + ", the exchange's bars stamped at " + std::to_string(stamped) + ":00"
        + (told ? ", the regular hours told" : "") + (listed ? ", all trading days listed" : "");
    Script script;
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session("0600-1800");
    const bool ready = script.set_syminfo_string("session_kind", "extended")
        && script.set_syminfo_string("extended_hours", "0600-1800")
        && (!told || script.set_syminfo_string("regular_hours", "1000-1400"))
        && (!listed || script.set_symbol_calendar(all.list))
        && script.set_native_security_feed("D", all.official.data(), static_cast<int>(all.official.size()));
    if (ready) script.run(all.rows.data(), static_cast<int>(all.rows.size()), std::to_string(60 * step), chart);
    if (!ready || script.last_run_status() || !script.last_error().empty() || script.shown[0].empty()) {
        std::cerr << "NOT COMPARED " << name << ": expected a run, got " << script.shown[0].size()
                  << " chart bars and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t way = 0; way < std::size(ways); ++way) {
        for (std::size_t request = 0; request < timeframes; ++request) {
            const auto& shown = script.shown[way];
            int compared = 0;
            for (std::size_t bar = 0; bar + 1 < shown.size(); ++bar) {
                // On its last chart bar a bar with lookahead gives way to the next one, and it is over.
                const Shown &finished = shown[bar][2 * request], &ahead = shown[bar][2 * request + 1];
                if (ahead.volume == 0 || same(ahead, shown[bar + 1][2 * request + 1])) continue;
                ++compared;
                if (same(ahead, finished)) continue;
                std::cerr << "FAIL " << name << ": \"" << asked[request] << "\", " << ways[way] << ", on chart bar "
                          << bar + 1 << " of " << shown.size() << ": expected with lookahead the open/close/volume "
                          << finished << " of the bar that is over there, got " << ahead << '\n';
                ok = false;
                break;
            }
            if (compared) continue;
            std::cerr << "NOT COMPARED " << name << ": \"" << asked[request] << "\", " << ways[way]
                      << ": expected a bar that is over inside the data, got none\n";
            ok = false;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* chart : {"120", "240"})
        for (const int stamped : {0, regular_opens})
            for (const bool told : {false, true})
                for (const bool listed : {false, true}) ok &= check(chart, stamped, told, listed);
    return ok ? 0 : 1;
}
