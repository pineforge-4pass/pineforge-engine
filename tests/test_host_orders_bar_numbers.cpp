// SPDX-License-Identifier: Apache-2.0
// To which bar does a trade belong that a host makes behind it? An order that it trades at once in the last
// calculation of a bar is told behind that calculation. What the host trades at once when it hears of it is
// still a trade of this bar: the script and the report read the bar's number and its opening. The test uses
// only calls that version 1.16.0 already had. Where the host only closes, the expected line is what that
// version answers over bars. On trades it gave the same bars, but the end of the bar as the time of such a
// trade, where a script now reads the opening. It refused each opening of a host beside a script, so it has
// no answer to the others.
#include "host_order_scenes.hpp"

namespace {
using namespace host_order_scenes;

constexpr Setup prints{false, false, false, 0, 0, 1, false, false, true};

struct Program {
    const char* name;
    double units; // of the script's entry
    bool opens;   // the host opens two units behind each of its closes that come behind a bar
    std::string expected;
    double bars;  // for a trade on average, with the first and the last one
};

// On the bars 1 to 3 the host closes a unit in the calculation. On bar 4 the script reads all trades.
void at_bar(Host& h, int bar, const Program& program) {
    if (bar == 0) h.enter("a", program.units);
    if (bar >= 1 && bar <= 3) { h.send("own", Host::reduce(1)); h.at_once("own"); }
    if (bar != 4) return;
    std::ostringstream bars, minutes;
    for (int i = 0; i < static_cast<int>(h.closed_trade_count()); ++i) {
        bars << ' ' << h.closed_trade_entry_bar_index(i) << '>' << h.closed_trade_exit_bar_index(i);
        minutes << ' ' << h.closed_trade_entry_time(i) / minute - 1 << '>' << h.closed_trade_exit_time(i) / minute - 1;
    }
    h.note("bars", bars.str());
    h.note("minutes", minutes.str());
    if (program.opens) h.send("rest", Host::flatten());
}

// When it hears of that, behind the calculation, it closes another unit.
void at_fill(Host& h, const std::string& filled, const Program& program) {
    if (filled == "own") { h.send("two", Host::reduce(1)); h.at_once("two"); }
    if (filled == "two" && program.opens) { h.send("three", Host::order(no::Transact{2})); h.at_once("three"); }
}

const Program programs[] = {
    // The trades last 1, 1, 2, 2, 3 and 3 bars.
    {"closes", 6, false,
     "1 a 0/6@110, 1 own 1/0@110, 1 two 1/0@110, 2 own 1/0@120, 2 two 1/0@120, 3 own 1/0@130, 3 two 1/0@130, "
     "bars 1>1 1>1 1>2 1>2 1>3 1>3, minutes 1>1 1>1 1>2 1>2 1>3 1>3, holds 0, "
     "1 a 110>110 own 1=0, 1 a 110>110 two 1=0, 1 a 110>120 own 2=10, 1 a 110>120 two 2=10, "
     "1 a 110>130 own 3=20, 1 a 110>130 two 3=20", 2},
    // They last 1, 1, 2, 2, 3, 2, 4 and 3 bars.
    {"closes and openings", 3, true,
     "1 a 0/3@110, 1 own 1/0@110, 1 two 1/0@110, 1 three 0/2@110, 2 own 1/0@120, 2 two 1/0@120, 2 three 0/2@120, "
     "3 own 1/0@130, 3 two 1/0@130, 3 three 0/2@130, "
     "bars 1>1 1>1 1>2 1>2 1>3 2>3, minutes 1>1 1>1 1>2 1>2 1>3 2>3, 5 rest 3/0@150, holds 0, "
     "1 a 110>110 own 1=0, 1 a 110>110 two 1=0, 1 a 110>120 own 2=10, 1 three 110>120 two 2=10, "
     "1 three 110>130 own 3=20, 1 three 120>130 two 3=10, 1 three 120>150 rest 5=30, 2 three 130>150 rest 5=40", 2.25},
};

bool plays(const Program& program, const char* where, const Setup& setup) {
    const Scene scene{program.name, setup, steps,
                      [&](Host& h, int bar) { at_bar(h, bar, program); }, program.expected,
                      [&](Host& h, const std::string& filled) { at_fill(h, filled, program); }};
    Host host(scene);
    const auto got = host.play();
    ReportC report{};
    host.fill_report(&report);
    const double bars = report.metrics.all.avg_bars_in_trade;
    BacktestEngine::free_report(&report);
    if (got == program.expected && bars == program.bars) return true;
    std::cerr << "FAIL " << program.name << ' ' << where << ", " << bars << " bars for a trade\n  got:  " << got
              << "\n  want: " << program.expected << '\n';
    return false;
}
} // namespace

int main() {
    bool good = true;
    for (const auto& program : programs) {
        good &= plays(program, "in a run over bars", fifo);
        good &= plays(program, "in a run on trades", prints);
    }
    return good ? 0 : 1;
}
