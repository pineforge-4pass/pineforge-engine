#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A file can cut its days an hour ahead of the close, at 15:00. So each day opens with the last hour of the date on its
// stamp, and Monday's is stamped on the Sunday, when nothing trades. A chart of such days has the file's months beside
// it (strategy_set_native_security_feed), each with the stamp of its first day, and the run has the list of all trading
// days. January and April open with a Monday. The list doesn't name their stamps, and by the file's own cut each of
// these months reaches over the evening on which the next one opens by the hours. A request for months that is made
// while the script runs took January's bar for February then, and April's for May: February and May never came.
//
// "With lookahead off, a chart bar sees the last period that has ended by the chart bar's end" (docs/pages/mtf.md), and
// with lookahead the one that it opens in. The hours, the cut and the prices are made up: the k-th day of the chart
// trades at k, and a month on file closes half a point above its last day.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// A minute of a date, six hours behind UTC all the year. The dates count from 1 January 1970, a Thursday.
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + minutes + 360) * 60'000; }
constexpr bool trades(Stamp date) { return (date + 3) % 7 < 5; }
constexpr Stamp first = native_calendar::native_civil_days(2024, 1, 1);  // a Monday
constexpr Stamp last = native_calendar::native_civil_days(2024, 5, 31);  // a Friday

struct Data {
    std::vector<Bar> days, months;
    std::vector<std::size_t> month_of;  // of each day, its place on file
    std::vector<std::size_t> ends;      // the last day of each month
    SessionDates list;
};
Data data_of_the_run() {
    Data out;
    for (Stamp date = first; date <= last; ++date)
        if (trades(date)) out.list.emplace_back(at(date - 1, 1020), at(date, 960));
    int newest = 0;
    for (Stamp cut = first - 1; cut <= last; ++cut) {
        // From 15:00 on up to the same time of the next date. A Saturday has nothing to trade.
        if (!trades(cut) && !trades(cut + 1)) continue;
        const auto month = native_calendar::native_civil_date(trades(cut) ? cut : cut + 1).month;
        const double price = static_cast<double>(out.days.size() + 1);
        const Stamp stamp = at(cut, 900);
        out.days.push_back({price, price, price, price, 1, stamp});
        if (month != newest) {
            out.months.push_back({price, price, price, price, 1000, stamp});
            out.ends.push_back(0);
            newest = month;
        }
        out.months.back().high = out.months.back().close = price + 0.5;
        out.month_of.push_back(out.months.size() - 1);
        out.ends.back() = out.days.size() - 1;
    }
    return out;
}

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double close = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) close = bar.close;
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    const bool ahead;  // with lookahead
    struct Shown {
        double written, made;
    };
    std::vector<Shown> shown;  // by chart bar

    explicit Script(bool with_lookahead) : ahead(with_lookahead) {
        set_syminfo_type("futures");
        set_syminfo_timezone("Etc/GMT+6");
        set_syminfo_session("1700-1600");
        runtime_contexts().enable_history();
    }

private:
    double written = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "M", input_tf_, ahead, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete || ahead) written = bar.close;
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, "M", service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor("M", ahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        shown.push_back({written, dynamic_cast<Made&>(service.published(handle)).close});
    }
};

bool check(const Data& data, bool ahead) {
    Script script(ahead);
    const int days = static_cast<int>(data.days.size()), months = static_cast<int>(data.months.size());
    if (script.set_symbol_calendar(data.list) && script.set_native_security_feed("M", data.months.data(), months))
        script.run(data.days.data(), days, "D", "D");
    const std::string name = ahead ? "with lookahead" : "without lookahead";
    if (!script.last_error().empty() || script.shown.size() != data.days.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << days << " chart bars and no error, got "
                  << script.shown.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (const bool made : {false, true})
        // Whether the last month is over with the data is not asked here.
        for (std::size_t day = 0; day + 1 < data.days.size(); ++day) {
            const auto month = data.month_of[day];
            const bool over = ahead || data.ends[month] == day;
            const double expected = over ? data.months[month].close : month ? data.months[month - 1].close : 0;
            const double got = made ? script.shown[day].made : script.shown[day].written;
            if (got == expected) continue;
            ok = false;
            std::cerr << "FAIL [" << name << ", " << (made ? "made during the run" : "written in the script")
                      << "] on day " << day + 1 << ", in month " << month + 1 << ": expected " << expected << ", got "
                      << got << '\n';
            break;
        }
    return ok;
}
}  // namespace

int main() {
    const Data data = data_of_the_run();
    const bool without = check(data, false), with = check(data, true);
    return without && with ? 0 : 1;
}
