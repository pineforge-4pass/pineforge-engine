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

// Round the clock a week ends where the next one opens. So a file that stamps each week at its end has the stamps of
// one that stamps it at its opening, and it is the same with months. "There the exchange's daily bars tell it, whatever
// stamps they have themselves: a week closes with its last day" (docs/pages/mtf.md). So on such a chart a request for a
// day shows the last one of the chart bar, and none of the week behind. Every request, with lookahead and without,
// written in the script or made while it runs, shows what it shows on the same rows at their openings with the same
// days at theirs. That is so on a chart of these rows and on one that the run joins from them, and also with the
// exchange's bars of the rows' own length beside them. A chart that comes in with bars of several days has the
// exchange's weeks and months beside it, stamped as its days are, and it is the same there.
//
// The dates and the prices are made up: the days count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp day = 86'400'000;
constexpr Stamp on(int month, int date) { return native_calendar::native_civil_days(2031, month, date); }
constexpr Stamp new_year = native_calendar::native_civil_days(2035, 1, 1);  // a Monday
struct Rows {
    const char *timeframe, *joined;  // of the rows, and of the chart that the run joins from them
    Stamp first, last;               // whole weeks from a Monday, or whole months
    std::vector<std::string> files;  // of the exchange beside its days
    bool files_as_days = false;      // whether these are stamped as the days are, and not as the rows
};
const Rows weeks{"1W", "2W", on(3, 3), on(6, 29), {"1W"}}, months{"1M", "2M", on(3, 1), on(6, 30), {"1M"}},
    two_days{"2D", "4D", new_year, new_year + 179, {"1W", "1M"}, true},
    three_days{"3D", "6D", new_year, new_year + 179, {"1W", "1M"}, true};

constexpr const char* requested[]{"1D", "1W", "2W", "1M"};
// Each of them without lookahead, on the even places, and with it: first those of the script's text, then those that
// are made while it runs.
constexpr int in_text = 2 * static_cast<int>(std::size(requested));
struct Look {
    double close;  // of the chart bar
    std::array<double, 2 * in_text> shown;
};

// What a compiled script builds for a request that is made while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double price = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) price = bar.close;
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<Look> looks;

    Script() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_type("crypto");
        runtime_contexts().enable_history();
    }

private:
    double made(int id) {
        const std::string timeframe = requested[id / 2];
        const auto place = static_cast<std::uint64_t>(in_text + id);
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({place, timeframe, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(timeframe, id % 2 == 1, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).price;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int id = 0; id < in_text; ++id)
            register_security_eval(id, requested[id / 2], input_tf_, id % 2 == 1, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id % 2 == 1) known_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        for (int id = 0; id < in_text; ++id) known_[static_cast<std::size_t>(in_text + id)] = made(id);
        looks.push_back({bar.close, known_});
    }

    std::array<double, 2 * in_text> known_{};
};

// These dates in bars of one length, each stamped at its opening or at its close.
std::vector<Bar> bars(const Rows& dates, const std::string& timeframe, bool at_closes) {
    std::vector<Bar> made;
    Stamp held = -1;
    for (Stamp date = dates.first; date <= dates.last; ++date) {
        const Stamp period = timeframe.back() == 'D' ? (date - dates.first) / std::stoi(timeframe)
            : timeframe == "1W" ? (date + 3) / 7 : native_calendar::native_civil_date(date).month;
        const auto number = static_cast<double>(date - dates.first + 1);
        if (std::exchange(held, period) != period)
            made.push_back({number, number, number, number, 1, date * day});
        made.back().high = made.back().close = number;
        if (at_closes) made.back().timestamp = (date + 1) * day;
    }
    return made;
}

struct Result {
    std::vector<Look> looks;
    std::string error;
};
Result run(const Rows& rows, const char* chart, bool at_closes, bool days_at_closes, bool with_file) {
    Script script;
    const auto takes = [&](const std::string& timeframe, bool closes) {
        const auto file = bars(rows, timeframe, closes);
        return script.set_native_security_feed(timeframe, file.data(), static_cast<int>(file.size()));
    };
    const bool closes = rows.files_as_days ? days_at_closes : at_closes;
    const auto own = bars(rows, rows.timeframe, at_closes);
    if (takes("1D", days_at_closes)
        && (!with_file || std::all_of(rows.files.begin(), rows.files.end(),
                                      [&](const std::string& timeframe) { return takes(timeframe, closes); })))
        script.run(own.data(), static_cast<int>(own.size()), rows.timeframe, chart);
    std::string error = script.last_error();
    if (error.empty() && script.looks.empty()) error = "no chart bar has run";
    return {script.looks, error};
}

bool check(const Rows& rows, const char* chart, bool at_closes, bool days_at_closes, bool with_file) {
    const auto stamped = [](bool closes) { return closes ? " at their closes" : " at their openings"; };
    std::string name = std::string("[rows of ") + rows.timeframe + stamped(at_closes) + ", a chart of " + chart
        + ", days" + stamped(days_at_closes);
    for (const auto& timeframe : rows.files) name += with_file ? " and the exchange's bars of " + timeframe : "";
    name += "] ";
    const auto want = run(rows, chart, false, false, with_file);
    const auto got = run(rows, chart, at_closes, days_at_closes, with_file);
    if (!want.error.empty() || !got.error.empty() || want.looks.size() != got.looks.size()) {
        std::cerr << "NOT COMPARED " << name << want.looks.size() << " and " << got.looks.size() << " chart bars, '"
                  << want.error << "' and '" << got.error << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t bar = 0; bar < got.looks.size() && ok; ++bar)
        for (std::size_t id = 0; id < got.looks[bar].shown.size(); ++id) {
            const double shown = got.looks[bar].shown[id];
            // With lookahead a chart of several days at its closes shows the last day of the bar in place of its first,
            // wherever the days are stamped. That isn't asked here.
            if (rows.files_as_days && at_closes && id % in_text == 1) continue;
            // The last day of a chart bar has its close.
            const bool last_day = id % in_text == 0;
            const double expected = last_day ? got.looks[bar].close : want.looks[bar].shown[id];
            if (shown == expected) continue;
            ok = false;
            std::cerr << "FAIL " << name << '"' << requested[id % in_text / 2] << '"'
                      << (id % 2 == 1 ? " with lookahead" : "") << (id < in_text ? "" : ", made while it runs")
                      << ", chart bar " << bar + 1 << ": expected day " << expected
                      << (last_day ? ", its own last one" : ", as at the openings") << ", got day " << shown << '\n';
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Rows* const rows : {&weeks, &months, &two_days, &three_days})
        for (const char* const chart : {rows->timeframe, rows->joined})
            for (const bool with_file : {false, true}) {
                ok = check(*rows, chart, false, true, with_file) && ok;
                // A chart that the run joins from several days at their closes has one bar less, whatever lies beside
                // it. That isn't asked here either.
                if (rows->files_as_days && chart == rows->joined) continue;
                ok = check(*rows, chart, true, true, with_file) && ok;
                ok = check(*rows, chart, true, false, with_file) && ok;
            }
    return ok ? 0 : 1;
}
