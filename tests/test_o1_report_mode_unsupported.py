"""A real older library gives its full report; a report mode is no option of the program.

The control runs a library with an older set of exports and checks its populated
report. A report mode is then refused like every option that the program does not
know: before a feed is read, a library is loaded or a callback runs. No fabricated
report, optional library or skip.
"""
from __future__ import annotations

import argparse
import csv
import json
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
from unittest import mock


def require(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)


def document(stdout: str) -> dict:
    lines = stdout.splitlines()
    require(len(lines) == 1, f"expected exactly one JSON result, received {stdout!r}")

    def nonfinite(token: str):
        raise AssertionError(f"nonfinite JSON token: {token}")

    result = json.loads(lines[0], parse_constant=nonfinite)
    require(isinstance(result, dict), "report must be a JSON object")
    return result


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--module", type=Path, required=True)
    parser.add_argument("--runner", type=Path, required=True)
    parser.add_argument("--fixture", type=Path, required=True)
    options = parser.parse_args()
    request = json.loads(options.fixture.read_text(encoding="utf-8"))
    feed = options.fixture.with_name("bars.csv")
    with feed.open(encoding="utf-8", newline="") as source:
        population = list(csv.DictReader(source))
    expected = request["population"]
    require(len(population) == expected["input_bars"], "fixture bar population changed")
    require(options.module.is_file(), f"required real legacy provider missing: {options.module}")
    command = [
        sys.executable, "-B", str(Path(__file__).resolve()), "--run-json", str(options.runner),
        "--so", str(options.module),
        "--ohlcv", str(feed), "--input-tf", "1", "--script-tf", "1",
    ]
    with tempfile.TemporaryDirectory(prefix="o1-contract-") as temporary:
        marker = Path(temporary) / "execution"
        environment = dict(os.environ, PINEFORGE_O1_EXECUTION_MARKER=str(marker))
        full = subprocess.run(command, capture_output=True, text=True, env=environment)
        require(full.returncode == 0, f"legacy control failed: {full.stdout}\n{full.stderr}")
        report = document(full.stdout)
        require(report["summary"]["total_trades"] == expected["trades"] - 1,
                "control must close the two reversed positions")
        require(len(report["trades"]) == expected["trades"], "control must return every trade row")
        require(len(report["equity_curve"]) == expected["equity_points"],
                "control must return eight equity points")
        require(report["summary"]["bars_processed"] == expected["script_bars"],
                "control must evaluate all script bars")
        visits = marker.read_text(encoding="utf-8").splitlines()
        require(visits == [row["timestamp"] for row in population],
                "control callback witness must consume the actual ordered population")
        marker.unlink()

        # expectation corrected: FULL ran and the other two were refused with
        # report_mode_unsupported and exit 1 -> all three are refused as an
        # unknown option with exit 2, because docs/pages/public-contract.md
        # lists --report-mode under "Options that 2.0.0 removed": "A batch
        # program refuses an option that it does not know before it reads an
        # input or loads the library, with exit status 2."
        refused = request["refused"]
        # The second pair of inputs cannot be opened. A mode refused after feed
        # access or library loading would produce a different typed failure.
        missing_feed = Path(temporary) / "missing.csv"
        missing_module = Path(temporary) / "missing.so"
        require(not missing_feed.exists() and not missing_module.exists(),
                "early-refusal controls must name missing inputs")
        for mode in request["modes"]:
            for inputs in ([], ["--so", str(missing_module), "--ohlcv", str(missing_feed)]):
                result = subprocess.run(command + inputs + ["--report-mode", mode],
                                        capture_output=True, text=True, env=environment)
                failure = document(result.stdout)
                require(result.returncode == refused["exit_status"]
                        and failure.get("code") == refused["code"]
                        and failure.get("args") == refused["args"],
                        f"--report-mode {mode} is not refused as an unknown option: {result.stdout}")
                require(f"{refused['diagnostic']} --report-mode {mode}" in failure.get("error", ""),
                        f"the refusal must name the option and {mode}: {result.stdout}")
                require(set(failure) == {"engine", "error", "code", "args"},
                        "a refused request must not masquerade as a full or empty report")
                require(not marker.exists(), f"a refused {mode} request executed callbacks")
    print("PASS O1 modes: the full report as before; --report-mode is refused before execution")


if __name__ == "__main__":
    if len(sys.argv) >= 3 and sys.argv[1] == "--run-json":
        runner = Path(sys.argv[2]).resolve()
        sys.argv = [str(runner), *sys.argv[3:]]
        sys.path.insert(0, str(runner.parent))
        # Preserve the complete JSON, including elapsed_seconds, when
        # comparing two executions of the real populated legacy provider.
        with mock.patch("time.time", return_value=10.0):
            runpy.run_path(str(runner), run_name="__main__")
    else:
        main()
