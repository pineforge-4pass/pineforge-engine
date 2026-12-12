#include <pineforge/series.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60'000, day = 1440 * minute;
constexpr auto first_open = (4 + 3200 * 7) * day + 480 * minute;

struct Daily final : source::PineStrategyHost {
    struct Read { std::int64_t stamp; double previous; };
    Series<double> closes{2};
    std::vector<Read> reads;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) closes.push(bar.close);
    }
    void on_source_bar(const Bar& bar) override {
        reads.push_back({bar.timestamp, closes[1]});
    }
    std::size_t listed_days() const { return symbol_calendar().size(); }
};

enum class Schedule { absent, early, regular };

bool run(const char* name, const char* type, Schedule schedule, double on_last) {
    Daily host;
    host.set_syminfo_string("tickerid", "paper:spindle");
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("0800-1000");
    host.set_syminfo_type(type);
    SessionDates dates;
    std::vector<Bar> chart;
    std::size_t last = 0;
    for (int d = 0; d < 4; ++d) {
        const auto open = first_open + d * day;
        const auto end = open + (d == 2 ? 60 : 120) * minute;
        if (schedule != Schedule::absent)
            dates.emplace_back(open, schedule == Schedule::early ? end : open + 120 * minute);
        for (auto t = open; t < end; t += 20 * minute) {
            const double price = 401 + chart.size();
            chart.push_back({price, price, price, price, 1, t});
        }
        if (d == 2) last = chart.size() - 1;
    }
    if (!dates.empty() && !host.set_symbol_calendar(dates)) {
        std::fprintf(stderr, "NOT COMPARED %s: expected %zu days, calendar rejected\n",
                     name, dates.size());
        return false;
    }
    host.run(chart.data(), static_cast<int>(chart.size()), "20", "20");
    if (!host.last_error().empty() || host.reads.size() != chart.size()
        || host.listed_days() != dates.size()) {
        std::fprintf(stderr, "NOT COMPARED %s: expected %zu bars/%zu days and no error,"
                     " got %zu/%zu '%s'\n", name, chart.size(), dates.size(),
                     host.reads.size(), host.listed_days(), host.last_error().c_str());
        return false;
    }
    for (std::size_t i = 0; i < chart.size(); ++i) {
        if (host.reads[i].stamp != chart[i].timestamp) {
            std::fprintf(stderr, "NOT COMPARED %s: expected chart bar %lld, got %lld\n", name,
                         (long long)chart[i].timestamp, (long long)host.reads[i].stamp);
            return false;
        }
    }
    // Before the last bar, the last confirmed day is day two, so close[1] is day one's close.
    const double before = chart[5].close;
    // Both recorded rules have confirmed the short day by the next open, so close[1] is day two's close.
    const double after = chart[11].close;
    if (host.reads[last - 1].previous != before || host.reads[last].previous != on_last
        || host.reads[last + 1].previous != after) {
        std::fprintf(stderr, "FAIL %s: daily close[1] before/last/next expected %g/%g/%g,"
                     " got %g/%g/%g\n", name, before, on_last, after,
                     host.reads[last - 1].previous, host.reads[last].previous,
                     host.reads[last + 1].previous);
        return false;
    }
    return true;
}
}  // namespace

int main() {
    // The recorded daily request on a short day (2025-12-24) completes on the last bar.
    bool ok = run("listed without dates", "stock", Schedule::absent, 412);
    // The older recorded intraday stream waits for the next open when prints stop before the close.
    ok &= run("stream without dates", "cfd", Schedule::absent, 406);
    // The recorded daily request on a short day (2025-12-24) completes on the last bar.
    ok &= run("early close listed", "stock", Schedule::early, 412);
    // The recorded intraday stream waits when the calendar still lists the regular close.
    ok &= run("regular close listed", "stock", Schedule::regular, 406);
    return ok ? 0 : 1;
}
