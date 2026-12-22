// A script that trades on the requested daily and weekly series of a 17:00 to
// 17:00 market, over the New York clock changes of 2025, makes the same trades
// as on the road that looks the calendar up for every bar.
//
// A higher-timeframe request keeps its period clock between input bars. With
// PF_SEC_TRACE set it keeps none and asks the calendar for every bar. The
// switch is read once per process, so that road runs in a forked child, made
// before this process has fed anything.
//
// The bars are hourly and made up: a week runs from Sunday 17:00 to Friday
// 17:00 New York time, two weeks before each change and two after it. The days
// go up and down in turn; the script buys after an up day, sells after a down
// day and closes everything after each week.
#include <pineforge/bar.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <stdlib.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t hour = 3600000;
constexpr const char* zone = "America/New_York";

struct Sunday { int month, day; };
// The third week of each tape opens on the evening of the day the clocks change.
struct Tape { const char* name; Sunday weeks[4]; };
const Tape spring{"spring", {{2, 23}, {3, 2}, {3, 9}, {3, 16}}};
const Tape autumn{"autumn", {{10, 19}, {10, 26}, {11, 2}, {11, 9}}};

class Turns final : public source::PineStrategyHost {
public:
    Turns() {
        set_syminfo_string("tickerid", "AAA:FX");
        set_syminfo_type("forex");
        set_syminfo_timezone(zone);
        set_syminfo_session("1700-1700");
        fixture_configuration().default_qty_type = static_cast<int>(QtyType::FIXED);
        fixture_configuration().default_qty_value = 1;
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
        register_security_eval(1, "W", input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        if (id == 0) {
            ++days_;
            up_ = bar.close > bar.open;
        } else {
            ++weeks_;
        }
    }
    void on_source_bar(const Bar&) override {
        if (weeks_ != seen_weeks_) {
            strategy_close_all();
        } else if (days_ != seen_days_) {
            strategy_entry(up_ ? "L" : "S", up_);
        }
        seen_days_ = days_;
        seen_weeks_ = weeks_;
    }

private:
    int days_ = 0, weeks_ = 0, seen_days_ = 0, seen_weeks_ = 0;
    bool up_ = false;
};

struct Outcome {
    std::string text;
    bool usable = false;  // enough trades, on both sides of the change
};

Outcome trades_of(const Tape& tape) {
    std::vector<Bar> bars;
    std::int64_t change_week = 0;
    for (int w = 0; w < 4; ++w) {
        const auto open = native_calendar::resolve_civil(zone, 2025, tape.weeks[w].month,
                                                         tape.weeks[w].day, 17, 0);
        if (!open) return {std::string(tape.name) + " no Sunday open\n", false};
        if (w == 2) change_week = open->epoch_ms;
        for (int h = 0; h < 5 * 24; ++h) {
            const int day = h / 24, k = h % 24;
            const double turn = (w + day) % 2 == 0 ? 1.0 : -1.0;
            const double first = 200 + 3 * w + day + turn * 0.125 * k;
            const double last = first + turn * 0.0625;
            bars.push_back({first, std::max(first, last) + 0.25, std::min(first, last) - 0.25,
                            last, 1.0 + k % 3, open->epoch_ms + h * hour});
        }
    }

    Turns host;
    host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");

    Outcome out;
    out.text = std::string(tape.name) + " error='" + host.last_error() + "'\n";
    bool before = false, after = false;
    for (int i = 0; i < host.trade_count(); ++i) {
        const Trade trade = host.get_trade(i);
        before = before || trade.entry_time < change_week;
        after = after || trade.exit_time >= change_week;
        char line[256];
        std::snprintf(line, sizeof line,
                      "%s %s %lld %.17g -> %lld %.17g qty=%.17g pnl=%.17g bars=%d/%d\n",
                      tape.name, trade.entry_id.c_str(),
                      static_cast<long long>(trade.entry_time), trade.entry_price,
                      static_cast<long long>(trade.exit_time), trade.exit_price, trade.qty,
                      trade.pnl, trade.entry_bar_index, trade.exit_bar_index);
        out.text += line;
    }
    // Three whole weeks of four trades each come before the data ends.
    out.usable = host.last_error().empty() && host.trade_count() >= 12 && before && after;
    return out;
}

// What `body` writes to stderr.
template <class Body>
std::string captured_stderr(Body body) {
    std::fflush(stderr);
    std::FILE* sink = std::tmpfile();
    if (!sink) return "<tmpfile failed>";
    const int saved = ::dup(fileno(stderr));
    ::dup2(fileno(sink), fileno(stderr));
    body();
    std::fflush(stderr);
    ::dup2(saved, fileno(stderr));
    ::close(saved);
    std::string text;
    std::rewind(sink);
    char buffer[4096];
    std::size_t got = 0;
    while ((got = std::fread(buffer, 1, sizeof buffer, sink)) > 0) text.append(buffer, got);
    std::fclose(sink);
    return text;
}

struct Road {
    Outcome spring_trades, autumn_trades;
    bool traced = false;  // the request asked the calendar for every bar
    std::string text() const {
        return spring_trades.text + autumn_trades.text + (traced ? "traced\n" : "not traced\n");
    }
};

Road run_both() {
    Road road;
    const std::string log = captured_stderr([&] {
        road.spring_trades = trades_of(spring);
        road.autumn_trades = trades_of(autumn);
    });
    road.traced = log.find("[calmode]") != std::string::npos;
    return road;
}

// The same two tapes with the calendar asked for every bar, in a child process.
std::string per_bar_road() {
    int pipes[2];
    if (::pipe(pipes) != 0) return "pipe failed\n";
    std::fflush(nullptr);
    const pid_t child = ::fork();
    if (child < 0) return "fork failed\n";
    if (child == 0) {
        ::close(pipes[0]);
        if (::setenv("PF_SEC_TRACE", "1", 1) != 0) ::_exit(2);
        const std::string text = run_both().text();
        std::size_t sent = 0;
        while (sent < text.size()) {
            const auto n = ::write(pipes[1], text.data() + sent, text.size() - sent);
            if (n <= 0) ::_exit(3);
            sent += static_cast<std::size_t>(n);
        }
        ::_exit(0);
    }
    ::close(pipes[1]);
    std::string text;
    char buffer[4096];
    ssize_t got = 0;
    while ((got = ::read(pipes[0], buffer, sizeof buffer)) > 0) {
        text.append(buffer, static_cast<std::size_t>(got));
    }
    ::close(pipes[0]);
    int status = 0;
    if (::waitpid(child, &status, 0) != child || status != 0) return text + "child failed\n";
    return text;
}
}  // namespace

int main() {
    ::unsetenv("PF_SEC_TRACE");
    const std::string every_bar = per_bar_road();
    Road kept = run_both();

    bool ok = true;
    if (!kept.spring_trades.usable || !kept.autumn_trades.usable || kept.traced) {
        std::printf("NOT COMPARED: expected 12 trades or more on both sides of each change,"
                    " and no trace on the road that keeps its clock\n%s", kept.text().c_str());
        ok = false;
    }
    // The child's list is the parent's, and only the child traced.
    Road expected = kept;
    expected.traced = true;
    if (every_bar != expected.text()) {
        std::printf("FAIL the two roads differ\n--- clock kept\n%s--- calendar asked every bar\n%s",
                    kept.text().c_str(), every_bar.c_str());
        ok = false;
    }
    if (ok) std::printf("%s", kept.text().c_str());
    return ok ? 0 : 1;
}
