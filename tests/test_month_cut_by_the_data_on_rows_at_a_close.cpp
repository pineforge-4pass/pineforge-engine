#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A file can stamp each daily bar at the end of its day, as a share's at 16:00. "A share's bar stamped at 16:00 is
// that of the day which ends there" (docs/pages/mtf.md), so the last bar of a month belongs to that month, also
// where the next session opens another one. Where the data begin inside a month, TradingView shows nothing for it
// (recorded), and nothing either for its last bar, as in 1.16.0: that one makes no month of its
// own. With and without lookahead, and whether the run is told all trading days or not. The weeks are read beside
// it. TradingView has no such stamps. The dates and the prices are made up: a day trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr bool trades(Stamp date) { return (date + 3) % 7 < 5; }  // from Monday to Friday

struct Data {
    const char* name;
    Stamp begins, ends;  // both on a Wednesday
};
// June begins with a Saturday, and May with a day that trades.
constexpr Data files[]{{"May, whose last bar is a Friday's", on(5, 15), on(6, 12)},
                       {"April, whose last bar is a Tuesday's", on(4, 17), on(5, 15)}};

constexpr const char* timeframes[]{"M", "W"};
constexpr std::size_t requests = 4;  // each timeframe without lookahead and with it
constexpr bool ahead(std::size_t request) { return request % 2 != 0; }

// The numbers of a requested bar's first and last row, from 1 on. Zeros stand for no bar.
struct Shown {
    double first = 0, last = 0;
    bool operator!=(const Shown& other) const { return first != other.first || last != other.last; }
};
std::string words(const Shown& bar) {
    return bar.last > 0 ? "the rows " + std::to_string(static_cast<int>(bar.first)) + " to "
        + std::to_string(static_cast<int>(bar.last)) : "nothing";
}

Stamp first_date(std::size_t request, Stamp date) {
    if (request >= 2) return date - (date + 3) % 7;
    return on(static_cast<int>(native_calendar::native_civil_date(date).month), 1);
}

// What a request shows on the row `at`.
Shown expected(const std::vector<Stamp>& dates, std::size_t request, std::size_t at) {
    const auto of = [&](std::size_t row) { return first_date(request, dates[row]); };
    // A row that no later one follows doesn't end its period here.
    const auto ends = [&](std::size_t row) { return row + 1 < dates.size() && of(row + 1) != of(row); };
    auto last = at;
    if (ahead(request)) {
        while (last + 1 < dates.size() && !ends(last)) ++last;
    } else {
        while (last > 0 && !ends(last)) --last;
        if (!ends(last)) return {};
    }
    auto begins = of(last);
    while (!trades(begins)) ++begins;
    if (begins < dates.front()) return {};
    auto first = last;
    while (first > 0 && of(first - 1) == of(last)) --first;
    return {static_cast<double>(first + 1), static_cast<double>(last + 1)};
}

struct Reader final : source::PineStrategyHost {
    std::vector<std::array<Shown, requests>> reads;  // on each bar

    Reader() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600:23456");
        set_syminfo_type("stock");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests; ++i)
            register_security_eval(static_cast<int>(i), timeframes[i / 2], input_tf_, ahead(i), false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto i = static_cast<std::size_t>(id);
        if (complete || ahead(i)) now_[i] = {bar.open, bar.close};
    }
    void on_source_bar(const Bar&) override { reads.push_back(now_); }

    std::array<Shown, requests> now_{};
};

bool check(const Data& data, bool listed) {
    std::vector<std::pair<Stamp, Stamp>> list;
    std::vector<Stamp> dates;
    std::vector<Bar> rows;
    for (Stamp date = on(3, 1); date < on(8, 1); ++date) {
        if (!trades(date)) continue;
        const Stamp midnight = date * 24 * hour;
        list.emplace_back(midnight + 19 * hour / 2, midnight + 16 * hour);
        if (date < data.begins || date > data.ends) continue;
        dates.push_back(date);
        const auto number = static_cast<double>(dates.size());
        rows.push_back({number, number, number, number, 1, midnight + 16 * hour});
    }
    Reader reader;
    const bool told = !listed || reader.set_symbol_calendar(list);
    if (told) reader.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    const auto name = std::string("the data begin inside ") + data.name + (listed ? ", all days listed" : "");
    if (!told || !reader.last_error().empty() || reader.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << rows.size() << " bars and no error, got "
                  << reader.reads.size() << " and '" << reader.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < requests; ++i)
        for (std::size_t row = 0; row < rows.size(); ++row) {
            const auto want = expected(dates, i, row), got = reader.reads[row][i];
            if (!(want != got)) continue;
            ok = false;
            std::cerr << "FAIL " << name << ", \"" << timeframes[i / 2] << '"' << (ahead(i) ? " with lookahead" : "")
                      << ", on row " << row + 1 << " of " << rows.size() << ": expected " << words(want) << ", got "
                      << words(got) << '\n';
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Data& data : files)
        for (const bool listed : {false, true}) ok &= check(data, listed);
    return ok ? 0 : 1;
}
