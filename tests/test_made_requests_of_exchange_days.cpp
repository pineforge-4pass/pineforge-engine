#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The exchange's own daily bars say how far each day goes. Here a Wednesday and a Monday are off, and
// nobody tells the run. The night before such a day counts for the next date that trades, so the
// exchange's bar of that date holds the night and a day part that comes much later. A request for a
// day shows this bar once its last row has come and not with the first one behind the night. With
// lookahead it shows the bar from its first row on. It is the same for a request written in the script,
// for one made while it runs, and for one made inside another request. Each of the exchange's bars has
// the prices of its rows, so that only the days are compared here. The dates, the hours and the prices
// are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr int dates[]{2, 3, 5, 6, 10, 11};  // January 2034. The 4th is a Wednesday, the 9th a Monday
constexpr int night_opens = 17, night_closes = 25, day_opens = 9, day_closes = 15;

constexpr Stamp at(int date, int hour) {
    return ((native_calendar::native_civil_days(2034, 1, 1) + date - 1) * 24 + hour) * 3'600'000;
}

constexpr const char* requests[]{
    "written", "written, gaps", "written, lookahead",
    "made during the run", "made during the run, gaps", "made during the run, lookahead",
    "made inside a request", "made inside a request, lookahead"};

struct Day {
    Stamp opened = 0;  // 0: there is none
    double close = 0;
};
std::ostream& operator<<(std::ostream& out, const Day& day) { return out << day.opened << '/' << day.close; }
using Values = std::array<Day, std::size(requests)>;  // what the requests show

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Day now;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event,
                    [&](const Bar& bar, bool complete) {
                        if (complete || cursor.lookahead_on) now = {bar.timestamp, bar.close};
                    },
                    [&] { if (cursor.gaps_on) now = {}; });
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Reader final : source::PineStrategyHost {
    std::vector<Values> bars;

    explicit Reader(std::string chart) : chart_(std::move(chart)) { runtime_contexts().enable_history(); }

private:
    const std::string chart_;
    Values now_{};

    Day made(std::size_t request, bool ahead, bool gaps) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({request, "D", service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor("D", ahead, gaps, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Made&>(service.published(handle)).now;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
        register_security_eval(1, "D", input_tf_, false, true);
        register_security_eval(2, "D", input_tf_, true, false);
        register_security_eval(3, chart_, input_tf_, false, false);  // the inner ones stand in this one
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (id < 3) {
            if (complete || id == 2) now_[static_cast<std::size_t>(id)] = {bar.timestamp, bar.close};
            return;
        }
        const Day plain = made(6, false, false), ahead = made(7, true, false);
        if (!complete) return;
        now_[6] = plain;
        now_[7] = ahead;
    }
    void clear_security(int id) override {
        if (id == 1) now_[1] = {};
    }
    void on_source_bar(const Bar&) override {
        now_[3] = made(3, false, false);
        now_[4] = made(4, false, true);
        now_[5] = made(5, true, false);
        bars.push_back(now_);
    }
};

bool check(int width) {  // of a chart bar, in hours. A row has one.
    struct ChartBar {
        Stamp opened;
        std::size_t day;  // its place in `official`
        std::string name;
    };
    std::vector<Bar> rows, official;
    std::vector<ChartBar> chart;
    int before = -1;  // Friday, 30 December
    for (const int date : dates) {
        const auto first = rows.size();
        const auto part = [&](int on, int opens, int closes) {
            for (int hour = opens; hour < closes; ++hour) {
                const double paid = 100 + static_cast<double>(rows.size());
                rows.push_back({paid, paid, paid, paid, 1, at(on, hour)});
                const int from = hour - (hour - opens) % width;
                if (chart.empty() || chart.back().opened != at(on, from))
                    chart.push_back({at(on, from), official.size(),
                                     "the bar of " + std::to_string(from % 24) + ":00 that counts for January "
                                         + std::to_string(date)});
            }
        };
        part(before, night_opens, night_closes);
        part(date, day_opens, day_closes);
        official.push_back({rows[first].open, rows.back().high, rows[first].low, rows.back().close,
                            static_cast<double>(rows.size() - first), at(before, night_opens)});
        before = date;
    }

    const auto chart_tf = std::to_string(60 * width);
    Reader reader(chart_tf);
    reader.set_syminfo_type("futures");
    reader.set_syminfo_timezone("UTC");
    reader.set_syminfo_session("1700-0100,0900-1500");
    const bool ready = reader.set_native_security_feed("D", official.data(), static_cast<int>(official.size()));
    if (ready) reader.run(rows.data(), static_cast<int>(rows.size()), "60", chart_tf);
    if (!ready || reader.last_run_status() != 0 || !reader.last_error().empty() || reader.bars.size() != chart.size()) {
        std::cerr << "NOT COMPARED on a chart of " << chart_tf << ": expected " << chart.size()
                  << " chart bars without an error, got " << reader.bars.size() << ", '" << reader.last_error()
                  << "'\n";
        return false;
    }
    bool ok = true;
    Day known;  // the last one that is over
    for (std::size_t i = 0; i < chart.size(); ++i) {
        const auto& bar = official[chart[i].day];
        const Day own{bar.timestamp, bar.close};
        const bool ends = i + 1 == chart.size() || chart[i + 1].day != chart[i].day;
        if (ends) known = own;
        const Day gapped = ends ? own : Day{};
        const Values want{known, gapped, own, known, gapped, own, known, own};
        for (std::size_t request = 0; request < want.size(); ++request) {
            const auto &one = want[request], &got = reader.bars[i][request];
            if (got.opened == one.opened && got.close == one.close) continue;
            std::cerr << "FAIL on a chart of " << chart_tf << ", \"D\" " << requests[request] << ", " << chart[i].name
                      << ": expected the day (opening/close) " << one << ", got " << got << '\n';
            ok = false;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    // Each row is a chart bar, or the run joins four of them.
    for (const int width : {1, 4}) ok &= check(width);
    return ok ? 0 : 1;
}
