# SPDX-License-Identifier: Apache-2.0
"""The batch runner reads the file of a report sink whole, or names the line and the fault."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SCHEMA = "pf-report-sink"


def line(value):
    return json.dumps(value, separators=(",", ":")).encode() + b"\n"


HEADER = line({"schema": SCHEMA, "version": 1, "run_id": "", "records": [
    {"type": "E", "fields": ["time_ms", "equity"], "types": ["i64", "f64?"],
     "units": ["unix_ms", "account_ccy"]}]})
ROW = line(["E", 1704067200000, 10000.0])


def closing(count=1, digest=hashlib.sha256(HEADER + ROW).hexdigest()):
    return line({"trailer": SCHEMA, "version": 1, "counts": {"E": count}, "sha256": digest})


# What stands in the file, the line that is at fault, and the words for it.
DAMAGED = (
    (b"", 1, "empty file, missing header"),
    (HEADER + ROW, 3, "EOF before trailer"),
    (HEADER + ROW[:-1], 2, "missing LF"),
    (HEADER + b"\n" + ROW + closing(), 2, "blank line"),
    (HEADER + b"[" + b" " * (1 << 20) + b"]\n", 2, "line exceeds 1 MiB including LF"),
    (HEADER + ROW + closing() + b"\n", 3, "bytes or read error after trailer"),
    (HEADER + ROW + closing(digest="0" * 64), 3, "trailer or digest mismatch"),
    (HEADER + ROW + closing(count=2), 3, "sink record count mismatch"),
)


def main(program, folder):
    path = folder / "report.sink"

    def read(schema=SCHEMA):
        result = subprocess.run([program, schema, path], capture_output=True, text=True)
        return result.returncode, result.stdout + result.stderr

    assert read() == (1, "primary sink line 1 bytes=unknown: open failed\n"), read()
    path.write_bytes(HEADER + ROW + closing())
    assert read() == (0, ""), read()
    assert read("pf-report-replay") == (1, "report sink header mismatch\n"), read("pf-report-replay")
    for data, number, fault in DAMAGED:
        path.write_bytes(data)
        assert read() == (1, f"primary sink line {number} bytes={len(data)}: {fault}\n"), (fault, read())
    path.write_bytes(HEADER + line(["E", 1704067200000]) + closing())
    assert read() == (1, "sink row width mismatch\n"), read()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        main(sys.argv[1], Path(directory))
