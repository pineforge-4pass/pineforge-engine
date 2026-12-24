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

// A share can go through a date without a trade in its regular hours and still have a late one. The
// exchange's own daily bars have the regular hours alone and leave that date out. A chart of days or of
// weeks that a run joins from hourly rows has the late trade all the same: in a bar of its own, or first
// in the bar of a new week. The exchange's bars only tell there when the day before was over, and no
// chart bar ends ahead of its own opening. So
// - a request shorter than the chart shows the last row of each chart bar;
// - a requested week with lookahead shows no price of a later week, on the chart and inside of another
//   request.
// It is the same whether a request is written in the script or made while that runs. The dates and the
// prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// Four weeks from Monday, the 5th of May 2031. The market trades from 06:00 to 18:00, with the regular
// hours from 09:00 to 15:00.
constexpr int dates = 28, opens = 6, regular_opens = 9, closes = 18;
constexpr Stamp at(int date, int hour) {
    return ((native_calendar::native_civil_days(2031, 5, 5) + date) * 24 + hour) * 3'600'000;
}
// A Wednesday, a Friday and the Monday behind it have only their last hour.
constexpr bool late_alone(int date) { return date == 2 || date == 11 || date == 14; }

struct Data {
    std::vector<Bar> rows, official;
    std::vector<int> dates;  // of each row
};
Data data(int stamped) {
    Data all;
    for (int date = 0; date < dates; ++date) {
        if (date % 7 > 4) continue;
        for (int hour = late_alone(date) ? closes - 1 : opens; hour < closes; ++hour) {
            const double price = 100 + static_cast<double>(all.rows.size());
            all.rows.push_back({price, price, price, price, 1, at(date, hour)});
            all.dates.push_back(date);
        }
        if (!late_alone(date)) all.official.push_back({500, 600, 400, 500.0 + date, 1000, at(date, stamped)});
    }
    return all;
}

constexpr const char* ways[]{"written in the script", "made during the run"};
struct Asked {
    const char* name;
    const char* timeframe;
    bool ahead;
};
enum Request : std::size_t { shorter, whole_week, inner_week, requests };
constexpr Asked asked[requests]{{"\"120\"", "120", false},
                                {"\"W\" with lookahead", "W", true},
                                {"\"W\" with lookahead inside of a \"120\"", "W", true}};
using AllShown = std::array<double, requests>;

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double now = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event,
                    [&](const Bar& bar, bool complete) { if (complete || cursor.lookahead_on) now = bar.close; },
                    [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Chart final : source::PineStrategyHost {
    std::vector<AllShown> shown[std::size(ways)];  // on each chart bar. The inner request is made in both

    Chart() { runtime_contexts().enable_history(); }

private:
    AllShown written_{};

    double made(std::size_t site, const Asked& request) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({site, request.timeframe, service.active_context()}, [&] {
            return std::make_unique<Made>(
                make_runtime_security_cursor(request.timeframe, request.ahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Made&>(service.published(handle)).now;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t id = 0; id < inner_week; ++id)
            register_security_eval(static_cast<int>(id), asked[id].timeframe, input_tf_, asked[id].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto request = static_cast<std::size_t>(id);
        if (complete || asked[request].ahead) written_[request] = bar.close;
        if (request != shorter) return;
        const auto inner = made(inner_week, asked[inner_week]);
        if (complete) written_[inner_week] = inner;
    }
    void on_source_bar(const Bar&) override {
        AllShown all = written_;
        for (std::size_t id = 0; id < inner_week; ++id) all[id] = made(requests + id, asked[id]);
        shown[0].push_back(written_);
        shown[1].push_back(all);
    }
};

// The date that has this close, in a row or in the exchange's bar, or -1.
int date_of(const Data& all, double close) {
    if (close >= 500) return static_cast<int>(close) - 500;
    return close < 100 ? -1 : all.dates.at(static_cast<std::size_t>(close) - 100);
}

// `days` is the length of a chart bar. The exchange's bars are stamped at this hour of their dates.
bool check(const char* timeframe, int days, int stamped) {
    const auto all = data(stamped);
    std::vector<std::size_t> last;  // the last row of each chart bar
    for (std::size_t i = 0; i < all.rows.size(); ++i)
        if (i + 1 == all.rows.size() || all.dates[i + 1] / days != all.dates[i] / days) last.push_back(i);

    const auto name = std::string("on a chart of ") + timeframe + ", the exchange's bars stamped at "
        + std::to_string(stamped) + ":00";
    Chart chart;
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session("0600-1800");
    const bool ready = chart.set_syminfo_string("session_kind", "extended")
        && chart.set_syminfo_string("extended_hours", "0600-1800")
        && chart.set_syminfo_string("regular_hours", "0900-1500")
        && chart.set_native_security_feed("D", all.official.data(), static_cast<int>(all.official.size()));
    if (ready) chart.run(all.rows.data(), static_cast<int>(all.rows.size()), "60", timeframe);
    if (!ready || chart.last_run_status() != 0 || !chart.last_error().empty() || chart.shown[0].size() != last.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << last.size() << " chart bars without an error, got "
                  << chart.shown[0].size() << ", '" << chart.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t way = 0; way < std::size(ways); ++way) {
        for (std::size_t bar = 0; bar < last.size(); ++bar) {
            const auto row = last[bar];
            const int date = all.dates[row], sunday = date - date % 7 + 6;
            const auto& shown = chart.shown[way][bar];
            const auto fail = [&](Request request) -> std::ostream& {
                ok = false;
                return std::cerr << "FAIL " << name << ", " << asked[request].name << ", " << ways[way]
                                 << ", on the chart bar with the date " << date << ": expected ";
            };
            if (shown[shorter] != all.rows[row].close)
                fail(shorter) << "the price " << all.rows[row].close << " of its last row, got " << shown[shorter]
                              << '\n';
            for (const auto request : {whole_week, inner_week}) {
                const int got = date_of(all, shown[request]);
                if (got < 0 || got > sunday)
                    fail(request) << "a price from before the date " << sunday + 1 << ", got " << shown[request]
                                  << " of the date " << got << '\n';
            }
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const int stamped : {0, regular_opens}) {
        ok &= check("1D", 1, stamped);
        ok &= check("1W", 7, stamped);
    }
    return ok ? 0 : 1;
}
