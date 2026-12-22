"""A limit of the smallest size costs a run with other symbols little time.

The closed profile of docker/run_json.py, started as in test_run_json_process_memory.py and
with the same library. Each symbol has its own one-minute bars in a binary file.
"""
import time

import pytest

from test_run_json_process_memory import LIMIT, files, number_in, plan_of, same_report, start  # noqa: F401


@pytest.mark.parametrize("symbols", [1, 2, 5])
def test_the_smallest_limit_costs_little_time(files, symbols):  # noqa: F811
    options = files.run(symbols=symbols, rows=100_000, kind="binary", trades=100)
    limit = plan_of(files, options, closed=True)["minimum_bytes"]
    answers = []
    for more in ([], [LIMIT, str(limit)]):
        begin = time.monotonic()
        status, text, _ = start(files, [*options, *more], closed=True)
        answers.append((time.monotonic() - begin, text))
        assert status == 0, text
    (free, plain), (limited, held) = answers
    area = [number_in(text, "scratch_arena_high_water_bytes") for text in (plain, held)]
    print(f"{symbols} symbols: limit {limit}, {free:.2f} s without a limit, {limited:.2f} s with it, "
          f"scratch area {area[0]} and {area[1]} bytes", flush=True)
    assert number_in(plain, "total_trades") == 100, "NOT COMPARED: " + plain[:2000]
    assert same_report(plain, held)
    assert limited <= 2 * free + 1, (free, limited)
