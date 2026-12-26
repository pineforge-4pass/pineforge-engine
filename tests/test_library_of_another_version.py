# SPDX-License-Identifier: Apache-2.0
"""A library that another version of PineForge built: each program refuses it with the same words for what to do.

  python3 tests/test_library_of_another_version.py MODULE PROGRAM

MODULE says 7 for its C interface, as the libraries of 1.16.0 do (docs/pages/abi-stability.md). PROGRAM is
pineforge-live, or pineforge-run, beside which docker/run_json.py is asked as well.
"""
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
WHAT_TO_DO = ("the strategy's library was built with another version of PineForge than this program. "
              "Compile the script again with this version")


def main():
    module, program = map(Path, sys.argv[1:])
    header = (ROOT / "include/pineforge/pineforge.h").read_text(encoding="utf-8")
    own, = re.findall(r"^#define PF_ABI_VERSION (\d+)\s*$", header, re.M)
    with tempfile.TemporaryDirectory(prefix="another-version-") as folder:
        bars, ledger = Path(folder) / "bars.csv", Path(folder) / "ledger.sqlite3"
        bars.write_text("timestamp,open,high,low,close,volume\n"
                        + "".join(f"{1704067200000 + i * 60000},9,9,9,9,1\n" for i in range(3)))

        def refused(*command):
            result = subprocess.run(list(map(str, command)), stdin=subprocess.DEVNULL, capture_output=True, text=True)
            assert result.returncode == 1, (command, result)
            return result

        if program.name == "pineforge-live":
            result = refused(program, "run", "--strategy", module, "--warmup", bars, "--feed", "-",
                             "--ledger", ledger, "--mode", "bars", "--symbol", "TEST:MADE", "--script-tf", "1")
            said = (f"pineforge-live: strategy ABI mismatch: module=7 runtime={own}: {WHAT_TO_DO} and give the run "
                    "a new --ledger")
            assert said in result.stderr.splitlines(), result.stderr
            assert result.stdout == "" and not ledger.exists(), result.stdout
            return
        for host in ([program], [sys.executable, "-B", ROOT / "docker" / "run_json.py"]):
            result = refused(*host, "--so", module, "--ohlcv", bars, "--input-tf", "1", "--script-tf", "1",
                             "--spill-dir", folder)
            record = json.loads(result.stdout)
            assert record == {
                "engine": "pineforge",
                "error": f"pineforge ABI mismatch: .so reports 7, harness expects {own}: {WHAT_TO_DO}",
                "code": "strategy_library_incompatible",
                "args": {"reason": "abi_mismatch", "abi": 7},
            }, (host, record)


if __name__ == "__main__":
    main()
    print("every program says what to do with a library of another version")
