#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "A day, a week or a month without a bar between two others isn't missing for a shorter request. The bar before it
// lasts up to the next one, as that of a holiday which the exchange joins with the day behind it"
// (docs/pages/mtf.md). Here the exchange joins a Friday with the Monday behind it, and nobody has told the run.
// "The holiday's trading belongs to that date" (docs/pages/timeframes.md), so the bar counts for Monday's week.
//
// The file cuts its days at 18:00, inside hours from 17:00 to 17:00. "There a daily bar stamped at 18:00 lasts from
// 18:00 to 18:00", and "the trading of a Sunday from 17:00 on belongs to Monday's" (docs/pages/mtf.md). So the bar of
// that Thursday, 18:00, holds everything up to Monday, 18:00, and Tuesday's bar begins there.
//
// On a chart of an hour a request shows the last bar that is over, on the chart bar that ends with it. With lookahead
// a bar "shows from the first chart bar that opens then or later" (the same page), counted from its stamp: at 17:00
// on a Sunday Friday's still stands. The k-th bar on file trades at k, and the hours trade at 1000. The dates and the
// prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr int joined = 11, last_date = 25;  // date 0 is a Monday, and the joined Friday ends the second week
constexpr bool trades(int date) { return date % 7 < 5; }
constexpr Stamp midnight(int date) { return (native_calendar::native_civil_days(2030, 3, 4) + date) * 24 * hour; }

struct Ask {
    const char* timeframe;
    bool ahead, made;  // with lookahead; made by the script while it runs, else known before
};
constexpr Ask asks[]{{"D", false, false}, {"D", true, false}, {"W", false, false}, {"W", true, false},
                     {"D", false, true}, {"D", true, true}, {"W", false, true}, {"W", true, true}};
constexpr std::size_t known = 4, asked = std::size(asks);

struct Shown {
    int first = 0, last = 0;  // the numbers of its bars on file, 0 for nothing
};
Shown read(const Bar& bar) {
    if (!(bar.volume > 0)) return {};
    return {static_cast<int>(bar.open), static_cast<int>(bar.close)};
}

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Bar shown{};

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete || cursor.lookahead_on) shown = bar; },
                    [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<std::vector<Shown>> looks;  // by chart bar

    Script() : now_(asked) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session("1700-1700");
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < known; ++i)
            register_security_eval(static_cast<int>(i), asks[i].timeframe, input_tf_, asks[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto at = static_cast<std::size_t>(id);
        if (complete || asks[at].ahead) now_[at] = read(bar);
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t i = known; i < asked; ++i) {
            const Ask& ask = asks[i];
            const auto handle = service.get_or_create({100 + i, ask.timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(ask.timeframe, ask.ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[i] = read(dynamic_cast<Made&>(service.published(handle)).shown);
        }
        looks.push_back(now_);
    }

    std::vector<Shown> now_;
};
}  // namespace

int main() {
    std::vector<Bar> rows, file;
    std::vector<int> weeks;          // of the bars on file
    std::vector<int> held, stamped;  // by row: which of them holds it, and which is the last one stamped by then
    for (int date = 0; date <= last_date; ++date) {
        if (!trades(date)) continue;
        const bool own = date != joined + 3;
        if (own) {
            const auto price = static_cast<double>(file.size() + 1);
            file.push_back({price, price, price, price, 1, midnight(date) - 6 * hour});
            weeks.push_back(date / 7);
        } else {
            weeks.back() = date / 7;
        }
        // The rows begin with the file.
        for (int at = date ? -7 : -6; at < 17; ++at) {
            const int number = static_cast<int>(file.size());
            const bool in_front = own && at == -7;  // of this date's bar
            rows.push_back({1000, 1000, 1000, 1000, 1, midnight(date) + at * hour});
            held.push_back(in_front && date % 7 ? number - 1 : number);
            stamped.push_back(in_front ? number - 1 : number);
        }
    }
    Script script;
    const bool ready = script.set_native_security_feed("D", file.data(), static_cast<int>(file.size()));
    script.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
    if (!ready || script.last_run_status() || !script.last_error().empty() || script.looks.size() != rows.size()) {
        std::cerr << "NOT COMPARED: expected " << rows.size() << " chart bars, got " << script.looks.size()
                  << ", error '" << script.last_error() << "'\n";
        return 1;
    }

    const auto week_of = [&](int number) { return weeks[static_cast<std::size_t>(number - 1)]; };
    // The bars on file from the first to the last one of the period that holds this one.
    const auto period = [&](const Ask& ask, int number) {
        Shown all{number, number};
        if (*ask.timeframe != 'W' || number < 1) return all;
        while (all.first > 1 && week_of(all.first - 1) == week_of(number)) --all.first;
        while (all.last < static_cast<int>(file.size()) && week_of(all.last + 1) == week_of(number)) ++all.last;
        return all;
    };
    bool ok = true;
    for (std::size_t request = 0; request < asked; ++request) {
        const Ask& ask = asks[request];
        // From the second week on, up to the last row but one.
        for (std::size_t row = 5 * 24 - 1; row + 1 < rows.size(); ++row) {
            Shown want = period(ask, ask.ahead ? stamped[row] : held[row]);
            if (!ask.ahead && period(ask, held[row + 1]).first == want.first) want = period(ask, want.first - 1);
            const Shown got = script.looks[row][request];
            if (got.first == want.first && got.last == want.last) continue;
            ok = false;
            const Stamp since = rows[row].timestamp - midnight(0);
            std::cerr << "FAIL \"" << ask.timeframe << '"' << (ask.ahead ? " with lookahead" : "")
                      << (ask.made ? ", made while it runs" : "") << ", chart bar of day " << since / (24 * hour)
                      << ", " << since / hour % 24 << ":00, held by bar " << held[row] << ": expected the bars "
                      << want.first << " to " << want.last << ", got " << got.first << " to " << got.last << '\n';
            break;  // the first one says it
        }
    }
    return ok ? 0 : 1;
}
