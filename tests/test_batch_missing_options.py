# SPDX-License-Identifier: Apache-2.0
"""A command line without the library or the chart bars leaves a failure record."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from test_batch_aux_security import HEADER, MINUTE, START, bar

RUN_JSON = Path(__file__).resolve().parents[1] / "docker" / "run_json.py"


def refused(command, expected, **switches):
    """The one record on stdout, and the whole of stderr."""
    env = {key: value for key, value in os.environ.items()
           if not key.startswith(("PINEFORGE_", "PF_"))}
    result = subprocess.run(command, capture_output=True, env={**env, **switches})
    if result.returncode != expected:
        raise AssertionError(f"NOT COMPARED: expected exit {expected}, got {result.returncode}: "
                             f"{command} {result.stdout!r} {result.stderr!r}")
    lines = result.stdout.splitlines()
    assert len(lines) == 1, f"expected one record on stdout: {command} {lines} {result.stderr!r}"
    return json.loads(lines[0]), result.stderr.decode()


def run(case, runner, module, work):
    chart, index = work / "chart.csv", work / "index.json"
    chart.write_text(HEADER + "".join(bar(START + i * MINUTE, 100 + i) for i in range(6)),
                     encoding="utf-8")
    index.write_text(json.dumps({"symbols": {}}), encoding="utf-8")
    spill = ["--spill-dir", work]
    # docker/README.md: `option` is the flag or `arguments`. Two missing flags have no one name.
    options, missing, option = {
        "library": (["--ohlcv", chart, *spill], "--so", "so"),
        "chart": (["--so", module, *spill], "--ohlcv", "ohlcv"),
        "index": (["--so", module, "--symbol-feeds", index, *spill], "--ohlcv", "ohlcv"),
        "both": ([], "--so", "arguments"),
    }[case]
    record, message = refused([runner, *options], 2)
    assert record == {"engine": "pineforge", "error": f"missing {missing}",
                      "code": "run_request_invalid", "args": {"option": option}}, record
    assert message == f"pineforge-run: unsupported mode: missing {missing}\n", message
    # run_json.py names the same option. It ends with 1 once it has read an index without a chart.
    script, _ = refused([sys.executable, "-B", RUN_JSON, *options], 1 if case == "index" else 2)
    assert (script["code"], script["args"]) == (record["code"], record["args"]), script


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(sys.argv[1], *map(Path, sys.argv[2:]), Path(directory))
