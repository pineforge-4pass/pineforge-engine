# SPDX-License-Identifier: Apache-2.0
"""The number before the run, for a run that calculates at every tick of history.

The run's warnings hold a list with a row for each chart bar then. The case "limit" holds
such a run to the least that its plan allows, and the case "closed" does so in the closed
profile, with an area of the size in its plan. The case "files" compares the files of the
run with the room that the plan has for them. In the last two a trade closes on every bar,
the most that the plan counts for one. The case "orders" is not in the test list, start it by
hand: it asks the same as "files" of a run that places two orders again at every calculation,
each time under a new name.
"""
import json
from pathlib import Path
import sys
import tempfile

from kept_pages import compares_memory
from test_batch_memory_limit import RUN_JSON
from test_batch_process_memory import (HIGH_WATER, JAILED, LIMIT, WORK_LIMIT, area, closed_trades,
                                       left_in_files, measured, plan, without)
from test_tick_list_report import MANY, SMALL, chart, rows_of

TRADES = {"TEST_TRADES": "1"}


def within_minimum(command, work, settings=(), *fields):
    """The least that the plan allows is enough, and it changes no more in the report than
    these fields."""
    limit = plan(command)["minimum_bytes"]
    usual, *_ = measured(command, work, settings)
    output, code, peak = measured([*command, LIMIT, str(limit)], work, settings)
    assert code == 0, output[:2000]
    diagnostics = json.loads(output)["diagnostics"]
    rows_of(diagnostics["warnings"], MANY)
    fields = ("elapsed_seconds", *fields)
    assert without(output, *fields) == without(usual, *fields), "another report under the limit"
    used = diagnostics.get(HIGH_WATER, 0)
    figures = f"highest use {peak} and {used} of the area, limit {limit}"
    print(figures, flush=True)
    if compares_memory(figures):
        assert peak + used <= limit, figures


def in_closed_profile(command, work):
    command = [*command, *JAILED]
    size = plan(command)["scratch_area_bytes"]
    within_minimum(command, work, {**TRADES, **area(size)}, HIGH_WATER)


def files_fit(command, work, settings, least):
    """So does the program's own limit for its work files, which stops a run above it."""
    _, trades, fits = left_in_files(command, work, MANY, settings)
    assert trades >= least, f"NOT COMPARED: {trades} closed trades"
    rows_of(json.loads((work / "report.json").read_bytes())["diagnostics"]["warnings"], MANY)
    assert fits, "more in files than the plan has room for"
    output, code, _ = measured([*command, "--spill-dir", work, WORK_LIMIT, "auto"], work, settings)
    assert code == 0 and closed_trades(output) == trades, output[:2000]


if __name__ == "__main__":
    case, program, runner, module = sys.argv[1:]
    host = {"runner": [runner], "harness": [sys.executable, "-B", RUN_JSON]}[program]
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        work = Path(directory)
        command = [*host, "--so", Path(module), *chart(work, MANY, SMALL)]
        if case == "limit":
            within_minimum([*command, "--spill-dir", work], work)
        elif case == "closed":
            in_closed_profile(command, work)
        elif case == "files":
            files_fit(command, work, TRADES, MANY - 1)
        else:
            assert case == "orders", case
            files_fit(command, work, {}, 0)
