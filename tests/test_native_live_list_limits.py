# SPDX-License-Identifier: Apache-2.0
"""A live script's own lists end at its defaults, and each end is an option of the runner."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

runner, library = sys.argv[1:]


def main():
    with tempfile.TemporaryDirectory(prefix="pineforge-live-lists-") as directory:
        root = Path(directory)
        warmup = root / "warmup.csv"
        warmup.write_text("timestamp,open,high,low,close,volume\n0,100,101,99,100,5\n")
        # The strategy makes its list on the first of the two bars that are fed.
        feed = root / "feed.jsonl"
        feed.write_text("".join(json.dumps({"type": "bar", "bar": {
            "ts_open": index * 60000, "o": 100, "h": 101, "l": 99, "c": 100, "v": 5}}) + "\n"
            for index in (1, 2)))
        runs = 0

        def live(kind, size, *options):
            nonlocal runs
            runs += 1
            return subprocess.run(
                [runner, "run", "--strategy", library, "--warmup", str(warmup), "--feed", str(feed),
                 "--ledger", str(root / f"{runs}.sqlite"), "--mode", "bars", "--script-tf", "1",
                 "--symbol", "TEST:MOCK", *options],
                env=dict(os.environ, PINEFORGE_TEST_LIST=kind, PINEFORGE_TEST_LIST_SIZE=str(size)),
                capture_output=True, text=True)

        def stops(text, *arguments):
            result = live(*arguments)
            assert result.returncode == 1 and text in result.stderr, (arguments, result)

        def goes_on(*arguments):
            result = live(*arguments)
            assert result.returncode == 0, (arguments, result)
            assert json.loads(result.stdout)["inputs_committed"] == 2, (arguments, result)

        # A script's map ends at 50,000 pairs, as on TradingView, and 0 takes the end away.
        stops("A map cannot have more than 50000 key-value pairs. The current size is 50001.",
              "map_pairs", 50001)
        goes_on("map_pairs", 50001, "--limit-map-pairs", "0")
        # Each option reaches its own kind of list.
        for kind, option, text in (
                ("map_pairs", "--limit-map-pairs", "A map cannot have more than 3 key-value pairs."),
                ("matrix_elements", "--limit-matrix-elements", "Maximum size of the matrix is 3 elements."),
                ("array_elements", "--limit-array-elements", "Array is too large. Maximum size is 3.")):
            stops(text, kind, 4, option, "3")
            goes_on(kind, 3, option, "3")
            stops(option[2:] + " must not be negative", kind, 3, option, "-1")


if __name__ == "__main__":
    main()
