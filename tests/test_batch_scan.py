# SPDX-License-Identifier: Apache-2.0
"""The batch runner reads the file of a report sink whole, or names the line and the fault. It reads an object with
very many names as it reads a small one."""
import hashlib
import json
from pathlib import Path
import resource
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


def many_names(program, folder):
    """A symbol's record can name its trading days one by one, two numbers for each."""
    path = folder / "record.json"

    def limit():
        # In seconds of a processor. To look for each of 200,000 names among all others takes far longer.
        resource.setrlimit(resource.RLIMIT_CPU, (20, 20))

    def read(text):
        path.write_text(text)
        result = subprocess.run([program, path], capture_output=True, text=True, preexec_fn=limit)
        objects = [json.loads(one, object_pairs_hook=list) for one in result.stdout.splitlines()]
        return result.returncode, result.stderr, objects

    for count in 1, 63, 64, 65, 128, 129, 1000, 200_000:
        names = "{" + ",".join(f'"symbol_calendar_open:{day}":{day}' for day in range(count))
        code, error, objects = read(names + "}")
        assert (code, error) == (0, ""), (count, code, error)
        order = [(f"symbol_calendar_open:{day}", day) for day in range(count)]
        assert objects == [order, order], count
        for day in {0, count // 2, count - 1}:
            twice = names + f',"symbol_calendar_open:{day}":-1'
            code, error, objects = read(twice + ',"last":0}')
            # The later number counts, and it stands where the name came first. An index is refused right there.
            order = [(f"symbol_calendar_open:{i}", -1 if i == day else i) for i in range(count)] + [("last", 0)]
            assert (code, error) == (1, f"invalid JSON at byte {len(twice)}\n"), (count, day, code, error)
            assert objects == [order], (count, day)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        main(sys.argv[1], Path(directory))
        many_names(sys.argv[1], Path(directory))
