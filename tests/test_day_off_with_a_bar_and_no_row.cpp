#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The exchange's daily file can have a bar for a day off on which the chart has no row, as where it settles a contract
// on a holiday. Trading on that date would count for the next day. But a request shows no price from behind the chart
// bar's end (docs/pages/mtf.md). So the bar has its own price, and the day behind it isn't over before its last row,
// whether the script names the request or makes it while it runs.
//
// The hours, the dates and the prices are made up: the k-th row trades at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp monday = native_calendar::native_civil_days(2030, 1, 7);
constexpr int last_day = 25, day_off = 9;  // counted from that Monday: a Wednesday, 16 January
constexpr double settled = 5000;

struct Market {
    const char* hours;
    int opens, closes;  // in minutes of the date, the opening of an evening on the one before
};
constexpr Market markets[]{{"0900-1700", 540, 1020}, {"1700-1600", 1020 - 1440, 960}, {"1700-1700", 1020 - 1440, 1020}};

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double price = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete) price = bar.close; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<std::pair<double, double>> shown;  // `D` in the text and made while it runs

    explicit Script(const char* hours) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_type("futures");
        runtime_contexts().enable_history();
    }

private:
    double now_ = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override { if (complete) now_ = bar.close; }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, "D", service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor("D", false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        shown.emplace_back(now_, dynamic_cast<const Made&>(service.published(handle)).price);
    }
};

bool check(const Market& market) {
    std::vector<Bar> rows, file;
    std::vector<std::size_t> last;  // the last row of the day of each row
    double in_front = 0;            // the close of the day in front of the day off
    for (int day = 0; day <= last_day; ++day) {
        if (day % 7 > 4) continue;
        const Stamp opens = ((monday + day) * 1440 + market.opens) * minute;
        if (day == day_off) {
            file.push_back({settled, settled, settled, settled, 3, opens});
            in_front = rows.back().close;
            continue;
        }
        const auto first = rows.size();
        for (int at = market.opens; at < market.closes; at += 60) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, ((monday + day) * 1440 + at) * minute});
        }
        last.resize(rows.size(), rows.size() - 1);
        file.push_back({rows[first].open, rows.back().close, rows[first].open, rows.back().close,
                        static_cast<double>(rows.size() - first), opens});
    }
    Script script(market.hours);
    if (script.add_session_holiday(20300116)
        && script.set_native_security_feed("1D", file.data(), static_cast<int>(file.size())))
        script.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
    if (!script.last_error().empty() || script.shown.size() != rows.size()) {
        std::cerr << "NOT COMPARED [" << market.hours << "]: " << script.shown.size() << " of " << rows.size()
                  << " chart bars, '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (const bool made : {false, true}) {
        double over = 0;  // the close of the last day that has ended
        for (std::size_t row = 0; row + 1 < rows.size(); ++row) {  // no later row says that the last day is over
            if (last[row] == row) over = rows[row].close;
            const double got = made ? script.shown[row].second : script.shown[row].first;
            // Behind the day off its bar can show, too, up to the end of the next day.
            if (got == over || (got == settled && over == in_front)) continue;
            std::cerr << "FAIL [" << market.hours << (made ? ", made while it runs" : ", in the text") << "] row "
                      << row + 1 << ": expected " << over << ", got " << got << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets) ok &= check(market);
    return ok ? 0 : 1;
}
