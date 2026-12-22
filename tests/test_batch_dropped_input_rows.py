# SPDX-License-Identifier: Apache-2.0
"""The report counts the auxiliary rows that a selected window leaves out."""
import hashlib
import json
from pathlib import Path
import sys
import tempfile

from test_batch_aux_security import END, FEED, FRAME, HEADER, MINUTE, START, bar, invoke


def run(runner, module, work):
    chart, aux, inventory = work / "chart.csv", work / "aux.csv", work / "inventory.json"
    chart.write_text(HEADER + "".join(bar(START + i * 5 * MINUTE, 100 + i) for i in range(6)),
                     encoding="utf-8")
    inventory.write_text(json.dumps({
        "schema": "pineforge-request-feed-inventory/v1", "source_sha256": "0" * 64,
        "artifact_sha256": hashlib.sha256(module.read_bytes()).hexdigest(),
        "primary_chart_timeframe": "5", "entries": [],
    }), encoding="utf-8")
    command = [runner, "--so", module, "--ohlcv", chart, "--input-tf", "5", "--script-tf", "5",
               "--spill-dir", work, FEED, aux, FRAME, "1", "--report-policy", "selected-window/v1",
               "--request-feed-inventory", inventory, "--window-start-ms", str(START),
               "--fed-start-ms", str(START), "--window-end-ms", str(END), "--preroll-bars", "0"]
    # runner/README.md: a selected window keeps auxiliary rows strictly before its end.
    # 30 rows of one minute fill this one; every row after them starts at its end or later.
    for late, expected in ((0, {}), (3, {"dropped_input_rows": 3,
                                         "dropped_input_rows_reason": "after_window_end"})):
        aux.write_text(HEADER + "".join(bar(START + i * MINUTE, 7) for i in range(30 + late)),
                       encoding="utf-8")
        diagnostics = json.loads(invoke(command, 0))["diagnostics"]
        found = {key: value for key, value in diagnostics.items() if key.startswith("dropped")}
        assert found == expected, diagnostics


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(*map(Path, sys.argv[1:]), Path(directory))
