#!/usr/bin/env bash
# PineForge container entrypoint.
#
# Accepts a PineScript v6 strategy (/in/strategy.pine) OR a pre-transpiled
# translation unit (/in/strategy.cpp). When a .pine is given, it is transpiled
# locally with the bundled pineforge-codegen (no hosted API, no API key, source
# never leaves the container). The TU is then compiled against the prebuilt
# libpineforge.a and run against the OHLCV at /in/ohlcv.csv; a JSON report is
# emitted on stdout. Build / compile / transpile logs go to stderr so stdout
# stays clean for piping into `jq` etc.
#
# Mount points:
#   /in/strategy.pine  user's PineScript v6 source   (preferred)
#   /in/strategy.cpp   pre-transpiled TU             (back-compat; used if no .pine)
#   /in/ohlcv.csv      required (unless transpile-only or memory plan): timestamp,open,high,low,close,volume, or TradingView's chart export (time); without volume, it is na
#   (provide exactly one of strategy.pine / strategy.cpp)
#
# Transpile-only mode:
#   PINEFORGE_TRANSPILE_ONLY=1   transpile /in/strategy.pine and write the C++
#                                to stdout, then exit (no compile, no backtest,
#                                no OHLCV needed).
#
# What the converter warns of in a script that it does convert goes to stderr with the transpile
# step, one line for each thing that can move a value or a trade or that the run lacks, and one
# for all that only draws. The report has all of it: diagnostics.converter_warnings.
#
# Optional env vars (parameter overrides — applied before backtest):
#   PINEFORGE_INPUTS     JSON object of input.*() name -> value
#                        e.g. '{"Fast Length": "8", "Slow Length": "21"}'
#   PINEFORGE_OVERRIDES  JSON object of strategy() header field -> value
#                        e.g. '{"default_qty_value": "5", "commission_value": "0.04"}'
#
# Optional compile guards (Linux; the feature is OFF when all three are unset):
#   PINEFORGE_COMPILE_WALL_MS       Absolute compiler/helper/binder lifetime in ms.
#   PINEFORGE_COMPILE_AS_BYTES      Inherited per-process RLIMIT_AS, soft=hard, in bytes.
#   PINEFORGE_COMPILE_DIAGNOSTIC_MAX_BYTES
#                                  Combined compiler/binder stdout+stderr byte cap.
# Once opted in, an unset dimension and an explicit zero are unlimited. Set
# values are unsigned decimal integers in 0..9007199254740990. Positive values
# are exact; an AS cap above the inherited hard limit is refused. Empty, signed,
# whitespace, nondecimal and out-of-range values are usage errors
# (run_request_invalid, exit 4), before compiler launch.
# Deadline: run_deadline_exceeded{stage:compile}; diagnostic overflow:
# diagnostic_budget_exceeded{cap_bytes,used_bytes,requested_bytes:1}; exit 4.
# Stops kill/reap compiler descendants, including adopted orphans, with at most
# 1000 ms cleanup grace. Capture reads at most cap+1 and forwards at most cap,
# as raw bytes on stderr. The fixed shell progress/failure messages are separate.
# These are cooperative engine guards, not a host isolation or memory quota.
# AS failures alone retain ordinary compile exit 3, without inferred cause.
# No positive compile guard: the original g++/binder path, arguments and
# environment is used after any supplied zero-only settings are validated.
# Details: docker/README.md, "Opt-in compile guards".
#
# Optional env vars (runtime args — applied to run_backtest_full):
#   PINEFORGE_INPUT_TF           Chart bar timeframe ('1','5','15','60','D',...).
#                                Empty / unset = auto-detect from bar timestamps.
#   PINEFORGE_SCRIPT_TF          Strategy timeframe; empty = same as input_tf.
#                                Must be coarser than or equal to input_tf.
#   PINEFORGE_BAR_MAGNIFIER      'true' / 'false'; empty / unset = as the script declares.
#   PINEFORGE_MAGNIFIER_SAMPLES  Sub-bar sample count when magnifier=true (>=2, default 4).
#   PINEFORGE_MAGNIFIER_DIST     Sample distribution: uniform / cosine / triangle /
#                                endpoints (default) / front_loaded / back_loaded.
#   PINEFORGE_RUN_ID             Sink header id: raw --run-id, even empty; unset keeps default "".
# Optional env var (instrument metadata):
#   PINEFORGE_SYMINFO    Path to a syminfo JSON file, a flat object or {"syminfo": {...}}.
#                        Keys applied: mincontract (the lot size: order quantities are
#                        floored to it), mintick, variable_tick_size (the price steps of a
#                        market whose step grows with the price), pointvalue, timezone,
#                        session, session_holidays (days off) and session_corrections (days
#                        with other hours; give both lists or neither), and those that
#                        docker/README.md adds under "Instrument metadata"; other keys are
#                        ignored. mincontract absent or null: no lot grid. Any other
#                        mincontract that is not a positive finite number fails the run
#                        (exit 4, one {"engine":"pineforge","error":...} line on stdout).
#   PINEFORGE_MARKET_PROFILE  Name of a market profile of this image. It has the facts of a
#                        market that the file above leaves open.
#   PINEFORGE_AUX_SECURITY_FEED      Auxiliary OHLCV CSV for request.security on the
#                                    chart symbol (/in/aux_security.csv).
#   PINEFORGE_AUX_SECURITY_INPUT_TF  Timeframe of that CSV. Supply both or neither.
#   PINEFORGE_SYMBOL_FEEDS  Path to a JSON index of other symbols' bars for
#                        request.security on another symbol: {"symbols": {"<symbol string>":
#                        {"syminfo": {...}, "feeds": {"<timeframe>": "<csv path>"}}}}, the
#                        symbol string exactly as the script passes it, one CSV per
#                        timeframe the script requests (paths relative to the index). Unset:
#                        nothing is installed and such a request stops the run where its
#                        value is read. An index or feed the harness cannot install fails
#                        the run (exit 4, one {"engine":"pineforge","error":...} line).
#   PINEFORGE_MAX_SYMBOL_FEEDS  Maximum symbols and total feeds (--max-symbol-feeds).
#   PINEFORGE_MAX_INVENTORY_BYTES  Maximum inventory bytes (--max-inventory-bytes), forwarded to both the binder and runner.
#   PINEFORGE_LIMIT_TA_LOOKBACK  Maximum bars back of a TA length that the script computes (--limit-ta-lookback); the runner
#                        reads it from the environment.
#                        For these three limits: unset or 0 = unlimited; positive integer = limit; other text = usage error in the tool.
#   PINEFORGE_LIMIT_ARRAY_ELEMENTS / PINEFORGE_LIMIT_MATRIX_ELEMENTS / PINEFORGE_LIMIT_MAP_PAIRS
#                        Where the script's own lists end. The runner reads them from the environment. Unset: 100000 / 100000 /
#                        50000, as on TradingView; 0 = no end; positive integer = that number; other text = usage error.
#
# Optional env vars (selected-window mode; unset PINEFORGE_REPORT_POLICY = the
# unchanged path above, which reads no inventory):
#   PINEFORGE_REPORT_POLICY   'selected-window/v1' turns the selected path on. A .pine is
#                        transpiled with transpile_with_request_inventory, with no chart
#                        timeframe binding; the generated C++ (exact UTF-8 bytes) and its
#                        source-bound request-feed inventory are kept in the per-run work dir.
#                        After g++ links the library, bind_compiled_inventory.py binds that
#                        inventory to the C++ and library bytes (pinned codegen binder) and the
#                        bound file goes to pineforge-run as --request-feed-inventory. Any other
#                        non-empty value is forwarded to the runner as --report-policy to be
#                        refused there; no inventory is read or bound for it.
#   PINEFORGE_WINDOW_START_MS / PINEFORGE_WINDOW_END_MS / PINEFORGE_PREROLL_BARS /
#   PINEFORGE_FED_START_MS    forwarded, with the policy set and only when non-empty, as
#                        --window-start-ms / --window-end-ms / --preroll-bars / --fed-start-ms,
#                        raw. Nothing is defaulted or checked here: the runner validates them.
#   PINEFORGE_REQUEST_FEED_INVENTORY   Path to the source-bound inventory of a pre-transpiled
#                        /in/strategy.cpp, from the trusted caller; read only on the selected
#                        path, and not used with a .pine (that run makes its own). Unset: no
#                        inventory is passed to the runner, never an empty one, and the run
#                        needs none. A supplied file that is unreadable, not strict JSON or
#                        not that of the C++ bytes compiled ends the run (exit 3).
#                        A mounted /in/strategy.cpp is copied once into the per-run
#                        work dir, and that private copy is what g++ compiles, the binder reads
#                        and pineforge-run gets as --generated-cpp (--transpiled stays false), so a
#                        change the caller makes to its file afterwards cannot change what was
#                        bound. A copy that fails ends the run (exit 3). The digest the binder
#                        checks is the inventory's own, never one read from the strategy code.
#
# Exit codes:
#   0  success (JSON report, C++ in transpile-only mode, or empty build-only stdout)
#   2  missing input mount, mounted C++ attestation/allowlist refusal, or a setting refused at the start
#   3  compile failure (g++, copying a mounted strategy.cpp, or binding the request-feed inventory)
#   4  backtest, compile-guard or build-only request/manifest failure
#   5  transpile failure (unsupported Pine construct or syntax error)
#
# Memory and scratch controls (environment): PINEFORGE_MEMORY_PLAN=1 prints what the run and its container can need and runs nothing (a
# chart is optional). PINEFORGE_CONTAINER_MEMORY_LIMIT_BYTES (the container with its files) or PINEFORGE_PROCESS_MEMORY_LIMIT_BYTES (memory)
# and PINEFORGE_WORK_FILE_LIMIT_BYTES (its work files), each auto or a number, are for the run, not for the compiler; PINEFORGE_CLOSED_TRADES
# is the number of closed trades that have room there; PINEFORGE_MEMORY_RECORD names a file for one line about the run.
# PINEFORGE_WORK_FILES=memory keeps in memory what the run writes for itself, and in /dev/shm what this script and the compiler write
# (docker run --shm-size=256m), so nothing goes to a disk.
# PINEFORGE_COMMAND_SCRATCH_MAX_BYTES caps the bytes the command-store scratch may extend (one thread, in total); TMPDIR picks the disk-backed
# scratch directory (PINEFORGE_COMMAND_SCRATCH_DIR: command stores only); PF_SCRATCH_ARENA_FD=5 with PF_SCRATCH_ARENA_BYTES supplies an inherited
# arena, PF_SCRATCH_ARENA_JAILED=1 requires a sealed memfd, and PF_SCRATCH_WINDOW_BYTES (default 32 MiB) caps what is mapped at once;
# PINEFORGE_RUN_JSON_PROFILE=jailed selects the bounded-memory profile. Defaults, units and limits: docs/pages/memory-management.md in the engine repository.
set -euo pipefail

PREFIX="${PINEFORGE_PREFIX:-/opt/pineforge}"
IN_DIR="${PINEFORGE_IN_DIR:-/in}"
PINE="${IN_DIR}/strategy.pine"
SRC_CPP="${IN_DIR}/strategy.cpp"
OHLCV="${IN_DIR}/ohlcv.csv"
if [[ -n "${PINEFORGE_AUX_SECURITY_FEED:-}" && -z "${PINEFORGE_AUX_SECURITY_INPUT_TF:-}" ]] ||
   [[ -n "${PINEFORGE_AUX_SECURITY_INPUT_TF:-}" && -z "${PINEFORGE_AUX_SECURITY_FEED:-}" ]]; then
    echo "[pineforge] error: PINEFORGE_AUX_SECURITY_FEED and PINEFORGE_AUX_SECURITY_INPUT_TF must be set together" >&2
    exit 2
fi
if [[ -n "${PINEFORGE_TV_COMPAT:-}" ]]; then
    echo "[pineforge] error: PINEFORGE_TV_COMPAT is gone; set PINEFORGE_MAX_SYMBOL_FEEDS=256, PINEFORGE_MAX_INVENTORY_BYTES=8388608 and PINEFORGE_LIMIT_TA_LOOKBACK=15000 in its place" >&2
    exit 2
fi
# With the run's files in memory every step below keeps its own there too.
if [[ "${PINEFORGE_WORK_FILES:-}" == "memory" ]]; then
    export TMPDIR=/dev/shm PYTHONDONTWRITEBYTECODE=1
fi
BUILD_ONLY=false
if [[ "${PINEFORGE_BUILD_ONLY:-}" == "1" || "${PINEFORGE_BUILD_ONLY:-}" == "true" ]]; then
    BUILD_ONLY=true
fi
if [[ "${BUILD_ONLY}" == "true" || -n "${PINEFORGE_WORK_DIR+x}" ]]; then
    run_engine_step() {
        python3 - "$@" <<'PY'
"""Validate a persistent build request and publish its engine-step manifest."""

import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile


FORBIDDEN_ENVIRONMENT_SPAWNING = (
    "PINEFORGE_REPORT_CHANNEL",
    "PINEFORGE_TERMINAL_STATUS_FD",
    "PINEFORGE_REPORT_MAX_BYTES",
    "PINEFORGE_DIAGNOSTIC_MAX_BYTES",
    "PINEFORGE_CHANNEL_WALL_MS",
    "PINEFORGE_CHANNEL_STALL_MS",
    "PINEFORGE_CHANNEL_POST_EXIT_DRAIN_MS",
    "PINEFORGE_CHANNEL_STOP_GRACE_MS",
    "PINEFORGE_REPORT_PLANNED_SINK_BYTES",
    "PINEFORGE_REPORT_ATTEMPT_ID",
    "PINEFORGE_REPORT_HOST_ATTESTATION_FD",
)
FORBIDDEN_ENVIRONMENT_PRODUCER = (
    "PINEFORGE_REPORT_PRODUCER",
    "PINEFORGE_REPORT_CANDIDATE_FD",
    "PINEFORGE_REPORT_NATIVE_SINK_FD",
)
FORBIDDEN_FLAGS = (
    "--report-channel", "--terminal-status-fd", "--report-max-bytes",
    "--diagnostic-max-bytes", "--channel-wall-ms", "--channel-stall-ms",
    "--post-exit-drain-ms", "--stop-grace-ms", "--planned-sink-bytes",
    "--attempt-id", "--host-attestation-fd",
)


def failure(message, code="run_request_invalid", option="arguments"):
    text = "entrypoint.sh: error: " + message
    sys.stderr.write(text + "\n")
    print(json.dumps({
        "engine": "pineforge", "error": text, "code": code,
        "args": {} if code == "harness_internal_error" else {"option": option},
    }, ensure_ascii=True, allow_nan=False, separators=(",", ":")))
    return 4


def validate():
    enabled = os.environ.get("PINEFORGE_BUILD_ONLY") in ("1", "true")
    if not enabled:
        return failure("PINEFORGE_WORK_DIR requires PINEFORGE_BUILD_ONLY=1 or true",
                       option="work_dir")
    if os.environ.get("PINEFORGE_TRANSPILE_ONLY") in ("1", "true"):
        return failure("PINEFORGE_BUILD_ONLY and PINEFORGE_TRANSPILE_ONLY cannot be combined")
    for name in (*FORBIDDEN_ENVIRONMENT_SPAWNING, *FORBIDDEN_ENVIRONMENT_PRODUCER):
        if name in os.environ:
            return failure("PINEFORGE_BUILD_ONLY cannot be combined with " + name)
    work = os.environ.get("PINEFORGE_WORK_DIR", "")
    if (not os.path.isabs(work) or not os.path.isdir(work) or os.path.islink(work)
            or not os.access(work, os.W_OK | os.X_OK)):
        return failure("PINEFORGE_WORK_DIR must name an absolute existing empty directory "
                       "that is writable, searchable and not a symlink",
                       option="work_dir")
    try:
        with os.scandir(work) as entries:
            empty = next(entries, None) is None
    except OSError:
        empty = False
    if not empty:
        return failure("PINEFORGE_WORK_DIR must be empty and readable", option="work_dir")
    return 0


def artifact(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(block)
    return {"path": path, "sha256": digest.hexdigest()}


def manifest(arguments):
    work, cpp, so, ohlcv, inventory, status, *argv = arguments
    if not argv or not os.path.isabs(argv[0]):
        return failure("the pineforge-run path must be absolute",
                       code="harness_internal_error")
    temporary = None
    try:
        for token in argv:
            if token.partition("=")[0] in FORBIDDEN_FLAGS:
                Path(so).unlink(missing_ok=True)
                return failure("PINEFORGE_BUILD_ONLY cannot use channel argument " + repr(token))
        document = {
            "schema": "pineforge-engine-step/v1",
            "argv": argv,
            "cwd": os.getcwd(),
            "work_dir": work,
            "artifacts": {
                "so": artifact(so),
                "cpp": artifact(cpp),
                "ohlcv": {"path": ohlcv, "sha256": None},
                "request_feed_inventory": artifact(inventory) if inventory else None,
            },
            "inherits": {
                "environment": "unchanged",
                "descriptors": ([os.environ["PINEFORGE_REPORT_SINK_FD"]]
                                if "PINEFORGE_REPORT_SINK_FD" in os.environ else []),
            },
            "forbidden_environment_spawning": FORBIDDEN_ENVIRONMENT_SPAWNING,
            "forbidden_environment_producer": FORBIDDEN_ENVIRONMENT_PRODUCER,
            "forbidden_flags": FORBIDDEN_FLAGS,
            "status_mapping": {
                "engine_step_statuses": [0, 1, 2],
                "engine_step_meaning": {
                    "0": "report written, run complete",
                    "1": "failed run, harness fault or a report that could not be written whole",
                    "2": "a command line the runner refuses or an explicit request validation failure",
                },
                "build_phase_only": [3, 5],
                "entrypoint_only_codes": {
                    "2": "missing input or C++ attestation/allowlist refusal "
                         "(a different meaning from the engine step's 2)",
                    "3": "compile/bind",
                    status: "full-run mapping of ANY non-zero engine status, or a usage/limit "
                            "failure of an opt-in compile guard or of build-only",
                    "5": "transpile",
                },
                "full_run_mapping": (
                    "the entrypoint reports any non-zero engine-step status as " + status
                ),
                "signals": "a process killed by a signal has no status of its own; "
                           "the caller reports it (conventionally 128+N)",
            },
        }
        # The temporary file is private from creation; replacement publishes one complete object.
        fd, temporary = tempfile.mkstemp(prefix="engine-step.", suffix=".json.tmp", dir=work)
        with os.fdopen(fd, "w", encoding="ascii") as handle:
            os.fchmod(handle.fileno(), 0o600)
            json.dump(document, handle, ensure_ascii=True, allow_nan=False, separators=(",", ":"))
            handle.write("\n")
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(temporary, Path(work) / "engine-step.json")
    except Exception:
        if temporary is not None:
            try:
                os.unlink(temporary)
            except OSError:
                pass
        return failure("the engine-step manifest could not be written",
                       code="harness_internal_error")
    return 0


if __name__ == "__main__":
    if sys.argv[1] == "validate":
        raise SystemExit(validate())
    raise SystemExit(manifest(sys.argv[2:]))
PY
    }
    run_engine_step validate || exit "$?"
fi
if [[ "${BUILD_ONLY}" == "true" ]]; then
    WORK="${PINEFORGE_WORK_DIR}"
else
# Per-run work dir so parallel in-process invocations never collide on the
# generated TU / shared object. Cleaned up on exit. (Was fixed /tmp/strategy.*)
WORK="$(mktemp -d "${TMPDIR:-/tmp}/pf-work.XXXXXXXXXX")" || {
    echo "[pineforge] the image can't write in ${TMPDIR:-/tmp}: start the container with --mount type=volume,dst=${TMPDIR:-/tmp}" >&2
    exit 1
}
trap 'rm -rf "$WORK"' EXIT
fi
GEN="${WORK}/strategy.cpp"
SO="${WORK}/strategy.so"

# The Python that both transpile steps start with. advise(error) writes, under the error line,
# the code, the advice and the explanation that the converter has for its first three findings.
# tell(findings, report) says what it warns of in a script that it did convert.
advice_py() {
    cat <<'PY'
import json
import os
import sys

SCRIPT = "strategy.pine"  # the converter gets the script under this name


def codes():
    # What the converter has on each code; nothing, if it is one without a catalog.
    try:
        from pineforge_codegen import diagnostics_catalog
        return diagnostics_catalog()["codes"]
    except Exception:
        return {}


def advise(error):
    # What a converter does not have is left out. Nothing here may turn a refused script
    # into another failure.
    try:
        findings = list(getattr(error, "diagnostics", None) or ())
        catalog = codes()
        for finding in findings[:3]:
            code = getattr(finding, "code", None)
            if code:
                sys.stderr.write(f"  {code}\n")
            hint = getattr(finding, "hint", None)
            if hint:
                sys.stderr.write(f"    advice: {hint}\n")
            explanation = (catalog.get(code) or {}).get("explanation")
            if explanation:
                sys.stderr.write(f"    explanation: {explanation}\n")
        left = len(findings) - 3
        if left > 0:
            sys.stderr.write(f"  {left} more finding{'s' if left > 1 else ''} not shown\n")
    except Exception:
        pass


def listed(findings):
    # All of them for the run's report, in the order of the script. A place in a library that the
    # script imports names the library.
    rows = []
    for finding in findings:
        at = finding.location
        rows.append({"code": finding.code, "line": at.line, "column": at.col,
                     "message": finding.message, "hint": finding.hint})
        if at.file != SCRIPT:
            rows[-1]["library"] = at.file
    return sorted(rows, key=lambda row: (row.get("library", ""), row["line"], row["column"]))


def screen_lines(rows):
    # The lines for the screen, each with the number of rows that it stands for. Rows with the same
    # words share a line, which names their places. What only draws comes with nearly every script,
    # so all of it shares one line. The converter's catalog knows which rows these are.
    catalog, drawn, places = codes(), [], {}
    for row in rows:
        if (catalog.get(row["code"]) or {}).get("visual_only"):
            drawn.append(row["message"].partition("(")[0])  # it begins with the call: plot(...)
            continue
        words = " ".join(f"{row['message']} {row['hint'] or ''}".split())
        places.setdefault((row["code"], row.get("library", SCRIPT), words), []).append(
            f"{row['line']}:{row['column']}")
    if drawn:
        calls = ("calls that only draw or alert have" if len(drawn) > 1
                 else "call that only draws or alerts has")
        yield len(drawn), (f"{len(drawn)} {calls} no effect in a backtest: "
                           + ", ".join(dict.fromkeys(drawn)))
    for (code, file, words), at in places.items():
        more = f" and {len(at) - 3} more" if len(at) > 3 else ""
        yield len(at), f"warning {code} at {file}:{', '.join(at[:3])}{more}: {words}"


def tell(findings, report):
    # `findings` can be the error that kept the converter from listing them. `report` is the file
    # from which the run's report takes the whole list, empty if no report follows. The screen gets
    # 20 lines at most, and no more than a quarter of what a host allows the run to say in all.
    # Nothing here may change how the step ends.
    said, left = [], 0
    try:
        if isinstance(findings, Exception):
            raise findings
        rows = listed(findings)
        most = os.environ.get("PINEFORGE_DIAGNOSTIC_MAX_BYTES", "")
        room = min(16384, int(most) // 4) if most.isdecimal() and int(most) else 16384
        for count, line in screen_lines(rows):
            room -= len(f"[pineforge] {line}\n".encode("utf-8", "replace"))
            if room < 0 or len(said) == 20:
                left += count
            else:
                said.append(line)
        if left:
            said.append(f"{left} more warning{'s' if left > 1 else ''} not shown"
                        + ("; the report has them all, in diagnostics.converter_warnings" if report else ""))
        if rows and report:
            with open(report, "w", encoding="ascii") as file:
                json.dump(rows, file, separators=(",", ":"))
    except Exception as error:
        said.append(f"not all that the converter warns of could be listed: {error}")
    try:
        sys.stderr.write("".join(f"[pineforge] {line}\n" for line in said))
        sys.stderr.flush()
    except Exception:
        sys.stderr = None  # a closed screen; what still waits in it would give another exit code
PY
}

# Transpile Pine -> C++. $1 = pine path, $2 = output path ('-' for stdout), $3 = the file for what
# the converter warns of, empty if no report follows. Maps any transpile/parse error to exit 5 with
# a clean message on stderr. The C++ is that of the converter's transpile, byte for byte.
run_transpile() {
    { advice_py; cat <<'PY'; } | python3 - "$1" "$2" "$3"
import sys
from pineforge_codegen import transpile
from pineforge_codegen.errors import CompileError

pine, out, report = sys.argv[1], sys.argv[2], sys.argv[3]


def convert(source):
    # transpile_full gives the C++ of transpile and the warnings beside it, and lists the inputs and
    # the requests, too. A script that fails at such a list alone is converted all the same.
    try:
        from pineforge_codegen import transpile_full
    except ImportError:  # an older converter
        return transpile(source, filename=SCRIPT), []
    try:
        result = transpile_full(source, filename=SCRIPT)
        return result["cpp"], result["diagnostics"]
    except CompileError:
        raise
    except Exception as e:
        return transpile(source, filename=SCRIPT), e


try:
    cpp, findings = convert(open(pine).read())
except CompileError as e:
    sys.stderr.write(f"[pineforge] transpile error: {e}\n"); advise(e); sys.exit(5)
except Exception as e:  # syntax / unexpected — still a transpile failure
    sys.stderr.write(f"[pineforge] transpile error: {e}\n"); sys.exit(5)
if out == "-":
    sys.stdout.write(cpp)
else:
    open(out, "w").write(cpp)
tell(findings, report)
PY
}

# Selected path: transpile $1 once with transpile_with_request_inventory, passing no
# primary_chart_timeframe (the inventory stays chart-unbound). Writes the generated C++ to
# $2 as exact UTF-8 bytes (the inventory's source_sha256 is over those bytes) and the
# source-bound inventory (artifact_sha256 null) to $3. The C++ is the one run_transpile
# writes, and $4 is its $3. Any failure, an installed codegen without the inventory API
# included, is exit 5 with a message on stderr: there is no fallback to run_transpile.
run_transpile_with_inventory() {
    { advice_py; cat <<'PY'; } | python3 - "$1" "$2" "$3" "$4"
import json
import sys

pine, out, inventory_out, report = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4]
try:
    from pineforge_codegen import transpile_with_request_inventory
    from pineforge_codegen.errors import CompileError
except Exception as e:  # a codegen without the inventory API
    sys.stderr.write(f"[pineforge] transpile error: no request-feed inventory API: {e}\n"); sys.exit(5)
try:
    result = transpile_with_request_inventory(open(pine).read(), filename=SCRIPT)
    cpp = result["cpp"]
    inventory = result["request_feed_inventory"]
    with open(out, "wb") as handle:
        handle.write(cpp.encode("utf-8"))
    with open(inventory_out, "w", encoding="utf-8") as handle:
        json.dump(inventory, handle, ensure_ascii=True, allow_nan=False, separators=(",", ":"))
except CompileError as e:
    sys.stderr.write(f"[pineforge] transpile error: {e}\n"); advise(e); sys.exit(5)
except Exception as e:  # syntax / unexpected — still a transpile failure
    sys.stderr.write(f"[pineforge] transpile error: {e}\n"); sys.exit(5)
tell(result.get("diagnostics", ()), report)
PY
}

# --- Transpile-only mode: emit C++ on stdout and exit. ---------------------
if [[ "${PINEFORGE_TRANSPILE_ONLY:-}" == "1" || "${PINEFORGE_TRANSPILE_ONLY:-}" == "true" ]]; then
    if [[ ! -f "${PINE}" ]]; then
        echo "error: transpile-only mode needs /in/strategy.pine (mount with -v path/to/strategy.pine:/in/strategy.pine:ro)" >&2
        exit 2
    fi
    run_transpile "${PINE}" "-" ""
    exit 0
fi

# --- Selected-window path on? Only this exact policy value (see the header). -
SELECTED=false
if [[ "${PINEFORGE_REPORT_POLICY:-}" == "selected-window/v1" ]]; then
    SELECTED=true
fi
# The source-bound inventory the bind step will read; empty = none to bind.
INVENTORY_IN=""
# What the converter warns of, on its way into the run's report. A build that stays for a later run
# (PINEFORGE_BUILD_ONLY) has it on the screen alone.
CONVERTER_WARNINGS=""
if [[ "${BUILD_ONLY}" != "true" ]]; then
    CONVERTER_WARNINGS="${WORK}/converter_warnings.json"
fi

# --- Resolve the translation unit: prefer .pine, fall back to .cpp. --------
if [[ -f "${PINE}" ]]; then
    echo "[pineforge] transpiling strategy.pine ..." >&2
    if [[ "${SELECTED}" == "true" ]]; then
        INVENTORY_IN="${WORK}/request_feed_inventory.source.json"
        run_transpile_with_inventory "${PINE}" "${GEN}" "${INVENTORY_IN}" "${CONVERTER_WARNINGS}" >&2   # set -e aborts (exit 5)
    else
        run_transpile "${PINE}" "${GEN}" "${CONVERTER_WARNINGS}" >&2   # set -e aborts (exit 5) on failure
    fi
    SRC="${GEN}"
    TRANSPILED=true
elif [[ -f "${SRC_CPP}" ]]; then
    TRANSPILED=false
    if [[ "${SELECTED}" == "true" ]]; then
        INVENTORY_IN="${PINEFORGE_REQUEST_FEED_INVENTORY:-}"
    fi
    # Attest, check and compile the same private snapshot in both trust modes.
    cp -- "${SRC_CPP}" "${GEN}" >&2 \
        || { echo "[pineforge] cannot snapshot strategy.cpp into the work dir" >&2; exit 3; }
    SRC="${GEN}"
    # A mounted strategy.cpp is native code run in this process. Compile it only when the
    # host vouches for these exact bytes (PINEFORGE_STRATEGY_CPP_SHA256, set in the container's
    # environment, which the mount's author does not control), or on the explicit local opt-out.
    # The digest is taken over the frozen copy that g++ then reads, so there is no gap between
    # the check and the use.
    if [[ "${PINEFORGE_ALLOW_UNATTESTED_CPP:-}" != "1" ]]; then
        want="${PINEFORGE_STRATEGY_CPP_SHA256:-}"
        if command -v sha256sum >/dev/null 2>&1; then
            have="$(sha256sum < "${GEN}")"
        else
            have="$(shasum -a 256 < "${GEN}")"
        fi
        have="${have%% *}"
        if [[ ! "${want}" =~ ^[0-9a-f]{64}$ || "${have}" != "${want}" ]]; then
            echo "[pineforge] refused: mounted strategy.cpp is not vouched for by PINEFORGE_STRATEGY_CPP_SHA256" >&2
            # Same shape as the catalog's "{prog}: error: {argparse message}" text for run_request_invalid.
            printf '%s\n' '{"engine":"pineforge","error":"entrypoint.sh: error: mounted strategy.cpp is not vouched for by a matching PINEFORGE_STRATEGY_CPP_SHA256","code":"run_request_invalid","args":{"option":"generated_cpp"}}'
            exit 2
        fi
    fi
    # Local opt-out skips only the digest. Use the same policy as Pine translation.
    if ! python3 - "${SRC}" >&2 <<'PY'
import sys

# Drop the implicit current-directory import path.
if sys.path and sys.path[0] == "":
    del sys.path[0]

from pathlib import Path

try:
    from pineforge_codegen.cpp_allowlist import check_generated_cpp

    cpp = Path(sys.argv[1]).read_bytes().decode("utf-8")
    findings = check_generated_cpp(cpp) if cpp.strip() else None
except Exception:
    sys.exit(1)

sys.exit(0 if isinstance(findings, list) and not findings else 1)
PY
    then
        echo "[pineforge] refused: mounted strategy.cpp did not pass the generated-C++ allowlist" >&2
        printf '%s\n' '{"engine":"pineforge","error":"entrypoint.sh: error: mounted strategy.cpp did not pass the generated-C++ allowlist","code":"run_request_invalid","args":{"option":"generated_cpp"}}'
        exit 2
    fi
else
    echo "error: missing input — mount /in/strategy.pine (preferred) or /in/strategy.cpp" >&2
    exit 2
fi

if [[ ! -f "${OHLCV}" && ! "${PINEFORGE_MEMORY_PLAN:-}" =~ ^(1|true|yes|on)$ ]]; then
    echo "error: missing /in/ohlcv.csv (mount with -v path/to/ohlcv.csv:/in/ohlcv.csv:ro)" >&2
    exit 2
fi

group_limit="$(cat /sys/fs/cgroup/memory.max 2>/dev/null || cat /sys/fs/cgroup/memory/memory.limit_in_bytes 2>/dev/null || true)"
# Estimate the peak before disk spill, from the very copy g++ will read. The
# image measurements in memory-management.md fit a fixed header cost plus
# roughly one MiB per 780 square KiB of generated code. Beyond 2 MiB continue
# at the last slope, rather than squaring arbitrarily large files.
compile_estimate="" compile_takes=""  # the second is said if the system ends the compiler
if cpp_bytes=$(wc -c < "${SRC}") && [[ ${cpp_bytes} =~ ^[[:space:]]*[0-9]+$ ]]; then
    cpp_kib=$((cpp_bytes / 1024))
    if (( cpp_kib <= 2048 )); then
        compile_estimate=$((552 + (cpp_kib * cpp_kib + 390) / 780))
    else
        compile_estimate=$((552 + (4096 * (cpp_kib - 1024) + 390) / 780))
    fi
    compile_takes=" Compiling this strategy takes about ${compile_estimate} MiB."
fi
compiler_memory=()
compiler_disk=""
if [[ "${group_limit}" =~ ^[0-9]{1,18}$ ]]; then  # a container without a limit says "max", or a longer number
    # The compiler knows the memory of the machine, not of the container. If files lie on a disk here with
    # 1 GiB of room, each of its programs holds itself to a part of the container, and the rest goes into
    # files (docker/compile_heap.cpp): to an eighth below 1 GiB, and to a quarter from there on. Then an
    # ordinary strategy takes about a second longer between 1 and 2 GiB and no longer above, and one of
    # thousands of lines is not ended in any of them. The compiler never clears up with files, for that would
    # bring all of it back. Without such a disk it clears up below 1 GiB when its heap has grown by 5 per cent,
    # not when it has doubled, and takes about twice as long. The library is the same byte for byte each way.
    compile_heap="${PREFIX}/lib/libpineforge_compile_heap.so"
    compile_part=4
    if [[ "${group_limit}" -lt 1073741824 ]]; then compile_part=8; fi
    if [[ ! "${PINEFORGE_COMPILE_AS_BYTES:-}" =~ [1-9] &&
          "$(LD_PRELOAD="${compile_heap}" PINEFORGE_COMPILE_HEAP_ASK=1073741824 env true 2>/dev/null)" == "files" ]]; then
        compiler_memory=(--param ggc-min-expand=100 --param ggc-min-heapsize=16777216
            -wrapper "env,LD_PRELOAD=${compile_heap},PINEFORGE_COMPILE_HEAP_BYTES=$((group_limit / compile_part))")
    else
        if [[ "${compile_part}" -eq 8 ]]; then
            compiler_memory=(--param ggc-min-expand=5 --param ggc-min-heapsize=8192)
        fi
        compiler_disk="missing"  # said if the system ends the compiler
    fi
    # Round the recommended size up to whole MiB. This is advice, not a guard.
    if [[ -n "${compile_estimate}" ]]; then
        compile_room=$(((compile_estimate * 11 + 9) / 10))
        # The estimate goes by the length alone. Where there was more and it wasn't enough, it would help nobody.
        if (( group_limit / 1048576 >= compile_estimate )); then
            compile_takes=" Compiling this strategy takes more than the $((group_limit / 1048576)) MiB of this container."
        fi
        if (( group_limit / 1048576 < compile_room )); then
            spill=""
            if [[ -z "${compiler_disk}" ]]; then
                spill=" The compiler can put data into files, which takes longer."
            fi
            echo "[pineforge] Compiling this strategy takes about ${compile_estimate} MiB; this container may use $((group_limit / 1048576)) MiB. Give it ${compile_room} MiB for this build, or compile elsewhere with PINEFORGE_BUILD_ONLY=1 and bring the library here.${spill}" >&2
        fi
    fi
fi
echo "[pineforge] compiling strategy.cpp ..." >&2
# Same link incantation as tutorial/CMakeLists.txt, condensed: whole-archive forces the c_abi.cpp symbols
# (pf_version_get, strategy_set_trace_enabled, etc.) into the .so even though the strategy body never references them.
# -ffp-contract=off is parity-critical: the static lib is built with it (CMakeLists.txt) so FMA contraction can't
# reassociate float ops. The strategy TU must match or any inlined TA/sizing math drifts at the last ULP.
COMPILE_GUARD_ORIGINAL=false
if [[ -n "${PINEFORGE_COMPILE_WALL_MS+x}" ||
      -n "${PINEFORGE_COMPILE_AS_BYTES+x}" ||
      -n "${PINEFORGE_COMPILE_DIAGNOSTIC_MAX_BYTES+x}" ]]; then
    if python3 - <<'PY'
import json
import os
import re
import sys

names = (
    "PINEFORGE_COMPILE_WALL_MS",
    "PINEFORGE_COMPILE_AS_BYTES",
    "PINEFORGE_COMPILE_DIAGNOSTIC_MAX_BYTES",
)
maximum = 9007199254740990
values = []


def reject(message):
    text = "entrypoint.sh: error: " + message
    sys.stderr.write(text + "\n")
    sys.stdout.write(json.dumps({
        "engine": "pineforge",
        "error": text,
        "code": "run_request_invalid",
        "args": {"option": "arguments"},
    }, separators=(",", ":")) + "\n")
    raise SystemExit(4)


for name in names:
    if name not in os.environ:
        continue
    raw = os.environ[name]
    if not re.fullmatch(r"[0-9]+", raw):
        reject(name + " must be an unsigned decimal integer in 0..9007199254740990")
    digits = raw.lstrip("0") or "0"
    value = int(digits)
    if len(digits) > 16 or value > maximum:
        reject(name + " is outside 0..9007199254740990")
    values.append(value)

raise SystemExit(0 if all(value == 0 for value in values) else 1)
PY
    then
        COMPILE_GUARD_ORIGINAL=true
    else
        validation_status=$?
        if [[ "${validation_status}" -ne 1 ]]; then
            exit "${validation_status}"
        fi
    fi
fi

# The Python that both compile paths start with: our_fault(prefix, first_error, takes) is what the user
# reads when the compiler names an error in C++ that our converter wrote. A full folder and a
# compiler killed for want of memory are nobody's fault, and there it says what helps.
our_fault_py() {
    cat <<'PY'
import os
import re
import sys
from pathlib import Path


def our_fault(prefix, first_error, takes):
    if "No space left on device" in first_error:
        folder = os.environ.get("TMPDIR") or "/tmp"
        helps = ("start the container with --shm-size=256m" if folder == "/dev/shm"
                 else "free some space there, or name another folder in TMPDIR")
        return ("[pineforge] The compiler found no space for a file. Its own files lie in"
                f" {folder}: {helps}.\n")
    if "Killed signal" in first_error:
        return ("[pineforge] The compiler was stopped because the container has no memory left."
                f"{takes} Give it more memory, or compile elsewhere with PINEFORGE_BUILD_ONLY=1"
                " and bring the library here."
                + ("" if os.environ.get("COMPILER_DISK") != "missing" else
                   " With a disk for its files the compiler needs less: start the container with"
                   f" --mount type=volume,dst={os.environ.get('TMPDIR') or '/tmp'}.") + "\n")
    try:
        from importlib.metadata import version
        codegen = version("pineforge-codegen")
    except Exception:
        codegen = "unknown"
    try:
        header = Path(prefix, "include/pineforge/version.h").read_text(errors="replace")
        engine = re.search(r'PINEFORGE_VERSION_STRING\s+"([^"]+)"', header).group(1)
    except Exception:
        engine = "unknown"
    return (
        "[pineforge] This is a fault of ours, not of your script: the C++ compiler refused the"
        " code that our converter wrote from it.\n"
        f"[pineforge] The compiler's first error: {first_error}\n"
        "[pineforge] Please report it at https://github.com/pineforge-4pass/pineforge-codegen-oss/issues\n"
        f"[pineforge] and send your script and these versions: engine {engine}, codegen {codegen}.\n"
    )
PY
}

# g++ on the strategy's C++. What it says goes where stderr points at the call.
compile_strategy() {
g++ -std=c++17 -O2 -ffp-contract=off -fPIC -shared ${compiler_memory[@]+"${compiler_memory[@]}"} \
    -I"${PREFIX}/include" \
    -I/usr/include/eigen3 \
    "${SRC}" \
    -Wl,--whole-archive "${PREFIX}/lib/libpineforge.a" -Wl,--no-whole-archive \
    -o "${SO}" >&2 \
    || return "$?"
}

if [[ "${COMPILE_GUARD_ORIGINAL}" == "true" ||
      ( -z "${PINEFORGE_COMPILE_WALL_MS+x}" &&
      -z "${PINEFORGE_COMPILE_AS_BYTES+x}" &&
      -z "${PINEFORGE_COMPILE_DIAGNOSTIC_MAX_BYTES+x}" ) ]]; then
if [[ "${TRANSPILED}" == "true" ]]; then
    # Our converter wrote this C++: what the compiler says is kept, then printed, so that a
    # failure can quote its first error.
    compile_status=0
    compiler_text="$(compile_strategy 2>&1)" || compile_status=$?
    if [[ -n "${compiler_text}" ]]; then printf '%s\n' "${compiler_text}" >&2; fi
    if [[ "${compile_status}" -ne 0 ]]; then
        echo "[pineforge] compile failed" >&2
        # A compiler that names no error was stopped by something else: no words then.
        first_error="$(grep -m1 'No space left on device' <<<"${compiler_text}" ||
            grep -i -m1 'error: ' <<<"${compiler_text}" || true)"
        # g++ itself was killed (128 and signal 9), so it could not say so.
        if [[ -z "${first_error}" && "${compile_status}" -eq 137 ]]; then
            first_error="Killed signal"
        fi
        if [[ -n "${first_error}" ]]; then
            { our_fault_py; echo 'sys.stderr.write(our_fault(*sys.argv[1:]))'; } \
                | COMPILER_DISK="${compiler_disk}" python3 - "${PREFIX}" "${first_error:0:4000}" "${compile_takes}" || true
        fi
        exit 3
    fi
else
    compile_strategy || { echo "[pineforge] compile failed" >&2; exit 3; }
fi

# --- Selected path: bind the inventory to the C++ and library just built. ---
# Reached only after g++ linked (a failed link exited 3 above). A refusal ends the
# run: there is no fallback to the ordinary path and pineforge-run is not started.
# Without an inventory (a .cpp the caller gave none for) nothing is bound and none is
# invented; pineforge-run gets no --request-feed-inventory and needs none.
inventory_limits=()
[[ -n "${PINEFORGE_MAX_INVENTORY_BYTES+x}" ]] && inventory_limits+=(--max-inventory-bytes "${PINEFORGE_MAX_INVENTORY_BYTES}")
BOUND_INVENTORY=""
if [[ "${SELECTED}" == "true" ]]; then
    if [[ -n "${INVENTORY_IN}" ]]; then
        echo "[pineforge] binding request-feed inventory ..." >&2
        BOUND_INVENTORY="${WORK}/request_feed_inventory.json"
        python3 "${PREFIX}/bin/bind_compiled_inventory.py" \
            --inventory "${INVENTORY_IN}" \
            --cpp "${SRC}" \
            --so "${SO}" \
            --out "${BOUND_INVENTORY}" \
            ${inventory_limits[@]+"${inventory_limits[@]}"} >&2 \
            || { echo "[pineforge] request-feed inventory binding failed" >&2; exit 3; }
    else
        echo "[pineforge] no request-feed inventory for this strategy.cpp; none is passed on" >&2
    fi
fi
else
    BOUND_INVENTORY=""
    if [[ "${SELECTED}" == "true" && -n "${INVENTORY_IN}" ]]; then
        BOUND_INVENTORY="${WORK}/request_feed_inventory.json"
    fi
    { our_fault_py; cat <<'PY'; } | COMPILER_DISK="${compiler_disk}" python3 - "${PREFIX}" "${SRC}" "${SO}" "${BOUND_INVENTORY}" "${INVENTORY_IN}" "${TRANSPILED}" "${compile_takes}" ${compiler_memory[@]+"${compiler_memory[@]}"} || exit "$?"
import ctypes
import errno
import fcntl
import json
import os
from pathlib import Path
import re
import resource
import select
import signal
import subprocess
import sys
import time


class GuardFailure(Exception):
    def __init__(self, code, args, text):
        super().__init__(text)
        self.code, self.args_json, self.text = code, args, text


def usage(text):
    raise GuardFailure("run_request_invalid", {"option": "arguments"},
                       "entrypoint.sh: error: " + text)


def ceiling(name):
    if name not in os.environ:
        return None
    raw = os.environ[name]
    if not re.fullmatch(r"[0-9]+", raw):
        usage(name + " must be an unsigned decimal integer in 0..9007199254740990")
    digits = raw.lstrip("0") or "0"
    if len(digits) > 16 or int(digits) > 9007199254740990:
        usage(name + " is outside 0..9007199254740990")
    value = int(digits)
    return None if value == 0 else value


def now_ns():
    return time.clock_gettime_ns(time.CLOCK_BOOTTIME)


cancelled = False


def cancel(_signum, _frame):
    global cancelled
    cancelled = True


def diagnostic_failure(error):
    reason = "peer_closed" if error.errno in (
        errno.EPIPE, errno.ECONNRESET, errno.ENOTCONN) else "io"
    return GuardFailure("report_channel_failed",
                        {"channel": "diagnostic", "reason": reason},
                        "A report transport could not complete.")


class CompileGuard:
    def __init__(self):
        self.wall = ceiling("PINEFORGE_COMPILE_WALL_MS")
        self.address = ceiling("PINEFORGE_COMPILE_AS_BYTES")
        self.cap = ceiling("PINEFORGE_COMPILE_DIAGNOSTIC_MAX_BYTES")
        if sys.platform != "linux" or not hasattr(time, "CLOCK_BOOTTIME"):
            usage("compile guards require Linux with CLOCK_BOOTTIME and procfs")
        self.children_file = Path(f"/proc/self/task/{os.getpid()}/children")
        try:
            self.children_file.read_text()
            libc = ctypes.CDLL(None, use_errno=True)
            # Linux PR_SET_CHILD_SUBREAPER: detached orphans become our children.
            if libc.prctl(36, 1, 0, 0, 0) != 0:
                raise OSError(ctypes.get_errno(), "cannot become a child subreaper")
        except (OSError, AttributeError):
            usage("compile guards require procfs and child-subreaper support")
        if self.address is not None:
            hard = resource.getrlimit(resource.RLIMIT_AS)[1]
            if hard != resource.RLIM_INFINITY and self.address > hard:
                usage("PINEFORGE_COMPILE_AS_BYTES exceeds the inherited hard limit")
        self.accepted = 0
        self.said = bytearray()  # what was read and forwarded, to quote a compiler error
        self.killed = False  # the program itself ended by signal 9
        self.deadline = None if self.wall is None else now_ns() + self.wall * 1000000
        self.original_stderr_flags = fcntl.fcntl(2, fcntl.F_GETFL)
        signal.signal(signal.SIGTERM, cancel)
        signal.signal(signal.SIGINT, cancel)

    def capture(self):
        fcntl.fcntl(2, fcntl.F_SETFL, self.original_stderr_flags | os.O_NONBLOCK)

    def restore(self):
        fcntl.fcntl(2, fcntl.F_SETFL, self.original_stderr_flags)

    def check_stop(self):
        if cancelled:
            raise GuardFailure("run_aborted", {}, "native run aborted")
        if self.deadline is not None and now_ns() >= self.deadline:
            raise GuardFailure("run_deadline_exceeded", {"stage": "compile"},
                               "The admitted channel lifetime expired.")

    def message(self, text):
        pending = memoryview(text.encode("utf-8"))
        while pending:
            self.check_stop()
            try:
                written = os.write(2, pending)
                if written == 0:
                    raise OSError(errno.EIO, "zero diagnostic write")
                pending = pending[written:]
            except BlockingIOError:
                poller = select.poll()
                poller.register(2, select.POLLOUT | select.POLLHUP | select.POLLERR)
                wait_ms = 10
                if self.deadline is not None:
                    wait_ms = min(wait_ms, max(
                        0, (self.deadline - now_ns() + 999999) // 1000000))
                poller.poll(wait_ms)
            except OSError as error:
                raise diagnostic_failure(error)

    def install_child_limits(self):
        if self.address is not None:
            resource.setrlimit(resource.RLIMIT_AS, (self.address, self.address))

    def kill_children(self):
        # Direct children cannot have their PIDs recycled before we reap them.
        # Killing parents adopts further descendants; repeat until none remain.
        for spelling in self.children_file.read_text().split():
            try:
                os.kill(int(spelling), signal.SIGKILL)
            except ProcessLookupError:
                pass

    @staticmethod
    def reap(driver):
        while True:
            try:
                pid, status = os.waitpid(-1, os.WNOHANG)
            except ChildProcessError:
                return False
            if pid == 0:
                return True
            if pid == driver.pid:
                driver.returncode = os.waitstatus_to_exitcode(status)

    def run(self, command, failure_message):
        self.check_stop()
        try:
            driver = subprocess.Popen(command, stdout=subprocess.PIPE,
                                      stderr=subprocess.STDOUT, start_new_session=True,
                                      preexec_fn=self.install_child_limits)
        except OSError:
            # A failed compiler exec is not proof of a particular resource denial.
            self.message(failure_message)
            return 3
        except subprocess.SubprocessError:
            usage("could not install PINEFORGE_COMPILE_AS_BYTES before compiler launch")
        reader = driver.stdout
        pending = bytearray()
        primary = None
        cleanup_deadline = None

        def latch(failure):
            nonlocal primary, cleanup_deadline, reader
            if primary is None:
                primary = failure
                cleanup_deadline = now_ns() + 1000000000
            if reader is not None:
                reader.close()
                reader = None

        try:
            os.set_blocking(reader.fileno(), False)
            while True:
                if primary is not None:
                    self.kill_children()
                children_alive = self.reap(driver)
                current = now_ns()
                if cancelled:
                    latch(GuardFailure("run_aborted", {}, "native run aborted"))
                if primary is None and self.deadline is not None and current >= self.deadline:
                    latch(GuardFailure("run_deadline_exceeded", {"stage": "compile"},
                                       "The admitted channel lifetime expired."))
                if not children_alive and reader is None and not pending:
                    break
                if cleanup_deadline is not None and current >= cleanup_deadline:
                    self.kill_children()
                    self.reap(driver)
                    break

                poller = select.poll()
                read_fd = None
                if reader is not None and len(pending) < 65536:
                    read_fd = reader.fileno()
                    poller.register(read_fd, select.POLLIN | select.POLLHUP | select.POLLERR)
                if pending:
                    poller.register(2, select.POLLOUT | select.POLLHUP | select.POLLERR)
                expiry = cleanup_deadline if primary is not None else self.deadline
                wait_ms = 10
                if expiry is not None:
                    wait_ms = min(wait_ms, max(0, (expiry - now_ns() + 999999) // 1000000))
                events = dict(poller.poll(wait_ms))
                if read_fd is not None and read_fd in events:
                    amount = 65536 - len(pending)
                    if self.cap is not None:
                        amount = min(amount, self.cap - self.accepted + 1)
                    try:
                        block = os.read(read_fd, amount)
                    except BlockingIOError:
                        block = None
                    if block == b"":
                        reader.close()
                        reader = None
                    elif block:
                        take = len(block)
                        if self.cap is not None:
                            take = min(take, self.cap - self.accepted)
                        pending.extend(block[:take])
                        self.said.extend(block[:take])
                        self.accepted += take
                        if take < len(block):
                            latch(GuardFailure(
                                "diagnostic_budget_exceeded",
                                {"cap_bytes": self.cap, "used_bytes": self.accepted,
                                 "requested_bytes": 1},
                                "The diagnostics exceed their admitted byte budget."))
                if pending and 2 in events:
                    try:
                        written = os.write(2, pending)
                        if written == 0:
                            raise OSError(errno.EIO, "zero diagnostic write")
                        del pending[:written]
                    except BlockingIOError:
                        pass
                    except OSError as error:
                        latch(diagnostic_failure(error))
                        pending.clear()
            if primary is not None:
                raise primary
            if driver.returncode != 0:
                self.killed = driver.returncode == -signal.SIGKILL
                self.message(failure_message)
                return 3
            return 0
        finally:
            try:
                if reader is not None:
                    reader.close()
            finally:
                until = cleanup_deadline if cleanup_deadline is not None else now_ns() + 1000000000
                while True:
                    self.kill_children()
                    if not self.reap(driver) or now_ns() >= until:
                        break
                    select.poll().poll(1)


def main():
    prefix, source, shared_object, bound_inventory, inventory, transpiled, takes, *compiler_memory = sys.argv[1:]
    guard = CompileGuard()
    try:
        guard.capture()
        command = [
            "g++", "-std=c++17", "-O2", "-ffp-contract=off", "-fPIC", "-shared", *compiler_memory,
            "-I" + prefix + "/include", "-I/usr/include/eigen3", source,
            "-Wl,--whole-archive", prefix + "/lib/libpineforge.a", "-Wl,--no-whole-archive",
            "-o", shared_object,
        ]
        status = guard.run(command, "[pineforge] compile failed\n")
        if status:
            if transpiled == "true":
                said = guard.said.split(b"\n")
                first = next((line for line in said if b"No space left on device" in line), None)
                if first is None:
                    first = next((line for line in said if b"error: " in line.lower()), None)
                if first is None and guard.killed:  # g++ itself, so it could not say so
                    first = b"Killed signal"
                if first is not None:
                    guard.message(our_fault(prefix, first.decode("utf-8", "replace"), takes))
            return status
        if bound_inventory:
            guard.message("[pineforge] binding request-feed inventory ...\n")
            return guard.run(
                ["python3", prefix + "/bin/bind_compiled_inventory.py",
                 "--inventory", inventory, "--cpp", source, "--so", shared_object,
                 "--out", bound_inventory],
                "[pineforge] request-feed inventory binding failed\n")
        if os.environ.get("PINEFORGE_REPORT_POLICY") == "selected-window/v1":
            guard.message("[pineforge] no request-feed inventory for this strategy.cpp; none is passed on\n")
        return 0
    finally:
        guard.restore()


try:
    status = main()
except GuardFailure as failure:
    if failure.code == "run_request_invalid":
        sys.stderr.write(failure.text + "\n")
    try:
        sys.stdout.write(json.dumps({"engine": "pineforge", "error": failure.text,
                                    "code": failure.code, "args": failure.args_json},
                                   separators=(",", ":")) + "\n")
        sys.stdout.flush()
    except OSError:
        os._exit(4)
    status = 4
except Exception:
    try:
        sys.stdout.write('{"engine":"pineforge","error":"The compile guard could not complete.",'
                         '"code":"harness_internal_error","args":{}}\n')
        sys.stdout.flush()
    except OSError:
        os._exit(4)
    status = 4
sys.exit(status)
PY
fi

if [[ "${BUILD_ONLY}" != "true" ]]; then
    echo "[pineforge] running backtest ..." >&2
fi

# Optional per-run knobs (mirror scripts/run_strategy.py). Built conditionally so
# unset env never passes an empty/invalid flag; set limits are forwarded even empty.
#   PINEFORGE_TRADE_START_MS            unix-ms; suppress orders before it
#   PINEFORGE_CHART_TZ                  IANA tz for date builtins
#   PINEFORGE_MAGNIFIER_VOLUME_WEIGHTED 1/true → vw magnifier (when the magnifier runs)
#   PINEFORGE_SYMINFO                   path to a syminfo.json (see the header)
#   PINEFORGE_MARKET_PROFILE            name of a market profile (see the header)
#   PINEFORGE_AUX_SECURITY_FEED         auxiliary OHLCV CSV for the chart symbol
#   PINEFORGE_AUX_SECURITY_INPUT_TF     timeframe of the auxiliary bars
#   PINEFORGE_SYMBOL_FEEDS              path to other symbols' feed index (see the header)
#   PINEFORGE_BENCH (+_WARMUP/_REPEATS) 1/true → timing mode
extra=()
[[ -n "${PINEFORGE_TRADE_START_MS:-}" ]] && extra+=(--trade-start-ms "${PINEFORGE_TRADE_START_MS}")
[[ -n "${PINEFORGE_CHART_TZ:-}" ]]       && extra+=(--chart-tz "${PINEFORGE_CHART_TZ}")
[[ "${PINEFORGE_MAGNIFIER_VOLUME_WEIGHTED:-}" =~ ^(1|true|yes|on)$ ]] && extra+=(--magnifier-volume-weighted)
[[ -n "${PINEFORGE_SYMINFO:-}" ]]        && extra+=(--syminfo "${PINEFORGE_SYMINFO}")
[[ -n "${PINEFORGE_MARKET_PROFILE:-}" ]] && extra+=(--market-profile "${PINEFORGE_MARKET_PROFILE}")
[[ -n "${PINEFORGE_AUX_SECURITY_FEED:-}" ]] && extra+=(--aux-security-feed "${PINEFORGE_AUX_SECURITY_FEED}")
[[ -n "${PINEFORGE_AUX_SECURITY_INPUT_TF:-}" ]] && extra+=(--aux-security-input-tf "${PINEFORGE_AUX_SECURITY_INPUT_TF}")
[[ -n "${PINEFORGE_SYMBOL_FEEDS:-}" ]]   && extra+=(--symbol-feeds "${PINEFORGE_SYMBOL_FEEDS}")
[[ -n "${PINEFORGE_MAX_SYMBOL_FEEDS+x}" ]] && extra+=(--max-symbol-feeds "${PINEFORGE_MAX_SYMBOL_FEEDS}")
extra+=(${inventory_limits[@]+"${inventory_limits[@]}"})
[[ -n "${PINEFORGE_REPORT_SINK_FD+x}" ]] && extra+=(--report-sink-fd "${PINEFORGE_REPORT_SINK_FD}")
[[ -n "${PINEFORGE_RUN_ID+x}" ]] && extra+=(--run-id "${PINEFORGE_RUN_ID}")
if [[ "${PINEFORGE_BENCH:-}" =~ ^(1|true|yes|on)$ ]]; then
    extra+=(--bench --warmup "${PINEFORGE_WARMUP:-3}" --repeats "${PINEFORGE_REPEATS:-20}")
fi
# Selected-window flags (see the header): raw values for pineforge-run to validate, none
# defaulted here, and the inventory bound above.
if [[ -n "${PINEFORGE_REPORT_POLICY:-}" ]]; then
    extra+=(--report-policy "${PINEFORGE_REPORT_POLICY}")
    if [[ -n "${PINEFORGE_WINDOW_START_MS:-}" ]]; then
        extra+=(--window-start-ms "${PINEFORGE_WINDOW_START_MS}")
    fi
    if [[ -n "${PINEFORGE_WINDOW_END_MS:-}" ]]; then
        extra+=(--window-end-ms "${PINEFORGE_WINDOW_END_MS}")
    fi
    if [[ -n "${PINEFORGE_PREROLL_BARS:-}" ]]; then
        extra+=(--preroll-bars "${PINEFORGE_PREROLL_BARS}")
    fi
    if [[ -n "${PINEFORGE_FED_START_MS:-}" ]]; then
        extra+=(--fed-start-ms "${PINEFORGE_FED_START_MS}")
    fi
fi
if [[ -n "${BOUND_INVENTORY}" ]]; then
    extra+=(--request-feed-inventory "${BOUND_INVENTORY}")
fi
if [[ -s "${CONVERTER_WARNINGS}" ]]; then  # the converter had something to say
    extra+=(--converter-warnings "${CONVERTER_WARNINGS}")
fi

readonly ENGINE_FAILURE_STATUS=4
ENGINE_ARGV=("${PREFIX}/bin/pineforge-run"
    --so "${SO}" \
    --ohlcv "${OHLCV}" \
    --inputs    "${PINEFORGE_INPUTS:-}" \
    --overrides "${PINEFORGE_OVERRIDES:-}" \
    --input-tf          "${PINEFORGE_INPUT_TF:-}" \
    --script-tf         "${PINEFORGE_SCRIPT_TF:-}" \
    --bar-magnifier     "${PINEFORGE_BAR_MAGNIFIER:-}" \
    --magnifier-samples "${PINEFORGE_MAGNIFIER_SAMPLES:-4}" \
    --magnifier-dist    "${PINEFORGE_MAGNIFIER_DIST:-endpoints}" \
    --generated-cpp     "${SRC}" \
    --transpiled        "${TRANSPILED}" \
    ${extra[@]+"${extra[@]}"})
# PINEFORGE_MEMORY_PLAN: a plan in place of the run. Without a chart it counts none of its bars.
if [[ "${PINEFORGE_MEMORY_PLAN:-}" =~ ^(1|true|yes|on)$ ]]; then
    ENGINE_ARGV+=(--memory-plan)
    if [[ ! -f "${OHLCV}" ]]; then ENGINE_ARGV+=(--ohlcv ""); fi
fi
if [[ "${BUILD_ONLY}" == "true" ]]; then
    run_engine_step manifest "${WORK}" "${SRC}" "${SO}" \
        "${OHLCV}" "${BOUND_INVENTORY}" "${ENGINE_FAILURE_STATUS}" "${ENGINE_ARGV[@]}" \
        || exit "$?"
    echo "[pineforge] build complete; engine step not started" >&2
    exit 0
fi
engine_status=0
"${ENGINE_ARGV[@]}" || engine_status=$?
if [[ "${engine_status}" -ne 0 ]]; then
    # 137 is signal 9. That is how the system ends the largest program of a container that has no memory
    # left, and the program can't say so itself.
    if [[ "${engine_status}" -eq 137 && "${group_limit}" =~ ^[0-9]{1,18}$ ]]; then
        echo "[pineforge] the system has ended the run with signal 9, as it does with the largest program of a container that has no memory left; this one has $((group_limit / 1048576)) MiB; PINEFORGE_CONTAINER_MEMORY_LIMIT_BYTES=auto keeps a run inside, and PINEFORGE_MEMORY_PLAN=1 names the size that it needs" >&2
    fi
    echo "[pineforge] backtest failed" >&2
    exit "${ENGINE_FAILURE_STATUS}"
fi
