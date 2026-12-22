# SPDX-License-Identifier: Apache-2.0
"""Best and worst trade are null until a trade has closed; a closed trade that earned 0 keeps 0."""
import fcntl
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from test_batch_aux_security import HEADER, MINUTE, START, bar
from test_batch_missing_values import RUN_JSON, load


def report(command, pipe=False):
    """Run one program. A report sink descriptor is a pipe that holds the few rows unread."""
    ends = ()
    if pipe:
        reader, writer = os.pipe()
        ends = reader, writer, fcntl.fcntl(writer, fcntl.F_DUPFD, 10)  # 5 is a reserved number
        command = [*command, "--report-sink-fd", str(ends[2])]
    result = subprocess.run(command, capture_output=True, pass_fds=ends[2:])
    for end in ends:
        os.close(end)
    if result.returncode:
        raise AssertionError(f"NOT COMPARED: expected exit 0, got {result.returncode}: "
                             f"{result.stdout!r} {result.stderr!r}")
    return load(result.stdout)


def run(case, runner, module, work):
    # The module buys 2 units at 102 on the third bar and sells them at 104 on the fifth.
    # "zero": they earn 4, and a fee of 2 for each of the two orders takes it back.
    bars, fee, open_rows, closed, value = {
        "idle": (1, 0, [], 0, None),
        "open": (4, 0, [True], 0, None),
        "zero": (6, 2, [False], 1, 0),
    }[case]
    chart = work / "chart.csv"
    chart.write_text(HEADER + "".join(bar(START + i * MINUTE, 100 + i) for i in range(bars)),
                     encoding="utf-8")
    options = ["--so", module, "--ohlcv", chart, "--input-tf", "1", "--script-tf", "1",
               "--spill-dir", work, "--overrides", json.dumps({"commission_value": fee})]
    documents = []
    for name, host in (("program", [runner]), ("script", [sys.executable, "-B", RUN_JSON])):
        command = [*host, *options]
        documents += [report(command), report([*command, "--report-sink", work / f"{name}.sink"]),
                      report(command, pipe=True)]
        assert [row["open_at_end"] for row in documents[-3]["trades"]] == open_rows, documents[-3]
    for summary in (document["summary"] for document in documents):
        # docs/pages/report-schema.md: null when no trade has closed.
        assert (summary["total_trades"], summary["best_trade"], summary["worst_trade"]) == (
            closed, value, value), summary
        assert summary == documents[0]["summary"], (summary, documents[0]["summary"])


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(sys.argv[1], *map(Path, sys.argv[2:]), Path(directory))
