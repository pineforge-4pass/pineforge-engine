// A lot the engine still holds after the run's final bar is booked as a
// range-end close. The runner writes that row into the graded trade list only
// when the reference's range record says the reference prints a row for it
// (scripts/run_strategy.py, _tv_tape_has_range_end_rows). A reference cut from
// a computation that ran past the range's end prints none; one computed up to
// the range's end prints it as its range-end row.
//
// The rule is the runner's, so this row hands a short check to python3, the
// way other rows here run a Python script. The check drives the runner's
// main() with the engine stubbed out, through the fixtures of
// scripts/test_run_strategy_range_end.py, and counts the trades written.

#include <cerrno>
#include <cstring>
#include <iostream>
#include <string>
#include <unistd.h>

namespace {

const char* const kCheck = R"PY(
import json
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, sys.argv[1])
import test_run_strategy_range_end as fixtures

# The smallest run with the trade at the edge: one lot the engine still holds
# after its final bar, booked as its range-end close.
OPEN_LOT = fixtures.ENGINE_TRADES[1]
assert OPEN_LOT["open_at_end"] is True
# The reference's rows: one closed trade, and the row it prints for that same
# lot still open at the range's end (exit at the end, no Signal).
CLOSED_ROWS = fixtures.WS_OPEN_TAPE[4:]
RANGE_END_ROWS = fixtures.WS_OPEN_TAPE[2:4]
assert [row[3] for row in RANGE_END_ROWS] == ["", "B"]


# Form copied from ExclusiveRangeEndTests._written
# (scripts/test_run_strategy_range_end.py), with the reference's rows passed in.
def written_trades(range_mode, reference_rows):
    with tempfile.TemporaryDirectory() as tmp:
        d = Path(tmp)
        fixtures._write_eth_feed(d / "feed.csv")
        fixtures._write_tape(d / "tv_trades.csv", reference_rows)
        provenance = {**fixtures.WS_METRICS_ETH["rangeProvenance"], "rangeMode": range_mode}
        fixtures._write_metrics(d / "metrics.json",
                                {**fixtures.WS_METRICS_ETH, "rangeProvenance": provenance})
        (d / "inputs.json").write_text(json.dumps(
            {**fixtures.TZ8, "tv_served_range_ms": {"from": fixtures.SERVED_FROM,
                                                    "to": fixtures.TV_LAST_BAR}}),
            encoding="utf-8")
        fixtures._run_main(d, d / "feed.csv", d / "engine_trades.csv", [OPEN_LOT])
        rows = fixtures._csv_trades(d / "engine_trades.csv")
    return sum(1 for row in rows if row["Type"].startswith("Exit"))


failures = []
got = written_trades("trimmed-chart-window", CLOSED_ROWS)
if got != 0:
    failures.append(
        "trimmed range, lot still open at the end: trades written: "
        f"got {got}; expected 0 (the reference was cut from a computation "
        "past the end and keeps only the trades inside the range)")
got = written_trades("computation-chart-window", RANGE_END_ROWS + CLOSED_ROWS)
if got != 1:
    failures.append(
        "computed range, lot still open at the end: trades written: "
        f"got {got}; expected 1 (the reference's computation ends at the end "
        "and prints the open lot as its range-end row)")
for failure in failures:
    print("test_window_edge_trade: " + failure, file=sys.stderr)
sys.exit(1 if failures else 0)
)PY";

}  // namespace

int main(int argc, char**) {
    if (argc != 1) {
        std::cerr << "test_window_edge_trade: argument count: got " << argc - 1
                  << "; expected 0\n";
        return 1;
    }
    const std::string source = __FILE__;
    const auto tests_slash = source.find_last_of('/');
    const auto root_slash = (tests_slash == std::string::npos || tests_slash == 0)
        ? std::string::npos : source.find_last_of('/', tests_slash - 1);
    if (root_slash == std::string::npos) {
        std::cerr << "test_window_edge_trade: test source path: got " << source
                  << "; expected <root>/tests/<file>\n";
        return 1;
    }
    const std::string scripts = source.substr(0, root_slash + 1) + "scripts";
    const std::string fixtures = scripts + "/test_run_strategy_range_end.py";
    if (::access(fixtures.c_str(), R_OK) != 0) {
        std::cerr << "test_window_edge_trade: fixture module: got " << std::strerror(errno)
                  << "; expected readable " << fixtures << '\n';
        return 1;
    }
    ::execlp("python3", "python3", "-I", "-B", "-c", kCheck, scripts.c_str(),
             static_cast<char*>(nullptr));
    std::cerr << "test_window_edge_trade: Python launch: got " << std::strerror(errno)
              << "; expected python3 to run the check\n";
    return 1;
}
