"""A reversing strategy must retain the new position's exit through the JSON runner."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile


RUNNER = Path(__file__).resolve().parents[1] / "docker/run_json.py"


def check_turn(module):
    start = 1_704_067_200_000
    minute = 60_000
    bars = [
        (100, 100, 100, 100),
        (100, 101, 100, 101),
        (101, 101, 98, 100),
        (100, 100, 100, 100),
    ]
    with tempfile.TemporaryDirectory() as directory:
        chart = Path(directory) / "bars.csv"
        chart.write_text("timestamp,open,high,low,close,volume\n" + "".join(
            f"{start + i * minute},{o},{h},{low},{c},10\n"
            for i, (o, h, low, c) in enumerate(bars)), encoding="utf-8")
        result = subprocess.run([
            sys.executable, "-B", str(RUNNER), "--so", module, "--ohlcv", str(chart),
            "--input-tf", "1", "--script-tf", "1",
            "--inputs", json.dumps({"trades": "2", "exits": "1"}),
        ], capture_output=True, text=True)
    output = result.stdout + result.stderr
    assert result.returncode == 0, output
    for error in ("engine_invariant", "did not provision trade scratch",
                  "did not provision dependency scratch"):
        assert error not in output, output
    report = json.loads(result.stdout)
    assert not report.get("error"), report
    assert isinstance(report.get("trades"), list), report

    # With no other feeds the strategy buys one unit at the next open, 100.
    # Its 102 limit stays out of reach. The next open, 101, closes the long
    # and opens one short. The low of 98 crosses the short's 101 - 2 limit
    # before the fallback close could fill at 100 on the following bar.
    entry, turn = start + minute, start + 2 * minute
    expected = [
        (1, "long", entry, turn, 100, 101, 1, False),
        (2, "short", turn, turn, 101, 99, 1, False),
    ]
    fields = ("n", "side", "entry_time", "exit_time", "entry_price", "exit_price",
              "qty", "open_at_end")
    actual = [tuple(row[key] for key in fields) for row in report["trades"]]
    assert len(actual) == len(expected), f"NOT COMPARED: expected {expected}, got {actual}"
    assert actual == expected, f"expected {expected}, got {actual}"


if __name__ == "__main__":
    check_turn(sys.argv[1])
