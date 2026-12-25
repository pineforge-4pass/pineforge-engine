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

// A chart bar of two or three days holds so many trading days, also a Friday and the Monday behind it. "With lookahead
// off, a chart bar sees the last period that has ended by the chart bar's end" (docs/pages/mtf.md). The last row of a
// file has no row behind it that shows where it ends. So what a request for more days shows with it has to follow from
// its own days, and so it does over a weekend, over days off that the run knows, and in front of a new year, in which
// the days are counted anew. Such a row counts as a whole one, for nothing in it shows that the data cut it. Where the
// run joins the chart from daily rows and "the data end inside a chart bar, that bar is not calculated"
// (docs/pages/native-engine.md). And whatever a request shows, for a week or a month as well, doesn't depend on whether
// more rows follow, nor on whether daily rows come one by one.
//
// The dates and the prices are made up. Each trading day has its number for a price.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }

struct Market {
    const char *hours, *type;
    int opens, closes;     // in minutes from midnight of the date
    bool night;            // it opens on the evening of the last date that traded
    std::vector<int> off;  // days off that the run knows
};
const std::vector<Market> markets{
    {"0900-1500", "stock", 540, 900, false, {}},
    {"0900-1500", "stock", 540, 900, false, {20251127, 20251225, 20260101, 20260102}},
    {"1700-1700", "forex", -420, 1020, false, {}},
    {"1500-0500,0845-1345", "futures", 900, 825, true, {}},
};

struct Day {
    Stamp opens, closes;
    int place;  // among the trading days of its year, from 0 on
};
// From the end of October to the middle of January. The first one opens a bar of each length that is asked here.
std::vector<Day> days_of(const Market& market) {
    std::vector<Day> days;
    int place = 0, year = 2025;
    Stamp before = on(2024, 12, 31);
    for (Stamp date = on(2025, 1, 1); date <= on(2026, 1, 16); ++date) {
        const auto civil = native_calendar::native_civil_date(date);
        const auto key = static_cast<int>(civil.year * 10000 + civil.month * 100 + civil.day);
        if ((date + 3) % 7 > 4 || std::count(market.off.begin(), market.off.end(), key)) continue;
        if (civil.year != year) place = 0;
        year = static_cast<int>(civil.year);
        const Stamp opens = (market.night ? before : date) * 1440 + market.opens, closes = date * 1440 + market.closes;
        if (year > 2025 || place >= 216) days.push_back({opens * 60'000, closes * 60'000, place});
        before = date;
        ++place;
    }
    return days;
}
// Whether the day at `at` ends a bar of so many days.
bool ends(const std::vector<Day>& days, std::size_t at, int length) {
    return (days[at].place + 1) % length == 0 || (at + 1 < days.size() && days[at + 1].place == 0);
}

struct Data {
    std::vector<Bar> rows;
    std::vector<std::size_t> last;  // by chart bar that the run calculates: the day that ends it
};
// The first `known` days in rows of `row` days, on a chart of `chart` days. A row has the stamp of its opening or, with
// `at_closes`, that of its own close.
Data data_of(const std::vector<Day>& days, std::size_t known, int row, int chart, bool at_closes) {
    Data data;
    bool opens_row = true, opens_bar = true;
    for (std::size_t at = 0; at < known; ++at) {
        const double price = static_cast<double>(at + 1);
        if (opens_row) data.rows.push_back({price, price, price, price, 1, days[at].opens});
        else data.rows.back().high = data.rows.back().close = price;
        if (at_closes) data.rows.back().timestamp = days[at].closes;
        if (opens_bar) data.last.push_back(at);
        else data.last.back() = at;
        opens_row = ends(days, at, row);
        opens_bar = ends(days, at, chart);
    }
    // The data end inside the last chart bar. A row of its own counts as a whole one.
    if (!opens_bar && row < chart) data.last.pop_back();
    while (!ends(days, data.last.back(), chart)) ++data.last.back();
    return data;
}

// What a compiled script builds for a request that it makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double shown = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete) shown = bar.close; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

using Look = std::array<double, 2>;
constexpr const char* requests[]{"in the script's text", "made while it runs"};

struct Script final : source::PineStrategyHost {
    std::vector<Look> looks;  // by chart bar: the close that each request shows

    Script(const Market& market, std::string timeframe) : asked_(std::move(timeframe)) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
        set_syminfo_type(market.type);
        for (const int date : market.off) ready = ready && add_session_holiday(date);
        runtime_contexts().enable_history();
    }
    bool ready = true;

private:
    double made() {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, asked_, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(asked_, false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).shown;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, asked_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) known_ = bar.close;
    }
    void on_source_bar(const Bar&) override { looks.push_back({known_, made()}); }

    const std::string asked_;
    double known_ = 0;
};

struct Scene {
    std::string name;
    bool ok = true;

    bool played(const Script& script, bool taken, std::size_t bars) {
        if (taken && script.last_error().empty() && script.looks.size() == bars) return true;
        std::cerr << "NOT COMPARED [" << name << "]: expected " << bars << " chart bars and no error, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return ok = false;
    }
    void compare(const std::vector<Look>& looks, const std::vector<Look>& wanted, const Data& data) {
        for (std::size_t request = 0; request < std::size(requests); ++request)
            for (std::size_t bar = 0; bar < looks.size(); ++bar) {
                if (looks[bar][request] == wanted[bar][request]) continue;
                std::cerr << "FAIL [" << name << "] " << requests[request] << ", first on chart bar " << bar + 1
                          << " of " << looks.size() << ", which ends with day " << data.last[bar] + 1
                          << ": expected day " << wanted[bar][request] << ", got " << looks[bar][request] << '\n';
                ok = false;
                break;
            }
    }
};

bool check(const Market& market, int row, int chart, const std::string& asked, int length, bool at_closes = false) {
    auto days = days_of(market);
    while (!ends(days, days.size() - 1, chart)) days.pop_back();  // a live run gives whole chart bars alone
    const auto text = [](int count) { return std::to_string(count) + 'D'; };
    const auto name = std::string(market.hours) + (market.off.empty() ? "" : ", days off told") + ", rows of "
        + text(row) + (at_closes ? " at their closes" : "") + " on a chart of " + text(chart) + ", asked for " + asked;
    const auto run = [&](Scene& scene, const Data& data) {
        Script script(market, asked);
        if (script.ready) script.run(data.rows.data(), static_cast<int>(data.rows.size()), text(row), text(chart));
        const bool played = scene.played(script, script.ready && !script.last_run_status(), data.last.size());
        return played ? script.looks : std::vector<Look>{};
    };
    // The bar of the asked days that ended last, by the calendar. For a week and a month the whole run says it.
    const auto whole = data_of(days, days.size(), row, chart, at_closes);
    Scene first{name};
    auto by_whole = length ? std::vector<Look>{} : run(first, whole);
    const auto wanted = [&](const Data& data) {
        if (!length) return by_whole;
        std::vector<Look> looks;
        for (const auto last : data.last) {
            std::size_t count = last + 1;
            while (count && !ends(days, count - 1, length)) --count;
            const double shown = std::min(static_cast<double>(count), data.rows.back().close);
            looks.push_back({shown, shown});
        }
        return looks;
    };
    if (!first.ok) return false;
    bool ok = true;
    for (std::size_t known = 18; known <= days.size(); ++known) {
        // A week and a month are asked of whole bars, and the close of a row says itself where the data cut it.
        if ((!length || at_closes) && !ends(days, known - 1, chart)) continue;
        const auto data = data_of(days, known, row, chart, at_closes);
        Scene scene{name + ", the data end with day " + std::to_string(known)};
        const auto looks = run(scene, data);
        if (scene.ok) scene.compare(looks, wanted(data), data);
        ok = ok && scene.ok;
    }
    // The same rows one by one. "Feed a live run on such a chart with daily bars or shorter ones"
    // (docs/pages/streaming.md).
    if (row > 1) return ok;
    constexpr std::size_t history = 6;
    Script live(market, asked);
    auto taken = live.ready && live.stream_begin(whole.rows.data(), history, text(row), text(chart)) ? history : 0;
    while (taken && taken < whole.rows.size() && live.stream_push_bar(whole.rows[taken])) ++taken;
    const bool over = taken == whole.rows.size() && live.stream_end(false);
    Scene scene{name + ", live"};
    if (scene.played(live, over, whole.last.size())) scene.compare(live.looks, wanted(whole), whole);
    return ok && scene.ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets)
        for (const int chart : {2, 3}) {
            for (const int length : {2 * chart, 3 * chart}) {
                const auto asked = std::to_string(length) + 'D';
                ok &= check(market, chart, chart, asked, length);
                ok &= check(market, 1, chart, asked, length);
            }
            for (const char* const asked : {"W", "M"}) ok &= check(market, chart, chart, asked, 0);
        }
    // Rows at their closes. Hours with a pause behind the day show by themselves that such a stamp is one.
    ok &= check(markets.front(), 2, 2, "4D", 4, true);
    return ok ? 0 : 1;
}
