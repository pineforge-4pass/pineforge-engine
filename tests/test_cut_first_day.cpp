#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// The first price can come in the middle of a day. That day is a bar of a daily chart all the
// same, as a cut hour, week or month is, and a request for days reads it. A holiday behind it
// that was traded and makes one bar with the next day changes nothing there. The dates and
// prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp at(int date, int hour) {
    return (native_calendar::native_civil_days(2030, 1, date) * 24 + hour) * 3'600'000;
}

// A trading day goes from 17:00 to 16:00 and has two rows. The rows begin in the middle of
// Monday, the 7th, and close at 1, 2, 3 and so on. Tuesday is a holiday with trades.
std::vector<Bar> half_days() {
    std::vector<Bar> rows;
    for (const Stamp open : {at(7, 5), at(7, 17), at(8, 5), at(8, 17), at(9, 5), at(9, 17), at(10, 5)}) {
        const double price = static_cast<double>(rows.size() + 1);
        rows.push_back({price, price, price, price, 1, open});
    }
    return rows;
}

struct Read {
    Stamp open;
    double close, requested;
};
bool operator==(const Read& a, const Read& b) {
    return a.open == b.open && a.close == b.close && a.requested == b.requested;
}

class Chart final : public source::PineStrategyHost {
public:
    std::vector<Read> reads;

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "1D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) requested_ = bar.close;
    }
    void on_source_bar(const Bar& bar) override { reads.push_back({bar.timestamp, bar.close, requested_}); }

    double requested_ = 0;
};

enum Told { Nothing, Holidays, AllDays };
constexpr const char* told_names[]{"nobody tells of the holiday", "the holiday is listed", "all days are listed"};

bool tell(Chart& chart, Told told) {
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session("1700-1600");
    if (told == Holidays) return chart.add_session_holiday(20300108);
    return told == Nothing
        || chart.set_symbol_calendar({{at(6, 17), at(7, 16)}, {at(7, 17), at(9, 16)}, {at(9, 17), at(10, 16)},
                                      {at(10, 17), at(11, 16)}});
}

std::string text(const std::vector<Read>& reads) {
    std::string out;
    for (const auto& read : reads)
        out += ' ' + std::to_string(read.open) + '=' + std::to_string(read.close) + '/' + std::to_string(read.requested);
    return out.empty() ? " none" : out;
}

bool check(Told told) {
    const auto rows = half_days();
    const Read monday{at(6, 17), 1, 1};
    // The holiday's two rows belong to Wednesday where the run knows of it.
    const auto want = told == Nothing
        ? std::vector<Read>{monday, {at(7, 17), 3, 3}, {at(8, 17), 5, 5}, {at(9, 17), 7, 7}}
        : std::vector<Read>{monday, {at(7, 17), 5, 5}, {at(9, 17), 7, 7}};
    Chart whole, live;
    if (!tell(whole, told) || !tell(live, told)) {
        std::cerr << "NOT COMPARED, " << told_names[told] << ": the list was refused\n";
        return false;
    }
    whole.run(rows.data(), static_cast<int>(rows.size()), "720", "1D");
    bool ok = whole.last_error().empty() && whole.reads == want;
    if (!ok) std::cerr << "FAIL over history, " << told_names[told] << ": expected" << text(want) << ", got"
                       << text(whole.reads) << ", '" << whole.last_error() << "'\n";
    // Live, the first trade of the next day ends Monday at the latest.
    const bool played = live.stream_begin(rows.data(), 1, "720", "1D") && live.stream_push_bar(rows[1])
        && live.stream_end(false);
    if (played && !live.reads.empty() && live.reads.front() == monday) return ok;
    std::cerr << "FAIL live, " << told_names[told] << ": expected first" << text({monday}) << ", got"
              << text(live.reads) << ", '" << live.last_error() << "'\n";
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto told : {Nothing, Holidays, AllDays}) ok &= check(told);
    return ok ? 0 : 1;
}
