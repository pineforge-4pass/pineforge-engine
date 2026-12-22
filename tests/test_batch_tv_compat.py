# SPDX-License-Identifier: Apache-2.0
"""Both programs read PINEFORGE_TV_COMPAT alike: four exact words turn the limits on."""
import json
from pathlib import Path
import sys
import tempfile

from test_batch_aux_security import HEADER, MINUTE, START, bar
from test_batch_missing_options import RUN_JSON, refused


def run(runner, module, work):
    chart, index = work / "chart.csv", work / "index.json"
    chart.write_text(HEADER + "".join(bar(START + i * MINUTE, 100 + i) for i in range(6)),
                     encoding="utf-8")
    # The switch allows 256 symbols. An index of 257 is refused for their number when it is on,
    # and for the absent file of the first symbol when it is off.
    symbols = {f"S{i}": {} for i in range(257)}
    symbols["S0"]["feeds"] = {"1D": "absent.csv"}
    index.write_text(json.dumps({"symbols": symbols}), encoding="utf-8")
    options = ["--so", module, "--ohlcv", chart, "--symbol-feeds", index, "--spill-dir", work]
    # docker/README.md: the flag is set when the variable is `1`, `true`, `yes` or `on`.
    words = dict.fromkeys(("1", "true", "yes", "on"), "too_many_symbols")
    words.update(dict.fromkeys(("TRUE", "On", " 1"), "feed_unreadable"))
    for word, reason in words.items():
        for program in ([runner], [sys.executable, "-B", RUN_JSON]):
            record, _ = refused([*program, *options], 1, PINEFORGE_TV_COMPAT=word)
            assert record["code"] == "symbol_feeds_refused", (word, record)
            assert record["args"] == {"reason": reason}, (word, record)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(*map(Path, sys.argv[1:]), Path(directory))
