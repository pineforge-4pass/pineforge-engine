"""Check the temporary directory owned by each configured CTest pytest row."""

import argparse
import json
from pathlib import Path
import subprocess
import sys


# These unittest drivers replay a registered pytest command with their own input.
REPLAY_DRIVERS = {"test_run_pytest_no_skips.py", "test_run_json_sink_fd_skip_accounting.py"}


def pytest_args(command):
    for index, word in enumerate(command):
        if command[index:index + 2] == ["-m", "pytest"]:
            return command[index + 2:]
        script = Path(word).name
        if script in {"pytest", "pytest.exe", "py.test", "py.test.exe"} or script in REPLAY_DRIVERS:
            return command[index + 1:]
        if script == "run_pytest_no_skips.py":
            tail = command[index + 1:]
            return tail[tail.index("--") + 1:] if "--" in tail else []
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--ctest", default="ctest")
    parser.add_argument("--config")
    args = parser.parse_args()
    build = args.build_dir.absolute()
    argv = [args.ctest, "--show-only=json-v1"]
    if args.config:
        argv += ["-C", args.config]
    try:
        result = subprocess.run(argv, cwd=build, capture_output=True, text=True, check=True)
        tests = json.loads(result.stdout)["tests"]
    except (OSError, subprocess.CalledProcessError, ValueError, TypeError, KeyError) as error:
        detail = getattr(error, "stderr", None) or str(error)
        print(f"NOT COMPARED: expected a CTest registry in {build}; got {detail}", file=sys.stderr)
        return 2
    if not isinstance(tests, list) or not tests:
        print(f"NOT COMPARED: expected a nonempty list of CTest rows; got {tests!r}",
              file=sys.stderr)
        return 2

    found = set()
    failed = False
    for test in tests:
        options = pytest_args(test.get("command", []))
        if options is None:
            continue
        name = test["name"]
        expected = build / "pytest-tmp" / name
        roots = [word.partition("=")[2] if "=" in word else next_word
                 for word, next_word in zip(options, options[1:] + [""])
                 if word == "--basetemp" or word.startswith("--basetemp=")]
        if roots != [str(expected)]:
            print(f"FAIL {name}: expected one unique --basetemp={expected}; got {roots!r}",
                  file=sys.stderr)
            failed = True
        if name in found:
            print(f"FAIL {name}: expected one registration with its own root; got a repeat",
                  file=sys.stderr)
            failed = True
        found.add(name)
    if "test_run_json_selected_window" not in found:
        print("NOT COMPARED: expected test_run_json_selected_window in the pytest registry; "
              f"got {sorted(found)!r}", file=sys.stderr)
        return 2
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
