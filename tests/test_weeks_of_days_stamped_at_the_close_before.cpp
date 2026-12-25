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

// A file of days can stamp each of them at the close of the day before, Monday's on the Sunday. On a chart that is run
// from such days "their stamps never change which dates stand together in a bar: it holds the same ones as with each
// day stamped at its opening, and so does every request on it" (docs/pages/mtf.md). A day counts "for the day that
// opens behind" its stamp in a week and a month (the same page). The exchange's own daily bars make the weeks and the
// months of these requests. So the first day of a month, whose stamp lies on the last day of the month before, opens
// the new one all the same. Beside hours with a night apart from the day a Saturday that trades is Monday's: "the week
// and the month count the Saturday's bar with Monday". Its stamp is Friday's close, and it opens the next week. That is
// so for a day of the file that has no row, too: the data can end with the Friday, and the file goes on.
//
// With lookahead a chart bar shows the whole week or month of its day, as far as the file goes. Without lookahead it
// shows the last one that is over. That is so for a request written in the script and for one made while it runs.
//
// The dates and the prices are made up. A day trades at its number, and the exchange's bar closes a quarter higher.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp first_day = native_calendar::native_civil_days(2031, 9, 1);  // a Monday; 1 October is a Wednesday
constexpr int file_ends = 46;                                                // in days from there

struct Market {
    const char *hours, *zone;
    int clock;          // in minutes ahead of UTC
    int opens, closes;  // in minutes of a date; the night opens on the evening of the trading day before
    bool apart;         // whether there is a night. Then two Saturdays trade, too.
};
constexpr Market markets[]{{"1500-0500,0845-1345", "Etc/GMT-8", 480, 900, 825, true},
                           {"1700-0100,0900-1500:23456", "UTC", 0, 1020, 900, true},
                           {"0930-1600:23456", "UTC", 0, 570, 960, false}};

enum Stamped { at_the_openings, at_midnight, at_the_close_before };
constexpr const char* stamp_names[]{"at the openings", "at midnight", "at the close of the day before"};

struct {
    const char* timeframe;
    bool weeks, ahead;
} constexpr asked[]{{"W", true, true}, {"M", false, true}, {"W", true, false}, {"M", false, false}};
constexpr std::size_t kinds = std::size(asked);

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Bar shown{};

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) shown = bar;
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<std::vector<Bar>> reads;  // by the chart bar: the requests written in the script, then the made ones

    explicit Script(const Market& market) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }

private:
    std::vector<Bar> written_ = std::vector<Bar>(kinds);

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < kinds; ++i)
            register_security_eval(static_cast<int>(i), asked[i].timeframe, input_tf_, asked[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || asked[place].ahead) written_[place] = bar;
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        auto now = written_;
        for (std::size_t i = 0; i < kinds; ++i) {
            const auto handle = service.get_or_create({i + 1, asked[i].timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(
                    make_runtime_security_cursor(asked[i].timeframe, asked[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now.push_back(dynamic_cast<Made&>(service.published(handle)).shown);
        }
        reads.push_back(std::move(now));
    }
};

// A week or a month, by the numbers of its days.
struct Period {
    int first, last;
    bool over;  // whether its last day ends it by the hours, too
};

std::vector<Period> periods_of(const std::vector<int>& dates, std::size_t count, bool weeks) {
    const auto key = [&](int date) {
        return weeks ? date / 7 : native_calendar::native_civil_date(first_day + date).month;
    };
    std::vector<Period> all;
    for (std::size_t i = 0, held = 0; i < count; ++i) {
        const int date = dates[i] + (dates[i] % 7 == 5 ? 2 : 0);  // a Saturday counts with the Monday behind it
        const int next_weekday = date + (date % 7 < 4 ? 1 : 7 - date % 7), number = static_cast<int>(i) + 1;
        const auto its = static_cast<std::size_t>(key(date)) + 1;
        if (std::exchange(held, its) != its) all.push_back({number, number, false});
        all.back().last = number;
        all.back().over = key(next_weekday) != key(date);
    }
    return all;
}

// The data end with the last day up to `data_end`, and the file with it or some weeks behind.
bool check(const Market& market, Stamped rows_stamped, Stamped file_stamped, int data_end, bool goes_on) {
    std::vector<Bar> rows, file;
    std::vector<int> dates;
    for (int date = 0, before = -3; date <= (goes_on ? file_ends : data_end); ++date) {
        if (date % 7 > 4 && !(market.apart && (date == 12 || date == 33))) continue;
        const auto stamp = [&](Stamped stamped) {
            if (stamped == at_midnight) return (first_day + date) * 1440 * Stamp{60'000};
            const bool close = stamped == at_the_close_before;
            const int on = close ? date - 1 : market.apart ? before : date;
            return ((first_day + on) * 1440 + (close ? market.closes : market.opens) - market.clock) * Stamp{60'000};
        };
        const double number = static_cast<double>(file.size() + 1);
        if (date <= data_end) rows.push_back({number, number, number, number, 1, stamp(rows_stamped)});
        file.push_back({number, number + 0.5, number, number + 0.25, 10, stamp(file_stamped)});
        dates.push_back(date);
        before = date;
    }
    const auto name = std::string("[") + market.hours + ", rows " + stamp_names[rows_stamped] + ", the file "
        + stamp_names[file_stamped] + ", " + std::to_string(rows.size()) + " days of data and "
        + std::to_string(file.size()) + " on file] ";
    Script script(market);
    const bool taken = script.set_native_security_feed("D", file.data(), static_cast<int>(file.size()));
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    if (!taken || !script.last_error().empty() || script.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << script.reads.size() << " chart bars, '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t place = 0; place < 2 * kinds; ++place) {
        const auto& request = asked[place % kinds];
        const auto periods = periods_of(dates, request.ahead ? dates.size() : rows.size(), request.weeks);
        for (std::size_t bar = 0; bar < rows.size(); ++bar) {
            const int today = static_cast<int>(bar) + 1;
            const Bar& got = script.reads[bar][place];
            const int from = static_cast<int>(got.open), to = static_cast<int>(got.close);
            // With lookahead the one that holds this day. Else the last one that was over before it, or one that this
            // day ends.
            Period want{0, 0, false}, ends = want;
            for (const Period& one : periods) {
                if (request.ahead ? one.first <= today && today <= one.last : one.last < today) want = one;
                if (!request.ahead && one.last == today && one.over) ends = one;
            }
            if (from == want.first && to == want.last) continue;
            if (ends.last && from == ends.first && to == ends.last) continue;
            std::cerr << "FAIL " << name << '"' << request.timeframe << '"' << (request.ahead ? " with lookahead" : "")
                      << (place < kinds ? ", written in the script" : ", made while the script runs")
                      << ", on the chart bar of the day " << today << ": expected the days " << want.first << " to "
                      << want.last << ", got " << got.open << " to " << got.close << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Stamped rows : {at_the_openings, at_the_close_before})
            for (const Stamped file : {at_the_openings, at_midnight, at_the_close_before})
                for (const int data_end : {32, 33, 39})  // a Friday, the Saturday behind it, and the Friday behind that
                    for (const bool goes_on : {false, true}) ok &= check(market, rows, file, data_end, goes_on);
    return ok ? 0 : 1;
}
