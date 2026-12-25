#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// A file can stamp each daily bar where its day opens, a share's at 09:30, or where it ends, at 16:00. A request for
// two months holds the same days in both files, on every chart: where a month begins with a Saturday, the bar of the
// Friday before is the last one of its own months. So the file that is stamped at its openings says here what the
// other one has to show. Without lookahead the months show once they are over, and a request that the script makes
// while it runs shows the same bars as one in its text. The dates and the prices are made up: a day trades at its
// number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
using Bars = std::vector<std::pair<int, int>>;  // the numbers of the first and the last day of each

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + minutes) * 60'000; }

// From a Monday to a Friday. January and February begin before the data, and so they read "na until the first whole
// one has closed" (CHANGELOG.md). February has the days 1 to 20. The 1st of March is a Saturday, so March and April
// have the days from Monday, the 21st one, on, and May and June those from the 64th on. The data end inside July.
constexpr Stamp first = on(2, 3), last = on(7, 11);
const Bars whole_ones{{21, 63}, {64, 106}};

constexpr int opens = 570, closes = 960;  // 09:30 and 16:00, in minutes

std::string words(const Bars& bars) {
    std::string text;
    for (const auto& [from, to] : bars)
        text += (text.empty() ? "the days " : ", ") + std::to_string(from) + " to " + std::to_string(to);
    return text.empty() ? "nothing" : text;
}

struct Script final : source::PineStrategyHost {
    Bars written, made;  // that are over, by the request in the script's text and by the one made in the run

    explicit Script(bool gaps) : gaps_(gaps) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600:23456");
        set_syminfo_type("stock");
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "2M", input_tf_, false, gaps_);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override { take(written, bar, complete); }
    void on_source_bar(const Bar&) override {
        if (!request_) request_.emplace(make_runtime_security_cursor("2M", false, gaps_, false));
        // As in a compiled script, its own request takes the rows up to the chart bar's end.
        for (const auto end = runtime_security_frontier(); fed_ < end; ++fed_)
            request_->feed({runtime_contexts().row(fed_).value(), fed_, fed_ + 1},
                           [&](const Bar& bar, bool complete) { take(made, bar, complete); }, [] {});
    }
    static void take(Bars& bars, const Bar& bar, bool complete) {
        const std::pair days{static_cast<int>(bar.open), static_cast<int>(bar.close)};
        if (complete && (bars.empty() || bars.back() != days)) bars.push_back(days);
    }

    const bool gaps_;
    std::optional<source::PineRuntimeSecurityCursor> request_;
    std::uint64_t fed_ = 0;
};

// Whether both requests show these bars where the file stamps each day at this minute.
bool check(const char* chart, bool gaps, bool listed, int stamp) {
    std::vector<Bar> rows;
    std::vector<std::pair<Stamp, Stamp>> list;
    for (Stamp date = on(1, 1); date <= on(9, 30); ++date) {
        if ((date + 3) % 7 >= 5) continue;
        list.emplace_back(at(date, opens), at(date, closes));
        if (date < first || date > last) continue;
        const auto price = static_cast<double>(rows.size() + 1);
        rows.push_back({price, price, price, price, 1, at(date, stamp)});
    }

    Script script(gaps);
    const bool taken = !listed || script.set_symbol_calendar(list);
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "1D", chart);
    const auto name = std::string("\"2M\"") + (gaps ? " with gaps" : "") + " on a chart of \"" + chart + '"'
        + (listed ? ", all days listed" : "") + ", days stamped at their " + (stamp == opens ? "opening" : "close");
    if (!taken || script.last_run_status() || !script.last_error().empty()) {
        std::cerr << "NOT COMPARED " << name << ": '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (const auto& [bars, kind] : {std::pair{&script.written, ""}, std::pair{&script.made, ", made in the run"}}) {
        if (*bars == whole_ones) continue;
        std::cerr << "FAIL " << name << kind << ": expected " << words(whole_ones) << ", got " << words(*bars) << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* chart : {"1D", "1W", "1M"})
        for (const bool gaps : {false, true})
            for (const bool listed : {false, true})
                for (const int stamp : {opens, closes}) ok &= check(chart, gaps, listed, stamp);
    return ok ? 0 : 1;
}
