#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// The exchange's own daily bars (strategy_set_native_security_feed) can be stamped at midnight, ahead of their
// day's opening. The bars of a daily chart that the run joins from hours show these stamps as their times. A list
// of all trading days can have a day that opens earlier than the usual hours, or one that holds the trading on a
// holiday, too, which counts for the next date. Then the list itself counts the chart's bars. A request for "D" on
// this chart reads the chart bar's own day all the same, as it does by a list of usual days: with lookahead and
// without it, known before the run or made during it. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp on(int day) { return native_calendar::native_civil_days(2030, 3, day); }

// Three weeks from Monday the 4th of March, 09:00 to 15:00 in UTC. The lists differ about Wednesday the 13th.
constexpr Stamp first = on(4), last = on(22), wednesday = on(13), listed_until = on(29);
constexpr int opens = 9, closes = 15, early = 6, closes_on_holiday = 12;

enum class Wednesday { Usual, OpensEarly, CountsForThursday };
constexpr std::pair<const char*, Wednesday> lists[]{
    {"usual days", Wednesday::Usual},
    {"one day opens early", Wednesday::OpensEarly},
    {"the trading on a holiday counts for the next date", Wednesday::CountsForThursday}};

// No row has the close of an official bar.
constexpr double official_close(Stamp date) { return 5000 + static_cast<double>(date - first); }

constexpr const char* requests[]{"a request", "a request with lookahead", "a request made during the run",
                                 "a request with lookahead made during the run"};
using Closes = std::array<double, std::size(requests)>;

struct Chart final : source::PineStrategyHost {
    std::vector<Closes> shown;  // by chart bar

    Chart() { runtime_contexts().enable_history(); }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const int ahead : {0, 1}) register_security_eval(ahead, "D", input_tf_, ahead == 1, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 1) now_[static_cast<std::size_t>(id)] = bar.close;
    }
    void clear_security(int id) override { now_[static_cast<std::size_t>(id)] = 0; }
    void on_source_bar(const Bar&) override {
        while (made_.size() < 2) made_.push_back(make_runtime_security_cursor("D", made_.size() == 1, false, false));
        // Each one takes the rows that the run gives this chart bar, and then hears that they are all.
        const auto given = runtime_security_frontier();
        for (const std::size_t ahead : {std::size_t{0}, std::size_t{1}}) {
            const auto take = [&](const Bar& bar, bool complete) {
                if (complete || ahead == 1) now_[2 + ahead] = bar.close;
            };
            for (auto row = fed_; row < given; ++row)
                made_[ahead].feed({runtime_contexts().row(row).value(), row, row + 1}, take, [] {});
            made_[ahead].feed({{}, given, given, false}, take, [] {});
        }
        fed_ = given;
        shown.push_back(now_);
    }

    std::vector<source::PineRuntimeSecurityCursor> made_;
    std::uint64_t fed_ = 0;
    Closes now_{};
};

bool check(const std::string& name, Wednesday told) {
    std::vector<SessionDates::value_type> list;
    std::vector<Bar> rows, official;
    std::vector<double> days;  // the official closes of the chart's days
    for (Stamp date = first; date <= listed_until; ++date) {
        if ((date + 3) % 7 > 4) continue;
        const bool holiday = date == wednesday && told == Wednesday::CountsForThursday;
        const Stamp open = date * 24 + (date == wednesday && told == Wednesday::OpensEarly ? early : opens);
        const Stamp close = date * 24 + (holiday ? closes_on_holiday : closes);
        if (date == wednesday + 1 && told == Wednesday::CountsForThursday) list.back().second = close * hour;
        else list.emplace_back(open * hour, close * hour);
        if (date > last) continue;
        for (Stamp at = open; at < close; ++at) {
            const double price = 100 + static_cast<double>(rows.size());
            rows.push_back({price, price, price, price, 1, at * hour});
        }
        if (holiday) continue;
        const double price = official_close(date);
        official.push_back({price, price, price, price, 10, date * 24 * hour});
        days.push_back(price);
    }
    Chart script;
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session("0900-1500");
    script.set_syminfo_type("stock");
    const bool taken = script.set_symbol_calendar(list)
        && script.set_native_security_feed("1D", official.data(), static_cast<int>(official.size()));
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "60", "1D");
    if (!taken || script.last_run_status() || !script.last_error().empty() || script.shown.size() != days.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << days.size() << " chart bars, got "
                  << script.shown.size() << "; '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < std::size(requests); ++request)
        for (std::size_t bar = 0; bar < days.size(); ++bar) {
            if (script.shown[bar][request] == days[bar]) continue;
            std::cerr << "FAIL [" << name << "] " << requests[request] << " on chart bar " << bar + 1 << " of "
                      << days.size() << ": expected " << days[bar] << ", got " << script.shown[bar][request] << '\n';
            ok = false;
            break;  // the first one says it
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& [name, told] : lists) ok &= check(name, told);
    return ok ? 0 : 1;
}
