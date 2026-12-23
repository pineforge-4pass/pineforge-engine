# SPDX-License-Identifier: Apache-2.0
"""Both programs refuse --tv-compat and PINEFORGE_TV_COMPAT and name the options in their place."""
from pathlib import Path
import sys
import tempfile

from test_batch_aux_security import HEADER, MINUTE, START, bar
from test_batch_missing_options import RUN_JSON, refused


def run(runner, module, work):
    chart = work / "chart.csv"
    chart.write_text(HEADER + "".join(bar(START + i * MINUTE, 100 + i) for i in range(6)),
                     encoding="utf-8")
    request = ["--ohlcv", chart, "--spill-dir", work]
    for program in ([runner], [sys.executable, "-B", RUN_JSON]):
        # docs/pages/public-contract.md, "Options that 2.0.0 removed": any value of the variable.
        for name, words, switches in (
                ("--tv-compat", ["--tv-compat"], {}),
                ("PINEFORGE_TV_COMPAT", [], {"PINEFORGE_TV_COMPAT": "true"}),
                ("PINEFORGE_TV_COMPAT", [], {"PINEFORGE_TV_COMPAT": "0"})):
            record, _ = refused([*program, "--so", module, *request, *words], 2, **switches)
            assert record == {
                "engine": "pineforge",
                "error": f"error: {name} is gone; give --max-symbol-feeds 256, --max-inventory-bytes "
                         "8388608 and --limit-ta-lookback 15000 in its place",
                "code": "run_request_invalid", "args": {"option": "arguments"}}, record
        # An empty variable counts as absent, so the missing library is what is refused here.
        record, _ = refused([*program, *request], 2, PINEFORGE_TV_COMPAT="")
        assert record["args"] == {"option": "so"}, record


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(*map(Path, sys.argv[1:]), Path(directory))
