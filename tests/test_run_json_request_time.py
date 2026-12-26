"""The smallest limit that has room for all that is counted costs a run with other symbols little time.

The closed profile of docker/run_json.py, started as in test_run_json_process_memory.py and
with the same library. Each symbol has its own one-minute bars in a binary file. Such a run
writes no file, so it waits for none, and what it costs is the time of the processor.
"""
from functools import partial

import pytest

from kept_pages import beside_each_other
from test_run_json_process_memory import FREE, files, number_in, plan_of, same_report, start  # noqa: F401


@pytest.mark.parametrize("symbols", [1, 2, 5])
def test_the_smallest_limit_costs_little_time(files, symbols):  # noqa: F811
    options = files.run([100_000] * symbols, kind="binary", trades=100)
    plan = plan_of(files, options, area=0)
    limit, area = plan["total_bytes"] - FREE, plan["scratch_area_bytes"]
    free, limited = beside_each_other(
        *(partial(start, files, options, limit=size, area=area) for size in (None, limit)))
    assert (free.status, limited.status) == (0, 0), (free.text[-2000:], limited.text[-2000:])
    held = [number_in(run.text, "scratch_arena_high_water_bytes") for run in (free, limited)]
    seconds = [run.used["seconds"] for run in (free, limited)]
    print(f"{symbols} symbols: limit {limit}, processor time {seconds[0]:.2f} s without a limit, "
          f"{seconds[1]:.2f} s with it, scratch area {held[0]} and {held[1]} bytes", flush=True)
    assert number_in(free.text, "total_trades") == 100, "NOT COMPARED: " + free.text[:2000]
    assert same_report(free.text, limited.text)
    assert seconds[1] <= 2 * seconds[0] + 1, seconds
