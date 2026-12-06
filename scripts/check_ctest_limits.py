#!/usr/bin/env python3
"""Fail unless a CTest entry has no time limit and at least the given COST."""
from __future__ import annotations

import argparse
import json
import subprocess
import sys


def number(value):
    try:
        return float(value)
    except (TypeError, ValueError):
        return None


def main(argv=None):
    parser = argparse.ArgumentParser()
    parser.add_argument("--ctest", required=True)
    parser.add_argument("--test-dir", required=True)
    parser.add_argument("--test", required=True)
    parser.add_argument("--min-cost", type=float, required=True)
    args = parser.parse_args(argv)

    result = subprocess.run(
        [args.ctest, "--show-only=json-v1", "--test-dir", args.test_dir],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    if result.returncode:
        print(result.stderr.strip() or "ctest failed", file=sys.stderr)
        return result.returncode
    try:
        entries = json.loads(result.stdout).get("tests", [])
    except (json.JSONDecodeError, AttributeError) as error:
        print(f"check_ctest_limits: invalid ctest JSON: {error}", file=sys.stderr)
        return 1

    found = [entry for entry in entries if entry.get("name") == args.test]
    if len(found) != 1:
        print(f"{args.test}: {len(found)} entries")
        return 1
    values = {item.get("name"): item.get("value")
              for item in found[0].get("properties", [])}
    timeout = values.get("TIMEOUT")
    cost = values.get("COST")
    print(f"{args.test}: TIMEOUT {timeout if 'TIMEOUT' in values else 'absent'}, COST {cost}")

    offenses = []
    # An absent TIMEOUT or an explicit 0 both mean no time limit.
    if "TIMEOUT" in values and number(timeout) != 0:
        offenses.append(f"{args.test}: has a time limit (TIMEOUT {timeout})")
    if number(cost) is None or number(cost) < args.min_cost:
        offenses.append(f"{args.test}: COST is {cost}, want at least {args.min_cost:g}")
    for line in offenses:
        print(line)
    return 1 if offenses else 0


if __name__ == "__main__":
    raise SystemExit(main())
