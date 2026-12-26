#!/usr/bin/env python3
"""PineForge container harness — load strategy.so, run against an
OHLCV CSV, emit a JSON report on stdout.

Schema:
    {
      "engine": "pineforge",
      "input": {
        "ohlcv":      "<path>",
        "bars":       int,
        "first_ts":   int,           # unix ms
        "last_ts":    int,           # unix ms
        "first_time": "YYYY-MM-DD HH:MM UTC",
        "last_time":  "YYYY-MM-DD HH:MM UTC"
      },
      "elapsed_seconds": float,
      "summary": {
        "total_trades": int,         # closed rows; trades also lists open marks
        "wins":         int,
        "losses":       int,
        "win_rate_pct": float,
        "net_pnl":      float,       # closed PnL less open entry fees
        "avg_trade":    float,       # net_pnl / closed count, or 0
        "best_trade":   float,       # null when no trade has closed
        "worst_trade":  float,       # null when no trade has closed
        "max_drawdown": float,
        "bars_processed": int
      },
      "trades": [
        {
          "n":            int,
          "side":         "long" | "short",
          "entry_time":   int,       # unix ms
          "exit_time":    int,       # unix ms
          "entry_price":  float,
          "exit_price":   float,
          "qty":          float,     # below zero for a lot that units below zero opened
          "pnl":          float,
          "pnl_pct":      float,
          "max_runup":    float,
          "max_drawdown": float,
          "commission":      float,   # ABI v2
          "entry_bar_index": int,     # ABI v2: script-bar index of entry fill
          "exit_bar_index":  int,     # ABI v2: script-bar index of exit fill
          "open_at_end":     bool,    # ABI v3: range-end close of a position still
                                      # open after the final bar (TV accounting)
          "entry_incarnation": int,   # run-scoped physical-entry provenance;
                                        # 0 when the strategy lacks the accessor
          "entry_commission": float   # ABI v9: entry share of commission
        },
        ...
      ],
      "metrics": {                     # ABI v2 computed trading metrics
        "all":    { ...pf_trade_stats_t... },   # all closed trades
        "longs":  { ...pf_trade_stats_t... },   # long trades only
        "shorts": { ...pf_trade_stats_t... },   # short trades only
        "equity": { ...pf_equity_stats_t... }   # sharpe/sortino/cagr/calmar/...
      },                               # defined metric absence -> null (see _num)
      "equity_curve": [                # ABI v2: one point per script bar
        { "time_ms": int, "equity": float, "open_profit": float },
        ...
      ],
      "fingerprint": {                 # decode-able backtest provenance
        "token":  "<base64(canonical provenance JSON)>",  # b64decode -> authoritative UTF-8 bytes
        "digest": "sha256:<hex of those bytes>",  # hash token bytes; do not assume json.loads round-trip
        "provenance": {
          "engine":   { version_string, major, minor, patch, commit_sha },
          "feed":     { canonicalization, source_values_sha256 },
          "codegen":  { version, generated_cpp_sha256, transpiled_from_pine },
          "strategy": { ...all strategy() params, effective... },
          "inputs":   { "<title>": { type, default, value }, ... },
          "applied":  { "inputs": {...}, "overrides": {...} },  # user deltas
          "runtime":  { ...same fields as applied_runtime... }
        }
      }
    }

applied_runtime (and so provenance.runtime) also holds "syminfo" for a lot grid
({"qty_step": float}, with "mincontract" when supplied), a flat series_origin_ms
(see series_origin_echo), every other text and number of the chart's record except
mintick, pointvalue, timezone and session, or the runner's ordered syminfo_metadata
object. The latter is recorded as [name, value] pairs in setter order, including explicit
zeros; nonfinite doubles use their text spelling. An origin enables both warmup
contexts; later raw settings win. Without these declarations the key is absent.

applied_runtime also holds "market_profile" for a run with --market-profile: the head of
the profile, the sum of its file, the facts that the --syminfo file has set over it,
whose days off count, and from whom the dates with hours of their own are (see
_take_market_profile).

applied_runtime also holds "list_limits" (see _list_limits) and, when --symbol-feeds
installed other symbols' bars for request.security, "symbol_feeds" (see load_symbol_feeds):
    {"canonicalization": "pf-symbol-feed-barc-close-le-v1",
     "symbols": {"<symbol string>": {
         "facts": {"canonical": str, "type": str, ..., "mintick": float, "pointvalue": float},
         "feeds": {"<timeframe>": {"bars": int, "first_ts": int, "last_ts": int,
                                   "source_values_sha256": "<hex>"}}}}}
Without --symbol-feeds (or with an index naming no symbol) the key is absent.

--outputs reads what a library that records outputs recorded (the group
pf_outputs of pineforge.h; docs/outputs.md): the report gains "outputs",
written just before "fingerprint", and applied_runtime (and so
provenance.runtime) holds "outputs": true. See build_outputs_block:
    "outputs": {
      "schema_version":  "pineforge-outputs/v1",
      "message_format":  "pineforge/v1",
      "manifest_sha256": "<sha256 of the manifest bytes the library returned>",
      "manifest":        { ...the library's outputs manifest... },
      "bars":      {"open_ms": [int, ...], "close_ms": [int, ...]},
      "series":    [{"slot": int, "output": "<id>", "values": [number|null, ...]}, ...],
      "constants": [number|null, ...],            # one per run-constant index
      "hlines":    [{"output": "<id>", "price": number|null}, ...],
      "events":    [{"sequence": int, "output": "<id>", "bar_index": int,
                     "bar_open_ms": int, "bar_close_ms": int, "ordinal_in_bar": int,
                     "phase": "batch" | "warmup" | "realtime",
                     "value": number|null, "message": str|null,
                     "freq": str}, ...]           # freq: an alert output's events only
    }
A double that is not finite is null, as everywhere in the report; a time
equal to INT64_MIN is null; a slot or constant whose manifest encoding is
"rgba-u32" is written as an integer. --bench --outputs records in the timed
runs too. Without --outputs nothing of this is read or written.

A failed run prints one line instead, exit status 1 (2 for a command line
argparse refuses):
    {"engine":"pineforge","error":"<text>","code":"<code>","args":{...}}
That is the run's own error, a --syminfo the harness rejects (see
apply_syminfo), a --symbol-feeds it cannot install (see load_symbol_feeds), a
setting the strategy refuses, an --outputs it cannot honour (see OutputsError),
or any other failure of the harness (see failure_line and main). "code" is a stable code of the closed vocabulary
docker/run_failure_codes.json and "args" its typed arguments. The engine's code
is read only from strategy_get_last_error_code and its args from
strategy_get_last_error_args. For report_sink_failed, reason, high_water_bytes
and arena_bytes are also copied from args to the top level whenever present.
For run_aborted, args.bars_count is mirrored as bars.count and the boolean
args.strategy_started is mirrored as strategy_started. SIGTERM is observed
after a completed input bar; fd 4 closes without a trailer before this line.
A run failure from a library without the code
getter prints a line without "code" and "args": the earlier
{"engine":"pineforge","error":"<text>"} line byte for byte, or, for a run status
of 1 with no text, that line with the text "the run did not complete and the
engine reported no error". A report that cannot be written whole (a closed
pipe, a full disk) ends with exit status 1 and no line after it (see _main).

NaN convention: any metric with an empty/zero denominator is null (JSON has no
NaN); a real computed 0 stays 0. See the report-schema + metrics reference docs
for the per-field meaning of every metrics.* key. Overflow and other computed
nonfinite report values are absent, represented by JSON null.

Selected-window mode (selected-window wire v1.3, full/v1 report, no digest). Opt in
with --report-policy selected-window/v1, --window-start-ms T, --window-end-ms E,
--preroll-bars N, --fed-start-ms F and an explicit --input-tf and --script-tf (the
primary chart token). --request-feed-inventory is accepted and not read: a range works
with every request. The request is admitted first, before any feed, library or strategy
is touched. The native planner then
plans the window; the engine runs the retained rows (pre-roll plus window) and
supplies the selected trades, curve and metrics. The report gains report_window (R),
report_shape, diagnostics.phase_timing, fingerprint.version 2 and
fingerprint.provenance.schema_version 2; R is also applied_runtime.report_window and
fingerprint.provenance.runtime.report_window. --validate-window-only prints
{"validation_only": true, "report_window": R} with applied=false and runs nothing.
--so LIB --capabilities-json prints this runtime's capabilities. --run-phase-fd N
sends the phase records (selected and ordinary runs). Without any of these options a
run is the ordinary run described above, byte for byte.

--profile jailed (or PINEFORGE_RUN_JSON_PROFILE=jailed, read once at host
startup) installs bounded-memory scratch tables on every fresh handle and
keeps the report sink OFF unless --report-sink-fd explicitly selects a stream.
Path sinks (--report-sink) are refused in this profile. Scratch-table admission
is required for fd sinks too. Every jailed handle also requires an attached
scratch arena (PF_SCRATCH_ARENA_FD=5); absent/invalid backing is a typed refusal
before execution, never a temporary-file fallback. --spill-dir is refused,
and --report-sink-fd 5 is reserved for the arena in every profile.
An older library missing either admission API is a typed incompatibility.
The default profile is unjailed.
See docs/pages/scratch-tables.md for the policy tier and remaining jail work.

--report-sink-format 2 makes the sink one small binary result file: the strategy
library writes the rows, this host adds the report exactly as it prints it, and a
last block closes the file. Nobody here reads the rows again. "report_sink" in the
report names the file's schema, its rows by table and the check sum of the rows.
"""
from __future__ import annotations

import argparse
import base64
import calendar
import csv
import ctypes
import errno
import hashlib
import io
import json
import math
import mmap
import os
import re
import select
import signal
import stat
import struct
import sys
import tempfile
import time
import traceback
import types
from contextlib import ExitStack, suppress
from datetime import datetime, timezone
from itertools import chain, repeat
from pathlib import Path


# >>> fingerprint helpers (DUPLICATED verbatim in scripts/run_strategy.py;
#     scripts/ is .dockerignore'd so this cannot be a shared module.
#     scripts/fingerprint_self_test.py asserts both copies stay identical.)
try:
    from importlib import metadata as _ilmd
except ImportError:  # pragma: no cover
    _ilmd = None

# Canonical strategy() defaults: the member defaults of
# source::PineStrategyConfig (include/pineforge/source/pine_adapter.hpp).
# A record starts with them; what the library tells takes their place.
# KEEP IN SYNC with PineStrategyConfig.
STRATEGY_SEED = {
    "initial_capital": 1000000.0,
    "process_orders_on_close": False,
    "default_qty_type": "fixed",
    "default_qty_value": 1.0,
    "pyramiding": 1,
    "commission_type": "percent",
    "commission_value": 0.0,
    "slippage": 0,
    "close_entries_rule": "FIFO",
}

# Canonical primary-feed identity. Hash the numeric BarC values in source-row
# order, before any validation-only start/end slicing. The domain prefix makes
# the byte contract versioned and prevents cross-domain hash reuse.
SOURCE_FEED_CANONICALIZATION = "pf-ohlcv-barc-le-v1"
_SOURCE_FEED_HASH_PREFIX = b"pineforge:ohlcv:barc-le:v1\0"
_SOURCE_FEED_RECORD = struct.Struct("<5dq")


def _new_source_feed_hasher():
    h = hashlib.sha256()
    h.update(_SOURCE_FEED_HASH_PREFIX)
    return h


def _update_source_feed_hash(h, row) -> None:
    h.update(_SOURCE_FEED_RECORD.pack(*row))


def _coerce_scalar(rhs: str):
    rhs = rhs.strip()
    if rhs in ("true", "false"):
        return rhs == "true"
    if re.fullmatch(r"[+-]?\d+", rhs):
        return int(rhs)
    try:
        f = float(rhs)
        return f if (f == f and f not in (float("inf"), float("-inf"))) else rhs
    except ValueError:
        return rhs


def _sha256_file(path) -> str | None:
    try:
        h = hashlib.sha256()
        with open(path, "rb") as f:
            for chunk in iter(lambda: f.read(65536), b""):
                h.update(chunk)
        return h.hexdigest()
    except OSError:
        return None


def _codegen_version() -> str:
    if _ilmd is None:
        return "unknown"
    try:
        return _ilmd.version("pineforge-codegen")
    except MemoryError:
        raise
    except Exception:
        return "unknown"


def build_provenance(engine: dict, cpp_path, transpiled: bool,
                     inputs_applied: dict, overrides_applied: dict,
                     runtime: dict | None, *, source_feed_sha256: str) -> dict:
    if not isinstance(source_feed_sha256, str) or not re.fullmatch(
            r"[0-9a-f]{64}", source_feed_sha256):
        raise ValueError("source_feed_sha256 must be a lowercase SHA-256 hex digest")
    return {
        "engine": engine,
        "feed": {
            "canonicalization": SOURCE_FEED_CANONICALIZATION,
            "source_values_sha256": source_feed_sha256,
        },
        "codegen": {
            "version": _codegen_version(),
            "generated_cpp_sha256": _sha256_file(cpp_path) if cpp_path else None,
            "transpiled_from_pine": bool(transpiled),
        },
        # The caller lays the settings that the library tells over these.
        "strategy": {**STRATEGY_SEED, **(overrides_applied or {})},
        "inputs": {title: {"type": "unknown", "default": None, "value": value}
                   for title, value in (inputs_applied or {}).items()},
        "applied": {
            "inputs": dict(inputs_applied or {}),
            "overrides": dict(overrides_applied or {}),
        },
        "runtime": runtime or {},
    }


def untold_settings(provenance: dict, names) -> dict:
    """The record of a library without the settings interface: it tells none of
    its settings. What the run gave it stays under "applied", as it was given."""
    untold = {"status": "unresolved", "reason": "foreign_unverified_source", "raw_default": None}
    for row in provenance["inputs"].values():
        row.update(value=None, resolution=dict(untold))
    provenance["strategy"].update(dict.fromkeys(names))
    provenance["strategy_resolution"] = {name: dict(untold) for name in names}
    return provenance


# Product accepted-type domain for exact Python integers: JavaScript
# Number.MAX/MIN_SAFE_INTEGER (= ±(2**53 - 1)). Rejecting larger exact ints
# guarantees unique lossless integer identity across generic ECMAScript
# consumers. This is not a claim that every such magnitude must round as
# binary64 — e.g. float(2**53) is exactly representable and remains legal
# on the float path, while exact int(2**53) is deliberately outside the
# product integer domain. Out-of-domain provenance yields no fingerprint
# under existing callers (exception → fingerprint None / skipped).
# Booleans are handled separately (bool subclasses int).
_JS_MAX_SAFE_INTEGER = 9007199254740991
_JS_MIN_SAFE_INTEGER = -9007199254740991


def _canonical_json_number(num: float) -> str:
    """Serialize a finite IEEE-754 float via ECMAScript NumberToString.

    Matches ECMAScript NumberToString (RFC 8785 / JCS numeric form):
    integral values have no trailing ``.0``, ``±0`` is ``0``, and
    scientific notation uses ES exponent thresholds (``e`` when the
    exponent is < -6 or >= 21). Non-finite values raise ValueError.
    Float subclasses are normalized via base ``float.__float__`` first so
    hooks such as ``__float__``/``__abs__``/comparisons/``__repr__`` cannot
    alter the underlying binary64 value used for math and emission.
    """
    # Plain built-in float: ignore subclass __float__/__abs__/__lt__/...
    num = float.__float__(num)
    if not math.isfinite(num):
        raise ValueError(
            "non-finite numbers are not permitted in fingerprint JSON")
    if num == 0.0:
        return "0"
    negative = num < 0
    r = repr(abs(num))
    if "e" in r or "E" in r:
        mant, exp_s = r.lower().split("e")
        exp = int(exp_s)
        if "." in mant:
            whole, frac = mant.split(".")
            digits_raw = whole + frac
            n = exp + len(whole)
        else:
            digits_raw = mant
            n = exp + len(digits_raw)
    else:
        if "." in r:
            whole, frac = r.split(".")
            digits_raw = whole + frac
            n = len(whole)
        else:
            digits_raw = r
            n = len(digits_raw)
    # Leading-zero strip adjusts n so value = int(digits)*10^(n-k) holds.
    lead = len(digits_raw) - len(digits_raw.lstrip("0"))
    digits = digits_raw.lstrip("0") or "0"
    if digits != "0":
        n -= lead
    while len(digits) > 1 and digits[-1] == "0":
        digits = digits[:-1]
    k = len(digits)
    sign = "-" if negative else ""
    if 0 < n <= 21:
        if k <= n:
            return sign + digits + ("0" * (n - k))
        return sign + digits[:n] + "." + digits[n:]
    if -6 < n <= 0:
        return sign + "0." + ("0" * (-n)) + digits
    exp = n - 1
    exp_s = f"+{exp}" if exp >= 0 else str(exp)
    if k == 1:
        return sign + digits + "e" + exp_s
    return sign + digits[0] + "." + digits[1:] + "e" + exp_s


def _reject_unpaired_surrogates(s: str, *, what: str) -> None:
    """Fail closed on unpaired UTF-16 surrogates (invalid I-JSON / UTF-8)."""
    for ch in s:
        cp = ord(ch)
        if 0xD800 <= cp <= 0xDFFF:
            raise ValueError(
                f"unpaired UTF-16 surrogate in fingerprint JSON {what}")


def _canonical_json_string(s: str) -> str:
    """Serialize a string in RFC 8785 / JCS string form.

    JSON control characters, quotes, and backslashes are escaped; valid
    Unicode (including non-ASCII, emoji, and U+2028/U+2029) is emitted as
    raw code points (not ``ensure_ascii`` ``\\uXXXX`` escapes). Unpaired
    surrogates raise ValueError rather than producing invalid I-JSON.
    Str subclasses are normalized via base ``str.__str__`` first so
    ``__str__``/``__iter__`` hooks cannot redirect iteration or emission.
    """
    # Plain built-in str: ignore subclass __str__/__iter__/...
    s = str.__str__(s)
    _reject_unpaired_surrogates(s, what="string")
    return json.dumps(s, ensure_ascii=False)


def _utf16_code_unit_key(s: str) -> bytes:
    """Object-key sort key matching JCS / ECMAScript UTF-16 code unit order.

    Str subclasses are normalized via base ``str.__str__`` first so
    ``__str__``/``__iter__``/``encode`` hooks cannot corrupt key order or
    hide unpaired surrogates.
    """
    # Plain built-in str: ignore subclass __str__/__iter__/encode hooks.
    s = str.__str__(s)
    _reject_unpaired_surrogates(s, what="object key")
    return s.encode("utf-16-be")


def _canonical_fingerprint_json(value) -> str:
    """Canonical JSON text for fingerprint token/digest bytes.

    Direct RFC 8785 / JCS-style canonical writer over the accepted Python
    value tree. The resulting UTF-8 token bytes are authoritative for
    ``digest``; verifiers should hash those bytes rather than assuming plain
    ``JSON.stringify`` is itself JCS (it does not sort keys or implement
    full JCS). Over values parsed under a JavaScript / IEEE-754 binary64
    number model, this matches a JCS direct encoder for the accepted types:
    - objects: each key is normalized once via base ``str.__str__`` to a
      plain built-in str; keys sorted by UTF-16 code unit order on those
      normalized names; no whitespace. Duplicate normalized names raise
      ValueError (fail closed — distinct str-subclass keys can override
      ``__eq__``/``__hash__`` so both coexist in a Python dict while
      ``str.__str__`` yields the same text; emitting both would produce
      duplicate JSON names that JS silently drops). Non-str keys raise
      TypeError. The retained original key is used only for value lookup.
    - arrays: element order preserved; no whitespace
    - numbers (float): ECMAScript NumberToString for every finite IEEE-754
      value after base ``float.__float__`` normalization (subclass hooks
      ignored); non-finite numbers raise ValueError
    - numbers (int): decimal digits only for exact integers inside the
      product safe-integer domain [-(2**53-1), 2**53-1]. This is a strict
      accepted-type policy guaranteeing unique lossless integer identity
      across generic ECMAScript consumers — not a claim that every larger
      individual value is unrepresentable as binary64. Exact integers
      outside the domain raise ValueError (e.g. int 2**53); isolated
      binary64 floats such as float(2**53) remain legal via the float path.
      Int subclasses (e.g. IntEnum) are normalized via base ``int.__index__``
      to a plain built-in int before domain checks and digit emission, so
      ``__index__``/``__int__``/comparison/``__str__``/``__repr__``/
      ``__format__`` hooks cannot change the value or bypass rejection.
      Booleans are not integers.
    - strings: JCS form — control/quote/backslash escapes, raw valid
      Unicode; unpaired surrogates raise ValueError. Str subclasses are
      normalized via base ``str.__str__`` so ``__str__``/``__iter__``/
      ``encode`` hooks cannot change emission, key order, or bypass
      surrogate rejection.
    - bools/null: ``true`` / ``false`` / ``null``
    """
    if value is None:
        return "null"
    if value is True:
        return "true"
    if value is False:
        return "false"
    if isinstance(value, str):
        return _canonical_json_string(value)
    if isinstance(value, int) and not isinstance(value, bool):
        # Plain built-in int via base slot: subclass __index__/__int__/
        # comparison hooks must not bypass domain checks or alter digits
        # (Python 3.9 IntEnum str was "Enum.NAME").
        value = int.__index__(value)
        if value < _JS_MIN_SAFE_INTEGER or value > _JS_MAX_SAFE_INTEGER:
            raise ValueError(
                "integers outside the JavaScript safe-integer range "
                f"[{_JS_MIN_SAFE_INTEGER}, {_JS_MAX_SAFE_INTEGER}] "
                "are not permitted in fingerprint JSON")
        return int.__repr__(value)
    if isinstance(value, float):
        return _canonical_json_number(value)
    if isinstance(value, list):
        return "[" + ",".join(
            _canonical_fingerprint_json(v) for v in value) + "]"
    if isinstance(value, dict):
        # Normalize each original key exactly once to a plain built-in str.
        # Distinct str subclasses can override __eq__/__hash__ so two keys
        # coexist while str.__str__ yields the same text; emit the
        # normalized name, look up values via the retained original key,
        # and fail closed on duplicate normalized names.
        items = []  # (normalized_key, original_key)
        seen_normalized = set()
        for k in value.keys():
            if not isinstance(k, str):
                raise TypeError(
                    "fingerprint JSON object keys must be str, "
                    f"got {type(k).__name__}")
            nk = str.__str__(k)
            if nk in seen_normalized:
                raise ValueError(
                    "duplicate fingerprint JSON object key after "
                    f"str normalization: {nk!r}")
            seen_normalized.add(nk)
            items.append((nk, k))
        parts = []
        for nk, orig in sorted(items, key=lambda ik: _utf16_code_unit_key(ik[0])):
            parts.append(
                _canonical_json_string(nk) + ":"
                + _canonical_fingerprint_json(value[orig]))
        return "{" + ",".join(parts) + "}"
    raise TypeError(
        f"fingerprint JSON cannot encode {type(value).__name__}")


def build_fingerprint(provenance: dict) -> dict:
    """Build ``{token, digest, provenance}`` for a provenance dict.

    ``token`` is base64 of the canonical UTF-8 JSON bytes; ``digest`` is
    ``sha256:`` + hex of those same bytes. Verifiers should treat the decoded
    token bytes as authoritative and hash them directly. Re-canonicalizing a
    decoded value tree requires an RFC 8785/JCS direct encoder with an
    IEEE-754 binary64 number model — default Python ``json.loads`` may yield
    ints outside the product integer domain for tokens such as ``1e20``
    (``100000000000000000000``). Project tests that rebuild from token text
    use ``json.loads(text, parse_int=float)``. Out-of-domain inputs raise
    here; existing callers yield no fingerprint (``None`` / skip).
    """
    canonical = _canonical_fingerprint_json(provenance)
    raw = canonical.encode("utf-8")
    return {
        "token": base64.b64encode(raw).decode("ascii"),
        "digest": "sha256:" + hashlib.sha256(raw).hexdigest(),
        "provenance": provenance,
    }
# <<< fingerprint helpers


_BAR_HEADER = b"timestamp,open,high,low,close,volume\n"
_BAR_FLOAT = rb"[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?"
_BAR_CANONICAL_LINE = re.compile(
    rb"([0-9]{13}),(" + _BAR_FLOAT + rb"),(" + _BAR_FLOAT
    + rb"),(" + _BAR_FLOAT + rb"),(" + _BAR_FLOAT + rb"),("
    + _BAR_FLOAT + rb")\n")
# The rows converted at once are the most a reader holds beside the array,
# about 0.2 MiB of Python objects.
_BAR_BULK_SLAB_ROWS = 256
_BAR_ROW = struct.Struct("5dq")  # one BarC, in this host's byte order
_CSV_PIECE = 64 * 1024


_RELEASE_OVERRIDE_TYPES = {
    "initial_capital": "float",
    "commission_value": "float",
    "default_qty_value": "float",
    "pyramiding": "int",
    "slippage": "int",
    "process_orders_on_close": "bool",
    "calc_on_order_fills": "bool",
    "close_entries_rule": "string",
    "default_qty_type": "string",
    "commission_type": "string",
}
_RELEASE_ENUM_WORDS = {
    "close_entries_rule": ("FIFO", "ANY"),
    "default_qty_type": ("fixed", "percent_of_equity", "cash"),
    "commission_type": ("percent", "cash_per_order", "cash_per_contract"),
}


def _release_scalar(value, declared_type):
    if declared_type in ("string", "source", "enum", "unknown"):
        return str(value)
    if declared_type == "bool":
        if type(value) is bool:
            return value
        if value in ("true", "1"):
            return True
        if value in ("false", "0"):
            return False
        raise ValueError("unrepresentable declared boolean")
    scalar = _coerce_scalar(str(value))
    if type(scalar) not in (int, float):
        raise ValueError("unrepresentable declared number")
    if declared_type in ("int", "int64"):
        if type(scalar) is float and not scalar.is_integer():
            raise ValueError("nonintegral declared integer")
        return int(scalar)
    if declared_type in ("float", "double"):
        result = float(scalar)
        if not math.isfinite(result):
            raise ValueError("nonfinite declared float")
        return result
    raise ValueError("unsupported declared scalar type")


# PineScheduler::source_series: the finite native source selector vocabulary.
_RELEASE_SOURCE_SELECTORS = ("open", "high", "low", "close", "volume",
                             "hl2", "hlc3", "ohlc4", "hlcc4")


def _release_settings_receipt(lib, state, checked):
    if not checked or not hasattr(lib, "strategy_get_effective_settings"):
        return None
    try:
        required = ctypes.c_size_t()
        error = ctypes.create_string_buffer(_SETTINGS_ERROR_CAPACITY)
        getter = lib.strategy_get_effective_settings
        if getter(state, None, 0, ctypes.byref(required), error,
                  _SETTINGS_ERROR_CAPACITY) != PF_SETTINGS_BUFFER_TOO_SMALL:
            return None
        if not 0 < required.value <= 16 * 1024 * 1024:
            return None
        buffer = ctypes.create_string_buffer(required.value)
        if getter(state, buffer, required.value, ctypes.byref(required), error,
                  _SETTINGS_ERROR_CAPACITY) != PF_SETTINGS_OK:
            return None
        receipt = json.loads(buffer.value.decode("utf-8"))
        if not isinstance(receipt, dict) or receipt.get("version") != 1:
            return None
        return receipt
    except (AttributeError, TypeError, ValueError, RecursionError):
        return None


def _release_receipt_rows(receipt, section):
    rows = receipt.get(section)
    if not isinstance(rows, list):
        raise ValueError("missing checked settings section")
    result = {}
    for row in rows:
        if not isinstance(row, dict) or not isinstance(row.get("name"), str):
            raise ValueError("malformed checked setting")
        name = row["name"]
        if name in result or type(row.get("supported")) is not bool:
            raise ValueError("ambiguous or malformed checked setting")
        if not all(isinstance(row.get(key), str)
                   for key in ("type", "default", "effective_value")):
            raise ValueError("malformed checked scalar")
        result[name] = row
    return result


def _generated_cpp_sha256(path):
    """The digest of the C++ file the run names. A file that cannot be read raises."""
    if not path:
        return None
    digest = hashlib.sha256()
    with open(path, "rb") as source:
        for piece in iter(lambda: source.read(65536), b""):
            digest.update(piece)
    return digest.hexdigest()


def normalize_release_provenance(provenance, receipt, checked):
    """Normalize only the fresh release document, before its fingerprint."""
    if not checked:
        return untold_settings(provenance, _RELEASE_OVERRIDE_TYPES)
    applied_inputs = provenance["applied"]["inputs"]
    applied_overrides = provenance["applied"]["overrides"]
    # This is the entrypoint's internal run fact, set only by its successful
    # Pine transpile branch. Source contents never establish producer origin.
    producer_source = provenance["codegen"].get("transpiled_from_pine") is True
    if receipt is None or not producer_source and (
            not isinstance(receipt, dict) or type(receipt.get("version")) is not int
            or receipt["version"] != 1):
        raise ValueError("checked settings receipt unavailable")
    input_rows = _release_receipt_rows(receipt, "inputs")
    override_rows = _release_receipt_rows(receipt, "overrides")

    declared = {}
    for name, row in input_rows.items():
        declared_type = ("source" if row.get("kind") == "source"
                         else row["type"])
        scalar_type = ("int" if declared_type == "enum" and row["supported"]
                       else declared_type)
        value = _release_scalar(row["effective_value"], scalar_type)
        # Unsupported means the setter cannot honour an override. Its
        # getter still evaluates the default; metadata can be a placeholder.
        default = (_release_scalar(row["default"], scalar_type)
                   if row["supported"] else value)
        if declared_type == "source" and not (
                value in _RELEASE_SOURCE_SELECTORS and default in _RELEASE_SOURCE_SELECTORS):
            raise ValueError("noncanonical checked source selector")
        if not producer_source and row["supported"] is not True:
            declared[name] = {"type": declared_type, "default": None, "value": None,
                              "resolution": {"status": "unresolved",
                                  "reason": "foreign_unverified_source",
                                  "raw_default": row["default"]}}
            continue
        declared[name] = {"type": declared_type, "default": default,
                          "value": value}
    for name, text in applied_inputs.items():
        # ctypes passes UTF-8 C strings: embedded NUL terminates a key.
        # Keep the raw applied key, but use the native key for its value.
        native_name = name.split("\0", 1)[0]
        if native_name in declared:
            if "resolution" not in declared[native_name]:
                applied_inputs[name] = declared[native_name]["value"]
        else:
            declared[name] = {"type": "unknown", "default": None,
                              "value": str(text)}
    provenance["inputs"] = declared

    for name, declared_type in _RELEASE_OVERRIDE_TYPES.items():
        row = override_rows.get(name)
        if (row is None or row["type"] != declared_type
                or row["supported"] is not True):
            raise ValueError("declared override missing or mistyped in receipt")
        value = _release_scalar(row["effective_value"], declared_type)
        if name in _RELEASE_ENUM_WORDS and value not in _RELEASE_ENUM_WORDS[name]:
            raise ValueError("noncanonical checked strategy enum")
        provenance["strategy"][name] = value
        for raw_name in applied_overrides:
            if raw_name.split("\0", 1)[0] == name:
                applied_overrides[raw_name] = value
    return provenance


# --- The failure line -------------------------------------------------------
#
# Every failure publishes ONE line on the report channel, written by failure_line:
#     {"engine":"pineforge","error":"<text>","code":"<code>","args":{...}}
# "engine" and "error" lead, so the line still starts with
# {"engine":"pineforge","error":" and "error" is the English text, unchanged
# wherever one existed before codes. "code" is a code of the closed vocabulary
# docker/run_failure_codes.json and "args" its typed arguments. The code is the
# engine's (strategy_get_last_error_code / _args), or run_json's own for a
# failure it finds itself (RunFailure): never read from any text. A run failure
# from a library without the code getter prints neither key, so that line is
# the earlier one byte for byte (a consumer keeps its text rules for it).
# report_sink_failed also mirrors reason, high_water_bytes and arena_bytes
# from args at the top level when present, without querying after cleanup.
#
# Caps keep the line well inside the 64 KiB a consumer reads: the text is cut at
# 16 KiB and each string argument at 1 KiB of UTF-8, on a character boundary;
# a line still over 60 KiB (only text that JSON escapes heavily, control
# characters are six bytes each) has its text cut further until it fits, once
# the arguments are dropped when they alone overflow it. A lone surrogate (a
# non-UTF-8 byte Python kept from the command line or a path) is printed as
# U+FFFD, never as an escape such as \udcff that a strict JSON parser rejects.

ERROR_TEXT_MAX = 16 * 1024
ERROR_ARG_TEXT_MAX = 1024
ERROR_LINE_MAX = 60 * 1024
_CODE_RE = re.compile(r"[a-z][a-z0-9_]{2,47}")
_LONE_SURROGATE_RE = re.compile("[\ud800-\udfff]")

# A failed run that reported neither a text nor a code (strategy_last_run_status
# 1 and nothing else): the line's text, with run_json's own
# engine_unclassified_error when the library has the code getter, without a code
# when it has none.
RUN_STATUS_FAILED_TEXT = "the run did not complete and the engine reported no error"


class RunFailure(Exception):
    """A failure run_json reports itself: the line's text, its code, the code's
    typed arguments and the exit status. The arguments are code_args because
    BaseException.args is the exception's own tuple. The code is chosen where
    the failure is raised, never derived from a text."""

    def __init__(self, text, code, code_args=None, *, exit_status=1):
        super().__init__(text)
        self.code = code
        self.code_args = dict(code_args or {})
        self.exit_status = exit_status


class StrategyLibraryError(RunFailure, RuntimeError):
    """The strategy library does not match the harness (a load failure, an ABI
    or a missing export): strategy_library_incompatible."""

    def __init__(self, text, code_args):
        super().__init__(text, "strategy_library_incompatible", code_args)


class _SigtermAbort:
    """Block startup SIGTERM until the native flag-only handler can own it.

    Python callbacks cannot interrupt a ctypes run at a bar boundary. No
    Python signal handler is installed: a pending startup signal stays in the
    kernel until attach(), or is reported before the strategy starts.
    """

    def __init__(self):
        self.lib = None
        self.started = False
        self.mask = (signal.pthread_sigmask(signal.SIG_BLOCK, {signal.SIGTERM})
                     if hasattr(signal, "pthread_sigmask") else None)

    def requested(self):
        if self.lib is not None:
            return bool(self.lib.pf_run_abort_requested_v1())
        return self.mask is not None and signal.SIGTERM in signal.sigpending()

    @staticmethod
    def failure():
        return RunFailure("native run aborted", "run_aborted",
                          {"bars_count": 0, "strategy_started": False})

    def check_before_start(self):
        if self.requested():
            raise self.failure()

    def attach(self, lib):
        self.check_before_start()
        names = ("pf_run_abort_install_sigterm_v1", "pf_run_abort_requested_v1",
                 "pf_run_abort_restore_sigterm_v1")
        present = [hasattr(lib, name) for name in names]
        if not any(present):
            # Libraries predating this opt-in API retain their signal behavior.
            if self.mask is not None:
                signal.pthread_sigmask(signal.SIG_SETMASK, self.mask)
            return
        if not all(present) or self.mask is None:
            raise StrategyLibraryError("the strategy library has an incomplete SIGTERM API",
                                       {"reason": "symbol_missing"})
        for name in names:
            function = getattr(lib, name)
            function.argtypes, function.restype = [], ctypes.c_int
        if lib.pf_run_abort_install_sigterm_v1() != 0:
            raise _engine_invariant("the invocation SIGTERM handler could not be installed")
        self.lib = lib
        signal.pthread_sigmask(signal.SIG_UNBLOCK, {signal.SIGTERM})
        self.check_before_start()

    def begin_call(self):
        self.check_before_start()
        self.started = True

    def close(self):
        if self.mask is None:
            return
        # Keep the native handler through cleanup AND the single report line.
        # Consume blocked repeats before restoring an embedding caller's mask.
        signal.pthread_sigmask(signal.SIG_BLOCK, {signal.SIGTERM})
        if self.lib is not None and self.lib.pf_run_abort_restore_sigterm_v1() != 0:
            raise RuntimeError("the invocation SIGTERM handler could not be restored")
        while signal.SIGTERM in signal.sigpending():
            signal.sigwait({signal.SIGTERM})
        signal.pthread_sigmask(signal.SIG_SETMASK, self.mask)
        self.mask = None


def _cut_utf8(text: str, limit: int) -> str:
    """text cut to at most limit bytes of UTF-8, on a character boundary (a lone
    surrogate counts as its three bytes and survives)."""
    raw = text.encode("utf-8", "surrogatepass")
    if len(raw) <= limit:
        return text
    while limit > 0 and (raw[limit] & 0xC0) == 0x80:  # inside a character
        limit -= 1
    return raw[:limit].decode("utf-8", "surrogatepass")


def _no_surrogates(text: str) -> str:
    """text with every lone surrogate replaced by U+FFFD (three UTF-8 bytes, as
    the surrogate counted), so json.dump never writes an escape such as \\udcff."""
    return _LONE_SURROGATE_RE.sub("\ufffd", text)


def _dump_line(doc: dict) -> str:
    # The writer the failure line has always used: json.dump with these
    # separators and json's default ensure_ascii, so the line is ASCII.
    # Only failure_line calls this helper, with capped diagnostic text/args.
    # Successful reports use _prepare_stream_report; no report rows enter here.
    out = io.StringIO()
    json.dump(doc, out, separators=(",", ":"))
    return out.getvalue()


def failure_line(text, code=None, code_args=None) -> str:
    """The one failure line, newline included. Without a code (a run error from
    a library without strategy_get_last_error_code) it is exactly the earlier
    {"engine":"pineforge","error":"<text>"} line. When the line is over
    ERROR_LINE_MAX, arguments that overflow it on their own are dropped first
    (the code stays), then the text is cut to the longest prefix that fits."""
    full = _no_surrogates(str(text))
    doc = {"engine": "pineforge", "error": _cut_utf8(full, ERROR_TEXT_MAX)}
    mirrors = ("reason", "high_water_bytes", "arena_bytes") if code == "report_sink_failed" else ()
    if code is not None:
        doc["code"] = _noted_code(code)
        doc["args"] = {
            (_no_surrogates(name) if isinstance(name, str) else name):
            (_cut_utf8(_no_surrogates(value), ERROR_ARG_TEXT_MAX)
             if isinstance(value, str) else value)
            for name, value in (code_args or {}).items()}
        doc.update({name: doc["args"][name] for name in mirrors if name in doc["args"]})
        if code == "run_aborted":
            if "bars_count" in doc["args"]:
                doc["bars"] = {"count": doc["args"]["bars_count"]}
            if "strategy_started" in doc["args"]:
                doc["strategy_started"] = doc["args"]["strategy_started"]
        if code == "report_result_invalid":
            # Translate native metric fields at the public wire boundary.
            field = doc["args"].get("field")
            if isinstance(field, str):
                prefix, separator, name = field.rpartition(".")
                if prefix == "metrics.equity":
                    doc["args"]["field"] = prefix + separator + EQUITY_REPORT_KEYS.get(name, name)
    line = _dump_line(doc)
    if len(line) > ERROR_LINE_MAX:
        if code is not None and len(_dump_line({**doc, "error": ""})) > ERROR_LINE_MAX:
            doc["args"] = {}  # arguments no registry could hold: the code stays
            for name in mirrors:
                doc.pop(name, None)
            if code == "run_aborted":
                doc.pop("bars", None)
                doc.pop("strategy_started", None)
        low, high = 0, len(doc["error"].encode("utf-8", "surrogatepass"))
        while low < high:  # the longest cut whose line fits
            mid = (low + high + 1) // 2
            doc["error"] = _cut_utf8(full, mid)
            if len(_dump_line(doc)) <= ERROR_LINE_MAX:
                low = mid
            else:
                high = mid - 1
        doc["error"] = _cut_utf8(full, low)
        line = _dump_line(doc)
    return line + "\n"


def write_failure(text, code=None, code_args=None, *, destination=None) -> None:
    line = failure_line(text, code, code_args)
    _publish_failure(line, destination=destination)


def _c_text(raw) -> str:
    """A const char* result (bytes, or None for NULL) as text."""
    if raw is None:
        return ""
    if isinstance(raw, str):
        return raw
    return bytes(raw).decode("utf-8", "replace")


def _engine_args(raw) -> dict:
    """strategy_get_last_error_args re-parsed: a JSON object whose values are all
    strings, integers, finite numbers, booleans or null; anything else is {}."""
    try:
        doc = json.loads(raw.decode("utf-8") if isinstance(raw, bytes) else raw)
    except (TypeError, ValueError, AttributeError, RecursionError):
        return {}
    if not isinstance(doc, dict):
        return {}
    for value in doc.values():
        if isinstance(value, float) and not math.isfinite(value):
            return {}
        if value is not None and not isinstance(value, (str, int, float)):
            return {}
    return doc


class _WarningText:
    """Read warning objects from pieces of their text, one value at a time.

    Future codes and their argument objects stay as they are. The items of a
    list among the arguments go to a column, each as the report writes it, so
    such a list is never held as a whole. `new_column` gets the number of the
    list, counted from 0.
    """

    def __init__(self, new_column):
        import codecs
        self.new_column, self.lists = new_column, 0
        self.decode = codecs.getincrementaldecoder("utf-8")().decode
        self.scan = json.JSONDecoder().raw_decode
        # Non-finite numbers or excessive nesting must not break report encoding.
        self.encode = json.JSONEncoder(separators=(",", ":"), allow_nan=False).encode
        self.text, self.at, self.ended = "", 0, False
        self.warnings = []
        self.reader = self._read()

    def take(self, piece):
        """Read on with the next piece of the text; None stands for its end."""
        self.text = self.text[self.at:] + self.decode(piece or b"", piece is None)
        self.at, self.ended = 0, piece is None
        next(self.reader, None)

    # In the readers below a bare `yield` waits for the next piece.

    def _next(self):
        """The first character after any space, not taken yet; "" at the end."""
        while True:
            while self.at < len(self.text) and self.text[self.at] in " \t\r\n":
                self.at += 1
            if self.at < len(self.text) or self.ended:
                return self.text[self.at:self.at + 1]
            yield

    def _expect(self, sign):
        if (yield from self._next()) != sign:
            raise ValueError("the text of the run's warnings is not as expected")
        self.at += 1

    def _value(self):
        """Take one whole value."""
        yield from self._next()
        enough = 0
        while True:
            if self.ended or len(self.text) - self.at >= enough:
                try:
                    value, end = self.scan(self.text, self.at)
                except ValueError:
                    if self.ended:
                        raise
                    # Cut by the end of a piece: try again with twice the text.
                    enough = 2 * (len(self.text) - self.at)
                else:
                    # A number can go on in the next piece: "1", "1.", "1e-".
                    if self.ended or len(self.text) - end > 2:
                        self.at = end
                        return value
            yield

    def _each(self, signs, read):
        """Take the items between two brackets; `read` takes one of them."""
        yield from self._expect(signs[0])
        if (yield from self._next()) != signs[1]:
            yield from read()
            while (yield from self._next()) == ",":
                self.at += 1
                yield from read()
        yield from self._expect(signs[1])

    def _object(self, read):
        """Take an object; `read(name)` takes the value of one name."""
        def member():
            if (yield from self._next()) != '"':
                raise ValueError("a name is missing in the text of the run's warnings")
            name = yield from self._value()
            yield from self._expect(":")
            yield from read(name)

        yield from self._each("{}", member)

    def _read(self):
        yield from self._each("[]", self._warning)
        yield from self._expect("")

    def _warning(self):
        if (yield from self._next()) != "{":
            yield from self._value()  # not a warning
            return
        found = {}

        def member(name):
            if name == "args" and (yield from self._next()) == "{":
                found[name] = args = {}
                yield from self._object(lambda name: self._argument(args, name))
            else:
                found[name] = yield from self._value()

        yield from self._object(member)
        if isinstance(found.get("code"), str) and isinstance(found.get("args"), dict):
            self.warnings.append({"args": found["args"], "code": found["code"]})

    def _argument(self, args, name):
        if (yield from self._next()) != "[":
            args[name] = yield from self._value()
            self.encode(args[name])
            return
        args[name] = []

        def item():
            text = self.encode((yield from self._value()))
            if not args[name]:
                args[name] = self.new_column(self.lists)
                self.lists += 1
            args[name].append_ascii(text.encode("ascii"))

        yield from self._each("[]", item)


# int (*write)(void *context, const char *text, uint64_t size)
_WriteWarningsFn = ctypes.CFUNCTYPE(
    ctypes.c_int, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint64)


def _read_warnings(lib, state, new_column) -> list:
    """The run's warnings, read piece by piece where the library hands them out so."""
    write = getattr(lib, "strategy_write_run_warnings_v1", None)
    text, fault = _WarningText(new_column), None

    @_WriteWarningsFn
    def take(context, piece, size):
        nonlocal fault
        try:
            text.take(ctypes.string_at(piece, size))
        except BaseException as error:  # may not pass through the engine
            fault = error
            return 1
        return 0

    status = -1 if write is None else write(state, take, None)
    if fault is not None:
        raise fault
    if status != 0:
        # An older library, or the engine can't read its own file any more.
        text = _WarningText(new_column)
        text.take(lib.strategy_get_run_warnings(state))
    text.take(None)
    return text.warnings


def _engine_warnings(lib, state, new_column) -> list:
    """The run's warnings, or none when their text can't be read."""
    try:
        return _read_warnings(lib, state, new_column)
    except (TypeError, ValueError, RecursionError):
        return []


def engine_failure_code(lib, strat):
    """The engine's (code, args) for the last failure on strat: None when the
    library has no strategy_get_last_error_code, ("", {}) when it recorded no
    failure. A code that is not a code name reads engine_unclassified_error."""
    if not hasattr(lib, "strategy_get_last_error_code"):
        return None
    code = _c_text(lib.strategy_get_last_error_code(strat))
    if not code:
        return "", {}
    if not _CODE_RE.fullmatch(code):
        return "engine_unclassified_error", {}
    args = {}
    if hasattr(lib, "strategy_get_last_error_args"):
        args = _engine_args(lib.strategy_get_last_error_args(strat))
    return code, args


# --- ctypes mirror of <pineforge/pineforge.h> -------------------------

class BarC(ctypes.Structure):
    _fields_ = [
        ("open",      ctypes.c_double),
        ("high",      ctypes.c_double),
        ("low",       ctypes.c_double),
        ("close",     ctypes.c_double),
        ("volume",    ctypes.c_double),
        ("timestamp", ctypes.c_int64),
    ]


class TradeC(ctypes.Structure):
    _fields_ = [
        ("entry_time",   ctypes.c_int64),
        ("exit_time",    ctypes.c_int64),
        ("entry_price",  ctypes.c_double),
        ("exit_price",   ctypes.c_double),
        ("pnl",          ctypes.c_double),
        ("pnl_pct",      ctypes.c_double),
        ("is_long",      ctypes.c_int),
        ("max_runup",    ctypes.c_double),
        ("max_drawdown", ctypes.c_double),
        ("qty",          ctypes.c_double),
        ("commission",      ctypes.c_double),
        ("entry_bar_index", ctypes.c_int32),
        ("exit_bar_index",  ctypes.c_int32),
        ("open_at_end",     ctypes.c_int32),   # ABI v3: range-end close row
        ("entry_commission", ctypes.c_double),
    ]


class TradeStatsC(ctypes.Structure):
    """Mirror of pf_trade_stats_t (ABI v2)."""
    _fields_ = [
        ("num_trades", ctypes.c_int32), ("num_wins", ctypes.c_int32),
        ("num_losses", ctypes.c_int32), ("num_even", ctypes.c_int32),
        ("percent_profitable", ctypes.c_double),
        ("net_profit", ctypes.c_double), ("net_profit_pct", ctypes.c_double),
        ("gross_profit", ctypes.c_double), ("gross_profit_pct", ctypes.c_double),
        ("gross_loss", ctypes.c_double), ("gross_loss_pct", ctypes.c_double),
        ("profit_factor", ctypes.c_double),
        ("avg_trade", ctypes.c_double), ("avg_trade_pct", ctypes.c_double),
        ("avg_win", ctypes.c_double), ("avg_win_pct", ctypes.c_double),
        ("avg_loss", ctypes.c_double), ("avg_loss_pct", ctypes.c_double),
        ("ratio_avg_win_avg_loss", ctypes.c_double),
        ("largest_win", ctypes.c_double), ("largest_win_pct", ctypes.c_double),
        ("largest_loss", ctypes.c_double), ("largest_loss_pct", ctypes.c_double),
        ("commission_paid", ctypes.c_double),
        ("expectancy", ctypes.c_double),
        ("max_consecutive_wins", ctypes.c_int32), ("max_consecutive_losses", ctypes.c_int32),
        ("avg_bars_in_trade", ctypes.c_double), ("avg_bars_in_wins", ctypes.c_double),
        ("avg_bars_in_losses", ctypes.c_double),
    ]


class EquityStatsC(ctypes.Structure):
    """Mirror of pf_equity_stats_t (ABI v2)."""
    _fields_ = [
        ("max_equity_drawdown", ctypes.c_double), ("max_equity_drawdown_pct", ctypes.c_double),
        ("max_equity_runup", ctypes.c_double), ("max_equity_runup_pct", ctypes.c_double),
        ("buy_hold_return", ctypes.c_double), ("buy_hold_return_pct", ctypes.c_double),
        # The C field names. _stats_dict writes these two under their JSON
        # report keys sharpe_tv / sortino_tv (ADR-0001, "Deprecated public
        # spellings"), so the report schema does not change.
        ("sharpe_monthly", ctypes.c_double), ("sortino_monthly", ctypes.c_double),
        ("sharpe_bar", ctypes.c_double), ("sortino_bar", ctypes.c_double),
        ("cagr", ctypes.c_double), ("calmar", ctypes.c_double),
        ("recovery_factor", ctypes.c_double), ("time_in_market_pct", ctypes.c_double),
        ("open_pl", ctypes.c_double),
    ]


class MetricsC(ctypes.Structure):
    """Mirror of pf_metrics_t (ABI v2)."""
    _fields_ = [("all", TradeStatsC), ("longs", TradeStatsC),
                ("shorts", TradeStatsC), ("equity", EquityStatsC)]


class EquityPointC(ctypes.Structure):
    """Mirror of pf_equity_point_t (ABI v2)."""
    _fields_ = [("time_ms", ctypes.c_int64), ("equity", ctypes.c_double),
                ("open_profit", ctypes.c_double)]


class SecurityDiagC(ctypes.Structure):
    _fields_ = [
        ("sec_id",              ctypes.c_int),
        ("feed_count",          ctypes.c_int64),
        ("eval_complete_count", ctypes.c_int64),
        ("eval_partial_count",  ctypes.c_int64),
    ]


class TraceEntryC(ctypes.Structure):
    _fields_ = [
        ("timestamp", ctypes.c_int64),
        ("bar_index", ctypes.c_int32),
        ("name_id",   ctypes.c_int32),
        ("value",     ctypes.c_double),
    ]


class ReportC(ctypes.Structure):
    _fields_ = [
        ("total_trades",                 ctypes.c_int),
        ("trades",                       ctypes.POINTER(TradeC)),
        ("trades_len",                   ctypes.c_int),
        ("net_profit",                   ctypes.c_double),
        ("input_bars_processed",         ctypes.c_int64),
        ("script_bars_processed",        ctypes.c_int64),
        ("security_feeds_total",         ctypes.c_int64),
        ("security_eval_complete_total", ctypes.c_int64),
        ("security_eval_partial_total",  ctypes.c_int64),
        ("magnifier_sub_bars_total",     ctypes.c_int64),
        ("magnifier_sample_ticks_total", ctypes.c_int64),
        ("input_tf_seconds",             ctypes.c_int),
        ("script_tf_seconds",            ctypes.c_int),
        ("script_tf_ratio",              ctypes.c_int),
        ("needs_aggregation",            ctypes.c_int),
        ("bar_magnifier_enabled",        ctypes.c_int),
        ("security_diag",                ctypes.POINTER(SecurityDiagC)),
        ("security_diag_len",            ctypes.c_int),
        ("trace",                        ctypes.POINTER(TraceEntryC)),
        ("trace_len",                    ctypes.c_int),
        ("trace_names",                  ctypes.POINTER(ctypes.c_char_p)),
        ("trace_names_len",              ctypes.c_int),
        ("metrics",                      MetricsC),
        ("equity_curve",                 ctypes.POINTER(EquityPointC)),
        ("equity_curve_len",             ctypes.c_int64),  # int64, NOT c_int
        ("broker_state_hash",            ctypes.POINTER(ctypes.c_uint64)),
        ("broker_state_hash_len",        ctypes.c_int64),
    ]


class OutputEventC(ctypes.Structure):
    """Mirror of pf_output_event_v1_t (strategy_outputs_event_get)."""
    _fields_ = [
        ("struct_version", ctypes.c_uint32),
        ("size",           ctypes.c_uint32),
        ("sequence",       ctypes.c_uint64),
        ("output_index",   ctypes.c_int32),
        ("bar_index",      ctypes.c_int32),
        ("bar_open_ms",    ctypes.c_int64),
        ("bar_close_ms",   ctypes.c_int64),
        ("ordinal_in_bar", ctypes.c_uint32),
        ("phase",          ctypes.c_uint32),
        ("confirmed",      ctypes.c_uint32),
        ("reserved0",      ctypes.c_uint32),
        ("value",          ctypes.c_double),
        ("message_hash64", ctypes.c_uint64),
        ("message",        ctypes.c_char_p),
    ]


class PfVersionC(ctypes.Structure):
    """Mirror of pf_version_t (returned by value from pf_version_get)."""
    _fields_ = [("major", ctypes.c_int), ("minor", ctypes.c_int),
                ("patch", ctypes.c_int), ("commit_sha", ctypes.c_char_p)]


def engine_version(lib: ctypes.CDLL) -> dict:
    """Read engine version+sha from the .so (whole-archive exports). The
    fields are hasattr-guarded so an older .so degrades to blanks."""
    eng = {"version_string": "", "major": None, "minor": None,
           "patch": None, "commit_sha": ""}
    if hasattr(lib, "pf_version_string"):
        lib.pf_version_string.restype = ctypes.c_char_p
        s = lib.pf_version_string()
        eng["version_string"] = s.decode("utf-8", "replace") if s else ""
    if hasattr(lib, "pf_version_get"):
        lib.pf_version_get.restype = PfVersionC
        v = lib.pf_version_get()
        eng["major"], eng["minor"], eng["patch"] = int(v.major), int(v.minor), int(v.patch)
        eng["commit_sha"] = v.commit_sha.decode("utf-8", "replace") if v.commit_sha else ""
    return eng


# pf_report_t is CALLER-allocated: growth can make a mismatched .so write
# past (or short of) our ReportC buffer. Check the module stamp up front.
# v4 added the live accessors and broker_state_hash after equity_curve_len.
# v5 requires rebuilt 1.8.0 modules. v6 appends limit_fill_penetration_ticks
# to pf_native_run_spec_v1 in 1.15.0. Neither grows the C report/trade layouts.
# v10 (2.0.0): the order machine, the native margin call notice and the pending
# order mirror.
EXPECTED_PF_ABI = 10  # ABI 10, 2.0.0: order machine, native margin notice, pending order mirror.


def check_abi(lib: ctypes.CDLL) -> None:
    try:
        lib.pf_abi_version.restype = ctypes.c_int
        abi = lib.pf_abi_version()
    except AttributeError:
        raise StrategyLibraryError(
            "strategy .so predates pf_abi_version (ABI v1); rebuild it against "
            "the current pineforge runtime (pf_report_t grew).",
            {"reason": "abi_missing"}) from None
    if abi != EXPECTED_PF_ABI:
        raise StrategyLibraryError(
            f"pineforge ABI mismatch: .so reports {abi}, harness expects {EXPECTED_PF_ABI}: the strategy's library was "
            "built with another version of PineForge than this program. Compile the script again with this version",
            {"reason": "abi_mismatch", "abi": int(abi)})


# --- helpers ----------------------------------------------------------

class ChartBarsError(RunFailure, ValueError):
    """An --ohlcv tape the harness cannot read: chart_bars_unreadable{reason}."""

    def __init__(self, text, reason):
        super().__init__(text, "chart_bars_unreadable", {"reason": reason})


def _bars_unreadable(text: str, reason: str) -> ChartBarsError:
    return ChartBarsError(text, reason)


def _bar_bulk_layout_matches() -> bool:
    return (
        sys.byteorder == "little"
        and ctypes.sizeof(BarC) == _SOURCE_FEED_RECORD.size
        and [getattr(BarC, name).offset for name in (
            "open", "high", "low", "close", "volume", "timestamp"
        )] == [0, 8, 16, 24, 32, 40]
    )


class _CsvFile(io.RawIOBase):
    """An open CSV file, read in pieces and never kept as a whole.

    count() reads a file once ahead, so its array gets the right size at once.
    A pipe can be read only once: its row count stays 0 and its array grows.
    """

    def __init__(self, file, sha256=None, tf=""):
        self.file, self.sha256, self.tf = file, sha256, tf  # tf: the timeframe of its rows, as the run was told
        self.again = file.seekable()
        self.first = True
        self.size = self.rows = 0
        self.last = b""

    def readable(self):
        return True

    def readinto(self, buffer):
        # Fill the buffer, so a pipe is decoded in the same steps as a file.
        view, used = memoryview(buffer), 0
        while used < len(view) and (got := self.file.readinto(view[used:])):
            used += got
        if self.first:
            self.size += used
            if self.sha256 is not None:
                self.sha256.update(view[:used])
        return used

    def count(self):
        """Count the rows behind the header: the lines that are not blank. Line
        ends between quotes make the count too high, never too low."""
        if not self.again:
            return
        lines, self.last = 0, b"\n"
        while piece := self.read(_CSV_PIECE):
            found = piece.splitlines()
            lines += len(found) - found.count(b"")
            if found[0] and self.last not in b"\r\n":
                lines -= 1  # the rest of a line counted with the piece before
            self.last = piece[-1:]
        self.rows, self.first = max(lines - 1, 0), False

    def text(self, encoding):
        if self.again:
            self.file.seek(0)
        return io.TextIOWrapper(io.BufferedReader(self), newline="", encoding=encoding)


class _Records:
    """The one array a reader fills. It starts with room for the rows counted
    ahead; a pipe's array grows with its rows."""

    def __init__(self, kind, room):
        self.kind, self.size, self.count = kind, ctypes.sizeof(kind), 0
        self.data = bytearray(room * self.size)

    def add(self, data):
        at = self.count * self.size
        self.data[at:at + len(data)] = data
        self.count += len(data) // self.size

    def array(self):
        """A ctypes view of the records, not a copy."""
        del self.data[self.count * self.size:]
        return (self.kind * self.count).from_buffer(self.data)


def _canonical_lines(source):
    """Each canonical line from here on, up to the first text that is none."""
    text = b""
    # A line that goes on for 1 MiB is not one.
    while len(text) < 16 * _CSV_PIECE and (piece := source.read(_CSV_PIECE)):
        text += piece
        used = 0
        for match in _BAR_CANONICAL_LINE.finditer(text):
            if match.start() != used:
                return
            used = match.end()
            yield match
        text = text[used:]
        if b"\n" in text:
            return


def _pack_bar_bulk_slab(matches):
    columns = tuple(zip(*matches))
    float_columns = []
    for raw_values in columns[1:]:
        # Apply float to exactly the same ASCII as DictReader. Check the
        # length envelope and finiteness by column, without a Python cell loop.
        values = list(map(float, raw_values))
        if max(map(len, raw_values)) > 24 or not all(map(math.isfinite, values)):
            return None
        # Only a zero can require a sign check, including negative underflow.
        if 0.0 in values and any(
                (value == 0.0 and raw.startswith(b"-"))
                for raw, value in zip(raw_values, values)):
            return None
        float_columns.append(values)
    rows = zip(*float_columns, map(int, columns[0]))
    return struct.pack("<" + "5dq" * len(matches), *chain.from_iterable(rows))


def _load_bars_bulk(source: _CsvFile):
    # The line grammar requires LF. Decline a partial final line before
    # converting any earlier slabs that DictReader would have to replay, and
    # a pipe, which can't be replayed.
    if not _bar_bulk_layout_matches() or source.last != b"\n":
        return None
    source.file.seek(0)
    if source.read(len(_BAR_HEADER)) != _BAR_HEADER:
        return None
    body = range(len(_BAR_HEADER), source.size)
    rows = _TimedBars(source.rows, source.tf)
    hasher = _new_source_feed_hasher()
    batch = []
    cursor = 0
    for match in _canonical_lines(source):
        batch.append(match.groups())
        cursor += match.end() - match.start()
        if len(batch) == _BAR_BULK_SLAB_ROWS:
            slab = _pack_bar_bulk_slab(batch)
            if slab is None:
                return None
            rows.add(slab)
            hasher.update(slab)
            batch.clear()
    if cursor != len(body):
        return None
    if batch:
        slab = _pack_bar_bulk_slab(batch)
        if slab is None:
            return None
        rows.add(slab)
        hasher.update(slab)
    return None if rows.units.wrong() else (rows.array(), rows.count, hasher.hexdigest())


def _aux_timestamp(cell: str) -> int:
    # Match the host's signed decimal millisecond parser, including beyond 2**53.
    if cell is None or not re.fullmatch(r"[+-]?[0-9]+", cell.strip()):
        raise ValueError("invalid auxiliary timestamp")
    stamp = int(cell)
    if not -(2**63) <= stamp < 2**63:
        raise ValueError("auxiliary timestamp outside signed 64-bit range")
    return stamp


_BAR_NAMES = ("open", "high", "low", "close", "volume", "timestamp", "time_close")
_TIME_DATE = re.compile(r"[0-9]{4}-[0-9]{2}-[0-9]{2}")
_TIME_OF_DATE = re.compile(r"[T ]([0-9]{2}):([0-9]{2}):([0-9]{2})(?:Z|([+-])([0-9]{2}):([0-9]{2}))")


class _BadTime(ValueError):
    """A cell of a `time` column that gives no open time; the text says why."""


def _time_reader(whole):
    """What gives the open time, in milliseconds, of a cell of a `time` column: whole seconds,
    read by `whole`, or a date with a time and an offset such as 2024-01-02T09:30:00-05:00.
    The first row says which of the two the column holds."""
    dated = None

    def read(cell):
        nonlocal dated
        text = (cell or "").strip(" \t\r\n\v\f")
        date = _TIME_DATE.match(text) is not None
        why = _no_open_time(text)
        if why:
            raise _BadTime(f"time is {why}; export the file with UNIX timestamp")
        if dated is not None and dated != date:
            raise _BadTime("time is not a date with a time and an offset, as in the first row"
                           if dated else "time is not whole seconds, as in the first row")
        dated = date
        if not date:
            seconds = whole(text)
            if abs(seconds) >= 10**11:  # twelve digits or more are no seconds
                raise _BadTime("a column named time holds seconds; "
                               "milliseconds belong in a column named timestamp")
            return seconds * 1000
        match = _TIME_OF_DATE.fullmatch(text, 10)
        if match:
            hours, minutes = int(match[5] or 0), int(match[6] or 0)
            if hours <= 23 and minutes <= 59:
                with suppress(ValueError):  # there is no such day or hour
                    at = datetime(int(text[:4]), int(text[5:7]), int(text[8:10]),
                                  int(match[1]), int(match[2]), int(match[3]), tzinfo=timezone.utc)
                    ahead = (hours * 60 + minutes) * 60
                    return (int(at.timestamp()) - (-ahead if match[4] == "-" else ahead)) * 1000
        raise _BadTime("time is not a date with a time and an offset, "
                       "such as 2024-01-02T09:30:00-05:00")

    return read


def _price_columns(header, whole):
    """How the rows of a price file are read: the header's own spelling for each of our names,
    and what gives the open time of a cell in milliseconds.

    A file with `timestamp`, and one with neither, is read by our names and its open time by
    `whole`. One with `time` and no `timestamp` is TradingView's: `time` is the open time of
    each bar. Its other names count in any capitals; the name as we write it goes before other
    spellings, and of equals the last counts."""
    columns = {name: name for name in _BAR_NAMES}
    if "timestamp" not in header:
        # TradingView's file may begin with a byte-order mark.
        spelt = [(own if at else own.removeprefix("\ufeff"), own) for at, own in enumerate(header)]
        exact = dict(spelt)
        if "time" in exact:
            loose = {title.lower(): own for title, own in spelt}
            for name in _BAR_NAMES:
                columns[name] = exact.get(name, loose.get(name, name))
            columns["timestamp"] = exact["time"]
            return columns, _time_reader(whole)
    return columns, whole


def _load_bars_legacy(csv_path: Path, source: _CsvFile, *, auxiliary=False):
    """The original DictReader path; each row goes straight into the one array."""
    option = "--aux-security-feed" if auxiliary else "--ohlcv"
    encoding = "utf-8-sig"  # some programs write a byte order mark in front of the names
    timestamp = _aux_timestamp if auxiliary else int
    rows = _Records(BarC, source.rows)
    feed_hasher = _new_source_feed_hasher()
    try:
        with source.text(encoding) as f:
            reader = _price_rows(f, lambda why: _bars_unreadable(f"{option}: {csv_path}{why}", "value"), tf=source.tf)
            columns, opened = _price_columns(reader.fieldnames or [], timestamp)
            for row in reader:
                try:
                    parsed = (
                        float(row[columns["open"]]),
                        float(row[columns["high"]]),
                        float(row[columns["low"]]),
                        float(row[columns["close"]]),
                        float((row.get(columns["volume"]) or "").strip() or "nan"),
                        opened(row[columns["timestamp"]]),
                    )
                except KeyError as e:
                    raise _bars_unreadable(
                        f"{option}: {csv_path}: no column {e.args[0]}", "columns") from None
                except _BadTime as e:
                    raise _bars_unreadable(
                        f"{option}: {csv_path} line {reader.line_num}: {e}", "value") from None
                except (TypeError, ValueError):
                    raise _bars_unreadable(
                        f"{option}: {csv_path} line {reader.line_num}: not a number",
                        "value") from None
                _update_source_feed_hash(feed_hasher, parsed)
                rows.add(_BAR_ROW.pack(*parsed))
    except OSError as e:
        raise _bars_unreadable(f"{option}: {csv_path}: {e.strerror or e}", "io") from None
    except (UnicodeDecodeError, csv.Error) as e:
        raise _bars_unreadable(f"{option}: {csv_path}: not a UTF-8 CSV ({e})", "value") from None
    finally:
        # A refusal still takes the rest of a pipe, so its writer can finish.
        while not source.again and source.file.read(_CSV_PIECE):
            pass
    return rows.array(), rows.count, feed_hasher.hexdigest()


def load_bars(csv_path: Path, so_path: Path | None = None, tf: str = "") -> tuple[ctypes.Array, int, str]:
    """Load the source tape and return bars, count, and canonical hash. The library
    at so_path reads it. What it leaves goes the bounded packed path if it is canonical
    ASCII, else it is replayed through the unchanged DictReader/conversion contract. tf: the timeframe, if told."""
    try:
        with _open_bars(csv_path) as file:
            # The library is only asked for its reader here. What is wrong with it is
            # said when the run loads it.
            return _read_csv_file(csv_path, file, _reading_library(so_path), tf=tf)[1]
    except OSError as error:
        raise _bars_unreadable(
            f"--ohlcv: {csv_path}: {error.strerror or error}", "io") from None


class _MappedBars(dict):
    """Own the maps and their only durable ctypes views, released in that order.

    The mapping itself is the chart/feed record so exception tracebacks cannot
    retain a second array reference in a loader's local variables. Callers must
    not retain a borrowed array beyond close(); main owns these with ExitStack.
    """

    def __init__(self):
        super().__init__(bars=None, close_ms=None)
        self.maps = []

    def close(self):
        self["bars"] = self["close_ms"] = None
        for mm in reversed(self.maps):
            with suppress(BufferError):  # a failure on its way out still holds the rows
                mm.close()
        self.maps.clear()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()


def _map_bar_file(path, owner, *, feed=False, close_count=None):
    """Check fstat before mmap; the read-only descriptor never permits file writes."""
    import pf_bars

    reason = "close_file" if close_count is not None else "feed_unreadable" if feed else "io"
    fd = None
    try:
        fd = os.open(path, os.O_RDONLY | getattr(os, "O_NONBLOCK", 0))
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode):
            raise pf_bars.BarsError(f"binary bars: {path}: not a regular file", reason, feed=feed)
        if close_count is None:
            count = pf_bars.bar_count(info.st_size, feed=feed)
        else:
            pf_bars.check_close_size(info.st_size, close_count)
            count = close_count
        mm = mmap.mmap(fd, 0, access=mmap.ACCESS_COPY)
        owner.maps.append(mm)
        if hasattr(mm, "madvise") and hasattr(mmap, "MADV_SEQUENTIAL"):
            try:
                mm.madvise(mmap.MADV_SEQUENTIAL)
            except OSError:
                pass  # an advisory hint, never a prerequisite to read the file
        return mm, count
    except (OSError, ValueError) as error:
        if isinstance(error, pf_bars.BarsError):
            raise
        raise pf_bars.BarsError(f"binary bars: {path}: {error}", reason, feed=feed) from None
    finally:
        if fd is not None:
            os.close(fd)


def _scan_bar_maps(mm, close_map, *, feed, verify_bin, own=False):
    """One bounded pass: canonical identity, optional digests, row checks/order.

    memoryview slices go straight to hashlib; no bytes/list/ctypes copy of the
    whole tape is made. The bar-aligned chunks stay below 128 KiB. Feed identity
    interleaves the exact bar and close bytes, including volume NaN signs.
    own: one of the chart's own feeds. The last answer says whether a close doesn't fit there.
    """
    import pf_bars

    source = hashlib.sha256(pf_bars.SYMBOL_VALUES_PREFIX if feed else pf_bars.SOURCE_VALUES_PREFIX)
    plain = hashlib.sha256() if verify_bin == "full" else None
    close_hash = hashlib.sha256() if feed and verify_bin == "full" else None
    previous = previous_close = None
    # Feeds retain CSV precedence: every first-pass value/range check precedes
    # the first order/close defect, without retaining rows or rescanning them.
    pending, beside = None, False
    chunk_size = pf_bars.BUFFER_SIZE // 8 // pf_bars.BAR_RECORD.size * pf_bars.BAR_RECORD.size
    with memoryview(mm) as view, ExitStack() as views:
        closes = views.enter_context(memoryview(close_map)) if feed else None
        for start in range(0, len(view), chunk_size):
            end = min(start + chunk_size, len(view))
            with view[start:end] as chunk:
                if plain is not None:
                    plain.update(chunk)
                if not feed:
                    source.update(chunk)
                elif close_hash is not None:
                    with closes[start // 48 * 8:end // 48 * 8] as close_chunk:
                        close_hash.update(close_chunk)
                for offset in range(start, end, 48) if feed else _bars_to_check(chunk, start, end, previous):
                    o, h, l, c, volume, timestamp = pf_bars.BAR_RECORD.unpack_from(view, offset)
                    if (not all(math.isfinite(x) for x in (o, h, l, c))
                            or volume < 0 or math.isinf(volume)):
                        raise pf_bars.BarsError("binary bars: prices must be finite and volume nonnegative or NaN",
                                                "feed_value_invalid" if feed else "value", feed=feed)
                    if not feed:
                        pf_bars.check_order(previous, timestamp)
                    else:
                        close_offset = offset // 48 * 8
                        close = pf_bars.CLOSE_RECORD.unpack_from(closes, close_offset)[0]
                        if abs(timestamp) > pf_bars.STAMP_MAX or abs(close) > pf_bars.STAMP_MAX:
                            raise pf_bars.BarsError("binary bars: time outside the safe integer range",
                                                    "feed_time_out_of_range", feed=True)
                        if previous is not None and pending is None:
                            if timestamp <= previous:
                                pending = "feed_not_increasing"
                            elif previous_close <= previous or previous_close > timestamp:
                                beside, pending = True, None if own else "feed_close_time_invalid"
                        previous_close = close
                        with view[offset:offset + 48] as bar_bytes, closes[close_offset:close_offset + 8] as close_bytes:
                            source.update(bar_bytes)
                            source.update(close_bytes)
                    previous = timestamp
    if feed:
        if pending is not None:
            raise pf_bars.BarsError("binary bars: invalid timestamp/close order", pending, feed=True)
        if previous_close <= previous:
            beside = True
            if not own:
                raise pf_bars.BarsError("binary bars: close must be after open", "feed_close_time_invalid", feed=True)
    return (source.hexdigest(), plain.hexdigest() if plain else None, close_hash.hexdigest() if close_hash else None,
            beside)


def load_bars_bin(path: Path, *, verify_bin="full", feed=False, own=""):
    """Map a committed pf_bar_t/v1 generation; use as a context manager.

    full checks both digests; sidecar checks metadata only. Both modes scan
    values/order and compute the existing provenance identity in O(1) heap.
    A malformed zero-byte binary is refused empty; a legitimate zero-bar feed
    remains a header-only CSV (QC1a), never a zero-record mapping.
    own: the timeframe of one of the chart's own feeds (_load_symbol_feed).
    """
    import pf_bars

    if verify_bin not in ("full", "sidecar"):
        raise _request_invalid("--verify-bin must be full or sidecar", "verify_bin")
    owner = _MappedBars()
    try:
        if sys.byteorder != "little" or ctypes.sizeof(BarC) != pf_bars.BAR_RECORD.size:
            raise pf_bars.BarsError("binary bars require a little-endian pf_bar_t/v1 host",
                                    "feed_value_invalid" if feed else "value", feed=feed)
        mm, count = _map_bar_file(path, owner, feed=feed)
        metadata = pf_bars.read_sidecar(pf_bars.sidecar_path(path), feed=feed)
        first_ts = pf_bars.CLOSE_RECORD.unpack_from(mm, 40)[0]
        last_ts = pf_bars.CLOSE_RECORD.unpack_from(mm, 48 * (count - 1) + 40)[0]
        pf_bars.check_sidecar(metadata, count=count, first_ts=first_ts, last_ts=last_ts, feed=feed)
        close_map = _map_bar_file(pf_bars.close_path(path), owner, feed=True, close_count=count)[0] if feed else None
        source, digest, close_digest, beside = _scan_bar_maps(mm, close_map, feed=feed, verify_bin=verify_bin,
                                                              own=bool(own))
        if beside and (why := pf_bars.other_timeframe(mm, own)):
            raise pf_bars.BarsError(f"binary bars: {path}: {why}", "feed_close_time_invalid", feed=True)
        pf_bars.check_sidecar(metadata, count=count, first_ts=first_ts, last_ts=last_ts,
                              sha256=digest, close_sha256=close_digest, feed=feed)
        pf_bars.check_stamps(mm, metadata["tf"], f"binary bars: {path}", feed=feed)
        owner.update(n=count, source_values_sha256=source, record={
            "bars": count, "source_values_sha256": source, "first_ts": first_ts, "last_ts": last_ts})
        # Only construct exported buffers after every refusal check has passed.
        owner["bars"] = (BarC * count).from_buffer(mm)
        if feed:
            owner["close_ms"] = (ctypes.c_int64 * count).from_buffer(close_map)
        return owner
    except BaseException as error:
        owner.close()
        if isinstance(error, pf_bars.BarsError):
            raise (SymbolFeedsError if feed else ChartBarsError)(str(error), error.code_args["reason"]) from None
        raise


# The exports every run calls; a library without one is
# strategy_library_incompatible{reason: symbol_missing, missing: <name>}.
_REQUIRED_EXPORTS = ("strategy_create", "strategy_set_input", "strategy_set_override",
                     "run_backtest_full", "strategy_free", "report_free")


def load_strategy(so_path: Path) -> ctypes.CDLL:
    try:
        lib = ctypes.CDLL(_strategy_load_path(so_path))
    except OSError as e:
        raise StrategyLibraryError(f"cannot load the strategy library: {e}",
                                   {"reason": "load_failed"}) from None
    check_abi(lib)
    for name in _REQUIRED_EXPORTS:
        if not hasattr(lib, name):
            raise StrategyLibraryError(f"the strategy library has no {name}",
                                       {"reason": "symbol_missing", "missing": name})

    lib.strategy_create.argtypes = [ctypes.c_char_p]
    lib.strategy_create.restype  = ctypes.c_void_p

    lib.strategy_set_input.argtypes    = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p]
    lib.strategy_set_override.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p]

    lib.run_backtest_full.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(BarC), ctypes.c_int,
        ctypes.c_char_p, ctypes.c_char_p,
        ctypes.c_int, ctypes.c_int, ctypes.c_int,
        ctypes.POINTER(ReportC),
    ]
    lib.run_backtest_full.restype = None

    for name in ("strategy_net_profit_sum", "strategy_report_pointvalue"):
        if hasattr(lib, name):
            getattr(lib, name).argtypes = [ctypes.c_void_p]
            getattr(lib, name).restype = ctypes.c_double
    if hasattr(lib, "strategy_set_report_replay_v1"):
        lib.strategy_set_report_replay_v1.argtypes = [
            ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p]
        lib.strategy_set_report_replay_v1.restype = ctypes.c_int

    _bind_scratch_tables(lib)  # optional unless the host selects the jailed profile
    _bind_cache_policy(lib)

    if hasattr(lib, "strategy_get_last_error"):
        lib.strategy_get_last_error.argtypes = [ctypes.c_void_p]
        lib.strategy_get_last_error.restype  = ctypes.c_char_p
    # The failure's code and arguments (engine 1.4.0+), and whether the last
    # run completed (ABI v4). hasattr-guarded: an older library has none.
    for _n in ("strategy_get_last_error_code", "strategy_get_last_error_args"):
        if hasattr(lib, _n):
            getattr(lib, _n).argtypes = [ctypes.c_void_p]
            getattr(lib, _n).restype = ctypes.c_char_p
    if hasattr(lib, "strategy_get_run_warnings"):
        lib.strategy_get_run_warnings.argtypes = [ctypes.c_void_p]
        lib.strategy_get_run_warnings.restype = ctypes.c_char_p
    if hasattr(lib, "strategy_write_run_warnings_v1"):
        lib.strategy_write_run_warnings_v1.argtypes = [
            ctypes.c_void_p, _WriteWarningsFn, ctypes.c_void_p]
        lib.strategy_write_run_warnings_v1.restype = ctypes.c_int
    if hasattr(lib, "strategy_last_run_status"):
        lib.strategy_last_run_status.argtypes = [ctypes.c_void_p]
        lib.strategy_last_run_status.restype = ctypes.c_int
    if hasattr(lib, "strategy_closed_trade_entry_incarnation"):
        lib.strategy_closed_trade_entry_incarnation.argtypes = [
            ctypes.c_void_p, ctypes.c_int]
        lib.strategy_closed_trade_entry_incarnation.restype = ctypes.c_uint64
    # The checked settings API of a generated strategy (docs/checked-settings.md),
    # used when present (see uses_checked_settings).
    if hasattr(lib, "strategy_settings_api_version"):
        lib.strategy_settings_api_version.argtypes = []
        lib.strategy_settings_api_version.restype = ctypes.c_uint32
    if hasattr(lib, "strategy_create_checked"):
        lib.strategy_create_checked.argtypes = [
            ctypes.c_char_p, ctypes.POINTER(ctypes.c_void_p), ctypes.c_char_p, ctypes.c_size_t]
        lib.strategy_create_checked.restype = ctypes.c_int
    for _n in ("strategy_set_input_checked", "strategy_set_override_checked"):
        if hasattr(lib, _n):
            getattr(lib, _n).argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p,
                                         ctypes.c_char_p, ctypes.c_size_t]
            getattr(lib, _n).restype = ctypes.c_int
    if hasattr(lib, "strategy_get_effective_settings"):
        lib.strategy_get_effective_settings.argtypes = [
            ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t),
            ctypes.c_char_p, ctypes.c_size_t]
        lib.strategy_get_effective_settings.restype = ctypes.c_int

    # syminfo setters — declare argtypes so ctypes does not default the float
    # args to c_int (which would truncate mintick=0.5 to 0). Guarded with
    # hasattr in case an older strategy.so predates these symbols.
    for _n in ("strategy_set_syminfo_mintick", "strategy_set_syminfo_pointvalue"):
        if hasattr(lib, _n):
            getattr(lib, _n).argtypes = [ctypes.c_void_p, ctypes.c_double]
    # The price-banded tick table (syminfo.variable_tick_size): thresholds, ticks, count.
    if hasattr(lib, "strategy_set_syminfo_tick_table"):
        lib.strategy_set_syminfo_tick_table.argtypes = [
            ctypes.c_void_p, ctypes.POINTER(ctypes.c_double),
            ctypes.POINTER(ctypes.c_double), ctypes.c_int]
        lib.strategy_set_syminfo_tick_table.restype = ctypes.c_int
    # The rates between two currencies (syminfo.currency_rates): from, to, times, rates, count.
    if hasattr(lib, "strategy_set_currency_rate_series"):
        lib.strategy_set_currency_rate_series.argtypes = [
            ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p,
            ctypes.POINTER(ctypes.c_int64), ctypes.POINTER(ctypes.c_double), ctypes.c_int64]
        lib.strategy_set_currency_rate_series.restype = ctypes.c_int
    for _n in ("strategy_set_syminfo_timezone", "strategy_set_syminfo_session",
               "strategy_set_syminfo_type"):
        if hasattr(lib, _n):
            getattr(lib, _n).argtypes = [ctypes.c_void_p, ctypes.c_char_p]
            getattr(lib, _n).restype = None
    if hasattr(lib, "strategy_set_syminfo_string"):
        lib.strategy_set_syminfo_string.argtypes = [
            ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p]
        lib.strategy_set_syminfo_string.restype = ctypes.c_int
    if hasattr(lib, "strategy_add_syminfo_session_correction"):
        lib.strategy_add_syminfo_session_correction.argtypes = [
            ctypes.c_void_p, ctypes.c_int32, ctypes.c_char_p]
        lib.strategy_add_syminfo_session_correction.restype = ctypes.c_int
    if hasattr(lib, "strategy_add_syminfo_session_holiday"):
        lib.strategy_add_syminfo_session_holiday.argtypes = [ctypes.c_void_p, ctypes.c_int32]
        lib.strategy_add_syminfo_session_holiday.restype = ctypes.c_int
    if hasattr(lib, "strategy_set_syminfo_metadata"):
        lib.strategy_set_syminfo_metadata.argtypes = [
            ctypes.c_void_p, ctypes.c_char_p, ctypes.c_double]
        lib.strategy_set_syminfo_metadata.restype = None
    for name in ("strategy_set_aux_security_feed", "strategy_set_aux_security_feed_borrowed_v1"):
        if hasattr(lib, name):
            setter = getattr(lib, name)
            setter.argtypes = [
                ctypes.c_void_p, ctypes.POINTER(BarC), ctypes.c_int, ctypes.c_char_p]
            setter.restype = ctypes.c_int
    # Optional request feeds. install_symbol_feeds checks just the exports
    # needed by the index. The chart's own bars are always copied.
    if hasattr(lib, "strategy_set_native_security_feed"):
        lib.strategy_set_native_security_feed.argtypes = [
            ctypes.c_void_p, ctypes.c_char_p, ctypes.POINTER(BarC), ctypes.c_int]
        lib.strategy_set_native_security_feed.restype = ctypes.c_int
    for name in ("strategy_set_symbol_feed", "strategy_set_symbol_feed_borrowed_v1"):
        if hasattr(lib, name):
            setter = getattr(lib, name)
            setter.argtypes = [
                ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p,
                ctypes.POINTER(BarC), ctypes.POINTER(ctypes.c_int64), ctypes.c_int]
            setter.restype = ctypes.c_int
    if hasattr(lib, "strategy_set_symbol_facts"):
        lib.strategy_set_symbol_facts.argtypes = [
            ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_char_p]
        lib.strategy_set_symbol_facts.restype = ctypes.c_int

    # Validation-parity setters mirrored from scripts/run_strategy.py. All
    # hasattr-guarded: trade_start_time + chart_timezone are runtime PF exports;
    # magnifier_volume_weighted is a PER-STRATEGY codegen symbol (may be absent
    # on a .so that didn't emit it) — never call it unconditionally.
    if hasattr(lib, "strategy_set_trade_start_time"):
        lib.strategy_set_trade_start_time.argtypes = [ctypes.c_void_p, ctypes.c_int64]
        lib.strategy_set_trade_start_time.restype = None
    if hasattr(lib, "strategy_set_chart_timezone"):
        lib.strategy_set_chart_timezone.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
        lib.strategy_set_chart_timezone.restype = None
    if hasattr(lib, "strategy_set_magnifier_volume_weighted"):
        lib.strategy_set_magnifier_volume_weighted.argtypes = [ctypes.c_void_p, ctypes.c_int]
        lib.strategy_set_magnifier_volume_weighted.restype = None

    # Recorded outputs (--outputs). The readers are runtime exports of every
    # library built on an engine that has them; the manifest and the version
    # are a recording library's own. All hasattr-guarded: require_outputs
    # refuses --outputs by name on a library that lacks them.
    _bind_outputs(lib)
    _bind_report_sink(lib)
    _bind_metrics_streaming(lib)
    lib.strategy_free.argtypes = [ctypes.c_void_p]
    lib.report_free.argtypes   = [ctypes.POINTER(ReportC)]
    return lib


class CachePolicyEntryC(ctypes.Structure):
    """Native C alignment; mirrors pf_cache_policy_entry_v1."""
    _fields_ = [("kind", ctypes.c_uint32),
                ("reserved", ctypes.c_uint32),
                ("capacity_bytes", ctypes.c_uint64)]


class CachePolicyC(ctypes.Structure):
    """Caller-owned descriptor; the runtime copies entries during the setter."""
    _fields_ = [("struct_size", ctypes.c_uint32),
                ("version", ctypes.c_uint32),
                ("entry_count", ctypes.c_uint64),
                ("entries", ctypes.POINTER(CachePolicyEntryC)),
                ("reserved", ctypes.c_uint32 * 2)]


def _bind_cache_policy(lib) -> None:
    if hasattr(lib, "strategy_set_cache_policy_v1"):
        lib.strategy_set_cache_policy_v1.argtypes = [
            ctypes.c_void_p, ctypes.POINTER(CachePolicyC)]
        lib.strategy_set_cache_policy_v1.restype = ctypes.c_int


def apply_ledger_cache_policy(lib, state, capacity_bytes: int | None = None) -> None:
    """Replace cache policy: None omits ledger/AUTO; integer bytes stay finite.

    Other kinds use runtime defaults. No wrapper copies a numeric default or
    treats zero as AUTO. Caller-owned storage survives through the setter.
    Every request requires the runtime setter, including omission/AUTO.
    """
    if capacity_bytes is not None:
        if type(capacity_bytes) is not int:
            raise TypeError("ledger cache capacity must be integer bytes or None")
        if not 0 <= capacity_bytes <= (1 << 64) - 1:
            raise ValueError("ledger cache capacity is outside uint64")
    _send_cache_policy(lib, state, 1, capacity_bytes, "ledger cache policy")


def _apply_memory_limit(lib, state, args):
    limit = getattr(args, "memory_limit", None)
    if limit is not None:
        args.memory_limit = _limit_stores(lib, state, limit)  # the next handle takes this one at once


def _send_cache_policy(lib, state, kind, capacity_bytes, label):
    setter = getattr(lib, "strategy_set_cache_policy_v1", None)
    if setter is None:
        raise StrategyLibraryError(f"{label} requires strategy_set_cache_policy_v1",
                                   {"reason": "setter_missing"})
    _bind_cache_policy(lib)
    entries = ((CachePolicyEntryC * 1)(CachePolicyEntryC(
        kind=kind, reserved=0, capacity_bytes=capacity_bytes))
        if capacity_bytes is not None else None)
    policy = CachePolicyC(struct_size=ctypes.sizeof(CachePolicyC), version=1,
                          entry_count=1 if entries is not None else 0, entries=entries)
    if setter(state, ctypes.byref(policy)) != 0:
        code, args = engine_failure_code(lib, state) or ("engine_unclassified_error", {})
        raise RunFailure("cache policy rejected: " + json.dumps(args, sort_keys=True),
                         code or "engine_unclassified_error", args)


class ScratchTablesC(ctypes.Structure):
    """Exact pf_scratch_tables_v1: four uint32 fields, then eleven uint64 maxima."""
    _fields_ = [(name, ctypes.c_uint32) for name in
                ("struct_size", "version", "backend", "reserved")] + [
        (name, ctypes.c_uint64) for name in
        ("K_q", "B_q", "K_e", "B_e", "K_c", "B_c", "U", "B_U", "V", "B_V", "R")]


def _bind_scratch_tables(lib) -> None:
    if hasattr(lib, "strategy_set_scratch_tables_v1"):
        lib.strategy_set_scratch_tables_v1.argtypes = [
            ctypes.c_void_p, ctypes.POINTER(ScratchTablesC)]
        lib.strategy_set_scratch_tables_v1.restype = ctypes.c_int
    setter = getattr(lib, "strategy_set_scratch_live_order_ids_limit_v1", None)
    if setter is not None:
        setter.argtypes = [ctypes.c_void_p, ctypes.c_uint64]
        setter.restype = ctypes.c_int


def default_scratch_manifest(bars: int | None) -> ScratchTablesC:
    """Host mirror of detail/scratch_defaults.hpp's P0 POLICY, not a measured bound.

    None means a stream without a declared lifetime bar count. Each call makes
    a fresh descriptor; the setter copies it and each run owns fresh occupancy.
    """
    if bars is None:
        roots = 65536
    else:
        if bars < 0 or bars > ((1 << 64) - 1) // 2:
            raise RunFailure("default scratch replacement reserve overflow",
                             "scratch_capacity_exceeded", {"resource": "layout"})
        roots = 2 * bars
    return ScratchTablesC(
        ctypes.sizeof(ScratchTablesC), 1, 1, 0,  # bounded_memory
        # The other tables are removed; retain their ABI fields with zero capacity.
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, roots)


def apply_scratch_tables(lib, state, manifest: ScratchTablesC,
                         live_order_ids_limit: int | None = None) -> None:
    """Install this run/trial's admission before its first execution; no fallback."""
    setter = getattr(lib, "strategy_set_scratch_tables_v1", None)
    if setter is None:
        raise StrategyLibraryError(
            "bounded-memory execution requires strategy_set_scratch_tables_v1",
            {"reason": "setter_missing"})
    if setter(state, ctypes.byref(manifest)) != 0:
        raise _engine_invariant("the fresh strategy refused its scratch-table manifest")
    if live_order_ids_limit is not None:
        set_limit = getattr(lib, "strategy_set_scratch_live_order_ids_limit_v1", None)
        if set_limit is None:
            raise StrategyLibraryError(
                "--limit-live-order-ids requires strategy_set_scratch_live_order_ids_limit_v1",
                {"reason": "setter_missing"})
        if set_limit(state, live_order_ids_limit) != 0:
            raise _engine_invariant("the fresh strategy refused its live order ID limit")


def _bind_outputs(lib) -> None:
    signatures = {
        "strategy_outputs_set_enabled": (ctypes.c_int, [ctypes.c_void_p, ctypes.c_int]),
        "strategy_outputs_series_count": (ctypes.c_int, [ctypes.c_void_p]),
        "strategy_outputs_bars_len": (ctypes.c_int64, [ctypes.c_void_p]),
        "strategy_outputs_bar_times_copy": (ctypes.c_int, [
            ctypes.c_void_p, ctypes.c_int64, ctypes.POINTER(ctypes.c_int64),
            ctypes.POINTER(ctypes.c_int64), ctypes.c_int64, ctypes.POINTER(ctypes.c_int64)]),
        "strategy_outputs_series_copy": (ctypes.c_int, [
            ctypes.c_void_p, ctypes.c_int, ctypes.c_int64, ctypes.POINTER(ctypes.c_double),
            ctypes.c_int64, ctypes.POINTER(ctypes.c_int64)]),
        "strategy_outputs_events_len": (ctypes.c_int, [ctypes.c_void_p]),
        "strategy_outputs_event_get": (ctypes.c_int, [
            ctypes.c_void_p, ctypes.c_int, ctypes.POINTER(OutputEventC), ctypes.c_size_t]),
        "strategy_outputs_events_clear": (None, [ctypes.c_void_p]),
        "strategy_outputs_constants_copy": (ctypes.c_int, [
            ctypes.c_void_p, ctypes.POINTER(ctypes.c_double), ctypes.c_int]),
        "strategy_outputs_api_version": (ctypes.c_uint32, []),
        "strategy_outputs_manifest": (ctypes.c_int, [
            ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t),
            ctypes.c_char_p, ctypes.c_size_t]),
        "strategy_signal_safety_receipt": (ctypes.c_int, [
            ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t),
            ctypes.c_char_p, ctypes.c_size_t]),
    }
    for name, (restype, argtypes) in signatures.items():
        if hasattr(lib, name):
            fn = getattr(lib, name)
            fn.restype = restype
            fn.argtypes = argtypes


# --- Creating a strategy and applying the run's settings ----------------------
#
# A library exporting the checked settings API (strategy_settings_api_version()
# == 1, docs/checked-settings.md) is created and configured through it, so a
# setting the strategy cannot honour fails the run before it starts: an unknown
# input or override key, an invalid enum, an unparseable value, which the
# legacy setters drop silently. A library exporting only part of it, or another
# version of it, is refused before any strategy exists
# (strategy_library_incompatible{reason: settings_api_mismatch}); a library
# exporting none of it keeps the legacy setters.

PF_SETTINGS_OK = 0
PF_SETTINGS_INVALID_ARGUMENT = 1
PF_SETTINGS_UNSUPPORTED = 2
PF_SETTINGS_BUFFER_TOO_SMALL = 4
_SETTINGS_ERROR_CAPACITY = 4096
_CHECKED_SETTINGS_EXPORTS = ("strategy_settings_api_version", "strategy_create_checked",
                             "strategy_set_input_checked", "strategy_set_override_checked")

# The checked setters' own messages (checked_settings.hpp and the generated
# setters, statuses INVALID_ARGUMENT / UNSUPPORTED) -> setting_rejected's reason.
# The message is the API's, never the value the request supplied.
SETTING_REJECTED_REASONS = {
    "expected an integer": "expected_integer",
    "invalid integer exponent": "invalid_integer_exponent",
    "invalid integer or trailing bytes": "invalid_integer_or_trailing_bytes",
    "expected an integral value": "expected_integral_value",
    "integer out of range": "integer_out_of_range",
    "invalid integer sign": "invalid_integer_sign",
    "expected a finite decimal number": "expected_finite_decimal",
    "invalid numeric exponent": "invalid_numeric_exponent",
    "invalid number or trailing bytes": "invalid_number_or_trailing_bytes",
    "number out of finite range": "number_out_of_finite_range",
    "number underflows to zero": "number_underflows_to_zero",
    "number cannot be consumed by the strategy getter": "number_not_consumable",
    "invalid boolean": "invalid_boolean",
    "invalid enum option": "invalid_enum_option",
    "value below minimum": "value_below_minimum",
    "value above maximum": "value_above_maximum",
    "invalid input option": "invalid_input_option",
    "unknown input key": "unknown_key",
    "unknown override key": "unknown_key",
    "ambiguous input key": "ambiguous_key",
}
# A declared input the compiled strategy cannot honour: setting_unsupported.
SETTING_UNSUPPORTED_MESSAGE = "input cannot be honoured by this compiled strategy"
# The setters' host-contract checks: a harness or engine fault, never the
# request's (run_json configures a fresh handle with non-null arguments).
SETTING_INVARIANT_MESSAGES = frozenset({
    "settings are frozen after execution begins",
    "input was not installed",
    "null strategy, key or value",
})


# A library exporting part of the checked settings API, or another version of
# it: strategy_library_incompatible{reason: settings_api_mismatch}.
SETTINGS_API_MISMATCH_TEXT = (
    "checked settings API mismatch: the strategy library must export "
    "strategy_settings_api_version() == 1, strategy_create_checked, "
    "strategy_set_input_checked and strategy_set_override_checked, or none of them; "
    "rebuild.")


def uses_checked_settings(lib) -> bool:
    """True when lib exports the checked settings API at version 1, False when it
    exports none of _CHECKED_SETTINGS_EXPORTS (the legacy setters run). Some but
    not all of them, or a strategy_settings_api_version() other than 1, is a
    StrategyLibraryError settings_api_mismatch: falling back to the legacy setters
    would drop silently the settings the checked API exists to refuse."""
    present = [name for name in _CHECKED_SETTINGS_EXPORTS if hasattr(lib, name)]
    if not present:
        return False
    if (len(present) != len(_CHECKED_SETTINGS_EXPORTS)
            or lib.strategy_settings_api_version() != 1):
        raise StrategyLibraryError(SETTINGS_API_MISMATCH_TEXT,
                                   {"reason": "settings_api_mismatch"})
    return True


def _create_strategy(lib, checked: bool):
    """A new strategy handle, through strategy_create_checked when checked. A
    creation that fails (a NULL handle, or a checked status other than OK) is
    strategy_create_failed, whatever the cause: run_json reads no code from the
    checked API's message, it only shows it."""
    if not checked:
        handle = lib.strategy_create(b"{}")
        if not handle:
            raise RunFailure("strategy_create failed", "strategy_create_failed")
        return handle
    out = ctypes.c_void_p()
    error = ctypes.create_string_buffer(_SETTINGS_ERROR_CAPACITY)
    status = lib.strategy_create_checked(None, ctypes.byref(out), error,
                                         _SETTINGS_ERROR_CAPACITY)
    if status == PF_SETTINGS_OK and out.value:
        return out.value
    if out.value:
        lib.strategy_free(out.value)
    message = _c_text(error.value)
    raise RunFailure("strategy_create failed" + (f": {message}" if message else ""),
                     "strategy_create_failed")


def receipt_input_titles(lib, strat) -> frozenset:
    """The input titles strategy_get_effective_settings lists (each the literal
    the transpiler emitted), or none when the receipt is unavailable."""
    if not hasattr(lib, "strategy_get_effective_settings"):
        return frozenset()
    try:
        required = ctypes.c_size_t(0)
        error = ctypes.create_string_buffer(_SETTINGS_ERROR_CAPACITY)
        if lib.strategy_get_effective_settings(
                strat, None, 0, ctypes.byref(required), error,
                _SETTINGS_ERROR_CAPACITY) != PF_SETTINGS_BUFFER_TOO_SMALL:
            return frozenset()
        receipt = ctypes.create_string_buffer(required.value)
        if lib.strategy_get_effective_settings(
                strat, receipt, required.value, ctypes.byref(required), error,
                _SETTINGS_ERROR_CAPACITY) != PF_SETTINGS_OK:
            return frozenset()
        rows = json.loads(receipt.value.decode("utf-8"))["inputs"]
        return frozenset(row["name"] for row in rows
                         if isinstance(row, dict) and isinstance(row.get("name"), str))
    except (TypeError, ValueError, KeyError, AttributeError, RecursionError):
        return frozenset()


def setting_failure(lib, strat, entrypoint: str, key: str, status: int,
                    message: str) -> RunFailure:
    """The failure of a checked setter that returned status with message. The
    text is "<entrypoint>: <message>", as the generated setters latch theirs.
    setting_rejected names its reason (SETTING_REJECTED_REASONS; another
    INVALID_ARGUMENT message is unparseable_value) and, for an input, the input
    when the key is a title the receipt lists; setting_unsupported has no
    arguments (also for another UNSUPPORTED message); an exception or a latched
    failure (RUN_FAILED) is engine_unclassified_error."""
    text = f"{entrypoint}: {message}"
    if status not in (PF_SETTINGS_INVALID_ARGUMENT, PF_SETTINGS_UNSUPPORTED):
        return RunFailure(text, "engine_unclassified_error")
    if message in SETTING_INVARIANT_MESSAGES:
        return RunFailure(text, "engine_invariant")
    reason = SETTING_REJECTED_REASONS.get(message)
    if message == SETTING_UNSUPPORTED_MESSAGE or (
            reason is None and status == PF_SETTINGS_UNSUPPORTED):
        return RunFailure(text, "setting_unsupported")
    args = {"entrypoint": entrypoint, "reason": reason or "unparseable_value"}
    if entrypoint == "strategy_set_input" and key in receipt_input_titles(lib, strat):
        args["input"] = key
    return RunFailure(text, "setting_rejected", args)


def apply_settings(lib, strat, inputs: dict, overrides: dict, checked: bool) -> None:
    """Every input, then every override. Through the checked setters the first
    one refused fails the run (setting_failure); the legacy setters report
    nothing here."""
    if not checked:
        for k, v in inputs.items():
            lib.strategy_set_input(strat, k.encode(), v.encode())
        for k, v in overrides.items():
            lib.strategy_set_override(strat, k.encode(), v.encode())
        return
    for entrypoint, setter, settings in (
            ("strategy_set_input", lib.strategy_set_input_checked, inputs),
            ("strategy_set_override", lib.strategy_set_override_checked, overrides)):
        for key, value in settings.items():
            error = ctypes.create_string_buffer(_SETTINGS_ERROR_CAPACITY)
            status = setter(strat, key.encode(), value.encode(), error,
                            _SETTINGS_ERROR_CAPACITY)
            if status != PF_SETTINGS_OK:
                raise setting_failure(lib, strat, entrypoint, key, status,
                                      _c_text(error.value))


class SyminfoError(RunFailure, ValueError):
    """A --syminfo file the harness cannot apply as given, with its code:
    lot_grid_rejected, syminfo_unreadable{reason} or
    strategy_library_incompatible{reason: setter_missing, missing}. main()
    reports it as the one failure line (exit 1), never as a traceback."""


class OutputsError(RunFailure, ValueError):
    """An --outputs the harness cannot honour, with its code: outputs_rejected
    {reason} for a library that records no outputs (or whose switch the engine
    refuses: the engine's own code), strategy_library_incompatible{reason:
    outputs_api_mismatch | outputs_manifest_invalid} for a recording library
    whose outputs exports the harness cannot read. main() reports it as the
    one failure line (exit 1)."""


_TICK_TABLE_NUMBER_RE = re.compile(r"(?:[0-9]+(?:\.[0-9]+)?|\.[0-9]+)")


def _parse_variable_tick_size(raw):
    """Read syminfo.variable_tick_size, TradingView's price-banded tick table: a
    tick, then the threshold up to which it applies, ..., then the tick above the
    last threshold ("0.01 10 0.05 50 0.1 100 0.5 500 1 2500 5"). Returns
    (thresholds, ticks, the numbers joined by single spaces). Each malformed form
    is SyminfoError symbol_metadata_rejected{field: price_tick_table} with its
    own message: not a string, a count of numbers that is even or under three, a
    number that is not a plain decimal or is out of range, a tick or a threshold
    that is not positive, and thresholds that do not ascend."""
    def refused(why):
        return SyminfoError("syminfo.variable_tick_size " + why,
                            "symbol_metadata_rejected", {"field": "price_tick_table"})

    if not isinstance(raw, str):
        raise refused("must be a string of numbers, got " + json.dumps(raw)[:80])
    tokens = raw.split()
    if len(tokens) < 3 or len(tokens) % 2 == 0:
        raise refused("must hold a tick, then threshold and tick pairs (an odd count of at "
                      f"least 3 numbers), got {len(tokens)}")
    numbers = []
    for position, token in enumerate(tokens, start=1):
        if not _TICK_TABLE_NUMBER_RE.fullmatch(token):
            raise refused(f"number {position} is not a plain decimal number: {token[:40]}")
        number = float(token)
        if not math.isfinite(number):
            raise refused(f"number {position} is out of range: {token[:40]}")
        numbers.append(number)
    ticks, thresholds = numbers[0::2], numbers[1::2]
    for position, tick in enumerate(ticks):
        if not tick > 0:
            raise refused(f"tick {position + 1} must be positive, got "
                          f"{tokens[2 * position][:40]}")
    for position, threshold in enumerate(thresholds):
        if not threshold > 0:
            raise refused(f"threshold {position + 1} must be positive, got "
                          f"{tokens[2 * position + 1][:40]}")
        if position and not threshold > thresholds[position - 1]:
            raise refused(f"threshold {position + 1} must be above threshold {position}, got "
                          f"{tokens[2 * position + 1][:40]} after "
                          f"{tokens[2 * position - 1][:40]}")
    return thresholds, ticks, " ".join(tokens)


def _parse_currency_rates(raw):
    """Read syminfo.currency_rates, the rates between two currencies: a list of
    {"from": "EUR", "to": "JPY", "times": [unix ms, ...], "rates": [number, ...]},
    where a rate says what one unit of `from` is worth in `to` from its time on.
    Returns (from, to, times, rates) for each pair. Any other form is SyminfoError
    syminfo_unreadable{reason: value_type}. runner/currency_rates.hpp reads the same."""
    refused = SyminfoError(
        'syminfo.currency_rates must be a list of pairs, each {"from": "EUR", "to": "JPY", '
        '"times": [unix ms, ...], "rates": [number, ...]} with one rate for each time',
        "syminfo_unreadable", {"reason": "value_type"})
    if not isinstance(raw, list):
        raise refused
    pairs = []
    for row in raw:
        if not isinstance(row, dict):
            raise refused
        one, other, times, rates = (row.get(key) for key in ("from", "to", "times", "rates"))
        if not (isinstance(one, str) and isinstance(other, str)
                and isinstance(times, list) and isinstance(rates, list)
                and len(times) == len(rates)
                and all(type(ms) is int and -2**63 <= ms < 2**63 for ms in times)
                and all(type(rate) in (int, float) and abs(rate) <= sys.float_info.max
                        for rate in rates)):
            raise refused
        pairs.append((one, other, times, [float(rate) for rate in rates]))
    return pairs


def _currency_rates_record(one, other, times, rates):
    """What applied_runtime records of one pair: its numbers by their hash, made as
    scripts/run_strategy.py makes the one of the account's rates."""
    digest = hashlib.sha256(b"pineforge:account-currency-fx:i64-f64-le:v1\0")
    digest.update(struct.pack("<" + "qd" * len(times), *chain.from_iterable(zip(times, rates))))
    return {"from": one, "to": other, "points": len(times),
            "effective_values_sha256": digest.hexdigest()}


class _SyminfoRecord(dict):
    """apply_syminfo's record of what it set, which also remembers how the file names the price
    step (_named_price_step)."""
    price_step = None


# The texts and numbers of the chart's record that apply_syminfo checks one by one.
_SYMINFO_CHECKED = frozenset((
    "qty_step", "mincontract", "series_origin_ms", "variable_tick_size", "country",
    "session_kind", "regular_hours", "extended_hours", "tickerid", "pro_name", "mintick",
    "pointvalue", "timezone", "session", "trades_at_zero"))


def _other_fields(record, checked):
    """Every other text and number of a symbol's record, in the record's own order: the engine
    knows which of them it works with, and a script reads all of them by name. An empty text, a
    number that is not finite and a text that C cannot hold set nothing."""
    for key, value in record.items():
        if key in checked or isinstance(value, bool) or not isinstance(value, (str, int, float)):
            continue
        try:
            value = value if isinstance(value, str) else float(value)
            written = f"{key}{value}".encode()
        except (OverflowError, UnicodeEncodeError):  # an int beyond binary64, half a character
            continue
        if key and value != "" and b"\0" not in written and (
                isinstance(value, str) or math.isfinite(value)):
            yield key, value


# The symbol in a ticker ID with data settings: ={"session":"extended","symbol":"X:ABC"}.
_ID_SYMBOL = re.compile(r'"symbol"[ \t\r\n]*:[ \t\r\n]*("(?:[^"\\]|\\.)*")', re.S)


def _ticker_of(tickerid):
    """The ticker in an ID: what stands behind the first colon of its symbol, or the whole
    symbol without one. The engine has the same rule in pineforge/source/pine_ticker_id.hpp."""
    symbol = tickerid
    held = _ID_SYMBOL.search(tickerid) if tickerid.startswith("={") else None
    if held:
        with suppress(ValueError):  # a symbol that cannot be read is none
            symbol = json.loads(held[1], strict=False).encode().decode()
    return symbol[symbol.find(":") + 1:]


def _syminfo_unreadable(text, reason):
    return SyminfoError(text, "syminfo_unreadable", {"reason": reason})


def _read_record(path, source):
    """The document in the JSON file at `path`, and the symbol's record in it. A refusal begins with
    `source`. closing_prints comes as the number that the engine takes: true and "last" are 1, and
    "all" is 2. Any other word is refused by name there: it would set nothing."""
    try:
        with open(path) as f:
            text = f.read()
    except OSError as e:
        raise _syminfo_unreadable(f"{source}: {e.strerror or e}", "io") from None
    except ValueError as e:  # not text in the file's encoding
        raise _syminfo_unreadable(f"{source} is not JSON: {e}", "not_json") from None
    try:
        doc = json.loads(text)
    except (ValueError, RecursionError) as e:
        raise _syminfo_unreadable(f"{source} is not JSON: {e}", "not_json") from None
    record = doc.get("syminfo", doc) if isinstance(doc, dict) else None
    if not isinstance(record, dict):
        raise _syminfo_unreadable(f"{source}: the syminfo is not a JSON object", "not_object")
    for place in (record, record.get("syminfo_metadata")):
        said = place.get("closing_prints") if isinstance(place, dict) else None
        if said is None or said == "" or type(said) in (int, float):
            continue
        try:
            number = 2.0 if said == "all" else 1.0 if said == "last" else float(said)
        except (TypeError, ValueError):
            number = math.nan
        if not math.isfinite(number):
            raise _syminfo_unreadable('syminfo.closing_prints must be true, false, "last" or "all", got '
                                      + json.dumps(said)[:80], "value_type")
        place["closing_prints"] = number
    return doc, _with_at_zero(record)


def _symbol_record(syminfo):
    """The symbol's record that --syminfo names: in its file, or a dict, which is the record itself
    with the facts of a market profile in it (_take_market_profile)."""
    return syminfo if isinstance(syminfo, dict) else _read_record(syminfo, f"--syminfo: {syminfo}")[1]


_DAY_LISTS = ("session_holidays", "session_corrections")


def _given(value):
    """Whether a record says something there. null and an empty text leave a fact open."""
    return value is not None and value != ""


def _in_table(name, value):
    """The table syminfo_metadata takes numbers, but not these four. They count beside it alone."""
    if name in ("mintick", "pointvalue", "qty_step", "mincontract"):
        return False
    try:
        return math.isfinite(float(value))
    except (TypeError, ValueError, OverflowError):
        return False


def _has_hours(session):
    """Round the clock there are no days off, and a time zone moves no hours."""
    return bool(session) and session != "24x7"


def _under(lower, upper):
    """What of the record `lower` still counts beside `upper`, whose word goes first, name by name.
    runner/symbol_file.cpp has the same rules."""
    def date(row):
        return str(row[0] if isinstance(row, list) and row else row)

    def plain(hours):  # those that name no days mean Monday to Friday
        return hours[:-6] if str(hours).endswith(":23456") else hours

    def other(key):  # than the text that the lower one has there
        return key in says and _given(lower.get(key)) and plain(lower[key]) != plain(upper.get(key))

    table = upper.get("syminfo_metadata")
    says = {key for key, value in upper.items() if _given(value)}
    says |= {key for key, value in table.items() if _in_table(key, value)} if isinstance(table, dict) else set()
    gone = set(says)
    # The hours of single dates are joined, date by date. What is no list there counts as it is, and is refused later.
    if isinstance(upper.get("session_corrections"), list):
        gone.discard("session_corrections")
    # These names state one fact together. With the lower ones left beside it, a run would count by them.
    # The price step: one number, two counts, or a table by price.
    if "mintick" in says:
        gone |= {"pricescale", "minmove", "variable_tick_size"}
    if says & {"variable_tick_size", "pricescale", "minmove"}:
        gone |= {"pricescale", "minmove"}
    if {"pricescale", "minmove"} <= says:
        gone |= {"mintick", "variable_tick_size"}
    if "mincontract" in says:
        gone.add("qty_step")
    # The hours: days with hours of their own go with the usual ones, and all of them with their time zone.
    if other("timezone") and _has_hours(lower.get("session")):
        gone |= {"session", "session_corrections", "regular_hours", "extended_hours"}
    if other("session"):
        gone.add("session_corrections")
    # The list of all trading days leaves out the days off, and has the hours of the short ones.
    if "symbol_calendar_days" in says:
        gone |= set(_DAY_LISTS)
    if other("tickerid"):
        gone |= {"ticker", "pro_name", "prefix", "root"}
    left = {key: value for key, value in lower.items() if key not in gone}
    # A date stands in one of the two lists, and what the upper one says of it counts.
    said = {date(row) for key in _DAY_LISTS if isinstance(upper.get(key), list) for row in upper[key]}
    for key in _DAY_LISTS:
        if isinstance(left.get(key), list):
            left[key] = [row for row in left[key] if date(row) not in said]
    return left


def _take_market_profile(args):
    """Lays the facts of --market-profile under those of the --syminfo file. From here on args.syminfo
    is the record with both, and args._market is what the report says of the profile. A run without a
    profile ends in the first line."""
    if args.market_profile is None:
        return
    name = args.market_profile
    if not name:
        raise _request_invalid("error: --market-profile requires a name", "arguments", exit_status=2)
    # The profiles of this installation: <prefix>/share, beside the bin that this program is in.
    folder = Path(__file__).resolve().parent.parent / "share/pineforge/market-profiles"
    names = sorted(path.stem for path in folder.glob("*.json"))
    if name not in names:  # so a name can be no path
        raise _request_invalid(
            f'--market-profile: there is no market profile "{name}"; '
            + (f"there are {', '.join(names)}" if names else f"none is installed in {folder}"),
            "arguments", exit_status=2)
    path = folder / f"{name}.json"
    doc, facts = _read_record(path, f"--market-profile: {name}")
    head = doc.get("profile")
    head = head if isinstance(head, dict) else {}
    own = _symbol_record(args.syminfo) if args.syminfo else {}
    # The profile's hours go with its time zone. Without others the run would count round the clock.
    zone, own_zone = facts.get("timezone"), own.get("timezone")
    if (_given(own_zone) and _given(zone) and own_zone != zone and _has_hours(facts.get("session"))
            and not _given(own.get("session"))):
        raise _request_invalid(
            f"--market-profile: {name}: your timezone {own_zone} isn't the profile's {zone}; say the session, too, or "
            "leave the timezone out", "arguments", exit_status=2)
    left = _under(facts, own)
    args.syminfo = {**own, **left}
    corrections, rest = own.get("session_corrections"), left.get("session_corrections")
    if isinstance(corrections, list) and isinstance(rest, list):  # joined, the user's rows first
        args.syminfo["session_corrections"] = corrections + rest

    def dates(rows):
        return [row[0] if isinstance(row, list) and row else row for row in rows] if isinstance(rows, list) else []

    # Whose days off count. The list of all trading days, also in the table, says it for every day. Of the
    # days with hours of their own only the word DAYOFF names one.
    table = own.get("syminfo_metadata")
    days = (own.get("session_holidays"), own.get("symbol_calendar_days"),
            table.get("symbol_calendar_days") if isinstance(table, dict) else None)
    by_word = isinstance(corrections, list) and any(
        isinstance(row, list) and len(row) == 2 and str(row[1]).strip().upper() == "DAYOFF" for row in corrections)
    if any(_given(value) for value in days):
        days_off = "own"
    elif left.get("session_holidays"):
        days_off = "profile"
    else:
        days_off = "own" if by_word else "none"
    args._market = {
        "name": name, "words": head.get("name"), "checked": head.get("checked"),
        "days_off_until": head.get("days_off_until"), "source": head.get("source"),
        "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
        "set_over_it": [key for key, value in facts.items() if left.get(key) != value],
        "days_off": days_off,
        # From whom the dates with hours of their own are, and on which dates of the profile the user's word counts.
        "session_corrections": {
            "profile": dates(rest), "own": dates(corrections),
            "set_over_it": [day for key in _DAY_LISTS if key in left
                            for day in dates(facts[key]) if day not in dates(left[key])]}}
    # A market can have two profiles: one for its regular hours alone, and one with the early and late bars, too.
    # Each names the other one in its head. Beside hours of the user's own neither is named.
    own_hours = any(_given(own.get(key)) for key in ("session", "session_kind", "regular_hours"))
    args._sister = None if own_hours else head.get("sister")


def _sister_fits(args, days, warnings):
    """One sentence where the chart calls for the market's other profile, else None. A chart of days or longer shows
    it by itself, any other one by a warning of the engine's. runner/symbol_file.cpp has the same words."""
    other, extended = args._sister, args.syminfo.get("session_kind") == "extended"
    calls = "no_bars_outside_regular_hours" if extended else "bars_outside_named_hours"
    # A chart of days has the regular hours alone with the first of the two, also over bars that have others.
    if not other or not (extended if days else any(warning["code"] == calls for warning in warnings)):
        return None
    is_for, take = f"the market profile {args._market['name']} is for", f"take {other}."
    if days:
        return (f"{is_for} a chart of minutes or hours. The days that the run joins from shorter bars have the early "
                "and late ones in them, too, and those that a script requests on TradingView don't. For a chart of "
                f"days or longer {take}")
    return (f"{is_for} data with early and late bars. If yours have the regular hours alone, {take}" if extended
            else f"{is_for} the regular hours alone. If your data have early or late bars, {take}")


def _days_off_missing(market, session, last_bar_ms):
    """What to say where the run lacks days off: its profile has none, or they end ahead of the last bar.
    None beside a list of the user's own, and None for hours round the clock."""
    if market["days_off"] == "none" and _has_hours(session):
        return (f"the market profile {market['name']} has no days off in it. A live run counts each weekday as a "
                "trading day then; over history the bars show the days on most markets. Name the days off in "
                "session_holidays.")
    until = market["days_off_until"] if market["days_off"] == "profile" else None
    day = time.strftime("%Y-%m-%d", time.gmtime(last_bar_ms // 1000))
    if not until or until >= day:
        return None
    return (f"the days off of the market profile {market['name']} end with {until}, and the last bar is of {day}. "
            "Behind that day each weekday counts as a trading day. Give a whole list of your own in session_holidays.")


# This file is vendored: pineforge-release copies it from the pineforge-engine
# tag at every release. Keep the lot-grid handling (qty_step/mincontract) identical in
# both repos, or a sync drops it.
def apply_syminfo(lib, strat, syminfo_path):
    """Apply a flat or wrapped syminfo.json object, skipping missing keys.

    qty_step and mincontract (TradingView's syminfo.mincontract, the instrument's
    lot size) are strict: absent or null applies nothing; anything else must
    be a positive finite JSON number, else SyminfoError lot_grid_rejected
    before any setter runs. An explicit qty_step supplies the grid; otherwise
    a valid mincontract supplies it. The minimum is also set as mincontract
    for syminfo.mincontract reads, preserving its own value when both differ.
    JSON member order does not change precedence.

    Read all values before calling any setter. A bad file or field raises
    syminfo_unreadable{reason: io|not_json|not_object|value_type}; a missing
    setter raises strategy_library_incompatible{reason: setter_missing, missing}.
    Non-positive or NaN mintick is symbol_feeds_refused{reason:
    syminfo_mintick_invalid}, as for --symbol-feeds. Non-positive or NaN
    pointvalue is symbol_metadata_rejected{field: point_value}.
    series_origin_ms is a positive JSON integer declaring the reference series'
    first bar open. Absent/null applies nothing; malformed values are
    syminfo_unreadable{reason: value_type}.
    variable_tick_size is TradingView's price-banded tick table as one string
    (_parse_variable_tick_size). Absent/null applies nothing. A well-formed
    string is installed through strategy_set_syminfo_tick_table after every
    other setter and recorded as variable_tick_size; a malformed one, and a
    table the engine refuses, is symbol_metadata_rejected{field:
    price_tick_table}.
    currency_rates lists the rates between two currencies (_parse_currency_rates).
    Absent/null applies nothing. Each pair is installed through
    strategy_set_currency_rate_series; another form, and a pair that the engine
    refuses, is syminfo_unreadable{reason: value_type}.
    country, session_kind, regular_hours, extended_hours, tickerid and pro_name must be
    text and go through the string setter. So does every other text of the record, and
    every other number goes through the metadata setter (_other_fields). A record without
    a ticker names it in its tickerid (_ticker_of).
    The runner sends numeric syminfo_metadata in order and optional overrides
    in _pineforge_runner_syminfo (runner-syminfo/v1), which win over the same fields of
    the record. PINEFORGE_STRICT_METADATA makes missing optional exports errors instead
    of warnings.
    Return the applied_runtime["syminfo"] record, or {} if nothing was set."""
    unreadable = _syminfo_unreadable

    def setter(name, key):
        if not hasattr(lib, name):
            raise SyminfoError(
                f"the strategy library has no {name}, so syminfo.{key} cannot be applied",
                "strategy_library_incompatible", {"reason": "setter_missing", "missing": name})
        return getattr(lib, name)

    si = _symbol_record(syminfo_path)
    applied = _SyminfoRecord()
    calls = []
    lot_values = {}
    for key in ("qty_step", "mincontract"):
        lot = si.get(key)
        if lot is None:
            continue
        try:
            v = (float(lot) if isinstance(lot, (int, float))
                 and not isinstance(lot, bool) else math.nan)
        except OverflowError:  # an int beyond binary64
            v = math.nan
        if not (math.isfinite(v) and v > 0):
            raise SyminfoError(
                f"syminfo.{key} must be a positive finite number, got "
                + json.dumps(lot)[:80], "lot_grid_rejected")
        lot_values[key] = v
    if lot_values:
        meta = setter("strategy_set_syminfo_metadata",
                      "qty_step" if "qty_step" in lot_values else "mincontract")
        step = lot_values.get("qty_step", lot_values.get("mincontract"))
        calls.append((meta, b"qty_step", step))
        applied["qty_step"] = step
        if "mincontract" in lot_values:
            calls.append((meta, b"mincontract", lot_values["mincontract"]))
            applied["mincontract"] = lot_values["mincontract"]
    origin = si.get("series_origin_ms")
    if origin is not None:
        if type(origin) is not int or origin <= 0:
            raise unreadable(
                "syminfo.series_origin_ms must be a positive JSON integer, got "
                + json.dumps(origin)[:80], "value_type")
        meta = setter("strategy_set_syminfo_metadata", "series_origin_ms")
        calls.append((meta, b"series_origin_ms", origin))
        applied["series_origin_ms"] = origin
    tick_table = None
    if si.get("variable_tick_size") is not None:
        tick_table = _parse_variable_tick_size(si["variable_tick_size"]) + (
            setter("strategy_set_syminfo_tick_table", "variable_tick_size"),)
    date_calls = []
    try:
        for key, date, session in _session_rows(si):
            if session is None:
                install = setter("strategy_add_syminfo_session_holiday", key)
                args = (date,)
            else:
                install = setter("strategy_add_syminfo_session_correction", key)
                args = (date, session.encode())
            date_calls.append((key, install, args))
            applied[key] = si[key]
    except (TypeError, UnicodeError) as error:
        raise unreadable(str(error), "value_type") from None
    runner = si.get("_pineforge_runner_syminfo")
    optional_missing = []
    optional_missing_exports = []
    for key in ("country", "session_kind", "regular_hours", "extended_hours",
                "tickerid", "pro_name"):
        value = si.get(key)
        if value is None or (key != "session_kind" and not value):
            continue
        if not isinstance(value, str) or "\0" in value:
            raise unreadable(f"syminfo.{key} must be text", "value_type")
        if key == "session_kind" and value not in ("regular", "extended"):
            raise unreadable("syminfo.session_kind must be regular or extended", "value_type")
        calls.append((setter("strategy_set_syminfo_string", key), key.encode(), value.encode()))
        applied[key] = value
    for key, value in _other_fields(si, _SYMINFO_CHECKED):
        text = isinstance(value, str)
        name = "strategy_set_syminfo_string" if text else "strategy_set_syminfo_metadata"
        if hasattr(lib, name):
            calls.append((getattr(lib, name), key.encode(), value.encode() if text else value))
            applied[key] = value
        else:
            optional_missing.append(key)
            optional_missing_exports.append(name)
    # A record without a ticker names it in its ID.
    ticker = "" if isinstance(applied.get("ticker"), str) else _ticker_of(applied.get("tickerid", ""))
    if ticker:
        calls.append((setter("strategy_set_syminfo_string", "ticker"), b"ticker", ticker.encode()))
        applied["ticker"] = ticker
    if isinstance(runner, dict):
        sys.stderr.write("pineforge: runner syminfo protocol=1\n")
        sys.stderr.flush()
        member = runner.get("type")
        if member:
            if hasattr(lib, "strategy_set_syminfo_type"):
                with suppress(UnicodeEncodeError):
                    calls.append((lib.strategy_set_syminfo_type, str(member).encode()))
                    applied["type"] = str(member)
            else:
                optional_missing.append("type")
                optional_missing_exports.append("strategy_set_syminfo_type")
        strings = runner.get("strings")
        if isinstance(strings, dict):
            for key, member in strings.items():
                if member is None or str(member) == "":
                    continue
                if hasattr(lib, "strategy_set_syminfo_string"):
                    with suppress(UnicodeEncodeError):
                        calls.append((lib.strategy_set_syminfo_string,
                                      key.encode(), str(member).encode()))
                        applied[key] = str(member)
                else:
                    optional_missing.append(str(key))
                    optional_missing_exports.append("strategy_set_syminfo_string")

    # Even raw numbers named "type" or "currency" go to the numeric setter.
    raw = si.get("syminfo_metadata")
    meta = getattr(lib, "strategy_set_syminfo_metadata", None)
    if isinstance(raw, dict) and meta is not None:
        submitted = []
        for key, value in raw.items():
            if key in ("qty_step", "mincontract", "trades_at_zero"):
                continue  # the grid comes from the lot declarations above, and the engine gets no trades_at_zero
            try:
                name, number = key.encode(), float(value)
            except (TypeError, ValueError, OverflowError):
                continue
            calls.append((meta, name, number))
            # An array preserves last-writer order even in a canonical (sorted)
            # fingerprint. JSON cannot represent a nonfinite double as a number.
            submitted.append([key, number if math.isfinite(number) else str(number)])
        if submitted:
            applied["syminfo_metadata"] = submitted
    rate_pairs = []
    if si.get("currency_rates") is not None:
        rate_pairs = _parse_currency_rates(si["currency_rates"])
    if rate_pairs:
        install_rates = setter("strategy_set_currency_rate_series", "currency_rates")
        applied["currency_rates"] = [_currency_rates_record(*pair) for pair in rate_pairs]
    for key, name, present, convert, kind in (
            ("mintick", "strategy_set_syminfo_mintick", "mintick" in si, float, "a number"),
            ("pointvalue", "strategy_set_syminfo_pointvalue", "pointvalue" in si, float,
             "a number"),
            ("timezone", "strategy_set_syminfo_timezone", bool(si.get("timezone")),
             lambda x: str(x).encode(), "UTF-8 text"),
            ("session", "strategy_set_syminfo_session", bool(si.get("session")),
             lambda x: str(x).encode(), "UTF-8 text")):
        if not present:
            continue
        try:
            value = convert(si[key])
        except (TypeError, ValueError, OverflowError):
            raise unreadable(f"syminfo.{key} must be {kind}, got {json.dumps(si[key])[:80]}",
                             "value_type") from None
        if key in ("mintick", "pointvalue") and not value > 0.0:
            message = f"syminfo.{key} must be positive, got {json.dumps(si[key])[:80]}"
            if key == "mintick":
                raise SyminfoError(message, "symbol_feeds_refused",
                                   {"reason": "syminfo_mintick_invalid"})
            raise SyminfoError(message, "symbol_metadata_rejected", {"field": "point_value"})
        calls.append((setter(name, key), value))
    if optional_missing:
        names = ", ".join(dict.fromkeys(optional_missing))
        exports = ", ".join(dict.fromkeys(optional_missing_exports))
        if os.environ.get("PINEFORGE_STRICT_METADATA") in ("1", "true", "yes", "on"):
            raise SyminfoError(
                "syminfo key(s) the image cannot apply: "
                f"{names}; missing optional export(s): {exports}; "
                "use --runner ctypes",
                "strategy_library_incompatible", {"reason": "setter_missing"})
        sys.stderr.write(
            "warning: --runner docker does not apply syminfo key(s): "
            f"{names}; the results do not apply them.\n")
        sys.stderr.flush()
    for call in calls:
        status = call[0](strat, *call[1:])
        if status and call[1] in (b"session_kind", b"regular_hours", b"extended_hours"):
            raise SyminfoError(f"the engine refused syminfo.{call[1].decode()}",
                               "symbol_metadata_rejected", {"field": "session"})
    for key, install, args in date_calls:
        if install(strat, *args):
            raise SyminfoError(f"the engine refused syminfo.{key} date {args[0]}",
                               "symbol_metadata_rejected", {"field": key})
    for one, other, times, rates in rate_pairs:
        count = len(times)
        if install_rates(strat, one.encode("utf-8", "replace"), other.encode("utf-8", "replace"),
                         (ctypes.c_int64 * count)(*times), (ctypes.c_double * count)(*rates), count):
            raise unreadable(
                f"the engine refused syminfo.currency_rates from {one} to {other}: a pair has "
                "two different currency codes, rising times and positive rates", "value_type")
    if tick_table is not None:
        thresholds, ticks, shown, install = tick_table
        count = len(thresholds)
        status = install(strat, (ctypes.c_double * count)(*thresholds),
                         (ctypes.c_double * (count + 1))(*ticks), count)
        if status:
            raise SyminfoError("the engine refused syminfo.variable_tick_size " + shown,
                               "symbol_metadata_rejected", {"field": "price_tick_table"})
        applied["variable_tick_size"] = shown
    applied.price_step = _named_price_step(si, tick_table)
    return applied


def series_origin_echo(applied, first_bar_ms):
    """Echo the declared reference origin and first fed chart bar, without mutation.

    Declaring the origin also starts request.security at the first whole bucket
    opening at/after it; plain expressions stay na until that bucket completes.
    No origin adds no fields, preserving undeclared reports and fingerprints.
    """
    if "series_origin_ms" not in applied or first_bar_ms is None:
        return applied
    echo = dict(applied)
    echo["series_origin_first_bar_ms"] = int(first_bar_ms)
    echo["series_origin_offset_ms"] = int(first_bar_ms) - applied["series_origin_ms"]
    if applied["series_origin_ms"] > first_bar_ms:
        echo["series_origin_warning"] = "origin_after_first_bar"
    return echo


def _price_step_note(lib, named, bars, count):
    """The report's note on the price step, under its key, or None. Without a step from the symbol
    file the engine counts in steps of 0.01 (SymInfo::mintick). When more than two thirds of the
    prices of the last 250 chart bars lie between two steps, those or the ones that the file names
    (_named_price_step), the screen says so once, with the first such price. A step ten or a hundred
    times too coarse shows in most prices, the newest ones as well. Trades at half a cent don't show
    one: they can be more than half of a share's prices. Nor do older bars that are adjusted for a
    split or that have another step. A native module sets its own step and is told nothing; only
    such a module has the export asked for here. runner/batch_feeds.cpp has the same rule."""
    if hasattr(lib, "strategy_metrics_only_capability_v1"):
        return None
    prices, between = 0, []
    for index in range(max(count - 250, 0), count):
        bar = bars[index]
        for price in (bar.open, bar.high, bar.low, bar.close):
            if not math.isfinite(price):
                continue
            prices += 1
            step = named[2][sum(limit <= price for limit in named[1])] if named else 0.01
            # In a file of four-byte numbers 5.31 is 5.309999942779541, and that is on a step of 0.01.
            if abs(math.remainder(price, step)) > abs(price) * 1e-6:
                between.append((price, step, int(bar.timestamp)))
    if len(between) * 3 <= prices * 2:
        return None
    price, step, time_ms = between[0]
    with suppress(OSError, ValueError):  # a closed screen does not end the run
        sys.stderr.write(_price_step_words(price, step, named))
        sys.stderr.flush()
    return {"price_step_too_coarse" if named else "price_step_not_given": {
        "price_step": step, "price": price, "time_ms": time_ms}}


def _ignored_names_note(args):
    """The report's syminfo_metadata_ignored list, or None. A symbol's record can have an object with more
    numbers, syminfo_metadata. What stands in it and sets nothing there, such as a list of days off, is
    named, and the screen says it once for each symbol: else the run goes on without that setting, and
    nobody knows. runner/batch_feeds.cpp has the same rule."""
    def number(value):
        try:
            float(value)
        except (TypeError, ValueError, OverflowError):
            return False
        return True

    records = []
    with suppress(OSError, ValueError, RecursionError):  # the run has read both files before
        if args.syminfo:
            records.append(("", _symbol_record(args.syminfo)))
        if args.symbol_feeds:
            index = json.loads(Path(args.symbol_feeds).read_text(encoding="utf-8"))
            records += [(symbol, entry.get("syminfo")) for symbol, entry in index["symbols"].items()]
    every = []

    def say(line):
        with suppress(OSError, ValueError):  # a closed screen does not end the run
            sys.stderr.write(line + "\n")
            sys.stderr.flush()

    for symbol, doc in records:
        record = doc.get("syminfo", doc) if isinstance(doc, dict) else {}
        if not isinstance(record, dict):
            continue
        table = record.get("syminfo_metadata")
        if not isinstance(table, dict):
            table = {}
        if symbol:  # texts are facts of another symbol, too, but not the fields that the record itself has to name
            told = {key for key, _ in _other_fields(table, {key for key, _ in _SYMBOL_FACT_KEYS})} | {"trades_at_zero"}
        else:  # these four count in the record itself alone
            told = {key for key, value in table.items() if number(value)
                    } - {"mintick", "pointvalue", "qty_step", "mincontract"}
        # What the record itself names, too, stands where it belongs.
        names = [key for key, value in table.items()
                 if value is not None and value != "" and key not in told and not record.get(key)]
        if names:
            every += [f"{symbol} {key}" if symbol else key for key in names]
            say("warning: inside syminfo_metadata" + (f" of {symbol}" if symbol else "")
                + f" these names set nothing: {', '.join(names)}. Write them beside it, in the symbol's record.")
        # The chart's form of a list of trading days. _symbol_facts keeps it back.
        if (symbol and (record.get("symbol_calendar_days") or table.get("symbol_calendar_days"))
                and not (record.get("session_calendar") or table.get("session_calendar"))):
            every.append(f"{symbol} symbol_calendar_days")
            say(f"warning: the record of {symbol} lists its trading days one by one (symbol_calendar_days). That form "
                "counts for the chart's symbol alone, so the run goes on without this list. Name the days off in "
                "session_holidays, or all trading days in session_calendar, one open_ms,close_ms pair per line.")
    return every or None


def _add_input_notes(diagnostics, ignored_names, price_step):
    """Behind list_limits and before annualization, where pineforge-run writes them."""
    if ignored_names is None and price_step is None:
        return
    annualization = diagnostics.pop("annualization", None)
    if ignored_names is not None:
        diagnostics["syminfo_metadata_ignored"] = ignored_names
    if price_step is not None:
        diagnostics.update(price_step)
    if annualization is not None:
        diagnostics["annualization"] = annualization


class _AuxSecurityFeed:
    """One snapshot of the chart symbol's request bars, reused for every state. lib is None
    where the plan needs them and the library, which the run loads later, is not to be had."""

    def __init__(self, lib, path: Path, input_tf: str):
        if lib is not None and not hasattr(lib, "strategy_set_aux_security_feed"):
            raise StrategyLibraryError(
                "strategy library lacks auxiliary request.security feed support "
                "(strategy_set_aux_security_feed); rebuild it",
                {"reason": "setter_missing"})
        self.input_tf = _utf8_option(input_tf, "--aux-security-input-tf")
        try:
            with _open_bars(path) as file:
                # One pass gives the bars, the digest of their values and that of the
                # file. A file that the library's reader leaves to this program is read
                # again from its start.
                source, parsed = _read_csv_file(path, file, lib, auxiliary=True, tf=input_tf)
        except OSError as error:
            raise _request_invalid(f"--aux-security-feed: {path}: {error.strerror or error}",
                                   "arguments") from None
        except ChartBarsError as error:
            raise _request_invalid(str(error), "arguments") from None
        if not source.size:
            raise _request_invalid(f"auxiliary request.security OHLCV export is empty: {path}",
                                   "arguments")
        self.bars, self.count, feed_sha256 = parsed
        if not self.count:
            raise _request_invalid("auxiliary request.security OHLCV export contains no bars",
                                   "arguments")
        self.record = {"input_tf": input_tf,
                       "source_file_sha256": source.sha256.hexdigest(),
                       "source_values_sha256": feed_sha256}

    def install(self, lib, state):
        # self.bars outlives every state, so the rows are lent. An older library copies them.
        lend = getattr(lib, "strategy_set_aux_security_feed_borrowed_v1", None)
        setter = lend or lib.strategy_set_aux_security_feed
        if setter(state, self.bars, self.count, self.input_tf) != 0:
            detail = (_c_text(lib.strategy_get_last_error(state))
                      if hasattr(lib, "strategy_get_last_error") else "")
            error = _request_invalid("engine rejected auxiliary request.security feed"
                                     + (f": {detail}" if detail else ""), "arguments")
            engine = engine_failure_code(lib, state)
            if engine and engine[0]:
                error.code, error.code_args = engine
            raise error


# --- Other symbols' bars for request.security (--symbol-feeds) --------------
#
# request.security on another symbol reads that symbol's own bars, never the
# chart's (engine and codegen 1.0.0+, C ABI strategy_set_symbol_feed /
# strategy_set_symbol_facts). The engine keys a feed by the exact symbol string
# the script passes at run time and by timeframe, and aggregates nothing: a
# request at "1D" needs a "1D" feed. --symbol-feeds names them in one index:
#
#   {"symbols": {"BINANCE:ETHUSDT": {
#       "syminfo": {<the symbol's catalog syminfo object, flat or wrapped>},
#       "feeds": {"240": "ethusdt-240.csv", "1D": "ethusdt-1D.csv"}}}}

SYMBOL_FEED_CANONICALIZATION = "pf-symbol-feed-barc-close-le-v1"
_SYMBOL_FEED_HASH_PREFIX = b"pineforge:symbol-feed:barc-close-le:v1\0"
# The requests manifest's timeframe spelling and caps (scripts/run_strategy.py).
_SYMBOL_TF_RE = re.compile(r"(?:[1-9][0-9]{0,4}|[1-9][0-9]{0,3}[DWMS])")
_SYMBOL_KEY_MAX = 256
_SYMBOL_HOURS_MAX = 65536  # hours may name many early closes
_SYMBOL_STAMP_MAX = 2**53 - 1  # unix ms; the record is fingerprinted as a JSON number
_SYMBOL_FACT_KEYS = (("tickerid", "canonical"), ("type", "type"), ("timezone", "timezone"),
                     ("country", "country"), ("session", "session"), ("currency", "currency"),
                     ("regular_hours", "regular_hours"),
                     ("extended_hours", "extended_hours"), ("pro_name", "pro_name"),
                     ("mintick", "mintick"), ("pointvalue", "pointvalue"))
_SYMBOL_FEED_SETTERS = ("strategy_set_symbol_facts", "strategy_set_symbol_feed")


class SymbolFeedsError(RunFailure, ValueError):
    """A --symbol-feeds index or feed the harness cannot install as given; main()
    reports it as the one failure line (exit 1). Its code is
    symbol_feeds_refused{reason}, one reason per refusal; a feed the engine
    refused carries the engine's own code instead when the library reports one
    (install_symbol_feeds)."""

    def __init__(self, text, reason):
        super().__init__(text, "symbol_feeds_refused", {"reason": reason})


def _shown(value) -> str:
    return json.dumps(value)[:80]


def _file_name_ok(name: str) -> bool:
    """name can name a file: it holds no NUL and the file system encoding takes
    it (a lone surrogate from a JSON escape may not), so opening it raises no
    ValueError."""
    if "\x00" in name:
        return False
    try:
        os.fsencode(name)
    except UnicodeEncodeError:
        return False
    return True


def _symbol_text(value, what: str, limit: int = _SYMBOL_KEY_MAX) -> str:
    try:
        if isinstance(value, str):
            value.encode("utf-8")
    except UnicodeEncodeError:
        value = None
    if (not isinstance(value, str) or not value or len(value) > limit
            or any(ord(ch) < 0x20 for ch in value)):
        raise SymbolFeedsError(
            f"--symbol-feeds: {what} must be a non-empty string of at most "
            f"{limit} characters without control characters, got {_shown(value)}",
            "symbol_text_invalid")
    return value


def symbol_timeframe(tf) -> str:
    """The engine's one feed timeframe spelling: whole minutes as a bare integer
    ("240", never "4h"), days, weeks, months and seconds as <n>D|W|M|S; Pine's
    bare D/W/M/S fold to 1D/1W/1M/1S, as the engine folds a request's."""
    if isinstance(tf, str) and tf in ("D", "W", "M", "S"):
        tf = "1" + tf
    if not (isinstance(tf, str) and _SYMBOL_TF_RE.fullmatch(tf)):
        raise SymbolFeedsError(
            "--symbol-feeds: a timeframe is whole minutes (\"15\", \"240\") or "
            f"<n>D|W|M|S (\"1D\", \"1W\"), got {_shown(tf)}", "timeframe_invalid")
    return tf


def _bar_close_ms(open_ms: int, tf: str) -> int:
    """A bar's close when its feed has no time_close column: its open plus the
    timeframe, n calendar months (UTC) for M. Right for a 24x7 symbol; a
    session-bound one must carry time_close."""
    n = int(tf) if tf.isdigit() else int(tf[:-1])
    unit = "" if tf.isdigit() else tf[-1]
    if unit != "M":
        return open_ms + n * {"": 60_000, "S": 1_000, "D": 86_400_000,
                              "W": 604_800_000}[unit]
    secs, ms = divmod(open_ms, 1000)
    try:
        t = datetime.fromtimestamp(secs, tz=timezone.utc)
        month = t.month - 1 + n
        year, month = t.year + month // 12, month % 12 + 1
        day = min(t.day, calendar.monthrange(year, month)[1])
        return int(t.replace(year=year, month=month, day=day).timestamp()) * 1000 + ms
    except (ValueError, OverflowError, OSError):
        return None  # out of the calendar's range: refused by the caller


def _add_symbol_rows(rows, bars, closes, hasher):
    """Put a batch of (open, high, low, close, volume, timestamp, close time)
    into both arrays and the hash, and empty it for the next rows."""
    hasher.update(struct.pack("<" + "5dqq" * len(rows), *chain.from_iterable(rows)))
    bars.add(struct.pack("5dq" * len(rows), *chain.from_iterable(row[:6] for row in rows)))
    closes.add(struct.pack(f"{len(rows)}q", *(row[6] for row in rows)))
    rows.clear()


def _load_symbol_feed(path: Path, symbol: str, tf: str, own=False) -> dict:
    """One feed CSV -> ctypes bars and closes plus its record. Columns:
    timestamp (open, unix ms), open, high, low, close, optional volume (empty or
    NaN when the symbol publishes none) and optional time_close (unix ms); other
    columns are ignored. TradingView's file has `time` in place of timestamp
    (`_price_columns`). own: one of the chart's own feeds. A run gets no closes for
    these, so one that doesn't fit only brings the question whether the file holds
    bars of another timeframe (pf_bars.other_timeframe)."""
    where = f"--symbol-feeds: feed {symbol}@{tf} ({path})"
    beside = False  # whether a close doesn't fit

    def misplaced(line, ts, close, next_line=None, next_open=None):
        """The refusal of a row by its times and the next row's open, or None."""
        nonlocal beside
        if next_open is not None and next_open <= ts:
            return SymbolFeedsError(f"{where} line {next_line}: timestamps must increase",
                                    "feed_not_increasing")
        if close <= ts or (next_open is not None and close > next_open):
            beside = True
            return None if own else SymbolFeedsError(
                f"{where} line {line}: its close {close} is not after its open {ts} "
                "and at or before the next bar's open (is the timeframe right?)",
                "feed_close_time_invalid")
        return None

    refusal = last = None
    batch = []
    hasher = hashlib.sha256(_SYMBOL_FEED_HASH_PREFIX)
    try:
        with _open_bars(path) as file:
            source = _CsvFile(file)
            with suppress(OSError):  # the rows below meet the same error in their turn
                source.count()
            bars, closes = _Records(BarC, source.rows), _Records(ctypes.c_int64, source.rows)
            reader = _price_rows(source.text("utf-8-sig"), *_feed_refusals(where), tf)
            header = reader.fieldnames or []
            columns, opened = _price_columns(header, int)
            missing = [c for c in ("timestamp", "open", "high", "low", "close")
                       if columns[c] not in header]
            if missing:
                raise SymbolFeedsError(f"{where}: no column {', '.join(missing)}",
                                       "feed_columns_missing")
            for row in reader:
                line = reader.line_num
                try:
                    ts = opened(row[columns["timestamp"]])
                    o, h, l, c = (float(row[columns[k]]) for k in ("open", "high", "low", "close"))
                    vol = (row.get(columns["volume"]) or "").strip()
                    v = float(vol) if vol else math.nan
                    cell = (row.get(columns["time_close"]) or "").strip()
                    close = int(cell) if cell else None  # empty: open + timeframe
                except _BadTime as e:
                    raise SymbolFeedsError(f"{where} line {line}: {e}",
                                           "feed_value_not_number") from None
                except (TypeError, ValueError):
                    raise SymbolFeedsError(f"{where} line {line}: not a number",
                                           "feed_value_not_number") from None
                if not all(math.isfinite(x) for x in (o, h, l, c)) or v < 0 or math.isinf(v):
                    raise SymbolFeedsError(
                        f"{where} line {line}: prices must be finite and volume "
                        "nonnegative or empty", "feed_value_invalid")
                if close is None:
                    close = _bar_close_ms(ts, tf)
                if not all(x is not None and abs(x) <= _SYMBOL_STAMP_MAX for x in (ts, close)):
                    raise SymbolFeedsError(
                        f"{where} line {line}: a time must be unix milliseconds "
                        f"within +-{_SYMBOL_STAMP_MAX}", "feed_time_out_of_range")
                # In order, the bar before closes after its open and by this open.
                if last and not last[1] < last[2] <= ts and not refusal:
                    refusal = misplaced(*last, line, ts)
                last = line, ts, close
                batch.append((o, h, l, c, v, ts, close))
                if len(batch) == _BAR_BULK_SLAB_ROWS:
                    _add_symbol_rows(batch, bars, closes, hasher)
            _add_symbol_rows(batch, bars, closes, hasher)
    except OSError as e:
        raise SymbolFeedsError(f"{where}: {e.strerror or e}", "feed_unreadable") from None
    except (UnicodeDecodeError, csv.Error) as e:
        raise SymbolFeedsError(f"{where}: not a UTF-8 CSV ({e})", "feed_not_utf8_csv") from None
    # The order of the rows is judged only once every row could be read.
    if last and not refusal:
        refusal = misplaced(*last)
    if refusal:
        raise refusal
    # A header-only feed is installed as the engine documents it: its requests
    # read na on every bar (a symbol with no bars in the window).
    n, bars, closes = bars.count, bars.array(), closes.array()
    if beside:
        import pf_bars

        if why := pf_bars.other_timeframe(bars, tf):
            raise SymbolFeedsError(f"{where}: {why}", "feed_close_time_invalid")
    record = {"bars": n, "source_values_sha256": hasher.hexdigest()}
    if n:
        record.update(first_ts=bars[0].timestamp, last_ts=bars[n - 1].timestamp)
    return {"timeframe": tf, "bars": bars, "close_ms": closes, "n": n, "record": record}


def _session_rows(si):
    for key in ("session_corrections", "session_holidays"):
        rows = si.get(key, [])
        if not isinstance(rows, list):
            raise TypeError(f"syminfo.{key} must be an array")
        for row in rows:
            if key == "session_corrections":
                if (not isinstance(row, list) or len(row) != 2
                        or not isinstance(row[1], str) or "\0" in row[1]):
                    raise TypeError("expected [yyyymmdd, session]")
                date, session = row
            else:
                date, session = row, None
            if type(date) is not int or not 10000101 <= date <= 99991231:
                raise TypeError(f"invalid syminfo.{key} date")
            yield key, date, session


def _symbol_facts(doc, symbol: str) -> list:
    """Catalog facts and local session rows to pass to strategy_set_symbol_facts.
    Absent, null or empty values set nothing. The fields checked here come first, then
    every other text and number of the record and of its syminfo_metadata table."""
    if doc is None:
        return []
    si = doc.get("syminfo", doc) if isinstance(doc, dict) else None
    if not isinstance(si, dict):
        raise SymbolFeedsError(f"--symbol-feeds: {symbol}: syminfo must be an object",
                               "syminfo_not_object")
    facts = []
    for key, field in _SYMBOL_FACT_KEYS:
        value = si.get(key)
        if value is None or value == "":
            continue
        if field in ("mintick", "pointvalue"):
            try:
                ok = (isinstance(value, (int, float)) and not isinstance(value, bool)
                      and math.isfinite(float(value)) and value > 0)
            except OverflowError:  # an int beyond binary64
                ok = False
            if not ok:
                message = (f"--symbol-feeds: {symbol}: syminfo.{key} must be a positive "
                           f"finite number, got {_shown(value)}")
                if field == "mintick":
                    raise SymbolFeedsError(message, "syminfo_mintick_invalid")
                raise SyminfoError(message, "symbol_metadata_rejected", {"field": "point_value"})
            facts.append((field, float(value)))
        else:
            hours = key in ("session", "regular_hours", "extended_hours")
            limit = _SYMBOL_HOURS_MAX if hours else _SYMBOL_KEY_MAX
            facts.append((field, _symbol_text(value, f"{symbol}: syminfo.{key}", limit)))
    try:
        for field, date, session in _session_rows(si):
            facts.append((field, str(date) if session is None else f"{date}={session}"))
    except TypeError as error:
        raise SymbolFeedsError(f"--symbol-feeds: {symbol}: {error}", "session_date_invalid") from None
    checked = {key for key, _ in _SYMBOL_FACT_KEYS}
    for table in (_with_at_zero(si, f"--symbol-feeds: {symbol}: "), si.get("syminfo_metadata")):
        if isinstance(table, dict):
            # The chart's record can list its trading days one by one. For another symbol these names set nothing, and
            # thousands of them would hold the strategy up. So they stay here, and _ignored_names_note tells of them.
            facts.extend((key, value) for key, value in _other_fields(table, checked)
                         if not key.startswith("symbol_calendar_") and key != "trades_at_zero")
    return facts


def _read_symbol_index(index_path):
    """One parser for chart selection and feeds; duplicate keys remain refusals."""
    def unique(pairs):
        out = {}
        for k, v in pairs:
            if k in out:
                raise SymbolFeedsError(f"--symbol-feeds: duplicate key {_shown(k)}",
                                       "index_duplicate_key")
            out[k] = v
        return out
    try:
        doc = json.loads(index_path.read_text(encoding="utf-8"), object_pairs_hook=unique)
    except OSError as e:
        raise SymbolFeedsError(f"--symbol-feeds: {index_path}: {e.strerror or e}",
                               "index_unreadable") from None
    except (ValueError, RecursionError) as e:
        if isinstance(e, SymbolFeedsError):
            raise
        raise SymbolFeedsError(f"--symbol-feeds: {index_path} is not JSON: {e}",
                               "index_not_json") from None
    symbols = doc.get("symbols") if isinstance(doc, dict) else None
    if not isinstance(symbols, dict):
        raise SymbolFeedsError('--symbol-feeds: the index must be {"symbols": {...}}',
                               "index_shape")
    return doc


def _index_chart_path(doc, index_path):
    if "chart" not in doc:
        return None
    chart = doc["chart"]
    if (not isinstance(chart, dict) or set(chart) != {"symbol", "tf", "file"}
            or not isinstance(chart["symbol"], str)
            or not isinstance(chart["file"], str) or not chart["file"]
            or not _file_name_ok(chart["file"]) or not chart["file"].endswith(".bin")):
        raise SymbolFeedsError('--symbol-feeds: chart must be {"symbol": STR, "tf": TF, "file": BIN}',
                               "index_shape")
    import pf_bars
    try:
        pf_bars.canonical_timeframe(chart["tf"])
    except pf_bars.BarsError as error:
        raise ChartBarsError(str(error), error.code_args["reason"]) from None
    return index_path.parent / chart["file"]


def _resolve_chart_source(args):
    """Exactly one chart; an index and explicit binary may name the same file."""
    chart = (_index_chart_path(_read_symbol_index(args.symbol_feeds), args.symbol_feeds)
             if args.symbol_feeds else None)
    if args.ohlcv is not None and (args.ohlcv_bin is not None or chart is not None):
        raise _request_invalid("error: --ohlcv requires exactly one chart source", "ohlcv")
    if args.ohlcv_bin is not None and chart is not None:
        same = args.ohlcv_bin.resolve() == chart.resolve()
        if not same:
            try:
                same = os.path.samefile(args.ohlcv_bin, chart)
            except OSError:
                pass
        if not same:
            raise _request_invalid("error: --ohlcv-bin and the index chart must name the same file", "ohlcv_bin")
    binary = args.ohlcv_bin if args.ohlcv_bin is not None else chart
    if args.ohlcv is None and binary is None and not getattr(args, "memory_plan", False):
        raise _request_invalid("error: one of --ohlcv, --ohlcv-bin or the index chart is required", "ohlcv")
    if binary is not None:
        args.ohlcv_bin = binary
        args.ohlcv = binary  # the effective input path used by the report


def load_symbol_feeds(index_path: Path, *, verify_bin="full", max_symbol_feeds=None) -> list:
    """Read all CSV/binary feeds before state construction, relative to the index.

    Alongside the required "symbols" object, --symbol-feeds accepts e.g.
    "own_feeds": {"1D": "chart-1D.csv"} for the chart instrument's own bars.
    Without them a completed day uses the aggregate of the chart's bars.
    The chart group has no symbol key (None cannot be a JSON object key),
    so it cannot collide with a named instrument. Binary feed records
    own their views; standalone callers close_symbol_feeds after strategy_free.
    A partially read index closes every map before propagating its refusal.
    """
    doc = _read_symbol_index(index_path)
    _index_chart_path(doc, index_path)
    with ExitStack() as pending:
        result = _load_index_feeds(index_path, doc, verify_bin, pending, max_symbol_feeds)
        pending.pop_all()  # success transfers ownership to the returned records
        return result


def _load_index_feeds(index_path, doc, verify_bin, pending, max_symbol_feeds, count=None):
    symbols = doc["symbols"]
    if max_symbol_feeds and len(symbols) > max_symbol_feeds:
        raise SymbolFeedsError(f"--symbol-feeds: more than {max_symbol_feeds} symbols",
                               "too_many_symbols")
    out, total = [], 0

    def load_group(key, feeds, syminfo=None):
        nonlocal total
        symbol = key if key is not None else "own_feeds"
        if not isinstance(feeds, dict):
            raise SymbolFeedsError(f"--symbol-feeds: {symbol}: feeds must be an object",
                                   "feeds_not_object")
        total += len(feeds)
        if max_symbol_feeds and total > max_symbol_feeds:
            raise SymbolFeedsError(f"--symbol-feeds: more than {max_symbol_feeds} feeds",
                                   "too_many_feeds")
        named = {}
        for tf, file in feeds.items():
            canonical = symbol_timeframe(tf)
            if canonical in named:
                raise SymbolFeedsError(
                    f"--symbol-feeds: {symbol}: two feeds at timeframe {canonical}",
                    "duplicate_timeframe")
            if not _count_in_index(file) and (not isinstance(file, str) or not file or not _file_name_ok(file)):
                raise SymbolFeedsError(
                    f"--symbol-feeds: {symbol}@{canonical}: the feed must name a CSV file",
                    "feed_path_invalid")
            named[canonical] = file if isinstance(file, int) else index_path.parent / file
        facts = _symbol_facts(syminfo, symbol)
        loaded = []
        for tf, path in named.items():
            if count is None and path.suffix == ".bin":
                feed = pending.enter_context(load_bars_bin(path, verify_bin=verify_bin, feed=True,
                                                           own=tf if key is None else ""))
                feed["timeframe"] = tf
            else:  # a memory plan only counts the rows
                feed = count(path, symbol, tf) if count else _load_symbol_feed(path, symbol, tf, own=key is None)
            loaded.append(feed)
        if key is not None or loaded:
            out.append({"symbol": key, "facts": facts, "feeds": loaded, "files": named, "syminfo": syminfo})

    for symbol, entry in symbols.items():
        _symbol_text(symbol, "a symbol")
        if not isinstance(entry, dict) or set(entry) - {"syminfo", "feeds"}:
            raise SymbolFeedsError(
                f'--symbol-feeds: {symbol}: an entry is {{"feeds": {{...}}, "syminfo": {{...}}}}',
                "entry_shape")
        load_group(symbol, entry.get("feeds", {}), entry.get("syminfo"))
    if "own_feeds" in doc:
        load_group(None, doc["own_feeds"])
    return out


def close_symbol_feeds(symbols):
    """Release ctypes views before their maps, after every installed state is freed."""
    for sym in symbols or ():
        for feed in sym["feeds"]:
            if isinstance(feed, _MappedBars):
                feed.close()


def _run_symbol_feeds(args, binary_inputs):
    if not args.symbol_feeds:
        return None
    # Keep the legacy call shape on the default path, including host test seams.
    options = {}
    if args.verify_bin != "full":
        options["verify_bin"] = args.verify_bin
    if getattr(args, "max_symbol_feeds", None):
        options["max_symbol_feeds"] = args.max_symbol_feeds
    symbols = load_symbol_feeds(args.symbol_feeds, **options)
    binary_inputs.callback(close_symbol_feeds, symbols)
    return _tell_long_bars(_judged_feeds(args, symbols))


def _release_copied_feeds(symbols):
    for sym in symbols or ():
        for feed in sym["feeds"]:
            if not isinstance(feed, _MappedBars) and not feed.get("lent"):
                feed["bars"] = feed["close_ms"] = None


def _split_feed_groups(groups):
    """The loader appends the chart group last, only if it has feeds."""
    if groups and groups[-1]["symbol"] is None:
        return groups[:-1], groups[-1]["feeds"]
    return groups, ()


def install_symbol_feeds(lib, strat, symbols) -> None:
    """Install named instruments' facts and feeds, then the chart's own feeds.
    Named instruments' rows are lent through strategy_free, own feeds are copied.
    A setter's refusal keeps run_json's text, with the engine's code and
    arguments for it when the library reports one (the engine names why it
    refused: a specific symbol_feeds_refused reason, out_of_memory, an engine
    fault), else symbol_feeds_refused{reason: engine_refused}."""
    symbols, own = _split_feed_groups(symbols)
    if own and not hasattr(lib, "strategy_set_native_security_feed"):
        raise SymbolFeedsError(
            "--symbol-feeds: the strategy library has no strategy_set_native_security_feed, "
            "so the chart's own feeds cannot be installed", "library_without_symbol_feeds")
    missing = [n for n in _SYMBOL_FEED_SETTERS if not hasattr(lib, n)] if symbols else []
    lend = getattr(lib, "strategy_set_symbol_feed_borrowed_v1", None)
    if lend is None and any(isinstance(f, _MappedBars) for sym in symbols for f in sym["feeds"]):
        missing.append("strategy_set_symbol_feed_borrowed_v1")
    if missing:
        raise SymbolFeedsError(
            f"--symbol-feeds: the strategy library has no {', '.join(missing)}, so "
            "other symbols' bars cannot be installed (engine 1.0.0 or later)",
            "library_without_symbol_feeds")

    def refused(what, csv=False):
        detail = ""
        if hasattr(lib, "strategy_get_last_error"):
            err = lib.strategy_get_last_error(strat)
            detail = err.decode("utf-8", "replace") if err else ""
        if csv:  # the same words whether the rows are lent or copied
            detail = detail.replace("_feed_borrowed_v1: ", "_feed: ", 1)
        error = SymbolFeedsError(f"--symbol-feeds: the engine refused {what}"
                                 + (f": {detail}" if detail else ""), "engine_refused")
        engine = engine_failure_code(lib, strat)
        if engine and engine[0]:
            error.code, error.code_args = engine
        raise error

    for sym in symbols:
        key = sym["symbol"].encode()
        for field, value in sym["facts"]:
            text = repr(value) if isinstance(value, float) else value
            if lib.strategy_set_symbol_facts(strat, key, field.encode(), text.encode()) != 0:
                refused(f"the {field} of {sym['symbol']}")
        for feed in sym["feeds"]:
            setter, feed["lent"] = lend or lib.strategy_set_symbol_feed, lend is not None
            if setter(strat, key, feed["timeframe"].encode(),
                      feed["bars"], feed["close_ms"], feed["n"]) != 0:
                refused(f"the feed {sym['symbol']}@{feed['timeframe']}", not isinstance(feed, _MappedBars))
    for feed in own:
        if lib.strategy_set_native_security_feed(
                strat, feed["timeframe"].encode(), feed["bars"], feed["n"]) != 0:
            refused(f"the chart's own feed at {feed['timeframe']}")


def _feed_records(feeds):
    return {feed["timeframe"]: feed["record"] for feed in feeds}


def symbol_feeds_record(symbols) -> dict:
    """applied_runtime["symbol_feeds"]: what was installed, so a run with other
    symbols' bars has its own fingerprint digest."""
    def fact_record(pairs):
        result = {}
        for key, value in pairs:
            if key in ("session_corrections", "session_holidays"):
                result.setdefault(key, []).append(value)
            else:
                result[key] = value
        return result

    return {"canonicalization": SYMBOL_FEED_CANONICALIZATION,
            "symbols": {sym["symbol"]: {
                "facts": fact_record(sym["facts"]),
                "feeds": _feed_records(sym["feeds"]),
            } for sym in symbols}}


def _record_feeds(runtime, groups):
    symbols, own = _split_feed_groups(groups)
    if symbols:
        runtime["symbol_feeds"] = symbol_feeds_record(symbols)
    if own:
        runtime["own_feeds"] = _feed_records(own)


# --- Recorded outputs (--outputs) --------------------------------------------
#
# A library that records outputs (docs/outputs.md) exports
# strategy_outputs_api_version and its manifest; every library built on an
# engine with the group has the readers. The harness switches recording on
# before the run, then reads the rows, the run constants and the events once,
# after it: a batch caller never clears.

OUTPUTS_API_VERSION = 1
OUTPUTS_SCHEMA_VERSION = "pineforge-outputs/v1"
OUTPUTS_MESSAGE_FORMAT = "pineforge/v1"
OUTPUT_PHASES = {0: "batch", 1: "warmup", 2: "realtime"}
_INT64_MIN = -(2 ** 63)
_OUTPUTS_EXPORTS = (
    "strategy_outputs_manifest", "strategy_outputs_set_enabled",
    "strategy_outputs_series_count", "strategy_outputs_bars_len",
    "strategy_outputs_bar_times_copy", "strategy_outputs_series_copy",
    "strategy_outputs_events_len", "strategy_outputs_event_get",
    "strategy_outputs_constants_copy")
_NO_OUTPUTS = ("--outputs: this library records no outputs (compile the script as an "
               "indicator, or with outputs on)")


def _outputs_incompatible(text: str, reason: str) -> OutputsError:
    return OutputsError("--outputs: " + text, "strategy_library_incompatible",
                        {"reason": reason})


def require_outputs(lib) -> None:
    """OutputsError unless `lib` records outputs, has every export recording
    reads, and answers the outputs API version this harness reads."""
    if not hasattr(lib, "strategy_outputs_api_version"):
        raise OutputsError(_NO_OUTPUTS, "outputs_rejected", {"reason": "not_declared"})
    for name in _OUTPUTS_EXPORTS:
        if not hasattr(lib, name):
            raise _outputs_incompatible(
                f"the library lacks {name}, which recording needs; rebuild.",
                "outputs_api_mismatch")
    version = int(lib.strategy_outputs_api_version())
    if version != OUTPUTS_API_VERSION:
        raise _outputs_incompatible(
            f"the library's outputs API version is {version}, the harness reads "
            f"{OUTPUTS_API_VERSION}; rebuild.", "outputs_api_mismatch")


def enable_outputs(lib, strat) -> None:
    """Switch recording on for `strat`. A refusal is the engine's own failure,
    its text after "--outputs: " and its code from the getters."""
    if lib.strategy_outputs_set_enabled(strat, 1) == 0:
        return
    text = ""
    if hasattr(lib, "strategy_get_last_error"):
        text = _c_text(lib.strategy_get_last_error(strat))
    engine = engine_failure_code(lib, strat)
    code, args = engine if engine is not None and engine[0] else (
        "outputs_rejected", {"reason": "not_declared"})
    raise OutputsError("--outputs: " + (text or "the library refused to record"), code, args)


def _outputs_manifest(lib, strat) -> bytes:
    required = ctypes.c_size_t(0)
    error = ctypes.create_string_buffer(512)
    lib.strategy_outputs_manifest(strat, None, 0, ctypes.byref(required), error, len(error))
    status = -1
    buffer = None
    if required.value > 0:
        buffer = ctypes.create_string_buffer(required.value)
        status = lib.strategy_outputs_manifest(strat, buffer, required.value,
                                               ctypes.byref(required), error, len(error))
    if status != 0 or buffer is None:
        raise _outputs_incompatible(
            "the library returned no outputs manifest: "
            + error.value.decode("utf-8", "replace"), "outputs_manifest_invalid")
    return buffer.raw[:required.value - 1]


def make_outputs_reader(lib, strat):
    """The reader build_outputs_block takes: callables over the C readers of
    `strat`. Each copies when called; an event's message is copied out with
    the event (the library lends it only until the next call that runs or
    clears)."""

    def times(which):
        n = max(0, int(lib.strategy_outputs_bars_len(strat)))
        opens, closes = (ctypes.c_int64 * 4096)(), (ctypes.c_int64 * 4096)()
        for offset in range(0, n, 4096):
            count, written = min(4096, n - offset), ctypes.c_int64()
            if lib.strategy_outputs_bar_times_copy(
                    strat, offset, opens, closes, count, ctypes.byref(written)) != 0:
                raise _outputs_incompatible("the bar times could not be read",
                                            "outputs_api_mismatch")
            for index in range(written.value):
                yield (opens if which == "open" else closes)[index]
            if written.value < count:
                break

    def bar_times():
        return (_JSONRecordArray(lambda: times("open")),
                _JSONRecordArray(lambda: times("close")))

    def series(slot):
        def values():
            n = max(0, int(lib.strategy_outputs_bars_len(strat)))
            buffer = (ctypes.c_double * 4096)()
            for offset in range(0, max(n, 1), 4096):
                count, written = min(4096, n - offset), ctypes.c_int64()
                if lib.strategy_outputs_series_copy(
                        strat, slot, offset, buffer, count, ctypes.byref(written)) != 0:
                    raise _outputs_incompatible(f"series slot {slot} could not be read",
                                                "outputs_api_mismatch")
                for index in range(written.value):
                    yield buffer[index]
                if written.value < count:
                    break
        return _JSONRecordArray(values)

    def constants():
        n = int(lib.strategy_outputs_constants_copy(strat, None, 0))
        values = (ctypes.c_double * max(n, 1))()
        if n > 0:
            lib.strategy_outputs_constants_copy(strat, values, n)
        return list(values[:max(n, 0)])

    def events():
        for index in range(int(lib.strategy_outputs_events_len(strat))):
            event = OutputEventC()
            if lib.strategy_outputs_event_get(strat, index, ctypes.byref(event),
                                              ctypes.sizeof(event)) != 0:
                raise _outputs_incompatible(f"event {index} could not be read",
                                            "outputs_api_mismatch")
            # Read the pointer itself: a c_char_p field access would copy the
            # complete message. Consume its bounded UTF-8 chunks before the
            # next event getter, while the library still lends the text.
            address = ctypes.c_void_p.from_buffer(event, OutputEventC.message.offset).value
            yield types.SimpleNamespace(
                **{name: (_JSONUTF8(address) if address else None) if name == "message"
                   else getattr(event, name) for name, _ in OutputEventC._fields_})

    return types.SimpleNamespace(
        manifest=lambda: _outputs_manifest(lib, strat),
        bar_times=bar_times,
        series_count=lambda: int(lib.strategy_outputs_series_count(strat)),
        series=series,
        constants=constants,
        events=events,
    )


def _output_value(value, encoding):
    """A slot or constant value: null when not finite, an integer under the
    rgba-u32 encoding, else the double."""
    number = _num(value)
    if number is not None and encoding == "rgba-u32":
        return int(number)
    return number


def _output_time(ms) -> int | None:
    ms = int(ms)
    return None if ms == _INT64_MIN else ms


def _manifest_entries(manifest: dict, key: str, fields: tuple) -> list:
    """Validate the indices and output IDs this reader consumes before use."""
    entries = manifest.get(key, [])
    if not isinstance(entries, list) or not all(
            isinstance(e, dict) and all(f in e for f in fields) for e in entries):
        raise _outputs_incompatible(
            f"the outputs manifest's {key} is not a list of entries with {', '.join(fields)}",
            "outputs_manifest_invalid")
    for entry in entries:
        for field in fields:
            value = entry[field]
            if field in ("index", "slot"):
                valid = type(value) is int and value >= 0
            else:
                valid = isinstance(value, str) and bool(value)
            if not valid:
                raise _outputs_incompatible(
                    f"the outputs manifest's {key} entry has an invalid {field}",
                    "outputs_manifest_invalid")
    return entries


def build_outputs_block(reader) -> dict:
    """The report's "outputs" block, from a reader of callables (see
    make_outputs_reader): manifest() -> the raw manifest bytes,
    bar_times() -> (opens, closes), series_count() -> int,
    series(slot) -> [double], constants() -> [double], events() -> records
    with the fields of pf_output_event_v1_t (message as bytes or None).

    series[] has one entry per manifest series[] entry, in slot order;
    hlines[] one per hline output, its price the run constant its manifest
    entry names (null when na or not written, as in a run with no rows);
    an event of an alert output also carries the output's freq. A manifest
    that is not a JSON object, names a slot the library does not record, or
    lacks an output an event names is an OutputsError."""
    raw = reader.manifest()
    try:
        manifest = json.loads(raw)
    except (ValueError, UnicodeDecodeError, RecursionError) as error:
        raise _outputs_incompatible(f"the outputs manifest is not JSON: {error}",
                                    "outputs_manifest_invalid") from None
    if not isinstance(manifest, dict):
        raise _outputs_incompatible("the outputs manifest is not a JSON object",
                                    "outputs_manifest_invalid")
    output_entries = _manifest_entries(manifest, "outputs", ("index", "id"))
    series_entries = _manifest_entries(manifest, "series", ("slot", "output"))
    constant_entries = _manifest_entries(manifest, "constants", ("index",))
    outputs = {entry["index"]: entry for entry in output_entries}
    opens, closes = reader.bar_times()
    slots = reader.series_count()
    series = []
    for entry in sorted(series_entries, key=lambda e: e["slot"]):
        slot = entry["slot"]
        if not isinstance(slot, int) or not 0 <= slot < slots:
            raise _outputs_incompatible(
                f"the outputs manifest names series slot {slot}, which the library "
                f"does not record", "outputs_manifest_invalid")
        encoding = entry.get("encoding")
        series.append({"slot": slot, "output": entry.get("output"),
                       "values": [_output_value(v, encoding) for v in reader.series(slot)]})
    encodings = {entry["index"]: entry.get("encoding") for entry in constant_entries}
    constants = [_output_value(v, encodings.get(k)) for k, v in enumerate(reader.constants())]
    hlines = []
    for entry in output_entries:
        if entry.get("kind") != "hline":
            continue
        price = entry.get("price")
        index = price.get("constant") if isinstance(price, dict) else None
        hlines.append({"output": entry.get("id"),
                       "price": (constants[index] if isinstance(index, int)
                                 and 0 <= index < len(constants) else None)})
    events = []
    for event in reader.events():
        events.append(_report_output_event(event, outputs))
    return {
        "schema_version": OUTPUTS_SCHEMA_VERSION,
        "message_format": manifest.get("message_format", OUTPUTS_MESSAGE_FORMAT),
        "manifest_sha256": hashlib.sha256(raw).hexdigest(),
        "manifest": manifest,
        "bars": {"open_ms": [_output_time(t) for t in opens],
                 "close_ms": [_output_time(t) for t in closes]},
        "series": series,
        "constants": constants,
        "hlines": hlines,
        "events": events,
    }


def fmt_utc(ms: int) -> str:
    return datetime.fromtimestamp(
        ms / 1000, tz=timezone.utc).strftime("%Y-%m-%d %H:%M UTC")


def _num(x):
    """Publish missing and non-finite report doubles as JSON null."""
    if x is None:
        return None
    f = float(x)
    return f if math.isfinite(f) else None


# The JSON report keys of pf_equity_stats_t's two monthly ratios. They are
# report-schema names: the C fields are sharpe_monthly / sortino_monthly (their
# pre-1.0 spellings were removed for 1.0), the keys did not change (ADR-0001,
# "Deprecated public spellings").
EQUITY_REPORT_KEYS = {"sharpe_monthly": "sharpe_tv", "sortino_monthly": "sortino_tv"}


# Proportional annualisation (revision 3.1): a span under one day annualises cagr
# by the simple proportional form; one day or more keeps the compounded form. The
# bound is docker/report_annualization.def's; run_json.py ships alone, so
# tests/test_run_json_nonfinite_report.py pins this copy to the native one.
MIN_ANNUALIZATION_SPAN_MS = 86_400_000


def _annualization_diagnostics(curve, metrics, trades=(), window_anchor=False,
                               initial_capital=None):
    """Name the simple proportional form of cagr, and of the calmar made from it.

    No span makes cagr, calmar, sharpe_bar or sortino_bar null, so the writer
    names the form from what it holds. Under one day the kernel always takes
    the simple form: a finite cagr on a positive sub-day span is flagged. From
    one day on it takes the compounded form unless that is not finite, so the
    writer repeats the kernel's arithmetic using the ratio of the closing
    account to the engine's initial capital when the optional
    strategy_initial_capital export supplied a finite positive value. Older
    libraries without that export fall back to the first mark only when the
    rows prove it untouched: the selected-window anchor (window_anchor), or no
    open profit and no trade entered at it. An invalid exported value also uses
    that fallback. With no such proof the writer makes no claim and names
    nothing. calmar is cagr over the drawdown percent, so it carries the same
    flag as the cagr it was computed from: its key is present exactly when the
    cagr key is and calmar is not null (zero drawdown leaves it null: then no
    calmar key). The bar ratios use one formula on every span and have no
    reason.
    Python's integer subtraction is exact across the full int64 timestamp
    domain; convert the difference to double just as the kernel does.
    """
    cagr = metrics["equity"]["cagr"]
    if not curve or cagr is None or not math.isfinite(cagr):
        return {}
    point = curve[-1]
    first, last = curve[0]["time_ms"], point["time_ms"]
    span_ms = float(last - first) if last >= first else -float(first - last)
    if not span_ms > 0:
        return {}
    if span_ms < MIN_ANNUALIZATION_SPAN_MS:
        form = "simple_proportional_subday"
    else:
        capital = initial_capital
        try:
            valid_capital = (
                capital is not None and math.isfinite(capital) and capital > 0)
        except (TypeError, ValueError, OverflowError):
            valid_capital = False
        if not valid_capital:
            if not window_anchor and (curve[0]["open_profit"] != 0
                                      or any(row["entry_bar_index"] <= 0 for row in trades)):
                return {}
            capital = curve[0]["equity"]
        # A fill can leave the last point at a different price from the close.
        if None in (capital, point["equity"], metrics["equity"]["open_pl"], point.get("open_profit", 0.0)):
            return {}
        final = point["equity"] + (metrics["equity"]["open_pl"] - point.get("open_profit", 0.0))
        if not (math.isfinite(capital) and capital > 0 and math.isfinite(final) and final > 0):
            return {}
        span_years = span_ms / (365.25 * 86400.0 * 1000.0)
        try:
            compounded = (math.pow(final / capital, 1.0 / span_years) - 1.0) * 100.0
        except OverflowError:
            compounded = math.inf
        if math.isfinite(compounded):
            return {}
        form = "simple_proportional_overflow"
    if metrics["equity"]["calmar"] is None:
        return {"cagr": form}
    return {"cagr": form, "calmar": form}


def _annualization_block(curve, metrics, trades=(), window_anchor=False,
                         initial_capital=None) -> dict:
    """The diagnostics entry for revision 3.1: present only when cagr used a simple form."""
    reasons = _annualization_diagnostics(
        curve, metrics, trades, window_anchor, initial_capital)
    return {"annualization": reasons} if reasons else {}


def _stats_dict(s) -> dict:
    """Serialize a pf_trade_stats_t / pf_equity_stats_t ctypes struct to a dict,
    keying off each field's ctype: integer counters stay ints, every double is
    normalized through _num.
    Driven by _fields_ so it tracks the struct verbatim;
    an equity struct's two monthly ratios take their EQUITY_REPORT_KEYS."""
    keys = EQUITY_REPORT_KEYS if isinstance(s, EquityStatsC) else {}
    out = {}
    for name, ctype in s._fields_:
        v = getattr(s, name)
        out[keys.get(name, name)] = _num(v) if ctype is ctypes.c_double else int(v)
    return out


def build_report_dict(report: ReportC, ohlcv_path: Path,
                      n_bars: int, first_ts: int, last_ts: int,
                      elapsed: float,
                      applied_inputs: dict[str, str],
                      applied_overrides: dict[str, str],
                      applied_runtime: dict[str, object] | None = None,
                      trade_entry_incarnations=None,
                      window_anchor: bool = False,
                      initial_capital=None, replay=None, replay_rows=None) -> dict:
    if replay is not None or replay_rows is not None:
        return _annotate_replay_report(
            _canonical_report_dict(
                report, ohlcv_path, n_bars, first_ts, last_ts, elapsed,
                applied_inputs, applied_overrides, applied_runtime,
                trade_entry_incarnations, window_anchor, initial_capital),
            replay, replay_rows)
    # window_anchor: the curve's first point is the selected-window anchor. It
    # remains the fallback proof when the runtime lacks strategy_initial_capital.
    def trade_at(i):
        t = report.trades[i]
        return {
            "n":            i + 1,
            "side":         "long" if t.is_long else "short",
            "entry_time":   int(t.entry_time),
            "exit_time":    int(t.exit_time),
            "entry_price":  _num(t.entry_price),
            "exit_price":   _num(t.exit_price),
            "qty":          _num(t.qty),
            "pnl":          _num(t.pnl),
            "pnl_pct":      _num(t.pnl_pct),
            "max_runup":    _num(t.max_runup),
            "max_drawdown": _num(t.max_drawdown),
            "commission":      _num(t.commission),
            "entry_bar_index": int(t.entry_bar_index),
            "exit_bar_index":  int(t.exit_bar_index),
            "open_at_end":     bool(t.open_at_end),
            "entry_incarnation": (
                int(trade_entry_incarnations(i))
                if callable(trade_entry_incarnations) else int(trade_entry_incarnations[i])
                if trade_entry_incarnations is not None
                and i < len(trade_entry_incarnations) else 0
            ),
            "entry_commission": _num(t.entry_commission),
        }

    n = int(report.trades_len)
    trades = _JSONRecordArray(lambda: (trade_at(i) for i in range(n)), n, trade_at)
    open_counts = int(report.metrics.all.num_trades) == n  # as in _sink_summary
    best, worst = math.nan, math.nan  # none before the first close
    closed, wins, losses, cum, peak, max_dd = 0, 0, 0, 0.0, 0.0, 0.0
    for i in range(n):
        p = float(report.trades[i].pnl)
        if open_counts or not report.trades[i].open_at_end:
            # Start with the first close and keep its sign on zero ties.
            best = _extreme(max, best, p) if closed else p
            worst = _extreme(min, worst, p) if closed else p
            closed += 1
            wins += int(p > 0)
            losses += int(p < 0)
        cum += p
        peak = _extreme(max, peak, cum)
        max_dd = _extreme(min, max_dd, cum - peak)
    if closed and math.isnan(worst):
        # A missing profit has no sign left in its row; the engine counted it.
        wins, losses = int(report.metrics.all.num_wins), int(report.metrics.all.num_losses)

    # Computed trading metrics (ABI v2): all/longs/shorts trade stats + the
    # equity-curve-derived block (sharpe/sortino/cagr/calmar/...). See the
    # report-schema + metrics reference pages for per-field definitions.
    m = report.metrics
    metrics = {
        "all":    _stats_dict(m.all),
        "longs":  _stats_dict(m.longs),
        "shorts": _stats_dict(m.shorts),
        "equity": _stats_dict(m.equity),
    }

    # Per-script-bar equity curve (ABI v2). equity_curve may be NULL if a
    # mid-run exception truncated it (len then 0); guard the pointer deref.
    def point_at(i):
        p = report.equity_curve[i]
        return {"time_ms": int(p.time_ms), "equity": _num(p.equity),
                "open_profit": _num(p.open_profit)}

    points = int(report.equity_curve_len) if report.equity_curve else 0
    equity_curve = _JSONRecordArray(
        lambda: (point_at(i) for i in range(points)), points, point_at)
    # _validate_report_result reads each row of both before the report is written.
    trades.checked = equity_curve.checked = True
    if isinstance(report.equity_curve, ctypes.POINTER(EquityPointC)):
        _take_rows_in_blocks(report, trades, equity_curve, trade_entry_incarnations)

    return {
        "engine": "pineforge",
        "input": {
            "ohlcv":      str(ohlcv_path),
            "bars":       n_bars,
            # None only for a selected-window run whose evaluated feed is empty
            # (first_ts/last_ts None); an ordinary run always passes integers.
            "first_ts":   None if first_ts is None else int(first_ts),
            "last_ts":    None if last_ts is None else int(last_ts),
            "first_time": None if first_ts is None else fmt_utc(first_ts),
            "last_time":  None if last_ts is None else fmt_utc(last_ts),
        },
        "applied_inputs":    applied_inputs,
        "applied_overrides": applied_overrides,
        "applied_runtime":   applied_runtime or {},
        "elapsed_seconds":   round(elapsed, 4),
        "summary": {
            "total_trades":   closed,
            "wins":           wins,
            "losses":         losses,
            "win_rate_pct":   round((wins / closed * 100.0) if closed else 0.0, 4),
            "net_pnl":        _num(report.net_profit),
            "avg_trade":      _num(float(report.net_profit) / closed) if closed else 0.0,
            "best_trade":     _num(best),
            "worst_trade":    _num(worst),
            "max_drawdown":   _num(max_dd),
            "bars_processed": int(report.input_bars_processed),
        },
        "diagnostics": {
            "input_bars_processed":         int(report.input_bars_processed),
            "script_bars_processed":        int(report.script_bars_processed),
            "magnifier_sub_bars_total":     int(report.magnifier_sub_bars_total),
            "magnifier_sample_ticks_total": int(report.magnifier_sample_ticks_total),
            "bar_magnifier_enabled":        bool(report.bar_magnifier_enabled),
            **{k: v for k, v in (applied_runtime or {}).items() if k == "list_limits"},
            **_annualization_block(equity_curve, metrics, trades, window_anchor, initial_capital),
        },
        "trades": trades,
        "metrics": metrics,
        "equity_curve": equity_curve,
    }


def _take_rows_in_blocks(report, trades, equity_curve, incarnations):
    """Let the run's C arrays be checked and written many rows at a time."""
    from pf_sink import doubtful_trades, point_texts, trade_texts

    def place(rows):
        return ctypes.cast(rows, ctypes.c_void_p).value

    def one_of(rows):
        return lambda i: json.dumps(rows[i], separators=(",", ":"), allow_nan=False)

    def incarnation(i):
        if callable(incarnations):
            return int(incarnations(i))
        return int(incarnations[i]) if incarnations is not None and i < len(incarnations) else 0

    trades.texts = lambda: trade_texts(
        place(report.trades), len(trades), incarnation, one_of(trades))
    equity_curve.texts = lambda: point_texts(
        place(report.equity_curve), len(equity_curve), one_of(equity_curve))
    trades.doubtful = lambda: (
        trades[i] for i in doubtful_trades(place(report.trades), len(trades)))
    equity_curve.doubtful = tuple  # none: a point may miss its numbers, and then writes null


def _rows_to_check(rows):
    """All of them, but of the run's C arrays only those that could be refused."""
    doubtful = getattr(rows, "doubtful", None)
    return rows if doubtful is None else doubtful()


def _extreme(compare, previous, value):
    # min/max alone can silently discard an unordered operand.
    return compare(previous, value) if math.isfinite(previous) and math.isfinite(value) else math.nan


def _validate_report_result(out: dict, *, validate_summary: bool = True,
                            equity_only: bool = False) -> None:
    """Check the assembled JSON values. Native absences have become null."""
    if "replay" in out:
        _validate_replay_result(out, equity_only=equity_only)
    if not equity_only:
        for trade in _rows_to_check(out["trades"]):
            for key, field in (
                ("entry_price", "trades.entry_price"),
                ("exit_price", "trades.exit_price"),
                ("qty", "trades.qty"), ("pnl", "trades.pnl"), ("pnl_pct", "trades.pnl_pct"),
                ("max_runup", "trades.max_runup"),
                ("max_drawdown", "trades.max_drawdown"),
                ("commission", "trades.commission"),
            ):
                # A calculated value may be missing, the units may not.
                if (key == "qty" if trade[key] is None else not math.isfinite(trade[key])):
                    raise RunFailure(f"the report result {field} is not finite",
                                     "report_result_invalid",
                                     {"field": field, "reason": "nonfinite"})
        if not validate_summary:
            return
        for key, field in (
            ("win_rate_pct", "summary.win_rate_pct"),
            ("net_pnl", "summary.net_pnl"),
            ("avg_trade", "summary.avg_trade"),
            ("best_trade", "summary.best_trade"),
            ("worst_trade", "summary.worst_trade"),
            ("max_drawdown", "summary.max_drawdown"),
        ):
            if out["summary"][key] is not None and not math.isfinite(out["summary"][key]):
                raise RunFailure(f"the report result {field} is not finite",
                                 "report_result_invalid",
                                 {"field": field, "reason": "nonfinite"})
        for block in ("all", "longs", "shorts", "equity"):
            for name, value in out["metrics"][block].items():
                if value is not None and not math.isfinite(value):
                    metric_field = f"metrics.{block}.{name}"
                    raise RunFailure(f"the report result {metric_field} is not finite",
                                     "report_result_invalid",
                                     {"field": metric_field, "reason": "nonfinite"})
    for point in _rows_to_check(out["equity_curve"]):
        for key, field in (
            ("equity", "equity_curve.equity"),
            ("open_profit", "equity_curve.open_profit"),
        ):
            if point[key] is not None and not math.isfinite(point[key]):
                raise RunFailure(f"the report result {field} is not finite",
                                 "report_result_invalid",
                                 {"field": field, "reason": "nonfinite"})


def _request_invalid(text: str, option: str, exit_status: int = 1) -> RunFailure:
    return RunFailure(text, "run_request_invalid", {"option": option},
                      exit_status=exit_status)


def _utf8_option(text: str, label: str) -> bytes:
    """A command-line option's text as UTF-8 bytes. A non-UTF-8 byte in it (which
    Python keeps from argv as a lone surrogate) is run_request_invalid{option}."""
    try:
        return text.encode("utf-8")
    except UnicodeEncodeError:
        option = label.lstrip("-").replace("-", "_")
        raise _request_invalid(f"error: {label} must hold UTF-8 text",
                               option if option in _RUN_REQUEST_OPTIONS else "arguments") from None


def _json_kind(value) -> str:
    """A JSON value that is neither a string nor a number, as a refusal names it."""
    if value is None or isinstance(value, bool):
        return json.dumps(value)
    return "an array" if isinstance(value, list) else "an object"


def parse_kv_json(s: str | None, label: str) -> dict[str, str]:
    """Parse a JSON object of {key: value} into a {str: str} map.
    Empty / None / "{}" → {}. Non-object payloads abort with a clear
    error so junk env vars don't silently noop: run_request_invalid{option}
    (the label without its dashes). A value is a string or a number; a number
    is passed as str() spells it, as it always was ("5", "0.5", "1000.0" for
    1e3). A boolean, null, array or object is refused before any setter runs,
    rather than passed as Python spells it ("True", "None")."""
    if not s or s.strip() in ("", "{}"):
        return {}
    option = label.lstrip("-").replace("-", "_")
    try:
        obj = json.loads(s)
    except (ValueError, RecursionError) as e:  # ValueError: also an int over 4300 digits
        raise _request_invalid(f"error: {label} is not valid JSON: {e}", option) from None
    if not isinstance(obj, dict):
        raise _request_invalid(
            f"error: {label} must be a JSON object, got {type(obj).__name__}", option)
    for key, value in obj.items():
        if isinstance(value, bool) or not isinstance(value, (str, int, float)):
            raise _request_invalid(
                f"error: {label}: {_shown(key)} must be a string or a number, "
                f"got {_json_kind(value)}", option)
    out = {str(k): str(v) for k, v in obj.items()}
    for text in (*out, *out.values()):
        try:
            text.encode("utf-8")
        except UnicodeEncodeError:  # a lone surrogate escape
            raise _request_invalid(f"error: {label} must hold UTF-8 text", option) from None
    return out


# MagnifierDistribution enum values mirror include/pineforge/magnifier.hpp.
MAGNIFIER_DISTS = {
    "uniform":      0,
    "cosine":       1,
    "triangle":     2,
    "endpoints":    3,
    "front_loaded": 4,
    "back_loaded":  5,
}


def parse_magnifier_dist(s: str) -> int:
    if not s:
        return 3
    key = s.strip().lower()
    if key in MAGNIFIER_DISTS:
        return MAGNIFIER_DISTS[key]
    try:
        if key.isdigit() and 0 <= int(key) <= 5:
            return int(key)
    except ValueError:  # a digit int() does not read, such as "²"
        pass
    raise _request_invalid(
        f"error: --magnifier-dist must be one of "
        f"{sorted(MAGNIFIER_DISTS)} or 0-5, got {s!r}",
        "magnifier_dist"
    )


def parse_bool(s: str) -> bool:
    return s.strip().lower() in ("1", "true", "yes", "on")


def _timing_block(samples_ns, *, warmup, repeats, bar_magnifier,
                  magnifier_samples, magnifier_dist, volume_weighted) -> dict:
    """diagnostics.timing payload from raw per-repeat run_backtest_full samples.
    Pure (no engine handle) so the --bench contract is unit-testable; consumed
    by benchmarks/speed/time_pineforge_docker.py."""
    return {
        "mode": "run_backtest_full",
        "warmup": int(warmup),
        "repeats": int(repeats),
        "samples_ns": list(samples_ns),
        "magnifier": {
            "enabled": bool(bar_magnifier),
            "samples": magnifier_samples,
            "dist": magnifier_dist,
            "volume_weighted": volume_weighted,
        },
    }


def _throughput_block(items_processed, samples_ns, *, bar_magnifier) -> dict:
    """diagnostics.throughput payload. magnifier_mode mirrors the GBench
    benchmark split (with_magnifier vs no_magnifier); consumed by
    benchmarks/throughput/time_throughput_docker.py."""
    return {
        "items_processed": int(items_processed),
        "samples_ns": list(samples_ns),
        "magnifier_mode": "with_magnifier" if bar_magnifier else "no_magnifier",
    }


# run_request_invalid's option for a command line argparse refuses: the flag the
# error names (dashes to underscores) when it is one of these, else "arguments"
# (an unknown flag, several missing ones).
_RUN_REQUEST_OPTIONS = frozenset({
    "so", "ohlcv", "inputs", "overrides", "input_tf", "script_tf", "bar_magnifier",
    "magnifier_samples", "magnifier_dist", "generated_cpp", "transpiled", "syminfo",
    "trade_start_ms", "chart_tz", "magnifier_volume_weighted", "bench", "warmup",
    "repeats", "symbol_feeds", "ohlcv_bin", "verify_bin", "report_sink", "run_id", "spill_dir",
    "limit_output_series", "limit_map_pairs",
})


def argparse_option(message: str) -> str:
    """run_request_invalid's option for an argparse error message."""
    m = (re.match(r"argument (--[a-z][a-z-]*): ", message)
         or re.fullmatch(r"the following arguments are required: (--[a-z][a-z-]*)", message))
    option = m.group(1)[2:].replace("-", "_") if m else "arguments"
    return option if option in _RUN_REQUEST_OPTIONS else "arguments"


class _ArgumentParser(argparse.ArgumentParser):
    """argparse whose usage error is also the failure line,
    run_request_invalid{option}; it still prints the usage and the message to
    stderr and exits 2."""

    def print_help(self, file=None):
        super().print_help(file=_report_output() if file is None else file)

    def error(self, message):
        self.print_usage(sys.stderr)
        text = f"{self.prog}: error: {message}"
        write_failure(text, "run_request_invalid", {"option": argparse_option(message)})
        self.exit(2, text + "\n")


def run_failure(lib, strat):
    """(text, code, args) of the failure line for the run just made on strat, or
    None when it succeeded. A run failed when the engine reports a text, a code
    or a run status of 1 (strategy_last_run_status), so runtime.error() with an
    empty message fails: text "", code strategy_runtime_error. A library without
    strategy_get_last_error_code gets a line without a code: the earlier line of
    its text, or RUN_STATUS_FAILED_TEXT for a status of 1 without one. With the
    getter, a failure reported with no code (status 1 alone, or a text the getter
    does not name) is run_json's engine_unclassified_error."""
    text = ""
    if hasattr(lib, "strategy_get_last_error"):
        text = _c_text(lib.strategy_get_last_error(strat))
    engine = engine_failure_code(lib, strat)
    status = (lib.strategy_last_run_status(strat)
              if hasattr(lib, "strategy_last_run_status") else 0)
    code, args = engine if engine is not None else (None, None)
    if not (text or code or status == 1):
        return None
    if engine is None:
        return text or RUN_STATUS_FAILED_TEXT, None, None
    if code:
        return text, code, args
    return text or RUN_STATUS_FAILED_TEXT, "engine_unclassified_error", {}


# --- Selected-window mode (selected-window/v1: full/v1 report, no digest) -------------------
#
# A request that names --report-policy selected-window/v1, a window option or
# --validate-window-only is run by _selected_run. Every other request follows the ordinary body
# of _main, which gains only the optional phase records of --run-phase-fd (they change no report
# byte). docker/selected_window_report.py holds the pure pieces. The sibling modules
# run_phase_transport, run_execution_observer, request_feed_inventory and selected_window_plan
# are imported lazily, and only on the paths that need them, so an ordinary run never loads them
# and never reads an inventory, a policy or the planner library.
#
# The order of a selected run; each step ends the run with its typed failure line:
#   1. validate the flags and the request: nothing is read, nothing is loaded;
#   2. open the phase writer (its descriptor is checked before any strategy code loads);
#   3. ADMISSION of the chart's timeframe, before
#      load_bars, load_symbol_feeds, any ctypes load (the planner included), any strategy
#      construction and the first phase record;
#   4. phase preflight; load the primary feed once; plan with the native planner; trim by a
#      pointer offset; hash. --validate-window-only ends here, applied=false, no strategy run;
#   5. phase execution, BEFORE the strategy library loads; load it, configure the selected-window
#      ABI, attach the observer to the phase writer, run;
#   6. the OBSERVER (never this file) moves the phase to result_assembly during the native call.
#      Afterwards the retained callback exception is raised first, the native counts must equal
#      the plan, the report is assembled (the engine supplies the selected trades, curve and
#      metrics; nothing is recalculated here) and serialized once the serialization phase has
#      begun; completed follows the report-channel flush.

_TYPED_ERROR_NAMES = frozenset({"SelectedWindowError", "InventoryAdmissionError",
                                "PlanBridgeError", "ObserverBindingError",
                                "PhaseTransportError"})


def _typed_failure(error):
    """The RunFailure for an exception raised by one of the selected-window helper modules
    (code, message and the code's arguments as that module defines them), or None for any other
    exception. Matched by class name so this file imports none of the modules at load."""
    if type(error).__name__ not in _TYPED_ERROR_NAMES:
        return None
    code = getattr(error, "code", None)
    if not isinstance(code, str) or _CODE_RE.fullmatch(code) is None:
        return None
    code_args = getattr(error, "code_args", None)
    if code_args is None:
        code_args = getattr(error, "detail", None)  # InventoryAdmissionError
    text = getattr(error, "message", None) or str(error)
    return RunFailure(text, code, dict(code_args) if isinstance(code_args, dict) else {})


def _engine_invariant(text: str) -> RunFailure:
    return RunFailure(text, "engine_invariant")


def trusted_planner_path() -> str:
    """The absolute path of the trusted standalone planner helper of this installation:
    <prefix>/lib/libpineforge_window_plan.so, where <prefix> is the parent of the directory
    this run_json.py is installed in (bin). Never a strategy library and never a path search."""
    return str(Path(__file__).resolve().parent.parent / "lib" / "libpineforge_window_plan.so")


def _selected_requested(args) -> bool:
    """Whether the command line opts into selected-window mode: the policy, any of the four
    window options or the validation-only switch. A window option without the policy is not
    legacy: it is refused (window_request_invalid, option report_policy)."""
    return (args.report_policy is not None or args.window_start_ms is not None
            or args.window_end_ms is not None or args.preroll_bars is not None
            or args.fed_start_ms is not None or bool(args.validate_window_only))


class _Phases:
    """The run's RunPhaseWriter with its error type: a transport failure of any advance() is
    the typed harness fault (harness_internal_error), never a strategy outcome."""

    def __init__(self, writer, error_type):
        self.writer = writer
        self._error_type = error_type

    def advance(self, phase: str) -> None:
        try:
            self.writer.advance(phase)
        except self._error_type as error:
            raise _typed_failure(error) from None


def _open_phases(fd_text, *, always: bool):
    """The run's phase session, or None. fd_text is --run-phase-fd as written: None gives
    None for an ordinary run (always=False) and a writer that exports nothing but still
    tracks the phases for a selected run (always=True). A descriptor that is not a number or
    not a usable socket is a preflight harness_internal_error (phase transport v1)."""
    if fd_text is None and not always:
        return None
    import run_phase_transport
    fd = None
    if fd_text is not None:
        if re.fullmatch(r"[0-9]{1,10}", fd_text) is None:
            raise RunFailure(f"--run-phase-fd must be a descriptor number from 3 up, got "
                             f"{_shown(fd_text)}", "harness_internal_error")
        fd = int(fd_text)
    try:
        writer = run_phase_transport.RunPhaseWriter(fd)
    except run_phase_transport.PhaseTransportError as error:
        raise _typed_failure(error) from None
    return _Phases(writer, run_phase_transport.PhaseTransportError)


def _advance(phases, phase: str) -> None:
    if phases is not None:
        phases.advance(phase)


def _require_result_assembly(phases) -> None:
    """After a successful native run the engine's observer must have moved the writer to
    result_assembly. It is never announced from here: anything else is a harness fault, not
    a strategy outcome."""
    if phases.writer.phase != "result_assembly":
        raise RunFailure(
            "the run ended without the engine announcing the end of execution (phase "
            f"{phases.writer.phase!r})", "harness_internal_error")


# Post-execution classification (the documented selected-window contract). Once the engine's
# observer has moved the REAL phase writer to result_assembly, strategy execution is over: a
# failure that is otherwise unclassified is the engine's, non-billable, and is
# report_post_execution_failed{phase, reason}, never a strategy error or timeout. The phase is
# read from the writer; it is never inferred from Python's _run returning. A specific typed
# fault (a RunFailure, a helper module's typed error, an engine failure with its own code) keeps
# its code, and a failure while the writer is still in `execution` is left to the rules that
# applied before this section existed.
_POST_BOUNDARY_PHASES = ("result_assembly", "results_digest", "serialization")
POST_EXECUTION_TEXT = ("The engine could not finish producing the result after strategy "
                       "execution completed.")


def _boundary_phase(phases):
    """The phase of the real writer when the end of execution has been acknowledged
    (result_assembly or later), else None (no writer, or still executing)."""
    if phases is None:
        return None
    phase = phases.writer.phase
    return phase if phase in _POST_BOUNDARY_PHASES else None


def _post_boundary_failure(error, phases):
    """report_post_execution_failed for an exception that is neither a RunFailure nor a typed
    helper error, raised after the acknowledged boundary: reason resource for MemoryError, io
    for OSError, exception for everything else. None when the boundary was not acknowledged
    or the error is a specific typed fault."""
    phase = _boundary_phase(phases)
    if phase is None or isinstance(error, RunFailure) or _typed_failure(error) is not None:
        return None
    if isinstance(error, MemoryError):
        reason = "resource"
    elif isinstance(error, OSError):
        reason = "io"
    else:
        reason = "exception"
    return RunFailure(POST_EXECUTION_TEXT, "report_post_execution_failed",
                      {"phase": phase, "reason": reason})


def _post_boundary_engine_failure(failure, phases):
    """The (text, code, args) of an engine failure line. After the acknowledged boundary an
    engine out_of_memory (reason resource) and an engine_unclassified_error (reason exception)
    are report_post_execution_failed; every other engine code, and every failure
    before the boundary (a strategy failure during execution included), is returned unchanged."""
    failure, phase = _memory_failure(failure), _boundary_phase(phases)
    if phase is None or failure[1] == "out_of_memory" and _memory_limited():
        return failure
    code = failure[1]
    if code == "out_of_memory":
        reason = "resource"
    elif code == "engine_unclassified_error":
        reason = "exception"
    else:
        return failure
    return POST_EXECUTION_TEXT, "report_post_execution_failed", {"phase": phase, "reason": reason}


def _observer_binding(lib, state, writer):
    import run_execution_observer
    return run_execution_observer.ExecutionObserverBinding(lib, state, writer)


def _detach_observer(binding):
    """Unregister the observer in cleanup. The error, if any, is returned instead of raised:
    the frees that follow must still run. The binding keeps its callback alive until the
    caller lets go of it, after the state is freed."""
    if binding is None:
        return None
    try:
        binding.detach()
    except Exception as error:
        return error
    return None


def _read_observation(lib, state) -> dict:
    """The identities (run_generation, attempt_serial, attempt_generation) of the latest
    attempt from strategy_execution_observation_v1."""
    import run_execution_observer as observer
    observation = observer.ObservationC(ctypes.sizeof(observer.ObservationC),
                                        observer.OBSERVER_VERSION)
    status = lib.strategy_execution_observation_v1(state, ctypes.byref(observation))
    if status != 0:
        raise RunFailure(f"strategy_execution_observation_v1 returned {status}",
                         "harness_internal_error")
    return {"run_generation": int(observation.run_generation),
            "attempt_serial": int(observation.attempt_serial),
            "attempt_generation": int(observation.attempt_generation)}


def _syminfo_clock(syminfo_path) -> tuple:
    """(timezone, session, the record) of the --syminfo file, the two as text, "" for an absent
    or empty member: read as data, with no library, in the shape apply_syminfo reads it (flat or
    wrapped under "syminfo"; a member that is present is str()-ed, as apply_syminfo sends it).
    The planner treats "" as UTC and 24x7. A file apply_syminfo would refuse has the same
    refusal here."""
    si = _symbol_record(syminfo_path)
    clock = []
    for key in ("timezone", "session"):
        value = si.get(key)
        value = str(value) if value else ""
        try:
            value.encode("utf-8")
        except UnicodeEncodeError:
            raise _syminfo_unreadable(f"syminfo.{key} must be UTF-8 text", "value_type") from None
        clock.append(value)
    return clock[0], clock[1], si


def _market_days(si, dated, aux_feed):
    """What the symbol's record says about its days, for the plan: each list as apply_syminfo
    sends it to the run, and whether the session is an extended one. None where it changes
    nothing: no day is listed, no bar is counted by trading dates (dated), and the session is a
    regular one. What the engine refuses in a list is left out here. The run gets it and says so."""
    import selected_window_plan

    holidays, corrections = [], []
    try:
        for _key, date, session in _session_rows(si):
            hours = None if session is None else session.encode()
            try:
                datetime(date // 10000, date // 100 % 100, date % 100)
            except ValueError:
                continue  # no such date
            if hours is None:
                holidays.append(date)
            else:
                corrections.append((date, session))
    except (TypeError, UnicodeError) as error:
        raise SyminfoError(str(error), "syminfo_unreadable", {"reason": "value_type"}) from None
    kind, numbers = "", {}
    for key, value in _other_fields(si, _SYMINFO_CHECKED):
        if not isinstance(value, str):
            numbers[key] = value
        elif key == "type":
            kind = value
    runner = si.get("_pineforge_runner_syminfo")
    if isinstance(runner, dict):
        strings = runner.get("strings")
        for member in (runner.get("type"),
                       strings.get("type") if isinstance(strings, dict) else None):
            with suppress(UnicodeEncodeError):
                kind = (str(member).encode().partition(b"\0")[0].decode() if member else "") or kind
    metadata = si.get("syminfo_metadata")
    for key, value in metadata.items() if isinstance(metadata, dict) else ():
        with suppress(TypeError, ValueError, OverflowError):
            numbers[key] = float(value)
    days = []
    with suppress(KeyError, ValueError, OverflowError):  # a day is missing, or no number
        days = [(round(numbers[f"symbol_calendar_open:{day}"]),
                 round(numbers[f"symbol_calendar_close:{day}"]))
                for day in range(round(numbers.get("symbol_calendar_days", 0)))]
    if (any(opened >= closed for opened, closed in days)
            or any(before[1] > after[0] for before, after in zip(days, days[1:]))):
        days = []
    if si.get("session_kind") == "extended":  # every bar counts there, also outside the hours
        kind += ";extended"
    elif not (dated or holidays or corrections or days):
        return None
    return selected_window_plan.MarketDays(
        symbol_type=kind, holidays=holidays, corrections=corrections, trading_days=days,
        security_rows=aux_feed.bars if aux_feed else None,
        security_row_count=aux_feed.count if aux_feed else 0)


def _write_report(text, phases=None, *, destination=None) -> int:
    """Write the whole document to the report channel and flush: 0, or 1 when it cannot
    take it. No failure line (no second JSON document) may follow part of a report, so the reason
    goes to stderr, the report descriptor is discarded, the exit status is 1 and the phase writer is left
    where it is (serialization): the watchdog sees the terminal status and the last phase.
    With a phase session (a run past the boundary) any exception from the write is that
    outcome, and the stderr line names it as report_post_execution_failed with the real
    phase and the reason (resource, io or exception); without one, the line is the ordinary
    one and library calls retain their OSError/ValueError handling."""
    caught = ((OSError, ValueError)
              if phases is None and _REPORT_OUTPUT is None and destination is None else Exception)
    already_published = _report_published(destination)
    try:
        _begin_report(destination)
        if isinstance(text, str):
            _report_output(destination).write(text)
        else:
            def send(chunk):
                written = _send_report(destination, chunk)
                if written is not None and written != len(chunk):
                    raise OSError("short report write")

            # A fully prepared, ASCII JSON temporary, or a proven document that is
            # serialized again here. Everything that can refuse the run came before.
            try:
                if isinstance(text, _DirectReport):
                    text.publish(send)
                else:
                    while chunk := text.read(1024 * 1024):
                        send(chunk)
            finally:
                # Close errors after publication obey the same stderr-only
                # rule as report-channel errors; the outer resource stack is idempotent.
                text.close()
        _finish_report(destination)
    except caught as error:
        # A rejected second library publication must not discard the caller's stdout.
        if destination is not None or _REPORT_OUTPUT is not None or not already_published:
            if destination is None:
                _discard_stdout()
            else:
                _discard_stdout(destination)
        if phases is None:
            print(f"run_json: the report could not be written: {error}", file=sys.stderr)
        else:
            reason = ("resource" if isinstance(error, MemoryError)
                      else "io" if isinstance(error, (OSError, ValueError)) else "exception")
            print("run_json: report_post_execution_failed (phase "
                  f"{phases.writer.phase}, reason {reason}): the report could not be written "
                  f"whole: {error}", file=sys.stderr)
        return 1
    return 0


def _runtime_supports_selected_window(lib) -> bool:
    """Whether this runtime can run selected-window mode: the selected-window ABI and the
    execution observer at version 1 on the given library, the phase transport and the trusted
    planner helper loadable. False on any missing piece, never an exception for a missing
    one; no feed is read and nothing runs."""
    try:
        import run_execution_observer
        import run_phase_transport  # noqa: F401  (present is all the probe asks of it)
        import selected_window_plan
        import selected_window_report as swr
        swr.SelectedWindowAbi(lib)
        for name in ("pf_execution_observer_version", "strategy_set_execution_observer_v1",
                     "strategy_execution_observation_v1"):
            if not hasattr(lib, name):
                return False
        lib.pf_execution_observer_version.argtypes = []
        lib.pf_execution_observer_version.restype = ctypes.c_uint32
        if lib.pf_execution_observer_version() != run_execution_observer.OBSERVER_VERSION:
            return False
        selected_window_plan.SelectedPrimaryPlanner(trusted_planner_path())
    except (ImportError, OSError):
        return False
    except Exception as error:
        if _typed_failure(error) is not None:
            return False
        raise
    return True


def _capabilities_main(args) -> int:
    """--so LIB --capabilities-json: what this runtime supports, without OHLCV and without a
    run. LIB is the build's trusted canary library; it is loaded like any strategy library
    (ABI check, required exports) and no strategy is constructed."""
    import selected_window_report as swr
    lib = load_strategy(args.so)
    ready = _runtime_supports_selected_window(lib)
    document = swr.capabilities_record(ready)
    # The harness now implements the full file contract; the borrowed runtime
    # export is the remaining library requirement (QC7a). Old builds omit it.
    binary = (sys.byteorder == "little" and ctypes.sizeof(BarC) == 48
              and all(hasattr(lib, name) for name in (*_SYMBOL_FEED_SETTERS, "strategy_set_symbol_feed_borrowed_v1")))
    if binary:
        document["capabilities"]["bars_bin_version"] = 1
    # A range takes binary bars where a run without one does.
    document["capabilities"]["selected_window_bars_bin_version"] = 1 if ready and binary else 0
    return _write_report(json.dumps(document, separators=(",", ":"), allow_nan=False) + "\n")


def _load_chart(args, binary_inputs):
    """(chart, row count, source_values_sha256) of a run's chart, text or binary. The rows are
    in chart["bars"] and nowhere else: another name for them would keep a binary map open."""
    if args.ohlcv_bin is not None:
        chart = binary_inputs.enter_context(load_bars_bin(args.ohlcv_bin, verify_bin=args.verify_bin))
        return chart, chart["n"], chart["source_values_sha256"]
    bars, n, source_values_sha256 = load_bars(args.ohlcv, args.so, args.input_tf)
    return {"bars": bars}, n, source_values_sha256


def _selected_run(args, inputs, overrides, input_tf, script_tf, bar_magnifier,
                  magnifier_samples, magnifier_dist, binary_inputs) -> int:
    import request_feed_inventory
    import selected_window_report as swr

    # 1. The request. Nothing is read or loaded until admission has passed.
    request = swr.validate_request(
        policy=args.report_policy, window_start_ms=args.window_start_ms,
        window_end_ms=args.window_end_ms, preroll_bars=args.preroll_bars,
        fed_start_ms=args.fed_start_ms, trade_start_ms=args.trade_start_ms,
        input_tf=input_tf.decode("utf-8"), script_tf=script_tf.decode("utf-8"))
    if args.bench:
        raise _request_invalid(
            "error: --bench cannot be combined with selected-window mode", "bench")
    # 2. The phase transport is checked before any strategy code loads. Validation only runs
    #    no strategy and has no phases.
    phases = None if args.validate_window_only else _open_phases(args.run_phase_fd, always=True)
    # 3. Admission: the build's support policy against the chart's timeframe.
    #    The policy takes every request, so their inventory stays
    #    unread. A refusal is window_mode_unsupported, before any feed, ctypes library,
    #    strategy or phase record, and keeps its code and detail.
    inventory_limits = ({"max_inventory_bytes": args.max_inventory_bytes}
                        if args.max_inventory_bytes else {})
    try:
        request_feed_inventory.admit_selected_request(
            request.script_tf, args.request_feed_inventory, args.so, inputs,
            swr.support_policy(), **inventory_limits)
    except request_feed_inventory.InventoryAdmissionError as error:
        raise RunFailure(error.message, error.code, error.detail) from None
    # Keep admission ahead of all index/feed I/O.
    _resolve_chart_source(args)
    _plan_memory(args, inputs, overrides, bar_magnifier, magnifier_samples)
    # 4. Preflight: the primary feed is read once and planned by the native planner.
    _advance(phases, "preflight")
    chart, n, source_values_sha256 = _judged_chart(args, _load_chart(args, binary_inputs))
    source_bytes_sha256 = _sha256_file(_bars_at(args.ohlcv))
    if source_bytes_sha256 is None:
        raise _bars_unreadable(f"--ohlcv: {args.ohlcv}: the file cannot be read", "io")
    timezone_text, session_text, syminfo = (_syminfo_clock(args.syminfo) if args.syminfo
                                            else ("", "", {}))
    # A bar of several days is counted by trading dates, also by those of the requests' bars.
    dated = swr.counts_trading_dates(request)
    aux_feed = (_AuxSecurityFeed(_reading_library(args.so), args.aux_security_feed,
                                 args.aux_security_input_tf)
                if dated and args.aux_security_feed else None)
    days = _market_days(syminfo, dated, aux_feed)
    import selected_window_plan
    planner = selected_window_plan.SelectedPrimaryPlanner(trusted_planner_path())
    asked = dict(
        start_ms=request.start_ms, end_ms=request.end_ms,
        # The plan's field ends at 32 bits. No chart has so many bars.
        fed_start_ms=request.fed_start_ms, preroll_bars=min(request.preroll_bars, 0xFFFFFFFF),
        input_tf=request.input_tf, script_tf=script_tf.decode("utf-8"),
        chart_timezone=args.chart_tz, engine_timezone=timezone_text, session=session_text,
        feed_tolerant=True)
    plan = (planner.plan(chart["bars"], n, **asked) if days is None
            else planner.plan_with_days(chart["bars"], n, days, **asked))
    refusal = swr.refusal_for_plan(
        plan, request, timezone=swr.calendar_timezone(timezone_text),
        session=swr.calendar_session(session_text))
    if refusal is not None:
        raise refusal
    # The retained rows are a view of the same allocation; the evaluated hash restarts the
    # existing primary hash domain over them (equal to the supplied hash when nothing is cut).
    chart["bars"], fed_count = swr.retained_rows(
        chart["bars"], n, plan["trim_index"], plan["fed_input_bars"], BarC)
    evaluated_values_sha256 = source_values_sha256
    if plan["trim_index"]:
        hasher = _new_source_feed_hasher()
        swr.update_rows_hash(hasher, chart["bars"], 0, fed_count, BarC, _SOURCE_FEED_RECORD)
        evaluated_values_sha256 = hasher.hexdigest()
    feed = {
        "input_tf_seconds": request.input_tf_seconds,
        "source_bytes_sha256": source_bytes_sha256,
        "source_values_sha256": source_values_sha256,
        "evaluated_source_values_sha256": evaluated_values_sha256,
    }
    calendar = swr.calendar_record(timezone_text, session_text)
    if args.validate_window_only:
        # Not execution evidence: the counts are the plan's, no strategy was loaded or run.
        window = swr.build_report_window(request, plan, applied=False, feed=feed,
                                         calendar=calendar)
        return _write_report(json.dumps(
            {"engine": "pineforge", "validation_only": True, "report_window": window},
            separators=(",", ":"), allow_nan=False) + "\n")
    symbol_feeds = _run_symbol_feeds(args, binary_inputs)

    # 5. Execution begins before the strategy library loads.
    _advance(phases, "execution")
    lib = load_strategy(args.so)
    abort = getattr(binary_inputs, "_sigterm_abort", None)
    if abort is not None:
        abort.attach(lib)
    checked = uses_checked_settings(lib)
    if args.outputs:
        require_outputs(lib)
    abi = swr.SelectedWindowAbi(lib)
    if args.aux_security_feed and aux_feed is None:
        aux_feed = _AuxSecurityFeed(lib, args.aux_security_feed, args.aux_security_input_tf)
    bar_magnifier, vw_on = _magnifier_settings(lib, bar_magnifier, args.magnifier_volume_weighted)
    syminfo_applied: dict = {}
    price_step_named = None  # by the --syminfo file
    if getattr(args, "report_sink_format", 1) == 2:
        args._sink_origin = _result_origin(args, source_values_sha256)

    def _make_state():
        """A fresh, fully configured strategy state (the ordinary run's setup without the
        legacy trade-start gate, which selected mode refuses); freed again if it fails."""
        nonlocal syminfo_applied, price_step_named
        st = _create_strategy_with_ta_lookback(lib, checked, args)
        sink = None
        try:
            _apply_memory_limit(lib, st, args)
            apply_settings(lib, st, inputs, overrides, checked)
            if args.syminfo:
                r = _apply_symbol(lib, st, args)
                price_step_named = getattr(r, "price_step", None)
                syminfo_applied = series_origin_echo(
                    dict(r) if isinstance(r, dict) else {},
                    chart["bars"][0].timestamp if fed_count else None)
            if symbol_feeds:
                install_symbol_feeds(lib, st, symbol_feeds)
            if args.chart_tz and hasattr(lib, "strategy_set_chart_timezone"):
                lib.strategy_set_chart_timezone(st, args.chart_tz.encode())
            if vw_on and hasattr(lib, "strategy_set_magnifier_volume_weighted"):
                lib.strategy_set_magnifier_volume_weighted(st, 1)
            if aux_feed:
                aux_feed.install(lib, st)
            if args.outputs:
                enable_outputs(lib, st)
            if args.profile == "jailed":
                apply_scratch_tables(lib, st, default_scratch_manifest(fed_count),
                                     getattr(args, "live_order_ids_limit", None))
                args._scratch_arena_admitted = _require_jailed_arena(lib, st)
            # The report sink comes last, on a strategy that is configured in full.
            sink = _new_report_sink(lib, st, args)
            if getattr(args, "report_replay", False) or getattr(args, "report_replay_sink", None):
                args._replay_capture = binary_inputs.enter_context(
                    _ReplayCapture(lib, st, args, sink))
        except BaseException:
            try:
                lib.strategy_free(st)
            finally:
                if sink is not None:
                    sink.close()
            raise
        return st, sink

    report = ReportC()
    binding = buffer = None
    state, sink = _make_state()
    try:
        _release_copied_feeds(symbol_feeds)
        started = time.time()
        settings_receipt = _release_settings_receipt(lib, state, checked)
        abi.configure(state, request.start_ms, request.end_ms)
        binding = _observer_binding(lib, state, phases.writer)
        binding.attach()
        if abort is not None:
            abort.begin_call()
        _in_container(lib)(
            state, chart["bars"], fed_count,
            input_tf, script_tf,
            bar_magnifier, magnifier_samples, magnifier_dist,
            ctypes.byref(report))
        elapsed = time.time() - started
        # The callback's retained exception comes before any report access.
        binding.raise_if_failed()
        failure = _noted_failure(lib, state, report)
        if failure is not None:
            # After the acknowledged boundary an engine out_of_memory or unclassified failure
            # is report_post_execution_failed; a failure during execution is unchanged.
            if getattr(sink, "fd_mode", False):
                # Unwind through the fd owner's finally before publishing the failure.
                raise RunFailure(*_post_boundary_engine_failure(failure, phases))
            write_failure(*_post_boundary_engine_failure(failure, phases))
            return 1
        _require_result_assembly(phases)
        # The engine's own counts must equal the plan's, and belong to the observed attempt.
        swr.check_native_counts(plan, abi.counts(state), _read_observation(lib, state))
        if (int(report.input_bars_processed) != plan["fed_input_bars"]
                or int(report.script_bars_processed) != plan["fed_script_bars"]):
            raise _engine_invariant(
                "the report's processed counts differ from the plan's evaluated-fed counts")
        if int(report.input_tf_seconds) != request.input_tf_seconds:
            raise _engine_invariant(
                f"the engine reports input_tf_seconds {int(report.input_tf_seconds)}, the "
                f"request's input timeframe is {request.input_tf_seconds} seconds")
        if sink is not None:
            sink.verify(lib, state, report)
        equity_points = sink.counts["E"] if sink is not None else int(report.equity_curve_len)
        if equity_points != plan["window_script_bars"] + 1:
            raise _engine_invariant(
                f"the engine's selected curve has {equity_points} points, the "
                f"plan says {plan['window_script_bars'] + 1}")
        # The report spells the evaluated first and last bar as UTC dates (fmt_utc).
        for ts in (plan["fed_first_data_ms"], plan["fed_last_data_ms"]):
            if ts is None:
                continue
            try:
                fmt_utc(ts)
            except (ValueError, OverflowError, OSError):
                raise _bars_unreadable(
                    f"--ohlcv: {args.ohlcv}: timestamp {ts} is out of the calendar's range",
                    "value") from None
        ignored_names = _ignored_names_note(args)
        price_step = _price_step_note(lib, price_step_named, chart["bars"], fed_count)
        window = swr.build_report_window(request, plan, applied=True, feed=feed,
                                         calendar=calendar)
        applied_runtime = {
            "input_tf":           input_tf.decode() if input_tf else "",
            "script_tf":          script_tf.decode() if script_tf else "",
            "input_tf_seconds":   int(report.input_tf_seconds),
            "script_tf_seconds":  int(report.script_tf_seconds),
            "script_tf_ratio":    int(report.script_tf_ratio),
            "needs_aggregation":  bool(report.needs_aggregation),
            "bar_magnifier":      bool(bar_magnifier),
            "magnifier_samples":  magnifier_samples,
            "magnifier_dist":     args.magnifier_dist.strip().lower() or "endpoints",
            "magnifier_volume_weighted": vw_on,
            "trade_start_ms":     None,
            "chart_tz":           args.chart_tz or "", **_list_limits(args, settings_receipt),
        }
        if syminfo_applied:
            applied_runtime["syminfo"] = syminfo_applied
        market = getattr(args, "_market", None)
        if market is not None:
            applied_runtime["market_profile"] = market
        _record_feeds(applied_runtime, symbol_feeds)
        if aux_feed:
            applied_runtime["aux_security_feed"] = aux_feed.record
        output_files = binary_inputs.enter_context(ExitStack()) if sink is not None else None
        outputs_block = None
        if args.outputs:
            outputs_block = (
                _sink_outputs_block(lib, state, sink, output_files, summary_only=sink.named)
                if sink is not None else _legacy_streamed_outputs_block(lib, state, validate=True))
            applied_runtime["outputs"] = True
        # ONE R object, placed in all three required places (the third is
        # fingerprint.provenance.runtime, which is applied_runtime itself).
        applied_runtime["report_window"] = window
        incarnation_accessor = getattr(lib, "strategy_closed_trade_entry_incarnation", None)
        trade_entry_incarnations = (
            (lambda i: int(incarnation_accessor(state, i)))
            if sink is None and incarnation_accessor is not None else None)
        if trade_entry_incarnations is not None:
            # Keep accessor refusals before report assembly, as in the old
            # list pre-pass. These read-only values are revisited during output.
            for i in range(report.trades_len):
                trade_entry_incarnations(i)
        engine_initial_capital = _read_strategy_initial_capital(lib, state)
        replay_options = _read_report_replay(lib, state, args, sink)
        builder = _build_sink_report if sink is not None else build_report_dict
        out = builder(
            report, args.ohlcv, plan["fed_input_bars"], plan["fed_first_data_ms"],
            plan["fed_last_data_ms"], elapsed, inputs, overrides, applied_runtime,
            sink if sink is not None else trade_entry_incarnations,
            window_anchor=True, initial_capital=engine_initial_capital, **replay_options)
        if sink is None:
            _validate_report_result(out)
        _add_input_notes(out["diagnostics"], ignored_names, price_step)
        _add_scratch_arena_diagnostics(lib, out["diagnostics"], args)
        _add_cache_diagnostics(lib, state, out["diagnostics"])
        _add_run_warnings(lib, state, out["diagnostics"], output_files or binary_inputs, args, sink)
        _add_converter_warnings(out["diagnostics"], args.converter_warnings)
        _add_notes(out["diagnostics"], chart["bars"], fed_count, args, applied_runtime["script_tf_seconds"] >= 86400)
        out["report_window"] = window
        out["report_shape"] = swr.report_shape_full(
            equity_points, sink.counts["T"] if sink is not None else len(out["trades"]))
        if outputs_block is not None:
            out["outputs"] = outputs_block
        # The selected fingerprint MUST exist, as version 2. There is no best-effort null here
        # (the ordinary report keeps its own): any failure below ends the run before anything is
        # serialized, as its own typed code, or, when otherwise unclassified, as
        # report_post_execution_failed of the except clause at the end of this try.
        provenance = build_provenance(
            engine_version(lib),
            None,
            parse_bool(args.transpiled),
            inputs,
            overrides,
            applied_runtime,
            source_feed_sha256=source_values_sha256,
        )
        provenance["codegen"]["generated_cpp_sha256"] = _script_sha256(args)
        provenance = normalize_release_provenance(provenance, settings_receipt, checked)
        provenance["schema_version"] = swr.FINGERPRINT_VERSION
        fingerprint = build_fingerprint(provenance)
        fingerprint["version"] = swr.FINGERPRINT_VERSION
        out["fingerprint"] = fingerprint
        # R in all three places, the v2 fingerprint over the same bytes, and the anchor of the
        # native curve at the strategy's initial capital: all checked before serialization.
        swr.check_report_placements(out, window)
        initial_capital = provenance["strategy"].get("initial_capital")
        if sink is not None and not _rows_elsewhere(sink):
            # verify() checked every record and the receipt. The engine's
            # selected latches own the window observations; only the anchor
            # and trailer count are needed here, including the M = 0 case.
            anchor = sink.diagnostics.first
            swr.check_selected_sink_curve(
                anchor.as_dict() if hasattr(anchor, "as_dict") else anchor,
                equity_points, request.start_ms,
                plan["window_script_bars"], initial_capital)
        elif sink is None:
            swr.check_selected_curve(out["equity_curve"], request.start_ms,
                                     plan["window_script_bars"], initial_capital,
                                     report_replay=bool(replay_options))
        # Fd mode and a result file trust the native selected presentation and
        # the checked observation/counts. No E point is available for a Python
        # anchor recheck: a stream goes directly to the trusted finalizer.
        # 6. Serialization begins; the timing is known now and is outside the provenance.
        _advance(phases, "serialization")
        out["diagnostics"]["phase_timing"] = phases.writer.phase_timing()
        buffer = _prepare_report_json(_noted_trades(out), binary_inputs, args, sink)
        if output_files is not None:
            output_files.close()  # surface column close failures before report publication
        if getattr(sink, "blocks", False):
            _finish_result_file(sink, buffer)
    except Exception as error:
        # Once the engine has acknowledged result_assembly (the REAL writer phase), an
        # unclassified failure is report_post_execution_failed{phase, reason}; typed faults,
        # and anything while still executing, are raised unchanged.
        classified = _post_boundary_failure(error, phases)
        if classified is None:
            raise
        raise classified from error
    finally:
        # Unregister the observer, clear the selection and free, on every path; the binding
        # (callback and descriptor) stays referenced until after the state is freed.
        detach_error = _detach_observer(binding)
        try:
            abi.clear(state)
        except Exception:
            pass
        _free_after_report(buffer, lambda: _free_sink_run(lib, state, report, sink))
        if detach_error is not None and sys.exc_info()[1] is None:
            raise _typed_failure(detach_error) or detach_error
    status = _write_report(_fits_container(buffer), phases)
    if status:
        return status
    try:
        phases.advance("completed")  # only after the flush
    except RunFailure as error:
        # The whole report is already out, so no failure line may follow it, and nothing may
        # claim success: this is the harness fault (exit status 1, stderr), never a result.
        print(f"run_json: harness_internal_error: the completed phase record could not be "
              f"handed over: {error}", file=sys.stderr)
        return 1
    return 0


def _csv2bin_main(argv) -> int:
    """Standalone conversion: no strategy library, one refusal line on stderr."""
    import pf_bars

    class ConverterParser(_ArgumentParser):
        def error(self, message):
            raise RunFailure(f"csv2bin: {message}", "run_request_invalid",
                             {"option": "arguments"}, exit_status=2)

    parser = ConverterParser(prog="run_json.py csv2bin",
                             description="Convert a chart or feed CSV to pf_bar_t/v1 files.",
                             allow_abbrev=False)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--chart", action="store_true", help="write chart bars and sidecar")
    mode.add_argument("--feed", action="store_true", help="also write feed close times")
    parser.add_argument("--symbol", required=True, help="exact LAKE symbol for the sidecar")
    parser.add_argument("--tf", required=True, help="minutes or <n>S|D|W|M; bare S/D/W/M allowed")
    parser.add_argument("input_csv", type=Path, metavar="IN.csv")
    parser.add_argument("output_bin", type=Path, metavar="OUT.bin")
    try:
        args = parser.parse_args(argv)
        pf_bars.convert_csv(args.input_csv, args.output_bin, symbol=args.symbol,
                            tf=args.tf, feed=args.feed)
    except (pf_bars.BarsError, RunFailure) as failure:
        sys.stderr.write(failure_line(str(failure), failure.code, failure.code_args))
        sys.stderr.flush()
        return 2
    except Exception as error:
        sys.stderr.write(failure_line(
            f"harness internal error: {type(error).__name__}: {error}",
            "harness_internal_error"))
        sys.stderr.flush()
        return 1
    return 0


def main(argv=None) -> int:
    """Run the harness. Every failure ends as the one failure line on the report channel:
    run_json's own (RunFailure) with its code, a selected-window helper's typed error
    (_typed_failure) with its code, and anything unexpected as
    harness_internal_error (its traceback on stderr). Exit status 1, or 2 for a
    command line argparse refuses. The one exception is a success report publication
    cannot take whole (_main): exit 1 with the reason on stderr and no line after
    the part written. The csv2bin subcommand instead returns 2 on refusal and
    writes its one failure line to stderr (the converter contract)."""
    with _LibraryReportRun(), _ProcessMemory():
        tokens = sys.argv[1:] if argv is None else argv
        if tokens and tokens[0] == "csv2bin":
            return _csv2bin_main(tokens[1:])
        abort = _SigtermAbort()
        try:
            with ExitStack() as binary_inputs:
                binary_inputs._sigterm_abort = abort
                return _memory_main(argv, binary_inputs)
        except RunFailure as failure:
            if not abort.started and abort.requested():
                failure = abort.failure()
            _write_run_failure(failure)
            return failure.exit_status
        except Exception as error:
            if not abort.started and abort.requested():
                failure = abort.failure()
                write_failure(str(failure), failure.code, failure.code_args)
                return 1
            typed = _typed_failure(error)
            if typed is not None:
                write_failure(str(typed), typed.code, typed.code_args)
                return typed.exit_status
            traceback.print_exc(file=sys.stderr)
            write_failure(f"harness internal error: {type(error).__name__}: {error}",
                          "harness_internal_error")
            return 1
        finally:
            abort.close()
    return 1  # A fault after library publication was diagnosed by the run guard.


def tv_compat_refusal(given):
    """What to say to whoever still gives --tv-compat or PINEFORGE_TV_COMPAT, or None. It stood for
    three limits at once, which have options of their own. The inventory binder says the same."""
    name = "--tv-compat" if given else "PINEFORGE_TV_COMPAT"
    if given or os.environ.get(name):
        return (f"{name} is gone; give --max-symbol-feeds 256, --max-inventory-bytes 8388608 "
                "and --limit-ta-lookback 15000 in its place")
    return None


def nonnegative_limit(value):
    try:
        limit = int(value)
        if limit >= 0:
            return limit
    except ValueError:
        pass
    raise argparse.ArgumentTypeError("must be a nonnegative integer (0 means unlimited)")


def _main(argv, binary_inputs) -> int:
    # Host startup only: freeze the profile before any library/handle/run.
    environment_profile = os.environ.get("PINEFORGE_RUN_JSON_PROFILE", "unjailed")
    ap = _ArgumentParser(description=__doc__, allow_abbrev=False,
                         formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--so",        type=Path, default=None, help="strategy.so path")
    ap.add_argument("--ohlcv", type=Path, default=None,
                    help="OHLCV CSV path: timestamp (unix ms),open,high,low,close,volume, or "
                         "TradingView's chart export (time in unix seconds or as a date with a "
                         "time and an offset); without a volume column, volume is na")
    ap.add_argument("--inputs",    default="",
                    help='JSON object overriding input.*() values, e.g. \'{"Fast Length": "8"}\'')
    ap.add_argument("--overrides", default="",
                    help='JSON object overriding strategy() header, e.g. \'{"default_qty_value": "5"}\'')
    ap.add_argument("--input-tf", default="",
                    help="Chart bar timeframe (e.g. '1', '5', '15', '60', 'D'). "
                         "Empty = auto-detect from bar timestamps.")
    ap.add_argument("--script-tf", default="",
                    help="Strategy timeframe. Empty = same as input_tf. "
                         "Must be coarser than or equal to input_tf; the engine "
                         "rejects finer values via strategy_get_last_error.")
    ap.add_argument("--bar-magnifier", default="",
                    help="Enable intra-bar price-path sampling for stop/limit fills "
                         "(true/false; empty = as the script declares).")
    ap.add_argument("--magnifier-samples", type=int, default=4,
                    help="Sub-bar sample count when --bar-magnifier=true (default 4).")
    ap.add_argument("--magnifier-dist", default="endpoints",
                    help="Sample distribution: uniform, cosine, triangle, "
                         "endpoints (default), front_loaded, back_loaded.")
    ap.add_argument("--generated-cpp", type=Path, default=None,
                    help="Path to the compiled generated.cpp; its digest goes into "
                         "the report fingerprint.")
    ap.add_argument("--transpiled", default="",
                    help="'true' if generated.cpp came from a .pine transpile this "
                         "run, 'false' if a user-supplied .cpp. Recorded in the "
                         "fingerprint as codegen.transpiled_from_pine.")
    ap.add_argument("--converter-warnings", default="", metavar="FILE",
                    help="JSON list of what the converter warns of in the script. It goes into "
                         "the report as diagnostics.converter_warnings.")
    ap.add_argument("--syminfo", type=Path, default=None,
                    help="syminfo.json to apply via strategy_set_syminfo_*")
    ap.add_argument("--market-profile", default=None, metavar="NAME",
                    help="A market profile of this installation: it has the facts of a market "
                         "that the --syminfo file leaves open.")
    ap.add_argument("--trade-start-ms", type=_trade_start_ms, default=None,
                    help="Suppress order execution before this unix-ms timestamp "
                         "(strategy_set_trade_start_time). Mirrors the validation "
                         "harness tv-window gate. Unset = no gate.")
    ap.add_argument("--chart-tz", default="",
                    help="IANA timezone for Pine date builtins (hour/minute/dayofweek) "
                         "+ intraday-cap rollover (strategy_set_chart_timezone). "
                         "Empty = engine UTC fast path.")
    ap.add_argument("--magnifier-volume-weighted", action="store_true",
                    help="Volume-weighted bar-magnifier sub-bar sampling; only effective "
                         "when the magnifier runs (strategy_set_magnifier_volume_weighted).")
    ap.add_argument("--bench", action="store_true",
                    help="Timing mode: warm up, then time ONLY run_backtest_full over N "
                         "repeats; emit diagnostics.timing.samples_ns + diagnostics.throughput. "
                         "Raw samples only — no median/ratio is computed in the image.")
    ap.add_argument("--warmup", type=int, default=3, help="Bench warmup runs (default 3).")
    ap.add_argument("--repeats", type=int, default=20, help="Bench timed repeats (default 20).")
    ap.add_argument("--aux-security-feed", type=Path,
                    help="Auxiliary OHLCV CSV for request.security on the chart symbol.")
    ap.add_argument("--aux-security-input-tf",
                    help="Timeframe of the bars in --aux-security-feed.")
    ap.add_argument("--symbol-feeds", type=Path, default=None,
                    help="JSON index of other symbols' bars (and syminfo) that "
                         "request.security reads, keyed by the exact symbol string "
                         "and timeframe (strategy_set_symbol_feed / _facts); see "
                         "load_symbol_feeds.")
    ap.add_argument("--outputs", action="store_true",
                    help="Record the library's outputs (a library compiled to record "
                         "them) and write them as the report's \"outputs\" block; see "
                         "build_outputs_block. A failure on a library that records none.")
    ap.add_argument("--max-symbol-feeds", type=nonnegative_limit, default=None, metavar="N",
                    help="Maximum symbols and total extra feeds; unset or 0 = unlimited.")
    ap.add_argument("--max-inventory-bytes", type=nonnegative_limit, default=None, metavar="N",
                    help="Maximum request-feed inventory bytes; unset or 0 = unlimited.")
    ap.add_argument("--tv-compat", action="store_true", help=argparse.SUPPRESS)
    ap.add_argument("--ohlcv-bin", type=Path, default=None,
                    help="pf_bar_t/v1 binary chart (or the symbol index chart); alternative to --ohlcv.")
    ap.add_argument("--verify-bin", choices=("full", "sidecar"), default="full",
                    help="Binary verification: full checks SHA-256; sidecar checks metadata. Both check order.")
    ap.add_argument("--report-sink", type=Path, default=None, metavar="PATH",
                    help="Write the lists of the body run to the file PATH and emit summary JSON.")
    ap.add_argument("--report-sink-fd", type=int, default=None, metavar="N",
                    help="Write the lists to inherited FIFO/AF_UNIX stream fd N; "
                         "emit summary JSON without report files and close N after capture.")
    ap.add_argument("--report-sink-format", type=int, choices=(1, 2), default=1,
                    help="What the sink gets: 1 (default) is text, one JSON line for each row "
                         "(pf-report-sink/v1); 2 is a small binary result file with the report in it "
                         "(suggested ending .pfr).")
    ap.add_argument("--report-replay", action="store_true",
                    help="Include authoritative settlement and equity replay operands.")
    ap.add_argument("--report-replay-sink", type=Path, default=None, metavar="PATH",
                    help="Write the separate pf-report-replay/v1 companion; enables replay.")
    ap.add_argument("--run-id", default="",
                    help="Caller run identifier copied into the report sink header (default empty).")
    ap.add_argument("--spill-dir", type=Path, default=None, metavar="DIR",
                    help="Writable directory for engine scratch and unlinked report temporaries; "
                         "defaults to the system temporary directory, then /var/tmp "
                         "if disk backing is required.")
    # Selected-window mode (selected-window/v1; see the section above main). All of these are
    # absent from an ordinary command line, which then behaves exactly as before.
    ap.add_argument("--report-policy", default=None,
                    help="selected-window/v1 opts into the selected-window report; absent = "
                         "the ordinary report, unchanged.")
    ap.add_argument("--window-start-ms", default=None,
                    help="Selected window start T (unix ms).")
    ap.add_argument("--window-end-ms", default=None,
                    help="Selected window end E (unix ms), T < E.")
    ap.add_argument("--preroll-bars", default=None,
                    help="Requested pre-roll N in script bars, zero or more.")
    ap.add_argument("--fed-start-ms", default=None,
                    help="Frozen start F of the supplied primary feed (unix ms), F <= T.")
    ap.add_argument("--capabilities-json", action="store_true",
                    help="With --so only: print this runtime's selected-window capabilities "
                         "as JSON. Reads no OHLCV and runs nothing.")
    ap.add_argument("--validate-window-only", action="store_true",
                    help="With the selected-window options: validate and plan the loaded "
                         "feed and print report_window (applied=false); runs no strategy.")
    ap.add_argument("--run-phase-fd", default=None,
                    help="N >= 3: an inherited AF_UNIX SOCK_STREAM descriptor that receives "
                         "the run's phase records (phase transport v1).")
    ap.add_argument("--request-feed-inventory", type=Path, default=None,
                    help="Accepted and not read: a selected window works with every "
                         "request.")
    ap.add_argument("--report-shape", default=None,
                    help="This build offers full/v1 only, for selected-window requests.")
    ap.add_argument("--curve-point-budget", default=None,
                    help="Refused: only the compact shape takes a budget, which this build "
                         "does not offer.")
    ap.add_argument("--results-digest", default=None,
                    help="Refused: this build offers no results digest.")
    ap.add_argument("--profile", choices=("unjailed", "jailed"), default=environment_profile,
                    help="Host profile (default: PINEFORGE_RUN_JSON_PROFILE or unjailed). "
                         "jailed requires bounded scratch tables and the inherited arena; only an explicit "
                         "--report-sink-fd enables a sink, and --report-sink paths are refused.")
    ap.add_argument("--metrics-only", nargs="?", const="auto", choices=("auto",),
                    default=None, help="Omit trade/curve arrays and volatile counters; bare = auto.")
    ap.add_argument("--limit-live-order-ids", dest="live_order_ids_limit", type=_live_order_ids_count,
                    default=None, metavar="N",
                    help="Jailed profile: maximum simultaneously active order IDs. Zero removes "
                         "the separate live limit; omission uses the loaded library's default.")
    argv = list(sys.argv[1:] if argv is None else argv)
    if not argv:
        ap.error("the following arguments are required: --so, --ohlcv")
    args = _parse_output_series_limit(ap, argv)
    if args.aux_security_feed is not None or args.aux_security_input_tf is not None:
        if args.aux_security_feed is None or not args.aux_security_input_tf:
            raise _request_invalid(
                "--aux-security-feed and --aux-security-input-tf must be set together",
                "arguments", exit_status=2)
    refusal = tv_compat_refusal(args.tv_compat)
    if refusal:
        raise _request_invalid("error: " + refusal, "arguments", exit_status=2)
    if args.profile not in ("unjailed", "jailed"):
        raise _request_invalid("PINEFORGE_RUN_JSON_PROFILE must be unjailed or jailed", "arguments")
    if args.live_order_ids_limit is not None and args.profile != "jailed":
        raise _request_invalid("--limit-live-order-ids requires the jailed profile", "arguments")
    missing = []
    if args.so is None:
        missing.append("--so")
    if (not args.capabilities_json and not args.memory_plan and args.ohlcv is None
            and args.ohlcv_bin is None and args.symbol_feeds is None):
        missing.append("--ohlcv")
    if missing:
        ap.error("the following arguments are required: " + ", ".join(missing))
    _validate_metrics_only_options(args)
    _refuse_jailed_path_sink(args)
    if args.capabilities_json:
        if args.report_sink_fd is not None:
            raise _request_invalid("error: --report-sink-fd requires execution, not "
                                   "--capabilities-json", "arguments", exit_status=2)
        return _capabilities_main(args)
    if args.ohlcv is not None and args.ohlcv_bin is not None:
        raise _request_invalid("error: --ohlcv and --ohlcv-bin are mutually exclusive", "ohlcv_bin")
    _validate_sink_options(args)
    abort = getattr(binary_inputs, "_sigterm_abort", None)
    if args.report_sink_fd is not None:
        args._sink_fd_owner = None
        def close_startup_sink():
            # Admission refusals retain caller ownership until the fd API
            # has been checked. Startup SIGTERM still delivers EOF before
            # the abort line, including before library/strategy creation.
            if args._sink_fd_owner is not None:
                args._sink_fd_owner.close()
            elif abort is not None and abort.requested():
                _InheritedSinkFd(args.report_sink_fd).close()
        binary_inputs.callback(close_startup_sink)
    if abort is not None:
        abort.check_before_start()
    selected = _selected_requested(args)
    if (selected or args.report_shape is not None or args.curve_point_budget is not None
            or args.results_digest is not None):
        import selected_window_report
        selected_window_report.check_unsupported_options(
            selected=selected, report_shape=args.report_shape,
            curve_point_budget=args.curve_point_budget, results_digest=args.results_digest)

    inputs    = parse_kv_json(args.inputs,    "--inputs")
    overrides = parse_kv_json(args.overrides, "--overrides")
    input_tf  = _utf8_option(args.input_tf.strip(), "--input-tf")
    script_tf = _utf8_option(args.script_tf.strip(), "--script-tf")
    _utf8_option(args.chart_tz, "--chart-tz")  # the setter takes it as UTF-8
    bar_magnifier = int(parse_bool(args.bar_magnifier)) if args.bar_magnifier.strip() else None
    magnifier_samples = max(2, int(args.magnifier_samples))
    magnifier_dist = parse_magnifier_dist(args.magnifier_dist)
    _take_market_profile(args)

    if selected:
        return _selected_run(args, inputs, overrides, input_tf, script_tf, bar_magnifier,
                             magnifier_samples, magnifier_dist, binary_inputs)

    _resolve_chart_source(args)
    _plan_memory(args, inputs, overrides, bar_magnifier, magnifier_samples)
    # Ordinary mode. --run-phase-fd alone adds the run's phase records (preflight, execution,
    # result_assembly through the engine's observer, serialization, completed after the
    # flush); the report and every other output are unchanged. None without the flag.
    phases = _open_phases(args.run_phase_fd, always=False)
    _advance(phases, "preflight")
    chart, n, source_feed_sha256 = _judged_chart(args, _load_chart(args, binary_inputs))
    if n == 0:
        raise _bars_unreadable(f"--ohlcv: {args.ohlcv}: no bars", "empty")
    first_ts, last_ts = chart["bars"][0].timestamp, chart["bars"][n - 1].timestamp

    _advance(phases, "execution")
    lib = load_strategy(args.so)
    if abort is not None:
        abort.attach(lib)
    checked = uses_checked_settings(lib)
    if args.outputs:
        require_outputs(lib)

    # Volume-weighted magnifier only meaningful when the magnifier is on.
    bar_magnifier, vw_on = _magnifier_settings(lib, bar_magnifier, args.magnifier_volume_weighted)

    # The metadata the last _make_state() applied (the body run's), for
    # applied_runtime["syminfo"]; {} when none.
    syminfo_applied: dict = {}
    price_step_named = None  # by the --syminfo file
    # Request feeds, read once before the first state (None without
    # --symbol-feeds).
    symbol_feeds = None
    aux_feed = (_AuxSecurityFeed(lib, args.aux_security_feed, args.aux_security_input_tf)
                if args.aux_security_feed else None)
    metrics = _MetricsOnlyRun(lib, args, checked) if args.metrics_only is not None else None
    if args.report_sink_format == 2:
        args._sink_origin = _result_origin(args, source_feed_sha256)
    def _make_state(*, body=False, metrics_legacy=False):
        """Fully configure a fresh handle outside the timed run_backtest_full call.
        Match the validation harness's setup and free a state whose
        configuration fails before propagating its failure."""
        nonlocal syminfo_applied, price_step_named
        st = _create_strategy_with_ta_lookback(lib, checked, args)
        sink = None
        try:
            _apply_memory_limit(lib, st, args)
            apply_settings(lib, st, inputs, overrides, checked)
            if args.syminfo:
                r = (metrics.apply_syminfo(st) if metrics is not None
                     else _apply_symbol(lib, st, args))
                price_step_named = getattr(r, "price_step", None)
                syminfo_applied = series_origin_echo(
                    dict(r) if isinstance(r, dict) else {}, first_ts)
            if symbol_feeds:
                install_symbol_feeds(lib, st, symbol_feeds)
            if args.trade_start_ms is not None and hasattr(lib, "strategy_set_trade_start_time"):
                lib.strategy_set_trade_start_time(st, args.trade_start_ms)
            if args.chart_tz and hasattr(lib, "strategy_set_chart_timezone"):
                lib.strategy_set_chart_timezone(st, args.chart_tz.encode())
            if vw_on and hasattr(lib, "strategy_set_magnifier_volume_weighted"):
                lib.strategy_set_magnifier_volume_weighted(st, 1)
            if aux_feed:
                aux_feed.install(lib, st)
            if args.outputs:
                enable_outputs(lib, st)
            if args.profile == "jailed":
                apply_scratch_tables(lib, st, default_scratch_manifest(n), args.live_order_ids_limit)
                args._scratch_arena_admitted = _require_jailed_arena(lib, st)
            # The report sink comes last, on a strategy that is configured in full.
            sink = _new_report_sink(lib, st, args, body=body)
            if body and (getattr(args, "report_replay", False)
                         or getattr(args, "report_replay_sink", None)):
                args._replay_capture = binary_inputs.enter_context(
                    _ReplayCapture(lib, st, args, sink))
            if metrics is not None:
                metrics.configure(st, legacy=metrics_legacy)
        except BaseException:
            try:
                lib.strategy_free(st)
            finally:
                if sink is not None:
                    sink.close()
            raise
        return st, sink

    def _run(st, rep):
        if abort is not None:
            abort.begin_call()
        _in_container(lib)(
            st, chart["bars"], n,
            input_tf, script_tf,
            bar_magnifier, magnifier_samples, magnifier_dist,
            ctypes.byref(rep),
        )

    # --- Bench mode: warm up, then time ONLY run_backtest_full over N repeats. ---
    # Setup (create/set_input/free) is OUTSIDE the timed region so the sample
    # isolates the engine hot loop (closest to the GBench harness). dlopen
    # already happened above (load_strategy), outside any loop. A rejected
    # --syminfo / --symbol-feeds / setting raises its RunFailure before any
    # publication; main() writes it.
    timing = None
    if args.symbol_feeds:
        symbol_feeds = _run_symbol_feeds(args, binary_inputs)
    if args.bench:
        warmup = max(0, int(args.warmup))
        repeats = max(1, int(args.repeats))
        for _ in range(warmup):
            rep = ReportC(); st, sink = _make_state()
            try:
                _run(st, rep)
                if sink is not None or args.profile == "jailed":
                    _check_bench_run(lib, st)
            finally:
                _free_sink_run(lib, st, rep, sink)
        samples_ns: list[int] = []
        for _ in range(repeats):
            rep = ReportC(); st, sink = _make_state()
            try:
                t0 = time.perf_counter_ns(); _run(st, rep); t1 = time.perf_counter_ns()
                if sink is not None or args.profile == "jailed":
                    _check_bench_run(lib, st)
                samples_ns.append(t1 - t0)
            finally:
                _free_sink_run(lib, st, rep, sink)
        timing = _timing_block(
            samples_ns, warmup=warmup, repeats=repeats,
            bar_magnifier=bar_magnifier, magnifier_samples=magnifier_samples,
            magnifier_dist=args.magnifier_dist.strip().lower() or "endpoints",
            volume_weighted=vw_on)

    # --- Body run: one configured run for trades / metrics / diagnostics. ---
    report = ReportC()
    binding = buffer = None
    state, sink = _make_state(body=True)
    if metrics is not None:
        metrics.own(state, sink, report)
    try:
        _release_copied_feeds(symbol_feeds)
        started = time.time()
        settings_receipt = _release_settings_receipt(lib, state, checked)
        if phases is not None:
            binding = _observer_binding(lib, state, phases.writer)
            binding.attach()
        if metrics is None:
            _run(state, report)
        else:
            state, sink, report, settings_receipt = metrics.execute(
                _run, _make_state, settings_receipt, abort)
        elapsed = time.time() - started
        if binding is not None:
            binding.raise_if_failed()  # the callback's exception, before any report access
        failure = _noted_failure(lib, state, report, metrics)
        if failure is not None:
            # Phase transport classifies failures after the acknowledged boundary.
            if getattr(sink, "fd_mode", False):
                raise RunFailure(*_post_boundary_engine_failure(failure, phases))
            write_failure(*_post_boundary_engine_failure(failure, phases))
            return 1
        if phases is not None:
            _require_result_assembly(phases)
        # Check UTC dates after the run so the engine's refusal keeps its line.
        for ts in (first_ts, last_ts):
            try:
                fmt_utc(ts)
            except (ValueError, OverflowError, OSError):
                raise _bars_unreadable(
                    f"--ohlcv: {args.ohlcv}: timestamp {ts} is out of the calendar's range",
                    "value") from None
        ignored_names = _ignored_names_note(args)
        price_step = _price_step_note(lib, price_step_named, chart["bars"], n)
        applied_runtime = {
            "input_tf":           input_tf.decode() if input_tf else "",
            "script_tf":          script_tf.decode() if script_tf else "",
            "input_tf_seconds":   int(report.input_tf_seconds),
            "script_tf_seconds":  int(report.script_tf_seconds),
            "script_tf_ratio":    int(report.script_tf_ratio),
            "needs_aggregation":  bool(report.needs_aggregation),
            "bar_magnifier":      bool(bar_magnifier),
            "magnifier_samples":  magnifier_samples,
            "magnifier_dist":     args.magnifier_dist.strip().lower() or "endpoints",
            "magnifier_volume_weighted": vw_on,
            "trade_start_ms":     args.trade_start_ms,
            "chart_tz":           args.chart_tz or "", **_list_limits(args, settings_receipt),
        }
        if syminfo_applied:
            applied_runtime["syminfo"] = syminfo_applied
        market = getattr(args, "_market", None)
        if market is not None:
            applied_runtime["market_profile"] = market
        _record_feeds(applied_runtime, symbol_feeds)
        if aux_feed:
            applied_runtime["aux_security_feed"] = aux_feed.record
        if sink is not None:
            sink.verify(lib, state, report)
        output_files = binary_inputs.enter_context(ExitStack()) if sink is not None else None
        outputs_block = None
        if args.outputs:
            outputs_block = (
                _sink_outputs_block(lib, state, sink, output_files, summary_only=sink.named)
                if sink is not None else _legacy_streamed_outputs_block(lib, state, validate=True))
            applied_runtime["outputs"] = True
        incarnation_accessor = getattr(
            lib, "strategy_closed_trade_entry_incarnation", None)
        trade_entry_incarnations = (
            (lambda i: int(incarnation_accessor(state, i)))
            if sink is None and incarnation_accessor is not None else None
        )
        if trade_entry_incarnations is not None:
            for i in range(report.trades_len):
                trade_entry_incarnations(i)
        engine_initial_capital = _read_strategy_initial_capital(lib, state)
        replay_options = _read_report_replay(lib, state, args, sink)
        builder = _build_sink_report if sink is not None else build_report_dict
        out = builder(
            report, args.ohlcv, n, first_ts, last_ts,
            elapsed, inputs, overrides, applied_runtime,
            sink if sink is not None else trade_entry_incarnations,
            initial_capital=engine_initial_capital, **replay_options)
        if metrics is not None:
            metrics.add_annualization(out)
        if sink is None:
            _validate_report_result(out)
        _add_input_notes(out["diagnostics"], ignored_names, price_step)
        _add_scratch_arena_diagnostics(lib, out["diagnostics"], args)
        _add_cache_diagnostics(lib, state, out["diagnostics"])
        _add_run_warnings(lib, state, out["diagnostics"], output_files or binary_inputs, args, sink)
        _add_converter_warnings(out["diagnostics"], args.converter_warnings)
        _add_notes(out["diagnostics"], chart["bars"], n, args, applied_runtime["script_tf_seconds"] >= 86400)
        if timing is not None:
            out["diagnostics"]["timing"] = timing
            out["diagnostics"]["throughput"] = _throughput_block(
                report.input_bars_processed, timing["samples_ns"],
                bar_magnifier=bar_magnifier)
        if outputs_block is not None:
            out["outputs"] = outputs_block
        try:
            provenance = build_provenance(
                engine_version(lib),
                None,
                parse_bool(args.transpiled),
                inputs,
                overrides,
                applied_runtime,
                source_feed_sha256=source_feed_sha256,
            )
            provenance["codegen"]["generated_cpp_sha256"] = (
                metrics.generated_cpp_sha256() if metrics is not None
                else _script_sha256(args))
            provenance = normalize_release_provenance(provenance, settings_receipt, checked)
            out["fingerprint"] = build_fingerprint(provenance)
        except Exception as error:
            out["fingerprint"] = _unless_memory(error, None)
        if metrics is not None:
            _metrics_only_document(out)
        _advance(phases, "serialization")  # phase records only: the report gains no field
        # Whatever refuses the document does it here, before any byte is published.
        try:
            buffer = _prepare_report_json(_noted_trades(out), binary_inputs, args, sink)
        except ValueError as error:
            # Match only the encoder's allow_nan=False refusal.
            if (_boundary_phase(phases) is None and str(error) in (
                "Out of range float values are not JSON compliant",
                "Out of range float values are not JSON compliant: nan",
                "Out of range float values are not JSON compliant: inf",
                "Out of range float values are not JSON compliant: -inf",
            )):
                raise RunFailure("the report document holds a non-finite number",
                                 "report_result_invalid",
                                 {"field": "report.document", "reason": "nonfinite"}) from error
            raise
        if output_files is not None:
            output_files.close()  # detect column close errors before report publication
        if getattr(sink, "blocks", False):
            _finish_result_file(sink, buffer)
    except Exception as error:
        # Preserve classification outside phase transport.
        classified = _post_boundary_failure(error, phases)
        if classified is None:
            raise
        raise classified from error
    finally:
        detach_error = _detach_observer(binding)  # None without --run-phase-fd
        _free_after_report(buffer, metrics.close if metrics is not None else
                           lambda: _free_sink_run(lib, state, report, sink))
        if detach_error is not None and sys.exc_info()[1] is None:
            raise _typed_failure(detach_error) or detach_error
    status = _write_report(_fits_container(buffer), phases)
    if status:
        return status
    if phases is not None:
        try:
            phases.advance("completed")  # only after the flush
        except RunFailure as error:
            # The whole report is already out: no failure line may follow it, and nothing may
            # claim success; this is the harness fault, exit status 1 on stderr.
            print(f"run_json: harness_internal_error: the completed phase record could not be "
                  f"handed over: {error}", file=sys.stderr)
            return 1
    return 0


# --- Full and summary JSON from the fixed v1 report sink -----------------------

class ReportSinkC(ctypes.Structure):
    """Exact pf_report_sink_v1; the setter copies all three strings."""
    _fields_ = [("struct_size", ctypes.c_uint32), ("version", ctypes.c_uint32),
                ("path", ctypes.c_char_p), ("run_id", ctypes.c_char_p),
                ("scratch_dir", ctypes.c_char_p)]


class ReportSinkFdC(ctypes.Structure):
    """Exact native-aligned pf_report_sink_fd_v1; the engine borrows fd."""
    _fields_ = [("struct_size", ctypes.c_uint32), ("version", ctypes.c_uint32),
                ("fd", ctypes.c_int), ("run_id", ctypes.c_char_p)]


class ReportSinkBlocksC(ctypes.Structure):
    """Exact pf_report_sink_blocks_v1, for a result file; the setter takes its first member."""
    _fields_ = [("sink", ReportSinkC), ("origin", ctypes.c_char_p),
                ("more", ctypes.c_uint32), ("reserved", ctypes.c_uint32)]


class ReportSinkFdBlocksC(ctypes.Structure):
    """Exact pf_report_sink_fd_blocks_v1, the same for a stream."""
    _fields_ = [("sink", ReportSinkFdC), ("origin", ctypes.c_char_p),
                ("more", ctypes.c_uint32), ("reserved", ctypes.c_uint32)]


class ReportSinkReceiptC(ctypes.Structure):
    """Exact 144-byte pf_report_sink_receipt_v1, including reserved[7]."""
    _fields_ = [("struct_size", ctypes.c_uint32), ("version", ctypes.c_uint32)] + [
        ("count_" + tag, ctypes.c_int64) for tag in "etovkxh"
    ] + [("sha256_hex", ctypes.c_char * 65), ("reserved", ctypes.c_uint8 * 7),
         ("complete", ctypes.c_uint32), ("trades_retained", ctypes.c_uint32)]


class ReportSinkSummaryC(ctypes.Structure):
    """Exact 72-byte pf_report_sink_summary_v1, with native alignment."""
    _fields_ = [("struct_size", ctypes.c_uint32), ("version", ctypes.c_uint32),
                ("count_t", ctypes.c_int64), ("wins", ctypes.c_int64),
                ("losses", ctypes.c_int64), ("best_trade", ctypes.c_double),
                ("worst_trade", ctypes.c_double), ("max_drawdown", ctypes.c_double),
                ("nonfinite_t_field", ctypes.c_int32), ("complete", ctypes.c_uint32),
                ("open_count", ctypes.c_int64)]


class ReportSinkDiagnosticsC(ctypes.Structure):
    """Independent 72-byte endpoint/provenance query; existing receipts stay fixed."""
    _fields_ = [("struct_size", ctypes.c_uint32), ("version", ctypes.c_uint32),
                ("count_e", ctypes.c_int64), ("first", EquityPointC), ("last", EquityPointC),
                ("trade_at_start", ctypes.c_uint32), ("complete", ctypes.c_uint32)]


def _bind_report_sink(lib) -> None:
    signatures = {
        "pf_report_sink_version": (ctypes.c_uint32, []),
        "pf_report_scratch_arena_stats": (ctypes.c_int, [
            ctypes.POINTER(ctypes.c_uint64), ctypes.POINTER(ctypes.c_uint64)]),
        "pf_report_cache_stats": (ctypes.c_int, [
            ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint64),
            ctypes.POINTER(ctypes.c_uint64)]),
        "strategy_require_report_scratch_arena_v1": (ctypes.c_int, [ctypes.c_void_p]),
        "strategy_set_report_sink_v1": (ctypes.c_int, [
            ctypes.c_void_p, ctypes.POINTER(ReportSinkC)]),
        "strategy_set_report_sink_fd_v1": (ctypes.c_int, [
            ctypes.c_void_p, ctypes.POINTER(ReportSinkFdC)]),
        "strategy_report_sink_receipt_v1": (ctypes.c_int, [
            ctypes.c_void_p, ctypes.POINTER(ReportSinkReceiptC)]),
        "strategy_report_sink_summary_v1": (ctypes.c_int, [
            ctypes.c_void_p, ctypes.POINTER(ReportSinkSummaryC)]),
        "strategy_report_sink_diagnostics_v1": (ctypes.c_int, [
            ctypes.c_void_p, ctypes.POINTER(ReportSinkDiagnosticsC)]),
    }
    for name, (restype, argtypes) in signatures.items():
        if hasattr(lib, name):
            function = getattr(lib, name)
            function.restype, function.argtypes = restype, argtypes


def _add_scratch_arena_diagnostics(lib, diagnostics, args=None):
    _add_scratch_arena_counters(lib, diagnostics)
    if args is not None:
        diagnostics["run_profile"] = args.profile
        diagnostics["scratch_arena_jailed"] = (
            args.profile == "jailed" and getattr(args, "_scratch_arena_admitted", False) is True)


def _add_scratch_arena_counters(lib, diagnostics):
    # Attachment-lifetime counters: read after report finalization, before
    # strategy_free can detach. Never add them to a sink trailer or fingerprint.
    getter = getattr(lib, "pf_report_scratch_arena_stats", None)
    if getter is None:
        return  # older modules have no such diagnostics
    high_water, arena_bytes = ctypes.c_uint64(), ctypes.c_uint64()
    if getter(ctypes.byref(high_water), ctypes.byref(arena_bytes)) != 0:
        raise _engine_invariant("the engine's scratch arena statistics could not be read")
    diagnostics["scratch_arena_high_water_bytes"] = high_water.value
    diagnostics["scratch_arena_bytes"] = arena_bytes.value


def _add_cache_diagnostics(lib, state, diagnostics):
    # Per-run counters: report assembly can read the ledger and fill its cache.
    # Query afterwards, while its strategy and allocation owners are still live.
    getter = getattr(lib, "pf_report_cache_stats", None)
    if getter is None:
        return  # older modules have no such diagnostics
    resident_bytes, bypasses = ctypes.c_uint64(), ctypes.c_uint64()
    if getter(state, ctypes.byref(resident_bytes), ctypes.byref(bypasses)) != 0:
        raise _engine_invariant("the engine's cache statistics could not be read")
    if bypasses.value > 0:
        diagnostics["cache_resident_bytes"] = resident_bytes.value
        diagnostics["cache_bypass_reason"] = "alloc_failed"
        diagnostics["allocation_bypass_count"] = bypasses.value


# The warnings that a day or its hours are wrong or were not told, that closes without a number of their own
# close less than a C++ program asks for, that the account counts another currency 1 to 1, that it can't pay
# for entries, and that entries are smaller than the symbol's smallest quantity. The screen has them, too, in the
# engine's own words (docs/pages/report-schema.md). runner/batch_report.cpp has the same list.
_DAY_WARNINGS = frozenset((
    "account_currency_rate_missing",
    "bars_on_unlisted_day", "bars_on_unnamed_day", "bars_outside_named_hours", "bars_stamped_at_their_end",
    "bars_stamped_on_another_date", "chart_bars_stamped_ahead", "closes_count_as_one",
    "closing_print_before_day_off", "dates_named_by_day_session", "days_cut_elsewhere",
    "days_stamped_at_a_close", "days_without_last_bar", "entries_below_smallest_quantity",
    "entries_not_paid_for", "entry_served_by_earlier_close", "exchange_bars_stamped_at_a_close",
    "listed_days_begin_late", "no_bars_outside_regular_hours", "other_symbol_beside_daily_bars",
    "other_symbol_beside_unlisted_day", "other_symbol_stamped_early", "other_symbol_stamped_late",
    "untold_days_without_bars", "weekday_without_bars_counted", "whole_session_on_day_off"))


def _say_day_warnings(warnings):
    for warning in warnings:
        code, args = warning["code"], warning["args"]
        if code not in _DAY_WARNINGS or not isinstance(args.get("hint"), str):
            continue
        # The report tells of every entry that wasn't paid for. The screen does only where most of them weren't.
        if code == "entries_not_paid_for" and args["entries"] <= args["of_entries"] // 2:
            continue
        facts = ", ".join(
            f"{name}: {json.dumps(value)[1:-1] if isinstance(value, str) else value}"
            for name, value in args.items() if name != "hint" and type(value) in (str, int, float))
        with suppress(OSError, ValueError):  # a closed screen does not end the run
            sys.stderr.write(f"warning: {code}: {args['hint']}" + (f" ({facts})" if facts else "") + "\n")
            sys.stderr.flush()


def _add_run_warnings(lib, state, diagnostics, resources, args, sink):
    # Read after report assembly, while the strategy still owns the text.
    # Warnings belong only to diagnostics, outside sink records and fingerprints.
    if not hasattr(lib, "strategy_get_run_warnings"):
        return

    def new_column(number):
        # A long list waits beside the report's own file; the jailed and fd
        # routes may not create one, so there it stays with the engine.
        if args.profile == "jailed" or getattr(sink, "fd_mode", False):
            return _EngineList(lib, state, number)
        resources._window_budget = _artifact_windows(resources if sink is None else sink)
        return _JSONColumn(resources, args.spill_dir if sink is None else sink.directory)

    warnings = _engine_warnings(lib, state, new_column)
    if warnings:
        diagnostics["warnings"] = warnings
        _say_day_warnings(warnings)


_CONVERTER_WARNING = {"code": (str,), "line": (int,), "column": (int,), "message": (str,),
                      "hint": (str, type(None))}


def _add_converter_warnings(diagnostics, path):
    """What the converter warns of in the script, as the file has it. Whoever converted the script has
    shown it by then. A file with something else in it ends no run: the screen says so, in the words of
    runner/batch_report.cpp."""
    if not path:
        return
    try:
        with open(path, "rb") as file:
            given = json.loads(file.read())
        json.dumps(given, allow_nan=False)  # a number that no report can hold is refused here
        fits = isinstance(given, list) and all(
            isinstance(warning, dict)
            and all(type(warning.get(name)) in kinds for name, kinds in _CONVERTER_WARNING.items())
            for warning in given)
    except (OSError, ValueError, RecursionError):
        fits = False
    if not fits:
        with suppress(OSError, ValueError):  # a closed screen does not end the run
            sys.stderr.write("warning: the report lacks what the converter warns of: "
                             f"--converter-warnings {path} holds no such list\n")
            sys.stderr.flush()
    elif given:
        diagnostics["converter_warnings"] = given


def _add_notes(diagnostics, bars, count, args, days):
    """What the reader of a report has to know about its chart, in plain words. A bar with a
    volume ends the look, so a chart that has one costs nothing. The screen says it, too, when
    the run's market profile lacks days off or the market's other profile fits the chart.
    `days`: it is one of days or longer."""
    notes = []
    if count and all(math.isnan(bars[i].volume) for i in range(count)):
        notes.append("the chart's file has no volume; volume is na on every bar. "
                     "TradingView writes it only when the volume is shown on the chart.")
    market = getattr(args, "_market", None)
    of_profile = (_days_off_missing(market, args.syminfo.get("session"), bars[count - 1].timestamp),
                  _sister_fits(args, days, diagnostics.get("warnings", ()))) if count and market else ()
    for note in filter(None, (*getattr(args, "_feed_notes", ()), *of_profile)):
        notes.append(note)
        with suppress(OSError, ValueError):  # a closed screen does not end the run
            sys.stderr.write(f"warning: {note}\n")
            sys.stderr.flush()
    if notes:
        diagnostics["notes"] = notes


def _refuse_jailed_path_sink(args):
    if (_validate_report_fd_separation(args)
            or (getattr(args, "profile", "unjailed") == "jailed"
            and getattr(args, "report_sink", None) is not None)):
        raise _request_invalid("error: --profile jailed refuses --report-sink paths; "
                               "use --report-sink-fd", "arguments")
    if (getattr(args, "profile", "unjailed") == "jailed"
            and getattr(args, "spill_dir", None) is not None):
        raise _request_invalid("error: --profile jailed refuses --spill-dir; "
                               "supply the inherited scratch arena", "arguments")


def _require_jailed_arena(lib, state):
    admission = getattr(lib, "strategy_require_report_scratch_arena_v1", None)
    if admission is None:
        raise StrategyLibraryError("the jailed profile requires "
                                   "strategy_require_report_scratch_arena_v1",
                                   {"reason": "symbol_missing"})
    if admission(state) != 0:
        failure = run_failure(lib, state)
        if failure is not None and failure[1]:
            raise RunFailure(*failure)
        raise RunFailure("the jailed profile requires an attached scratch arena",
                         "report_sink_failed", {"reason": "arena_backing"})
    return True


def _validate_sink_options(args):
    # A refused value keeps the generic "arguments" option; an argparse refusal names the flag.
    _refuse_jailed_path_sink(args)
    _refuse_memory_files(args)
    fd = args.report_sink_fd
    if fd is not None:
        if fd < 3 or fd > (1 << (ctypes.sizeof(ctypes.c_int) * 8 - 1)) - 1:
            raise _request_invalid("error: --report-sink-fd must be a descriptor number "
                                   "from 3 through INT_MAX", "arguments", exit_status=2)
        # ScratchArena::kInheritedFd is fixed by the engine, unlike the
        # wrapper's conventional sink/phase descriptor numbers.
        if fd == 5:
            raise _request_invalid("error: --report-sink-fd 5 collides with "
                                   "PF_SCRATCH_ARENA_FD", "arguments", exit_status=2)
        if args.report_sink is not None:
            raise _request_invalid("error: --report-sink-fd and --report-sink are mutually "
                                   "exclusive", "arguments", exit_status=2)
        if args.bench:
            raise _request_invalid("error: --report-sink-fd requires one run; --bench reuses "
                                   "the stream", "arguments", exit_status=2)
        if args.validate_window_only:
            raise _request_invalid("error: --report-sink-fd requires execution, not "
                                   "--validate-window-only", "arguments", exit_status=2)
        if (args.run_phase_fd is not None
                and re.fullmatch(r"[0-9]{1,10}", args.run_phase_fd) is not None
                and int(args.run_phase_fd) == fd):
            raise _request_invalid("error: --report-sink-fd and --run-phase-fd require "
                                   "different descriptors", "arguments", exit_status=2)
    if args.report_sink_format == 2 and args.report_sink is None and fd is None:
        raise _request_invalid("error: --report-sink-format 2 requires --report-sink PATH or "
                               "--report-sink-fd N", "arguments", exit_status=2)
    # Reject C-string truncation and non-UTF-8 argv before loading a library.
    for name in ("report_sink", "run_id", "spill_dir"):
        value = getattr(args, name)
        if value is None:
            continue
        text = os.fspath(value)
        label = "--" + name.replace("_", "-")
        try:
            text.encode("utf-8")
        except UnicodeEncodeError:
            raise _request_invalid(f"error: {label} must hold UTF-8 text", "arguments") from None
        if "\0" in text:
            raise _request_invalid(f"error: {label} must not contain NUL", "arguments")


def _script_sha256(args):
    """The check sum of the generated source, read once for a run; None without the file."""
    if not hasattr(args, "_script_digest"):
        args._script_digest = _generated_cpp_sha256(args.generated_cpp)
    return args._script_digest


def _result_origin(args, source_feed_sha256):
    """Where a run comes from, for the head of its result file: two objects of its fingerprint."""
    known = build_provenance({}, None, parse_bool(args.transpiled), {}, {}, None,
                             source_feed_sha256=source_feed_sha256)
    known["codegen"]["generated_cpp_sha256"] = _script_sha256(args)
    return json.dumps({name: known[name] for name in ("codegen", "feed")}, separators=(",", ":"))


def _new_report_sink(lib, state, args, *, body=True):
    _refuse_jailed_path_sink(args)
    _validate_metrics_only_options(args)
    jailed = getattr(args, "profile", "unjailed") == "jailed"
    origin = getattr(args, "_sink_origin", None)  # only a result file has one
    if getattr(args, "report_sink_fd", None) is not None:
        names = ("pf_report_sink_version", "strategy_set_report_sink_fd_v1",
                 "strategy_report_sink_receipt_v1", "strategy_report_sink_summary_v1",
                 "strategy_report_sink_diagnostics_v1")
        if not all(hasattr(lib, name) for name in names):
            raise StrategyLibraryError("the strategy library has no fd report sink API",
                                       {"reason": "symbol_missing"})
        if int(lib.pf_report_sink_version()) != 1:
            raise _engine_invariant("the strategy library has an incompatible report sink ABI")
        args._sink_fd_owner = (
            _SUPERVISED_NATIVE_SINK_OWNER
            if _SUPERVISED_NATIVE_SINK_OWNER is not None
            else _InheritedSinkFd(args.report_sink_fd))
        return _FdReportSink(lib, state, fd=args.report_sink_fd,
                             run_id=getattr(args, "run_id", ""),
                             owner=args._sink_fd_owner, origin=origin)
    if jailed or getattr(args, "metrics_only", None) is not None:
        return None
    names = ("pf_report_sink_version", "strategy_set_report_sink_v1",
             "strategy_report_sink_receipt_v1")
    present = [hasattr(lib, name) for name in names]
    if not any(present):
        if getattr(args, "report_sink", None) is not None:
            raise StrategyLibraryError("the strategy library has no report sink API",
                                       {"reason": "symbol_missing"})
        return None  # old modules keep their existing report ABI
    if not all(present) or int(lib.pf_report_sink_version()) != 1:
        raise _engine_invariant("the strategy library has an incompatible report sink ABI")
    if isinstance(_REPORT_OUTPUT, _CandidateOutput):
        # The automatic full projection needs S's read-only snapshot handoff.
        # Until supplied, do not create an unmetered internal native sink.
        raise RunFailure("the supervised internal sink handoff is unavailable",
                         "run_isolation_unavailable", {"reason": "descriptor"})
    # Only the body run may create/truncate the caller's sink.
    kind = _ReportSink if origin is None else _ResultFileSink
    return kind(lib, state, directory=getattr(args, "spill_dir", None),
                run_id=getattr(args, "run_id", ""),
                path=getattr(args, "report_sink", None) if body else None, origin=origin)


def _refuses_sink(install, state, lines, blocks_type, origin):
    """Whether the library refuses this sink. For a result file it gets the larger descriptor,
    and a library that takes only this one was compiled before there was such a file."""
    if origin is None:
        return install(state, ctypes.byref(lines)) != 0
    blocks = blocks_type(lines, origin.encode("utf-8"), 1, 0)
    blocks.sink.struct_size, blocks.sink.version = ctypes.sizeof(blocks), 2
    if install(state, ctypes.byref(blocks.sink)) == 0:
        return False
    if install(state, ctypes.byref(lines)) == 0:
        raise StrategyLibraryError(
            "the strategy library only knows the text form of a report sink; compile it again "
            "with this engine to use --report-sink-format 2", {"reason": "abi_mismatch"})
    return True


def _rows_elsewhere(sink):
    """The rows went to a descriptor or into a result file: nobody here reads them."""
    return getattr(sink, "fd_mode", False) or getattr(sink, "blocks", False)


class _InheritedSinkFd:
    """One close attempt shared by startup and native-state cleanup."""

    def __init__(self, fd):
        self.fd = fd

    def close(self):
        if self.fd is not None:
            fd, self.fd = self.fd, None
            try:
                os.close(fd)
            except OSError as error:
                # Never retry a descriptor that the OS may already have reused.
                if error.errno != errno.EBADF:
                    raise


class _FdReportSink:
    """Own the inherited endpoint; never create a path or consume its stream."""

    fd_mode, named = True, True

    def __init__(self, lib, state, *, fd, run_id, owner=None, origin=None):
        self.fd = fd
        self._owner = owner if owner is not None else _InheritedSinkFd(fd)
        self.run_id = run_id
        self.blocks = origin is not None
        self.counts = {}
        self.summary = None
        self.diagnostics = None
        try:
            descriptor = ReportSinkFdC(ctypes.sizeof(ReportSinkFdC), 1, fd,
                                       run_id.encode("utf-8"))
            if _refuses_sink(lib.strategy_set_report_sink_fd_v1, state, descriptor,
                             ReportSinkFdBlocksC, origin):
                failure = run_failure(lib, state)
                if failure is not None and failure[1]:
                    raise RunFailure(*failure)
                raise RunFailure("report sink fd setup failed", "report_sink_failed",
                                 {"reason": "sink_io"})
        except OSError as error:
            self.close()
            raise RunFailure(
                "report sink fd setup failed", "report_sink_failed",
                {"reason": "sink_peer_closed" if error.errno in (
                    errno.EPIPE, errno.ECONNRESET, errno.ENOTCONN) else "sink_io"}) from error
        except BaseException:
            self.close()
            raise

    def verify(self, lib, state, report):
        receipt = ReportSinkReceiptC()
        receipt.struct_size, receipt.version = ctypes.sizeof(receipt), 1
        if (lib.strategy_report_sink_receipt_v1(state, ctypes.byref(receipt)) != 0
                or receipt.complete != 1):
            raise _engine_invariant("the engine's report sink receipt is incomplete")
        summary = ReportSinkSummaryC()
        summary.struct_size, summary.version = ctypes.sizeof(summary), 1
        if (lib.strategy_report_sink_summary_v1(state, ctypes.byref(summary)) != 0
                or summary.complete != 1):
            raise _engine_invariant("the engine's report sink summary is incomplete")
        counts = {tag: int(getattr(receipt, "count_" + tag.lower())) for tag in "ETOVKXH"}
        if (any(value < 0 for value in counts.values())
                or summary.count_t != counts["T"]
                or int(report.total_trades) != counts["T"]
                or not 0 <= summary.open_count <= counts["T"]
                or report.metrics.all.num_trades not in (counts["T"], counts["T"] - summary.open_count)
                or summary.wins < 0 or summary.losses < 0
                or summary.wins + summary.losses > report.metrics.all.num_trades):
            raise _engine_invariant("the report sink summary differs from its engine receipt")
        diagnostics = ReportSinkDiagnosticsC()
        diagnostics.struct_size, diagnostics.version = ctypes.sizeof(diagnostics), 1
        if (lib.strategy_report_sink_diagnostics_v1(state, ctypes.byref(diagnostics)) != 0
                or diagnostics.complete != 1 or diagnostics.count_e != counts["E"]
                or diagnostics.trade_at_start not in (0, 1)
                or (diagnostics.count_e and diagnostics.last.time_ms < diagnostics.first.time_ms)):
            raise _engine_invariant("the report sink diagnostics differ from its engine receipt")
        self.counts, self.summary, self.diagnostics = counts, summary, diagnostics
        if self.blocks:
            # It stays open for the report: _finish_result_file.
            self.reference = _result_reference(self, receipt)
        elif self._owner is _SUPERVISED_NATIVE_SINK_OWNER:
            # The engine borrows K. Receipt checks finish capture; EOF must
            # precede candidate serialization and final strategy cleanup.
            self.close()

    def close(self):
        if self.fd is not None:
            self.fd = None
            self._owner.close()


_MEMORY_FILESYSTEM_TYPES = {0x01021994: "tmpfs", 0x858458f6: "ramfs"}
# --work-files memory, or this variable, keeps the work files of a run in memory. The engine reads
# the variable too. The system lists such a file under this name
# (include/pineforge/detail/work_files.hpp). It is in no folder. Here it is found under its number
# while it is open, and no other file can be made here: a strategy library that does not know the
# setting fails and writes nothing to a disk.
_WORK_PLACE_VARIABLE = "PINEFORGE_WORK_FILES"
_MEMORY_FILE = "pineforge-work"
_OPEN_FILES = "/proc/self/fd"


def _keeps_files_in_memory():
    return os.environ.get(_WORK_PLACE_VARIABLE) == "memory"


def _memory_file():
    """The descriptor of a new file in memory, which lasts while it is open. Some builds of Python
    leave the call out."""
    create = getattr(os, "memfd_create", None)
    if create is not None:
        return create(_MEMORY_FILE)
    libc = ctypes.CDLL(None, use_errno=True)
    fd = (libc.memfd_create(_MEMORY_FILE.encode("ascii"), 1)  # MFD_CLOEXEC
          if hasattr(libc, "memfd_create") else -1)
    if fd < 0:
        number = ctypes.get_errno() or errno.ENOTSUP
        raise OSError(number, os.strerror(number))
    return fd


def _filesystem_type(fd, libc=None):
    """Linux f_type, using the same stdlib probe for directories and artifacts."""
    if not sys.platform.startswith("linux"):
        return None
    libc = libc if libc is not None else ctypes.CDLL(None, use_errno=True)
    # f_type is the first long in Linux struct statfs. Reserve more than the
    # complete structure without depending on its tail ABI.
    filesystem = ctypes.create_string_buffer(256)
    if libc.fstatfs(fd, ctypes.byref(filesystem)) != 0:
        number = ctypes.get_errno()
        raise OSError(number, os.strerror(number))
    return ctypes.c_long.from_buffer(filesystem).value


def _disk_report_directory(directory=None):
    """Pass explicit backing to the engine; select disk backing only by default."""
    if _keeps_files_in_memory():
        return _OPEN_FILES
    if directory is not None:
        return os.path.abspath(os.fspath(directory))
    failures = []
    candidates = []
    try:
        candidates.append(("default temporary directory", tempfile.gettempdir()))
    except OSError as error:
        failures.append(f"TMPDIR default temporary directory is unavailable: {error}")
    candidates.append(("/var/tmp", "/var/tmp"))
    checked = set()
    for label, candidate in candidates:
        candidate = os.path.abspath(candidate)
        if candidate in checked:
            continue
        checked.add(candidate)
        try:
            fd = os.open(candidate, os.O_RDONLY | getattr(os, "O_DIRECTORY", 0)
                         | getattr(os, "O_CLOEXEC", 0))
            try:
                if not stat.S_ISDIR(os.fstat(fd).st_mode):
                    raise OSError("not a directory")
                kind = _filesystem_type(fd)
                if kind in _MEMORY_FILESYSTEM_TYPES:
                    failures.append(f"the {label} is {_MEMORY_FILESYSTEM_TYPES[kind]}, "
                                    "which the engine refuses")
                    continue
                if not os.access(candidate, os.W_OK | os.X_OK):
                    raise OSError("directory is not writable/searchable")
            finally:
                os.close(fd)
        except OSError as error:
            failures.append(f"{label} filesystem probe or directory access failed: {error}")
            continue
        return candidate
    raise _request_invalid(
        "; ".join(failures)
        + "; set TMPDIR or --spill-dir to a disk-backed directory", "arguments")


_BULK_E_ENABLED = True
_BULK_E_WINDOW = 64 * 1024
# A finite double's repr is at most 24 ASCII bytes. The lookahead bounds
# rejected tokens too, avoiding unbounded regex work on a malformed line.
_BULK_E_FLOAT = (
    rb"(?=[-+0-9.e]{1,24}[,\]])-?(?:0|[1-9][0-9]*)"
    rb"(?:\.[0-9]+(?:e[+-]?[0-9]+)?|e[+-]?[0-9]+)"
)
_BULK_E_LINE = re.compile(
    rb'\["E",(0|-?[1-9][0-9]{0,15}),(' + _BULK_E_FLOAT
    + rb"),(" + _BULK_E_FLOAT + rb")\]\n")
# Lines per regex call. The engine matches a repeated group with its whole
# backtracking state on a heap stack that is freed only when the call returns:
# every alternation and bounded repeat of a line nests a frame, about 2 KiB per
# canonical line. A call over a full window of 33-byte lines (about 2,000)
# would therefore hold several MiB, and a call over a shorter file less, so the
# transient memory would follow the window and the file instead of staying flat.
# The bound keeps that stack, and every list built from one batch, the same for
# any window and any file length; a window is consumed in successive batches.
_BULK_E_BATCH = 128
_BULK_E_RUN_PREFIX = rb"(?:" + _BULK_E_LINE.pattern + rb")"
_BULK_E_RUN = re.compile(_BULK_E_RUN_PREFIX + (rb"{1,%d}" % _BULK_E_BATCH))
# Cache only this exact pattern's interval. A replacement run still supplies
# its own bound, independently of the window and the original batch constant.
_BULK_E_DEFAULT_RUN = _BULK_E_RUN
_BULK_E_DEFAULT_BOUNDS = (1, _BULK_E_BATCH)
_BULK_E_LINE_BYTES = 80
_BULK_E_LITERAL_BYTES = len(b'["E",,,]\n')
# Coverage adds nine literal bytes to the three captures; the page-tail bound
# also depends on the timestamp and float token widths. Pin that arithmetic
# to the grammar so a later grammar edit cannot silently invalidate either.
assert (
    _BULK_E_FLOAT == (
        rb"(?=[-+0-9.e]{1,24}[,\]])-?(?:0|[1-9][0-9]*)"
        rb"(?:\.[0-9]+(?:e[+-]?[0-9]+)?|e[+-]?[0-9]+)")
    and _BULK_E_LINE.pattern == (
        rb'\["E",(0|-?[1-9][0-9]{0,15}),(' + _BULK_E_FLOAT
        + rb"),(" + _BULK_E_FLOAT + rb")\]\n")
    and _BULK_E_LINE.groups == 3
    and _BULK_E_LITERAL_BYTES == 9
    and _BULK_E_LITERAL_BYTES + 17 + 2 * 24 <= _BULK_E_LINE_BYTES
), "bulk equity coverage and line bounds must follow the grammar"


class _BulkEquity:
    """A batch's number text and endpoints; direct construction is unbounded."""
    def __init__(self, raw, count, first, last, columns=None):
        self.raw, self.count = raw, count
        self._first = tuple(first.values()) if isinstance(first, dict) else first
        self._last = tuple(last.values()) if isinstance(last, dict) else last
        if columns is None:
            # Directly constructed batches need no proof or bound. Recover
            # captures only when they tile the input; columns remain absent
            # only on direct batches that need substitution over unmatched bytes.
            rows = _BULK_E_LINE.findall(raw)
            columns = tuple(zip(*rows)) if rows else ((), (), ())
            if (sum(map(len, chain.from_iterable(columns)))
                    + _BULK_E_LITERAL_BYTES * len(rows) != len(raw)):
                columns = None
        self.columns = columns

    @property
    def first(self):
        self._first = _bulk_equity_endpoint(self._first)
        return self._first

    @first.setter
    def first(self, point):
        self._first = point

    @property
    def last(self):
        self._last = _bulk_equity_endpoint(self._last)
        return self._last

    @last.setter
    def last(self, point):
        self._last = point


def _bulk_equity_endpoint(point):
    if type(point) is tuple:
        return dict(time_ms=point[0], equity=point[1], open_profit=point[2])
    return point


def _bulk_equity(raw):
    """Accept a strict subset; a failed proof never supplies an error.

    Product callers supply one complete _BULK_E_RUN match or, in the pending-line
    caller, one LF-terminated line containing at most one row. The repeat bound
    bounds captures retained for encoding independently of window and file sizes.
    Direct proof callers have the same bound as the run pattern's fullmatch,
    including when its repeat is replaced. Rebind _BULK_E_LINE only together with
    a _BULK_E_RUN built from it, which takes the fullmatch branch.
    """
    if not raw:
        return None
    rows = _BULK_E_LINE.findall(raw)
    if not rows:
        return None
    times, equities, profits = columns = tuple(zip(*rows))
    # findall returns disjoint complete lines. Their token lengths plus
    # the nine literal bytes per line must cover every input byte, so no
    # prefix, gap or suffix can have been skipped. No second match is needed.
    if (sum(map(len, times)) + sum(map(len, equities)) + sum(map(len, profits))
            + _BULK_E_LITERAL_BYTES * len(rows) != len(raw)):
        return None
    # Coverage proves a concatenation of complete lines. Read its permitted
    # count from the run pattern itself, keeping that pattern the sole batch
    # bound even when replaced. Other pattern shapes keep their fullmatch.
    if _BULK_E_RUN is _BULK_E_DEFAULT_RUN:
        lower, upper = _BULK_E_DEFAULT_BOUNDS
    else:
        prefix, _, repeat_text = _BULK_E_RUN.pattern.rpartition(b"{")
        bounds = repeat_text[:-1].split(b",")
        if (prefix == _BULK_E_RUN_PREFIX and repeat_text.endswith(b"}")
                and len(bounds) == 2 and all(map(bytes.isdigit, bounds))
                and _BULK_E_RUN.flags == 0):
            lower, upper = map(int, bounds)
        else:
            if _BULK_E_RUN.fullmatch(raw) is None:
                return None
            lower = upper = len(rows)
    if not lower <= len(rows) <= upper:
        return None
    timestamps = list(map(int, times))
    if min(timestamps) < -((1 << 53) - 1) or max(timestamps) > (1 << 53) - 1:
        return None
    # Canonicality depends only on the exact ASCII token. Prove each spelling
    # once in this bounded batch, never merging equal doubles such as +/-0.
    texts = list(map(bytes.decode, set(equities + profits)))
    numbers = list(map(float, texts))
    if not all(map(math.isfinite, numbers)) or list(map(repr, numbers)) != texts:
        return None
    # Keep the original columns in wire order. Only two points need values.
    count = len(timestamps)
    return _BulkEquity(
        raw, count,
        (timestamps[0], float(equities[0]), float(profits[0])),
        (timestamps[-1], float(equities[-1]), float(profits[-1])),
        columns)


def _bulk_equity_ascii(batch):
    columns = getattr(batch, "columns", None)
    if columns is None:
        rows = _BULK_E_LINE.sub(
            rb'{"time_ms":\1,"equity":\2,"open_profit":\3},' + b"\n",
            batch.raw).splitlines()
        return b"".join(rows)[:-1] if rows else b""
    times, equities, profits = columns
    # Reuse the proof's captured text. zip/chain assemble the fixed keys
    # without another regex traversal or a replacement expansion per row.
    return b"".join(chain.from_iterable(zip(
        repeat(b'{"time_ms":'), times, repeat(b',"equity":'), equities,
        repeat(b',"open_profit":'), profits, repeat(b"},"))))[:-1]


def _bulk_equity_rows(batch):
    """Keep individual row boundaries for the ordinary array writer."""
    columns = getattr(batch, "columns", None)
    if columns is None:
        return _BULK_E_LINE.sub(
            rb'{"time_ms":\1,"equity":\2,"open_profit":\3},' + b"\n",
            batch.raw).splitlines()
    times, equities, profits = columns
    return list(map(b"".join, zip(
        repeat(b'{"time_ms":'), times, repeat(b',"equity":'), equities,
        repeat(b',"open_profit":'), profits, repeat(b"},"))))


class _BulkEquityFile:
    """Look ahead within a loaded direct page; replay all other bytes strictly."""
    def __init__(self, file):
        self.file, self.data, self.cursor, self.eof = file, b"", 0, False

    def _fill(self):
        self.data, self.cursor = self.data[self.cursor:], 0
        room = _BULK_E_WINDOW - len(self.data)
        if not room or self.eof:
            return
        first = self.file.read(1)  # populate exactly the page readline would use
        if not first:
            self.eof = True
            return
        self.data += first
        available = self.file.read_base + self.file.read_size - self.file.position
        take = min(room - 1, available)
        if take:
            self.data += self.file.read(take)

    def window(self):
        if self.cursor == len(self.data):
            self._fill()
        # A canonical line can cross a page. Carry only its bounded tail;
        # longer or malformed lines go back to the strict readline limit.
        while (not self.eof and len(self.data) - self.cursor < _BULK_E_LINE_BYTES
               and len(self.data) - self.cursor < _BULK_E_WINDOW
               and self.data.find(b"\n", self.cursor) < 0):
            self._fill()
        return self.data, self.cursor

    def readline(self, limit):
        stop = min(len(self.data), self.cursor + limit)
        newline = self.data.find(b"\n", self.cursor, stop)
        if newline >= 0:
            stop = newline + 1
        head = self.data[self.cursor:stop]
        self.cursor = stop
        if newline >= 0 or len(head) == limit:
            return head
        return head + self.file.readline(limit - len(head))

    def read(self, count):
        stop = min(len(self.data), self.cursor + count)
        head = self.data[self.cursor:stop]
        self.cursor = stop
        return head if len(head) == count else head + self.file.read(count - len(head))

    def close(self):
        self.data = b""
        self.file.close()


class _BulkEquityHash:
    """Keep the strict reader's byte order, updating SHA only by window."""
    def __init__(self, digest):
        self.digest, self.pending = digest, bytearray()

    def update(self, data):
        # Most records fit whole. Slice only at a digest window boundary.
        room = _BULK_E_WINDOW - len(self.pending)
        while len(data) >= room:
            self.pending.extend(data[:room])
            self.digest.update(self.pending)
            self.pending.clear()
            data = memoryview(data)[room:]
            room = _BULK_E_WINDOW
        self.pending.extend(data)

    def hexdigest(self):
        if self.pending:
            self.digest.update(self.pending)
            self.pending.clear()
        return self.digest.hexdigest()


def _bulk_equity_records(reader):
    """Advance the real strict reader only after a complete E-batch proof."""
    import pf_sink
    # Alternate readers retain their own iteration and refusal semantics.
    if (not _BULK_E_ENABLED or not isinstance(reader, pf_sink.SinkReader)
            or not isinstance(reader._file, _UncachedSinkFile)):
        yield from reader
        return
    file = reader._file = _BulkEquityFile(reader._file)
    reader._hash = _BulkEquityHash(reader._hash)
    reader._reuse_number_tokens()
    while not reader.complete:
        try:
            data, cursor = file.window()
        except OSError as error:
            # _readline increments only after a successful read.
            reader._refuse(error)
        match = _BULK_E_RUN.match(data, cursor)
        if match is not None:
            batch = _bulk_equity(data[cursor:match.end()])
            if batch is None or reader._counts["E"] + batch.count > pf_sink.I53_MAX:
                yield from reader
                return
            reader._counts["E"] += batch.count
            reader._line_number += batch.count
            reader._hash.update(batch.raw)
            file.cursor = match.end()
            yield batch
            continue
        try:
            record = next(reader)
        except StopIteration:
            return
        yield record
        if record.tag == "E":
            # Includes nulls, escaped tags and accepted noncanonical integers.
            # No second failed proof is attempted later in this file.
            yield from reader
            return


class _SinkReportDiagnostics:
    """Only the two E endpoints, their count and the first result refusal."""

    def __init__(self):
        self.count_e = 0
        self.first = self.last = None
        self.trade_at_start = False
        self.equity_failure = None

    def __len__(self):
        return self.count_e

    def __getitem__(self, index):
        if self.count_e:
            if index == 0:
                return self.first
            if index == -1:
                return self.last
        raise IndexError(index)

    def trades(self, reader, sink=None):
        # The existing strict reader exhausts its trailer in this same pass;
        # canonical E windows need only their count and decoded endpoints.
        # O/V/K/X/H do not enter the trade fold. A fused sink supplies the
        # optional sink argument so those records can be dispatched to their
        # bounded artifacts while the reader hashes every record.
        last_bulk = None
        for record in _bulk_equity_records(reader):
            if isinstance(record, _BulkEquity):
                if not self.count_e:
                    self.first = record.first
                # Only the final batch contributes the curve's last point.
                last_bulk = record
                self.count_e += record.count
                if sink is not None:
                    sink._append_equity_batch(record)
            elif record.tag == "E":
                last_bulk = None
                point = record.as_dict()
                if not self.count_e:
                    self.first = point
                self.last = point
                self.count_e += 1
                if self.equity_failure is None:
                    try:
                        _validate_report_result({"equity_curve": (point,)}, equity_only=True)
                    except RunFailure as error:
                        # Preserve the exception, but drop its fold traceback
                        # so it cannot retain the reader or per-row frames.
                        # Assembly raises it after trade/summary/metric checks.
                        self.equity_failure = error
                        error.__traceback__ = None
                if sink is not None:
                    sink._append_equity_record(point)
            elif record.tag == "T":
                self.trade_at_start |= record.values[12] <= 0
                trade = sink._append_trade_record(record) if sink is not None else None
                yield record if trade is None else trade
            elif sink is not None:
                sink._append_output_record(record)
        if last_bulk is not None:
            self.last = last_bulk.last


class _FusedOutputState:
    """Bounded output columns produced while the verified sink is dispatched."""

    def __init__(self, sink, lib, state):
        self.named = sink.named
        self.failure = None
        self.raw_manifest = None
        self.slots = 0
        self.manifest = None
        self.outputs = {}
        self.entries = []
        self.constant_encodings = {}
        self.constants = ()
        self.expected_row = 0
        self.opens = self.closes = self.events = None
        self.columns = []
        if self.named:
            return
        try:
            descriptor = next(
                entry for entry in sink.header["records"] if entry["type"] == "O")
            self.slots = len(descriptor["fields"]) - 3
            self.raw_manifest = _outputs_manifest(lib, state)
            metadata = _outputs_metadata(self.raw_manifest, self.slots, ())
            self.manifest = metadata["manifest"]
            self.outputs = {
                entry["index"]: entry
                for entry in _manifest_entries(
                    self.manifest, "outputs", ("index", "id"))
            }
            self.entries = sorted(
                _manifest_entries(
                    self.manifest, "series", ("slot", "output")),
                key=lambda entry: entry["slot"])
            self.constant_encodings = {
                entry["index"]: entry.get("encoding")
                for entry in _manifest_entries(
                    self.manifest, "constants", ("index",))
            }
            resources = _output_series_resources(sink, self.slots)
            directory = sink.directory
            self.opens = _JSONColumn(resources, directory)
            self.closes = _JSONColumn(resources, directory)
            self.events = _JSONColumn(resources, directory)
            self.columns = [
                _JSONColumn(resources, directory) for _ in self.entries
            ]
        except Exception as error:
            self.remember(error)

    def remember(self, error):
        if self.failure is None:
            if isinstance(error, OSError):
                error = RunFailure(
                    "report sink write failed", "report_sink_failed",
                    {"reason": "scratch_io"})
            self.failure = error
            if hasattr(error, "__traceback__"):
                error.__traceback__ = None

    def append(self, record):
        if record.tag == "K":
            self.constants = tuple(
                float("nan") if value is None else value
                for value in record.values)
            return
        if self.named or self.failure is not None:
            return
        try:
            if record.tag == "O":
                row, open_ms, close_ms, *values = record.values
                if row != self.expected_row:
                    self.remember(
                        _engine_invariant("the report sink output rows are out of order"))
                    return
                self.expected_row += 1
                self.opens.append(None if open_ms is None else _output_time(open_ms))
                self.closes.append(None if close_ms is None else _output_time(close_ms))
                for entry, column in zip(self.entries, self.columns):
                    value = values[entry["slot"]]
                    column.append(
                        None if value is None
                        else _output_value(value, entry.get("encoding")))
            elif record.tag == "V":
                self.events.append(
                    _report_output_event(record.as_dict(), self.outputs))
        except Exception as error:
            self.remember(error)

    def lists(self, places):
        """For the library: which value of every O line goes to which column, and room for each in
        a new one of ``places``. Lines that go nowhere are counted by their row numbers."""
        values = [(0, 0)]
        if not self.named and self.failure is None:
            values = [(1, 0), (2, 0)] + [
                (3 + entry["slot"], entry.get("encoding") == "rgba-u32") for entry in self.entries]
        room = max(_ROWS_ROOM // len(values), 64)
        places.append(ctypes.create_string_buffer(room * len(values)))
        start = ctypes.addressof(places[-1])
        return (ReportListC * len(values))(*(
            ReportListC(value, whole, start + number * room, room)
            for number, (value, whole) in enumerate(values)))

    def take(self, lists, rows):
        """The values of so many O lines, as append() would add them."""
        self.expected_row += rows
        if self.named or self.failure is not None:
            return
        try:
            for column, values in zip((self.opens, self.closes, *self.columns), lists):
                column.append_ascii(ctypes.string_at(values.text, values.text_size - 1), row_count=rows)
                column._flush_ascii()
        except Exception as error:
            self.remember(error)


# The compact encoder's settings are fixed; each encode owns its row state.
_encode_trade = json.JSONEncoder(separators=(",", ":"), allow_nan=False).encode


class _ReportSink:
    """A caller-owned path or an owner-only (0600) temporary sink file.

    Temporary sinks use mkstemp and give the engine a real path through its
    existing path-only ABI. The writer accepts and truncates the empty file
    (O_WRONLY | O_CREAT | O_TRUNC, no O_EXCL: src/report_sink_writer.cpp).
    Every reader opens the path again and owns its offset; Darwin's /dev/fd
    would share an offset instead. close() unlinks only temporary sinks,
    unless ``keep`` is set by the harness's test-only artifact switch.
    Keep the owner open until report_free and strategy_free have returned.
    A named file is created/truncated by the engine and persists for its caller.
    """

    fd_mode = False
    memory_fd = None  # keeps a temporary sink that lies in memory
    replay = None  # the _ReplayCapture of the run, if it has one

    def __init__(self, lib, state, *, directory=None, run_id="", path=None, origin=None):
        self.directory = _disk_report_directory(directory)
        self.header, self.counts, self.sha256 = {}, {}, ""
        self._identity = None
        self.summary = self.summary_failure = self.diagnostics = None
        self._fused_pass = True
        self._spool_resources = ExitStack()
        self._equity_spool = self._trades_spool = None
        self._spool_failure = None
        self._spool_open_failure = False
        self._equity_spool_failed = self._trades_spool_failed = False
        self._fused_outputs = None
        self.named, self.run_id = path is not None, run_id
        self.keep, self.closed = False, False
        if self.named:
            self.path = os.fspath(path)
        else:
            try:
                if self.directory == _OPEN_FILES:
                    self.memory_fd = _memory_file()
                    path = f"{_OPEN_FILES}/{self.memory_fd}"
                else:
                    handle, path = tempfile.mkstemp(prefix="pineforge-report-sink-", suffix=".sink",
                                                    dir=self.directory)
            except OSError as error:
                raise RunFailure("report sink open failed", "report_sink_failed",
                                 {"reason": "sink_io"}) from error
            self.path = os.path.abspath(path)
        try:
            if not self.named and self.memory_fd is None:
                os.close(handle)  # the engine and every reader open the path themselves
            descriptor = ReportSinkC(ctypes.sizeof(ReportSinkC), 1, os.fsencode(_own_file(self.path)),
                                     run_id.encode("utf-8"), os.fsencode(self.directory))
            if _refuses_sink(lib.strategy_set_report_sink_v1, state, descriptor,
                             ReportSinkBlocksC, origin):
                failure = run_failure(lib, state)
                recorded = engine_failure_code(lib, state)
                if failure is not None and recorded is not None and recorded[0]:
                    raise RunFailure(*failure)
                raise _engine_invariant("the fresh strategy refused its report sink")
        except BaseException:
            self.close()
            raise

    def _verify_legacy(self, lib, state, report):
        from pf_sink import SinkFormatError
        diagnostics = _SinkReportDiagnostics()
        summary = summary_failure = None
        try:
            with _open_uncached_sink(self.path) as reader:
                trades = diagnostics.trades(reader)
                try:
                    summary = _sink_summary(report, self, records=trades)
                except RunFailure as error:
                    # Format/digest/receipt refusals used to precede result
                    # validation. Defer the first trade refusal and finish the
                    # very same reader, even when the trade fold stopped early.
                    summary_failure = error
                    # Drop the fold traceback so the saved exception cannot
                    # retain the reader or per-row frames until assembly.
                    error.__traceback__ = None
                for _ in trades:
                    pass
                self.header, self.counts, self.sha256 = reader.header, reader.counts, reader.sha256
        except SinkFormatError as error:
            raise _engine_invariant(f"the engine's report sink is invalid: {error}") from error
        if self.header["run_id"] != self.run_id:
            raise _engine_invariant("the report sink run id differs from the request")
        receipt = ReportSinkReceiptC()
        receipt.struct_size, receipt.version = ctypes.sizeof(receipt), 1
        if lib.strategy_report_sink_receipt_v1(state, ctypes.byref(receipt)) != 0 or receipt.complete != 1:
            raise _engine_invariant("the engine's report sink receipt is incomplete")
        counts = {tag: getattr(receipt, "count_" + tag.lower()) for tag in "ETOVKXH"}
        if (any(counts[tag] != self.counts.get(tag, 0) for tag in counts)
                or bytes(receipt.sha256_hex) != self.sha256.encode("ascii")
                or int(report.total_trades) != self.counts["T"]):
            raise _engine_invariant("the report sink trailer differs from its engine receipt")
        try:
            status = os.stat(self.path)
        except OSError as error:
            raise _engine_invariant(f"the engine's report sink is invalid: {error}") from error
        # Identity is an early check alongside the verified receipt; the
        # subsequent scan still proves content against A's digest.
        self._identity = status.st_ino, status.st_size
        self.summary, self.summary_failure, self.diagnostics = summary, summary_failure, diagnostics

    def _remember_spool_failure(self, error, *, open_failure=False):
        if self._spool_failure is None:
            if isinstance(error, OSError):
                error = RunFailure(
                    "report sink write failed", "report_sink_failed",
                    {"reason": "scratch_io"})
            self._spool_failure = error
            if hasattr(error, "__traceback__"):
                error.__traceback__ = None
        self._spool_open_failure |= open_failure

    def _prepare_fused_artifacts(self, lib, state):
        if not self.named:
            self._spool_resources._window_budget = _artifact_windows(self)
            try:
                self._equity_spool = _JSONColumn(
                    self._spool_resources, self.directory, indexed=True)
                self._trades_spool = _JSONColumn(
                    self._spool_resources, self.directory, indexed=True)
            except Exception as error:
                self._remember_spool_failure(error, open_failure=True)
                self._equity_spool = self._trades_spool = None
        if any(entry["type"] in "OVK" for entry in self.header["records"]):
            self._fused_outputs = _FusedOutputState(self, lib, state)

    def _append_equity_batch(self, batch):
        if (self.named or self._equity_spool is None
                or self._equity_spool_failed):
            return
        try:
            self._equity_spool.append_ascii(_bulk_equity_ascii(batch), row_count=batch.count)
        except Exception as error:
            self._equity_spool_failed = True
            self._remember_spool_failure(error)

    def _append_equity_record(self, point):
        if (self.named or self._equity_spool is None
                or self._equity_spool_failed):
            return
        try:
            self._equity_spool.append(point)
        except Exception as error:
            self._equity_spool_failed = True
            self._remember_spool_failure(error)

    def _append_trade_record(self, record):
        if (self.named or self._trades_spool is None
                or self._trades_spool_failed):
            return
        try:
            trade = _sink_trade(record)
            if _json_fast_value(trade):
                try:
                    encoded = _encode_trade(trade)
                except ValueError:
                    pass  # retain the piecewise writer's prefix and exception
                else:
                    self._trades_spool.append_ascii(encoded.encode("ascii"))
                    return trade
            self._trades_spool.append(trade)
            return trade
        except Exception as error:
            self._trades_spool_failed = True
            self._remember_spool_failure(error)

    def _finish_fused_columns(self):
        # Pending row text has the same deferred refusal as an append failure.
        # Drain before assembly can inspect a column or select a later error.
        for column, failed in (
                (self._equity_spool, self._equity_spool_failed),
                (self._trades_spool, self._trades_spool_failed)):
            if column is not None and not failed:
                try:
                    column._flush_ascii()
                except Exception as error:
                    self._remember_spool_failure(error)

    def _append_output_record(self, record):
        if self._fused_outputs is not None:
            self._fused_outputs.append(record)

    def _close_fused_artifacts(self):
        resources = getattr(self, "_spool_resources", None)
        if resources is not None:
            resources.close()

    @staticmethod
    def _check_fused_identity(reader, path, named):
        start = reader._open_identity
        try:
            end = os.fstat(reader._open_fd)
        except OSError as error:
            raise _engine_invariant(
                f"the engine's report sink is invalid: {error}") from error
        if (
            end.st_dev != start.st_dev
            or end.st_ino != start.st_ino
            or end.st_size != start.st_size
            or end.st_mtime_ns != start.st_mtime_ns
        ):
            raise _engine_invariant(
                "the report sink changed after verification: file identity differs")
        if named:
            try:
                path_status = os.stat(path)
            except OSError as error:
                raise _engine_invariant(
                    f"the engine's report sink is invalid: {error}") from error
            if (path_status.st_dev, path_status.st_ino) != (
                    start.st_dev, start.st_ino):
                raise _engine_invariant(
                    "the report sink changed after verification: file identity differs")
        return end

    @staticmethod
    def _close_fused_reader(reader):
        if reader._file is None:
            return
        try:
            reader.close()
        except OSError as error:
            from pf_sink import SinkFormatError
            raise SinkFormatError(
                f"line {reader._line_number}: {error}") from error

    def _verify_fused(self, lib, state, report, rows=None):
        from pf_sink import SinkFormatError
        diagnostics = _SinkReportDiagnostics() if rows is None else rows
        summary = summary_failure = None
        try:
            with _open_uncached_sink(self.path) as reader:
                self.header, self.counts = reader.header, reader.counts
                trades = diagnostics.trades(reader, sink=self)  # can refuse the file, so before a column is opened
                self._prepare_fused_artifacts(lib, state)
                try:
                    summary = _sink_summary(report, self if rows is None else rows, records=trades)
                except RunFailure as error:
                    # Keep strict/trailer/receipt/identity refusals ahead of
                    # deferred result checks, and do not retain fold frames.
                    summary_failure = error
                    error.__traceback__ = None
                for _ in trades:
                    pass
                self.header, self.counts, self.sha256 = (
                    reader.header, reader.counts, reader.sha256)
                if self.header["run_id"] != self.run_id:
                    raise _engine_invariant(
                        "the report sink run id differs from the request")
                receipt = ReportSinkReceiptC()
                receipt.struct_size, receipt.version = ctypes.sizeof(receipt), 1
                if (lib.strategy_report_sink_receipt_v1(
                        state, ctypes.byref(receipt)) != 0
                        or receipt.complete != 1):
                    raise _engine_invariant(
                        "the engine's report sink receipt is incomplete")
                counts = {
                    tag: getattr(receipt, "count_" + tag.lower())
                    for tag in "ETOVKXH"
                }
                if (
                    any(counts[tag] != self.counts.get(tag, 0)
                        for tag in counts)
                    or bytes(receipt.sha256_hex) != self.sha256.encode("ascii")
                    or int(report.total_trades) != self.counts["T"]
                ):
                    raise _engine_invariant(
                        "the report sink trailer differs from its engine receipt")
                self._check_fused_identity(reader, self.path, self.named)
                self._close_fused_reader(reader)
                self._finish_fused_columns()
        except SinkFormatError as error:
            raise _engine_invariant(
                f"the engine's report sink is invalid: {error}") from error
        self._identity = (
            reader._open_identity.st_ino, reader._open_identity.st_size)
        self.summary, self.summary_failure, self.diagnostics = (
            summary, summary_failure, diagnostics)

    def verify(self, lib, state, report):
        if not getattr(self, "_fused_pass", False):
            return self._verify_legacy(lib, state, report)
        try:
            return _take_engine_rows(self, lib, state, report) or self._verify_fused(lib, state, report)
        except BaseException:
            # Verification selected its refusal before artifact cleanup. A
            # failing auxiliary close must not replace that exception.
            try:
                self._close_fused_artifacts()
            except BaseException:
                pass
            raise

    def records(self, tag=None):
        if tag == "T":
            yield from self._trade_records()
            return
        if tag == "E":
            yield from self._tagged_records(tag)
            return
        from pf_sink import SinkFormatError
        try:
            with _open_uncached_sink(self.path) as reader:
                for record in reader:
                    if tag is None or record.tag == tag:
                        yield record
                if reader.sha256 != self.sha256:
                    raise _engine_invariant("the report sink changed after verification")
        except SinkFormatError as error:
            raise _engine_invariant(f"the engine's report sink is invalid: {error}") from error

    def _trade_records(self):
        yield from self._tagged_records("T")

    def _tagged_records(self, tag, *, bulk=False):
        """Hash and extract one tag from the same fresh sequential raw reads."""
        import pf_sink
        bulk = bulk and _BULK_E_ENABLED and tag == "E"
        try:
            file = _open_uncached_sink(self.path, raw=True)
            try:
                status = os.fstat(file.fileno())
                if (status.st_ino, status.st_size) != self._identity:
                    raise _engine_invariant(
                        "the report sink changed after verification: file identity differs")
                parser = pf_sink.RecordParser(self.header)
                decode = parser.parse_verified if tag == "E" else parser.parse
                needle = f'\n["{tag}",'.encode("ascii")
                digest = hashlib.sha256()
                count = offset = processed = 0
                carry = b""
                pending = bytearray()
                kind = "header"
                tag_escaped = False
                last_byte = trailer_start = None
                done = False
                while not done:
                    chunk = file.read(min(file.window, _BULK_E_WINDOW) if bulk else file.window)
                    if not chunk:
                        if pending or (last_byte is not None and last_byte != 0x0A):
                            raise pf_sink.SinkFormatError("line does not end with LF")
                        raise pf_sink.SinkFormatError("missing header or trailer")
                    data = carry + chunk
                    base, end = offset - len(carry), len(data)
                    last_byte = chunk[-1]
                    if trailer_start is None:
                        marker = data.find(b"\n{")
                        if marker >= 0:
                            trailer_start = base + marker + 1
                    # Only new bytes enter the hash. Remember the absolute cut
                    # even while a trailer continues across later windows.
                    hash_end = (len(chunk) if trailer_start is None
                                else max(0, trailer_start - offset))
                    if hash_end:
                        digest.update(chunk[:hash_end])
                    cursor = len(carry) if kind is not None else max(0, processed - base)
                    record_at = escaped_at = None
                    while cursor < end:
                        if bulk and kind == "record" and not pending:
                            match = _BULK_E_RUN.match(data, cursor)
                            if match is not None:
                                batch = _bulk_equity(data[cursor:match.end()])
                                if batch is not None:
                                    cursor = match.end()
                                    processed = base + cursor
                                    kind = None
                                    count += batch.count
                                    yield batch
                                    del batch
                                    continue
                                bulk = False
                        if kind == "tag":
                            # The fallback decodes only the first string token;
                            # skipped bodies are never walked or retained.
                            while cursor < end:
                                byte = data[cursor]
                                pending.append(byte)
                                cursor += 1
                                if len(pending) > pf_sink.MAX_LINE_BYTES:
                                    raise pf_sink.SinkFormatError("line exceeds 1 MiB including LF")
                                if byte == 0x0A:
                                    raise pf_sink.SinkFormatError(
                                        "invalid UTF-8 or JSON: unterminated record tag")
                                if tag_escaped:
                                    tag_escaped = False
                                elif byte == 0x5C:
                                    tag_escaped = True
                                elif byte == 0x22:
                                    try:
                                        line_tag = json.loads(bytes(pending[1:]).decode("utf-8"))
                                    except (UnicodeError, ValueError, RecursionError) as error:
                                        raise pf_sink.SinkFormatError(
                                            f"invalid UTF-8 or JSON: {error}") from error
                                    if line_tag == tag:
                                        kind = "record"
                                    else:
                                        kind = None
                                        pending.clear()
                                        processed = base + cursor
                                    del line_tag
                                    break
                            if kind == "tag":
                                break
                            continue
                        if kind is not None:
                            limit = min(end, cursor + pf_sink.MAX_LINE_BYTES + 1 - len(pending))
                            newline = data.find(b"\n", cursor, limit)
                            stop = newline + 1 if newline >= 0 else limit
                            pending.extend(data[cursor:stop])
                            cursor = stop
                            if len(pending) > pf_sink.MAX_LINE_BYTES:
                                raise pf_sink.SinkFormatError("line exceeds 1 MiB including LF")
                            if newline < 0:
                                break
                            if kind == "trailer":
                                # A verified its receipt; B/C need only framing
                                # and EOF, without parsing or hashing the trailer.
                                if cursor != end or file.read(file.window):
                                    raise pf_sink.SinkFormatError("bytes after the trailer")
                                done = True
                                break
                            if kind == "header":
                                # Parse the raw header exactly once: malformed
                                # JSON must be a format refusal before digest.
                                pf_sink._parse(bytes(pending))
                                record = None
                            else:
                                record = _bulk_equity(bytes(pending)) if bulk else None
                                if record is None:
                                    bulk = False
                                    record = decode(bytes(pending))
                                    count += 1
                                else:
                                    count += record.count
                            pending.clear()
                            kind = None
                            processed = base + cursor
                            if record is not None:
                                yield record
                                del record
                            continue
                        # Cache each next needle so a skipped escaped tag does
                        # not rescan the window for a distant matching record.
                        # Literal skipped lines need no per-line Python work.
                        if record_at is None or record_at < cursor:
                            marker = data.find(needle, max(0, cursor - 1))
                            record_at = marker + 1 if marker >= 0 else end
                        if escaped_at is None or escaped_at < cursor:
                            marker = data.find(b'\n["\\', max(0, cursor - 1))
                            escaped_at = marker + 1 if marker >= 0 else end
                        trailer_at = (trailer_start - base
                                      if trailer_start is not None
                                      and trailer_start >= base + cursor else end)
                        cursor = min(record_at, escaped_at, trailer_at)
                        if cursor == end:
                            break
                        if cursor == trailer_at:
                            kind = "trailer"
                        elif cursor == record_at:
                            kind = "record"
                        else:
                            kind = "tag"
                            pending.extend(data[cursor:cursor + 2])
                            cursor += 2
                            tag_escaped = False
                    offset += len(chunk)
                    carry = data[-5:]
                # Streamed records remain provisional until exhaustion.
                if digest.hexdigest() != self.sha256:
                    raise _engine_invariant(
                        "the report sink changed after verification: digest differs")
                if count != self.counts[tag]:
                    raise _engine_invariant(
                        f"the report sink {tag} scan disagrees with its verified count")
            finally:
                file.close()
        except (OSError, pf_sink.SinkFormatError) as error:
            # Includes raw read failures (EIO or a mid-scan short read), not
            # just framing/parser failures; never relabel these as changes.
            raise _engine_invariant(f"the engine's report sink is invalid: {error}") from error

    def close(self):
        if not self.closed:
            preserve_failure = (sys.exc_info()[1] is not None
                                or getattr(self, "_spool_failure", None) is not None)
            try:
                self._close_fused_artifacts()
            except BaseException:
                if not preserve_failure:
                    raise
            finally:
                try:
                    if self.memory_fd is not None:
                        os.close(self.memory_fd)
                    elif not self.named and not self.keep:
                        try:
                            os.unlink(self.path)
                        except FileNotFoundError:
                            pass
                finally:
                    self.closed = True


# The harness uses the temporary-only spelling with no caller-owned path.
_TemporaryReportSink = _ReportSink


class _ResultFileSink(_ReportSink):
    """A result file with a path. As with a descriptor, the sums come from the engine's receipts."""

    blocks = True
    verify = _FdReportSink.verify


# The tables of a result file in its order: name, tag of its count in the receipt, and the number in
# the receipt's reserved[0] that says whether the file has it (0 where every file does).
_RESULT_TABLES = (("equity", "E", 0), ("trades", "T", 0), ("series", "O", 1), ("events", "V", 1),
                  ("constant", "K", 1), ("trace", "X", 2), ("hashes", "H", 4))


def _result_reference(sink, receipt):
    """What the report says about its result file."""
    has = receipt.reserved[0]
    if has > 7 or any(sink.counts[tag] for _, tag, number in _RESULT_TABLES
                      if number and not has & number):
        raise _engine_invariant(
            "the report sink receipt counts rows of tables that it does not name")
    return {
        **({} if sink.fd_mode else {"path": sink.path}),
        "schema": "pineforge-result",
        "version": 1,
        "run_id": sink.run_id,
        "counts": {name: sink.counts[tag] for name, tag, number in _RESULT_TABLES
                   if not number or has & number},
        "sha256": receipt.sha256_hex.decode("ascii"),
    }


# What begins a block of a result file that has no columns: magic, version, flags, bytes of this
# head and of the whole block, rows, kind, columns, 0.
_RESULT_BLOCK = struct.Struct("<8sHHIQQ8sII")


def _result_block(kind, content):
    return _RESULT_BLOCK.pack(b"PFRESULT", 1, 0, _RESULT_BLOCK.size, _RESULT_BLOCK.size + content,
                              1, kind, 0, 0)


def _sink_failure(what, error):
    """The words of the library for its part of a sink."""
    return RunFailure(
        f"report sink {what}: {os.strerror(error.errno)}", "report_sink_failed",
        {"reason": "sink_peer_closed" if error.errno in (errno.EPIPE, errno.ECONNRESET)
         else "sink_io"})


class _NextResultPart:
    """What a result file gets behind an end block. The next check sum covers that block's own one too."""

    def __init__(self, fd, sha256):
        self.fd, self.digest = fd, hashlib.sha256(bytes.fromhex(sha256))

    def add(self, data):
        self.digest.update(data)
        self._write(data)

    def add_sum(self):
        self._write(self.digest.digest())

    def _write(self, data):
        rest = memoryview(data)
        while rest:
            try:
                written = _write_in_time(self.fd, rest)
                if not written:
                    raise OSError(errno.EIO, os.strerror(errno.EIO))
                rest = rest[written:]
            except BlockingIOError:
                ready = select.poll()
                ready.register(self.fd, select.POLLOUT)
                ready.poll()  # the next write says what is wrong
            except OSError as error:
                raise _sink_failure("write failed", error) from error


def _add_result_report(fd, sink, report, size, last):
    """The report exactly as it is printed, and the last block."""
    part, written = _NextResultPart(fd, sink.reference["sha256"]), 0

    def add(text):
        nonlocal written
        part.add(text.encode("ascii"))
        written += len(text)

    part.add(_result_block(b"report", size))
    if isinstance(report, _DirectReport):
        report.publish(add)
    else:
        while chunk := report.read(1024 * 1024):
            add(chunk)
        report.seek(0)  # it is still to be printed
    if written != size:
        raise RuntimeError("the report differs from its size")
    part.add(last)
    part.add_sum()


def _finish_result_file(sink, report):
    """Add the report and the last block to a result file, and let go of it."""
    size, counts = _report_size(report), sink.reference["counts"]
    tables = struct.pack("<II", 0, len(counts)) + b"".join(  # 0: nothing follows
        struct.pack("<8sQ", name.encode("ascii"), rows) for name, rows in counts.items())
    last = _result_block(b"end", len(tables) + 32) + tables
    if sink.fd_mode:
        _add_result_report(sink.fd, sink, report, size, last)
        sink.close()
        return
    try:
        fd = os.open(sink.path, os.O_WRONLY | os.O_APPEND)
    except OSError as error:
        raise _sink_failure("open failed", error) from error
    try:
        before = os.fstat(fd).st_size
        try:
            if _PROCESS_MEMORY is not None and _PROCESS_MEMORY.file_most is not None:
                end = before + _RESULT_BLOCK.size + size + len(last) + 32
                now, then = (-(-length // 4096) * 4096 for length in (before, end))
                _PROCESS_MEMORY.sum_files(end - before, then - now, artifact="sink")
                _PROCESS_MEMORY.refuse_files()
            _add_result_report(fd, sink, report, size, last)
            try:
                os.fsync(fd)
            except OSError as error:
                raise _sink_failure("synchronize failed", error) from error
        except BaseException:
            # The file ends again where the library's part does, so that nobody takes it for a whole one.
            with suppress(OSError):
                os.ftruncate(fd, before)
            raise
    finally:
        os.close(fd)


def _free_sink_run(lib, state, report, sink):
    try:
        lib.report_free(ctypes.byref(report))
    finally:
        try:
            lib.strategy_free(state)
        finally:
            if sink is not None:
                sink.close()


def _check_bench_run(lib, state):
    failure = run_failure(lib, state)
    if failure is not None:
        text, code, args = failure
        raise RunFailure(text, code, args)


class _JSONRecordArray:
    """A repeatable iterator factory, never a retained list of report rows."""
    # An empty sink iterator still reads and checks its header on consumption.
    # Keep construction and iteration identical for every array length.
    # Replay-only empty values are handled after canonical report assembly.
    # True: every row was read once before the report is written, and holds only
    # whole or finite numbers, null, true, false and text. Writing it cannot fail.
    checked = False
    # Set for the run's C arrays: the rows as JSON text, many at a time, and the only rows a
    # check could refuse.
    texts = doubtful = None

    def __init__(self, records, length=None, item=None):
        self.records = records
        self.length, self.item = length, item

    def __iter__(self):
        return iter(self.records())

    def __len__(self):
        if self.length is None:
            raise TypeError("a streamed array has no resident length")
        return self.length

    def __getitem__(self, index):
        if self.item is None or not isinstance(index, int):
            raise TypeError("a streamed array has no random access")
        if index < 0:
            index += len(self)
        if not 0 <= index < len(self):
            raise IndexError(index)
        return self.item(index)


class _JSONEquityArray(_JSONRecordArray):
    """The ordinary record interface plus an opt-in encoded path-sink scan."""
    def __init__(self, sink):
        super().__init__(lambda: (row.as_dict() for row in sink.records("E")), sink.counts["E"])
        self.sink = sink


class _JSONUTF8:
    """A borrowed event message, decoded with the existing replacement rule."""
    _strlen = ctypes.CDLL(None).strlen
    _strlen.argtypes, _strlen.restype = (ctypes.c_void_p,), ctypes.c_size_t

    def __init__(self, address):
        self.address = address
        self.size = self._strlen(address)

    def chunks(self):
        import codecs
        decoder = codecs.getincrementaldecoder("utf-8")("replace")
        for offset in range(0, self.size, 4096):
            yield decoder.decode(ctypes.string_at(
                self.address + offset, min(4096, self.size - offset)))
        yield decoder.decode(b"", final=True)


class _BoundedJSONFile:
    """Append, synchronize, then read a transactional ASCII artifact.

    Disk files use Linux O_DIRECT or Darwin F_NOCACHE. Legacy libraries with
    no engine sink can also use tmpfs/ramfs for the unjailed JSON artifact.
    Engine sink and scratch directories are selected by _disk_report_directory.
    One aligned anonymous window is the I/O working set (64 KiB by default).
    Artifact callers choose larger windows within their per-run budget.
    Full windows are written before reuse; flush synchronizes pending writes before readback.
    Jailed and fd routes create no file.
    """
    window = 64 * 1024

    def __init__(self, file, window=None):
        import fcntl
        self.file = file
        if window is not None:
            if window <= 0 or window % 4096:
                raise ValueError("report artifact window must be a positive multiple of 4096")
            self.window = window
        self.buffer = None
        self.used = self.base = self.size = self.position = 0
        self.read_base, self.read_size = -1, 0
        self.reading = False
        self._dirty = False
        self._pending_ascii = []
        self._pending_rows = self._pending_bytes = 0
        self.binary = False
        self.libc = ctypes.CDLL(None, use_errno=True)
        fd = file.fileno()
        if not stat.S_ISREG(os.fstat(fd).st_mode):
            raise OSError("report artifacts require a regular file")
        if sys.platform.startswith("linux"):
            kind = _filesystem_type(fd, self.libc)
            memory_backed = kind in _MEMORY_FILESYSTEM_TYPES
            if not memory_backed:
                fcntl.fcntl(fd, fcntl.F_SETFL, fcntl.fcntl(fd, fcntl.F_GETFL) | os.O_DIRECT)
        elif sys.platform == "darwin":
            fcntl.fcntl(fd, 48, 1)  # F_NOCACHE: synchronous uncached file I/O
        else:
            raise OSError("uncached report artifact I/O is unavailable on this platform")
        for name in ("pread", "pwrite"):
            function = getattr(self.libc, name)
            function.argtypes = (ctypes.c_int, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_int64)
            function.restype = ctypes.c_ssize_t
        self.buffer = mmap.mmap(-1, self.window)
        self.address = ctypes.addressof(ctypes.c_char.from_buffer(self.buffer))

    @staticmethod
    def _io_error():
        number = ctypes.get_errno()
        raise OSError(number, os.strerror(number))

    @property
    def closed(self):
        return self.file.closed

    def fileno(self):
        return self.file.fileno()

    def _sync_window(self):
        if not self.used:
            return
        # Only the final disk block is padded. Truncation removes the padding
        # before any reader can publish it. A partial window stays available
        # for append, e.g. a flush before the trailer/last delimiter.
        aligned, done = (self.used + 4095) & ~4095, 0
        self.buffer[self.used:aligned] = b"\0" * (aligned - self.used)
        while done < aligned:
            count = _may_write(aligned - done)  # all of it without --work-file-limit
            written = self.libc.pwrite(self.file.fileno(), self.address + done, count, self.base + done)
            if written < 0 and ctypes.get_errno() != 4:  # EINTR
                self._io_error()
            if 0 <= written != count:
                raise OSError("short report artifact write")
            done += max(written, 0)
        if aligned != self.used:
            os.ftruncate(self.file.fileno(), self.size)
        if self.used == self.window:
            self.base += self.window
            self.used = 0

    def write(self, text):
        self._flush_ascii()
        if self.reading:
            raise ValueError("a prepared report artifact is read-only")
        for offset in range(0, len(text), self.window):
            self.write_ascii(text[offset:offset + self.window].encode("ascii"))
        return len(text)

    def write_ascii(self, data):
        """Append already encoded ASCII through the same aligned I/O window."""
        self._flush_ascii()
        if self.reading:
            raise ValueError("a prepared report artifact is read-only")
        position = 0
        while position < len(data):
            count = min(self.window - self.used, len(data) - position)
            self.buffer[self.used:self.used + count] = data[position:position + count]
            self.used += count
            self.size += count
            self._dirty = True
            position += count
            if self.used == self.window:
                self._sync_window()
        return len(data)

    def append_ascii(self, data, row_count):
        """Join complete column rows within the ordinary streaming bounds."""
        if self.reading:
            raise ValueError("a prepared report artifact is read-only")
        size = len(data)
        if self._pending_ascii and (
                self._pending_rows + row_count > _STREAM_BATCH_RECORDS
                or self._pending_bytes + size > _STREAM_BATCH_BYTES):
            self._flush_ascii()
        self._pending_ascii.append(data)
        self._pending_rows += row_count
        self._pending_bytes += size
        # A single oversized row is written alone, as in the array writer.
        if (self._pending_rows >= _STREAM_BATCH_RECORDS
                or self._pending_bytes >= _STREAM_BATCH_BYTES):
            self._flush_ascii()
        return size

    def _flush_ascii(self):
        if self._pending_ascii:
            data = b"".join(self._pending_ascii)
            self._pending_ascii.clear()  # never retry a failed write
            self._pending_rows = self._pending_bytes = 0
            self.write_ascii(data)

    def flush(self):
        self._flush_ascii()
        self.file.flush()  # retain checked flush/close failure behavior
        if not self.reading and self._dirty:
            self._sync_window()
            # A full last window has no buffered bytes, but still needs a
            # barrier. A following rewind must not sync unchanged bytes again.
            if hasattr(os, "fdatasync"):
                os.fdatasync(self.file.fileno())
            else:
                os.fsync(self.file.fileno())
            self._dirty = False

    def seek(self, position):
        if position != 0:
            raise ValueError("report artifacts only rewind to zero")
        self.flush()
        self.reading = True
        self.position, self.read_base, self.read_size = 0, -1, 0
        return 0

    def read_at(self, offset, count):
        """Read up to one aligned window without moving the sequential cursor."""
        if offset < 0 or count < 0:
            raise ValueError("report artifact read offsets and counts must be nonnegative")
        if not self.reading:
            self.flush()
            self.reading = True
            self.read_base, self.read_size = -1, 0
        if not count or offset >= self.size:
            return b"" if self.binary else ""
        base = offset // self.window * self.window
        if base != self.read_base:
            while True:
                copied = self.libc.pread(self.file.fileno(), self.address, self.window, base)
                if copied >= 0 or ctypes.get_errno() != 4:  # EINTR
                    break
            if copied < 0:
                self._io_error()
            if copied == 0:
                raise OSError("short report artifact read")
            self.read_base, self.read_size = base, copied
        within = offset - base
        take = min(count, self.read_size - within, self.size - offset)
        if take <= 0:
            raise OSError("short report artifact read")
        data = self.buffer[within:within + take]
        return data if self.binary else data.decode("ascii")

    def read(self, count=-1):
        if not self.reading:
            self.seek(0)
        count = 1024 * 1024 if count < 0 else min(count, 1024 * 1024)
        pieces = []
        while count > 0 and self.position < self.size:
            base = self.position // self.window * self.window
            if base != self.read_base:
                while True:
                    copied = self.libc.pread(self.file.fileno(), self.address, self.window, base)
                    if copied >= 0 or ctypes.get_errno() != 4:  # EINTR
                        break
                if copied < 0:
                    self._io_error()
                if copied == 0:
                    raise OSError("short report artifact read")
                self.read_base, self.read_size = base, copied
            offset = self.position - base
            take = min(count, self.read_size - offset, self.size - self.position)
            if take <= 0:
                raise OSError("short report artifact read")
            data = self.buffer[offset:offset + take]
            pieces.append(data if self.binary else data.decode("ascii"))
            count -= take
            self.position += take
        return (b"" if self.binary else "").join(pieces)

    def close(self):
        try:
            self._flush_ascii()
        finally:
            try:
                if self.buffer is not None:
                    self.buffer.close()
                    self.buffer = None
            finally:
                self.file.close()


class _UncachedSinkFile(_BoundedJSONFile):
    """Uncached binary readback with an independent bounded window."""
    window = 64 * 1024

    def __init__(self, file):
        position = file.tell()
        super().__init__(file)  # path sinks are unjailed only
        self.binary = self.reading = True
        self.position, self.size = position, os.fstat(file.fileno()).st_size

    def readline(self, limit):
        pieces, consumed = [], 0
        while consumed < limit and self.position < self.size:
            # Populate one direct window using the same bounded reader.
            first = self.read(1)
            if not first:
                break
            pieces.append(first)
            consumed += 1
            if first == b"\n":
                break
            offset = self.position - self.read_base
            end = min(self.read_size, offset + limit - consumed)
            newline = self.buffer.find(b"\n", offset, end)
            take = (newline + 1 if newline >= 0 else end) - offset
            if take:
                pieces.append(self.read(take))
                consumed += take
            if newline >= 0:
                break
        return b"".join(pieces)


def _open_uncached_sink(path, *, raw=False):
    """Open one unbuffered fd, including the header, through a bounded window."""
    file = open(path, "rb", buffering=0)
    try:
        uncached = _UncachedSinkFile(file)
        if raw:
            return uncached
        from pf_sink import SinkReader
        identity = os.fstat(file.fileno())
        try:
            reader = SinkReader(stream=uncached, keep_open=True)
        except TypeError:
            # Keep compatibility with the pre-fused reader seam used by the
            # older summary harness. The product reader above always accepts
            # the stream form and remains the one-fd path.
            uncached.close()
            reader = SinkReader(path)
            reader._keep_open = True
            reader._open_fd = reader._file.fileno()
            reader._open_identity = os.fstat(reader._open_fd)
            return reader
        reader._open_fd = file.fileno()
        reader._open_identity = identity
        return reader
    except BaseException:
        try:
            file.close()
        except BaseException:
            pass
        raise


# Six large windows for fixed files with outputs: report, equity/trade, open/close/event.
_ARTIFACT_WINDOW_BUDGET_BYTES = 6 * 1024 * 1024
_ARTIFACT_LARGE_WINDOW = 1024 * 1024
# These are default I/O sizes, not admission limits. After the fixed files,
# each declared output series adds one small window; the sink reader adds one.
# The per-run accountant receives the actual declaration, with no built-in cap.
# Indexed decoding bounds copied slices; sequential reads use the full file window.
_JSON_COLUMN_LOOKUP_READ_SIZE = 64 * 1024


class _ArtifactWindowBudget:
    """Reserve the final report first, then allocate large windows in order.

    Equity and trade spools precede open/close/event columns in creation
    order, followed by recorded output series in slot order.
    """

    def __init__(self):
        self.remaining = _ARTIFACT_WINDOW_BUDGET_BYTES
        self.declared_series = 0
        self.report_window = self.take()

    def take(self):
        if self.remaining >= _ARTIFACT_LARGE_WINDOW:
            self.remaining -= _ARTIFACT_LARGE_WINDOW
            return _ARTIFACT_LARGE_WINDOW
        return _BoundedJSONFile.window

    def declare_series(self, count):
        self.declared_series = max(self.declared_series, count)

    @property
    def worst_case_bytes(self):
        """Default artifact windows plus the independently bounded sink reader."""
        return (_ARTIFACT_WINDOW_BUDGET_BYTES
                + _BoundedJSONFile.window * self.declared_series
                + _UncachedSinkFile.window)


def _artifact_windows(owner):
    """Share one accountant through a sink and its report resource scopes."""
    budget = getattr(owner, "_window_budget", None)
    if budget is None:
        budget = owner._window_budget = _ArtifactWindowBudget()
    return budget


class _JSONColumn(_JSONRecordArray):
    """A comma-separated, already encoded column in an unlinked temporary."""
    # Some serializer callers supply only .file via object.__new__.
    length = 0

    def __init__(self, resources, directory, *, indexed=False):
        super().__init__(lambda: iter(self), 0, self._item_at if indexed else None)
        self.file = _json_temporary(
            resources, directory, _artifact_windows(resources).take())
        self.empty = True
        # One cursor: the next row number and its byte offset, never a row.
        self._cursor_index = self._cursor_offset = 0

    def __len__(self):
        return self.length

    def __iter__(self):
        """Decode rows lazily, with a fresh independent iterator on each call.

        The first read freezes the report spool, after which it accepts no
        more rows. Iterate before the report's resources are closed;
        afterwards iteration raises ValueError, even for an empty column.
        A single row larger than the read size is decoded again after each
        refill, taking time proportional to its size times the number of
        refills. Iteration reads a full file window; indexed reads use a
        separate fixed bound.
        Indexed columns support [i], which costs O(i) from the cursor;
        callers should iterate.
        """
        if self.file.closed:
            raise ValueError(
                "a report column cannot be iterated after the report resources were closed")
        return (value for value, _ in self._iter_rows())

    def _item_at(self, index):
        if index < self._cursor_index:
            self._cursor_index = self._cursor_offset = 0
        # The decoder lives only for this call. Retaining its generator would
        # also retain the last yielded row and a private encoded window.
        for value, offset in self._iter_rows(
                self._cursor_offset, _JSON_COLUMN_LOOKUP_READ_SIZE):
            self._cursor_index += 1
            self._cursor_offset = offset
            if self._cursor_index == index + 1:
                return value
        raise ValueError("invalid JSON report column: row count differs")

    def _iter_rows(self, offset=0, read_size=None):
        """Yield each decoded row and the byte offset following its separator."""
        if self.file.closed:
            raise ValueError(
                "a report column cannot be iterated after the report resources were closed")
        if read_size is None:
            read_size = self.file.window

        def invalid_constant(token):
            raise ValueError(f"invalid JSON report column: non-JSON number {token}")

        decoder = json.JSONDecoder(parse_constant=invalid_constant)
        buffer, position = "", 0
        eof = needs_value = False
        while True:
            while position < len(buffer) and buffer[position] in " \t\r\n":
                position += 1
            if position == len(buffer):
                if eof:
                    if needs_value:
                        raise ValueError("invalid JSON report column: trailing comma")
                    return
            else:
                try:
                    value, end = decoder.raw_decode(buffer, position)
                except json.JSONDecodeError as error:
                    if eof:
                        raise ValueError(f"invalid JSON report column: {error.msg}") from error
                else:
                    delimiter = end
                    while delimiter < len(buffer) and buffer[delimiter] in " \t\r\n":
                        delimiter += 1
                    if delimiter < len(buffer):
                        if buffer[delimiter] == ",":
                            position = delimiter + 1
                            needs_value = True
                            yield value, offset - len(buffer) + position
                            del value
                            continue
                        # A window can end in "1e-" or "1.", for which
                        # raw_decode accepts just the leading integer.
                        if (eof or delimiter != end or type(value) not in (int, float)
                                or buffer[delimiter] not in ".eE"):
                            raise ValueError("invalid JSON report column: expected comma")
                    elif eof:
                        yield value, offset
                        return
                    # A successful decode at a window's end can still be a
                    # number prefix. Confirm its separator or EOF first.
                    del value
            # Discard consumed rows before reading more. Only the current
            # encoded value can span windows; each iterator owns its offset.
            buffer, position = buffer[position:], 0
            try:
                chunk = self.file.read_at(offset, read_size)
            except UnicodeDecodeError as error:
                raise ValueError("invalid JSON report column: non-ASCII data") from error
            offset += len(chunk)
            eof = not chunk
            buffer += chunk

    def append(self, value):
        try:
            if not self.empty:
                self.file.write(",")
            _stream_json(value, self.file)
        except OSError as error:
            raise RunFailure("report sink write failed", "report_sink_failed",
                             {"reason": "scratch_io"}) from error
        self.empty = False
        self.length += 1

    def append_ascii(self, data, *, row_count=1):
        if not data and row_count == 0:
            return
        try:
            self.file.append_ascii(data if self.empty else b"," + data, row_count)
        except OSError as error:
            raise RunFailure("report sink write failed", "report_sink_failed",
                             {"reason": "scratch_io"}) from error
        self.empty = False
        self.length += row_count

    def _flush_ascii(self):
        try:
            self.file._flush_ascii()
        except OSError as error:
            raise RunFailure("report sink write failed", "report_sink_failed",
                             {"reason": "scratch_io"}) from error


class _EngineList(_JSONRecordArray):
    """A list in the run's warnings, for the routes that create no file.

    Its rows stay in the engine's own file and are only counted here. write()
    has the engine hand out the whole text once more, so the run must live
    until the report is written.
    """

    def __init__(self, lib, state, number, destination=None):
        super().__init__(None, 0)
        self.lib, self.state, self.number = lib, state, number
        self.destination = destination

    def append_ascii(self, data):
        if self.destination is not None:
            _write_json_ascii(self.destination, b"," + data if self.length else data)
        self.length += 1

    def write(self, destination):
        def new_column(number):
            return again if number == self.number else _EngineList(self.lib, self.state, number)

        again = _EngineList(self.lib, self.state, self.number, destination)
        _read_warnings(self.lib, self.state, new_column)
        if again.length != self.length:
            raise OSError("the run's warnings could not be read again")


def _json_temporary(resources, directory, window=None):
    try:
        # _BoundedJSONFile owns ASCII encoding and the aligned I/O window.
        # The owner supplies only an unbuffered, automatically unlinked fd.
        file = (os.fdopen(_memory_file(), "w+b", buffering=0) if _keeps_files_in_memory() else
                tempfile.TemporaryFile(mode="w+b", buffering=0, dir=directory))
    except OSError as error:
        raise RunFailure("report sink open failed", "report_sink_failed",
                         {"reason": "scratch_io"}) from error
    try:
        file = _BoundedJSONFile(file, window)  # unjailed report artifacts
        resources.callback(_close_json_temporary, file)
    except OSError as error:
        file.close()
        raise RunFailure("report sink open failed", "report_sink_failed",
                         {"reason": "scratch_io"}) from error
    except BaseException:
        file.close()
        raise
    return file


def _close_json_temporary(file):
    try:
        file.close()
    except OSError as error:
        # A failed buffered flush can fail again during close. Preserve the
        # disk-failure code instead of replacing it with an untyped exception.
        raise RunFailure("report sink write failed", "report_sink_failed",
                         {"reason": "scratch_io"}) from error


def _stream_json(value, destination):
    """json.dump's compact bytes, with bounded arrays supplied by the sink."""
    compound = isinstance(value, (dict, list, tuple, _JSONRecordArray))
    active = getattr(destination, "_json_active", None)
    owner = active is None
    if owner:
        active = destination._json_active = set()
    marker = id(value)
    if compound:
        if marker in active:
            raise ValueError("Circular reference detected")
        active.add(marker)
    try:
        _stream_json_value(value, destination)
    finally:
        if compound:
            active.remove(marker)
        if owner:
            del destination._json_active


_JSON_SCALAR_TYPES = (int, float, bool, str, type(None))
# Keep fast dumps to one window's worth of string values; 4096 is the same
# size as the windowed writer's window below.
_STREAM_FAST_STR_LIMIT = 4096
# Equity rows are normally under 128 ASCII bytes: 512 rows use about 64 KiB
# of joined text (ordinary trade rows stay below about 512 KiB per batch).
# The record count is fixed, independent of the array length or bar count.
_STREAM_BATCH_RECORDS = 512

# Cap joined text at 256 KiB too; json.dumps' default ensure_ascii makes
# len(encoded) a byte count. One oversized record is written alone, unsplit.
_STREAM_BATCH_BYTES = 262144


def _json_scalar_record(value):
    # The piecewise writer encodes non-string keys as standalone values.
    # Subclasses can also override items() or string slicing; keep that path.
    return type(value) is dict and all(
        type(key) is str and type(item) in _JSON_SCALAR_TYPES
        for key, item in value.items())


def _json_fast_value(value):
    if type(value) in _JSON_SCALAR_TYPES:
        return type(value) is not str or len(value) <= _STREAM_FAST_STR_LIMIT
    if not _json_scalar_record(value):
        return False
    return sum(len(item) for item in value.values() if type(item) is str) <= _STREAM_FAST_STR_LIMIT


def _write_json_ascii(destination, data):
    if isinstance(destination, _BoundedJSONFile):
        destination.write_ascii(data)
    else:
        destination.write(data.decode("ascii"))


def _stream_equity_array(value, destination):
    destination.write("[")
    pending, count, first = [], 0, True
    # Fixed E fields, a <=17-byte integer and two <=24-byte reprs make an
    # encoded row plus comma <=103 bytes. The ordinary 512-row boundary
    # therefore precedes its 256 KiB byte boundary, including strict fallback.
    try:
        for record in value.sink._tagged_records("E", bulk=True):
            if isinstance(record, _BulkEquity):
                # Reuse the proof's captures, preserving the same row list
                # and the ordinary writer's flush and failure boundaries.
                rows = _bulk_equity_rows(record)
            else:
                # The existing verified decoder owns all noncanonical cases.
                rows = [json.dumps(record.as_dict(), separators=(",", ":"),
                                   allow_nan=False).encode("ascii") + b","]
            offset = 0
            while offset < len(rows):
                take = min(_STREAM_BATCH_RECORDS - count, len(rows) - offset)
                chunk = b"".join(rows[offset:offset + take])[:-1]
                pending.append(chunk if first else b"," + chunk)
                first = False
                count += take
                offset += take
                if count == _STREAM_BATCH_RECORDS:
                    chunk = b"".join(pending)
                    pending.clear()  # never retry a failed write
                    count = 0
                    _write_json_ascii(destination, chunk)
    finally:
        # Match the ordinary array writer's completed prefix on producer error.
        if pending:
            _write_json_ascii(destination, b"".join(pending))
    destination.write("]")


def _stream_json_value(value, destination):
    if isinstance(value, _JSONColumn):
        destination.write("[")
        value.file.seek(0)
        while chunk := value.file.read(64 * 1024):
            destination.write(chunk)
        destination.write("]")
    elif isinstance(value, _EngineList):
        if isinstance(destination, _DroppedText):
            return  # every row was encoded once when it was counted
        destination.write("[")
        value.write(destination)
        destination.write("]")
    elif isinstance(value, _JSONEquityArray) and _BULK_E_ENABLED:
        _stream_equity_array(value, destination)
    elif isinstance(value, _JSONRecordArray):
        if value.checked and isinstance(destination, _DroppedText):
            return
        destination.write("[")
        if value.texts is not None:
            for text in value.texts():
                destination.write(text)
            destination.write("]")
            return
        first = True
        pending = []
        pending_bytes = 0
        try:
            for item in value.records():
                if _json_fast_value(item):
                    try:
                        encoded = json.dumps(item, separators=(",", ":"), allow_nan=False)
                    except ValueError:
                        # Replay the failing item below to preserve both the
                        # old partial record bytes and its precise exception.
                        pass
                    else:
                        encoded_bytes = len(encoded) + (0 if first else 1)
                        if pending and pending_bytes + encoded_bytes > _STREAM_BATCH_BYTES:
                            chunk = "".join(pending)
                            pending.clear()  # never retry a failed write
                            pending_bytes = 0
                            destination.write(chunk)
                        pending.append(encoded if first else "," + encoded)
                        pending_bytes += encoded_bytes
                        first = False
                        if (len(pending) == _STREAM_BATCH_RECORDS
                                or pending_bytes >= _STREAM_BATCH_BYTES):
                            chunk = "".join(pending)
                            pending.clear()  # never retry a failed write
                            pending_bytes = 0
                            destination.write(chunk)
                        continue
                if pending:
                    chunk = "".join(pending)
                    pending.clear()
                    pending_bytes = 0
                    destination.write(chunk)
                if not first:
                    destination.write(",")
                _stream_json(item, destination)
                first = False
        finally:
            # A producer can raise after yielding rows. Those completed rows
            # already belonged to the old writer's prefix, even on failure.
            if pending:
                destination.write("".join(pending))
        destination.write("]")
    elif isinstance(value, dict):
        if _json_fast_value(value):
            try:
                encoded = json.dumps(value, separators=(",", ":"), allow_nan=False)
            except ValueError:
                # Preserve the piecewise prefix before a non-finite value.
                pass
            else:
                destination.write(encoded)
                return
        destination.write("{")
        for index, (key, item) in enumerate(value.items()):
            if index:
                destination.write(",")
            destination.write(json.dumps(key, separators=(",", ":"), allow_nan=False))
            destination.write(":")
            _stream_json(item, destination)
        destination.write("}")
    elif isinstance(value, (list, tuple)):
        destination.write("[")
        for index, item in enumerate(value):
            if index:
                destination.write(",")
            _stream_json(item, destination)
        destination.write("]")
    elif isinstance(value, str):
        # Encode string interiors in fixed character windows; slicing at a
        # Unicode code point preserves ensure_ascii's surrogate/escape bytes.
        destination.write('"')
        for offset in range(0, len(value), 4096):
            destination.write(json.dumps(value[offset:offset + 4096], allow_nan=False)[1:-1])
        destination.write('"')
    elif isinstance(value, _JSONUTF8):
        destination.write('"')
        for chunk in value.chunks():
            destination.write(json.dumps(chunk, allow_nan=False)[1:-1])
        destination.write('"')
    else:
        destination.write(json.dumps(value, separators=(",", ":"), allow_nan=False))


def _prepare_stream_report(document, resources, directory, *, sink_errors=True):
    try:
        with ExitStack() as prepared:
            # The report's window was reserved before any column allocation.
            file = _json_temporary(
                prepared, directory, _artifact_windows(resources).report_window)
            _stream_json(document, file)
            file.write("\n")
            file.flush()  # disk errors must precede the first report byte
            file.seek(0)
            # A failed serialization closes its artifact immediately, even
            # when the caller catches the error inside its resource scope.
            resources.enter_context(prepared.pop_all())
    except OSError as error:
        if not sink_errors:
            raise
        raise RunFailure("report sink write failed", "report_sink_failed",
                         {"reason": "scratch_io"}) from error
    except RunFailure as error:
        if not sink_errors and error.code == "report_sink_failed" and isinstance(error.__cause__, OSError):
            raise error.__cause__
        raise
    return file


_REPORT_PIECE_CHARS = 1024 * 1024


class _DroppedText:
    """Take the text of a document and keep none of it."""

    def write(self, text):
        return len(text)


class _DirectReport:
    """A proven document that is serialized while it goes to the report channel.

    Its rows are read from the run, so close() frees the run, once.
    """

    def __init__(self, document):
        self.document = document
        self.release = None  # frees the run; set by _free_after_report
        self.send = None
        self.parts, self.size = [], 0
        self.closed = False

    def publish(self, send):
        """The whole text, each time."""
        self.send = send
        self.parts, self.size = [], 0
        _stream_json(self.document, self)
        self.write("\n")
        if self.size:
            send("".join(self.parts))

    def write(self, text):
        while self.size + len(text) >= _REPORT_PIECE_CHARS:
            cut = _REPORT_PIECE_CHARS - self.size
            piece = "".join([*self.parts, text[:cut]])
            text = text[cut:]
            self.parts, self.size = [], 0
            self.send(piece)
        self.parts.append(text)
        self.size += len(text)
        if len(self.parts) == 4096:
            # Many short texts take far more room than their characters.
            self.parts = ["".join(self.parts)]

    def close(self):
        self.closed, self.document, self.parts = True, None, []
        release, self.release = self.release, None
        if release is not None:
            release()


def _free_after_report(prepared, free):
    """Free the run now, or after the last byte of a report that reads its rows."""
    if isinstance(prepared, _DirectReport):
        prepared.release = free
    else:
        free()


def _holds_engine_list(document):
    return any(isinstance(value, _EngineList)
               for warning in document.get("diagnostics", {}).get("warnings", ())
               for value in warning["args"].values())


def _prepare_report_json(document, resources, args, sink):
    # The jailed and fd routes may not create a report file.
    fd_mode = getattr(sink, "fd_mode", False)
    if args.profile == "jailed" and sink is None or fd_mode and _holds_engine_list(document):
        # Serialize once without keeping the text: whatever refuses the document
        # does it here, before the first byte. The rows stay in the run.
        _stream_json(document, _DroppedText())
        if fd_mode and not getattr(sink, "blocks", False):
            # The caller may read the rows of the run to their end before it reads the report.
            sink.close()
        report = _DirectReport(document)
        resources.callback(report.close)
        return report
    if fd_mode:
        # Only the bounded summary; the rows went to the descriptor.
        buffer = resources.enter_context(io.TextIOWrapper(io.BytesIO(), encoding="utf-8", newline="\n"))
        _stream_json(document, buffer)
        buffer.write("\n")
        buffer.seek(0)
        return buffer
    fused = getattr(sink, "_fused_pass", False)
    try:
        if fused and sink._spool_failure is not None:
            # A rewind flushes the source column. Do not retry a write that
            # already failed while verification was still in progress.
            raise sink._spool_failure
        # Keep the final artifact provisional until auxiliary files have closed.
        with ExitStack() as prepared_files:
            prepared_files._window_budget = _declared_artifact_windows(
                sink if sink is not None else resources, _report_series_count(document))
            prepared = _prepare_stream_report(
                document, prepared_files,
                sink.directory if sink is not None else args.spill_dir,
                sink_errors=sink is not None)
            if fused:
                sink._close_fused_artifacts()
            resources.enter_context(prepared_files.pop_all())
    except BaseException:
        if fused:
            try:
                sink._close_fused_artifacts()
            except BaseException:
                pass
        raise
    return prepared


def _sink_trade(record):
    trade = dict(zip(record.fields[:16], record.values[:16]))
    # ABI 9 appends the entry fee after the sink-only close details.
    if record.fields[-1] == "entry_commission":
        trade["entry_commission"] = record.values[-1]
    return trade


def _sink_summary(report, sink, *, records=None):
    # A native run can have the engine's totals count a trade that is still open. Then this counts it, too.
    open_counts = int(report.metrics.all.num_trades) == int(report.total_trades)
    wins, losses = int(report.metrics.all.num_wins), int(report.metrics.all.num_losses)
    n, closed, cum, peak, max_dd, best, worst = 0, 0, 0.0, 0.0, 0.0, 0.0, 0.0
    elsewhere = _rows_elsewhere(sink)
    if not elsewhere and records is None:
        if sink.summary_failure is not None:
            raise sink.summary_failure
        if sink.summary is None:
            raise _engine_invariant("the engine's report sink summary is incomplete")
        return dict(sink.summary)
    if elsewhere:
        summary = sink.summary
        if summary is None or summary.complete != 1 or summary.count_t != sink.counts["T"]:
            raise _engine_invariant("the engine's report sink summary is incomplete")
        invalid = int(summary.nonfinite_t_field)
        if invalid:
            # Literal assignments are also the ownership checker's field vocabulary.
            if invalid == 5:
                field = "trades.entry_price"
            elif invalid == 6:
                field = "trades.exit_price"
            elif invalid == 7:
                field = "trades.qty"
            elif invalid == 8:
                field = "trades.pnl"
            elif invalid == 9:
                field = "trades.pnl_pct"
            elif invalid == 10:
                field = "trades.max_runup"
            elif invalid == 11:
                field = "trades.max_drawdown"
            elif invalid == 12:
                field = "trades.commission"
            else:
                raise _engine_invariant("the report sink summary has an unknown trade field")
            raise RunFailure(f"the report result {field} is not finite",
                             "report_result_invalid", {"field": field, "reason": "nonfinite"})
        n, wins, losses = int(summary.count_t), int(summary.wins), int(summary.losses)
        closed = n if open_counts else n - int(summary.open_count)
        best, worst = float(summary.best_trade), float(summary.worst_trade)
        max_dd = float(summary.max_drawdown)
    for record in () if elsewhere else records:
        trade = record if isinstance(record, dict) else _sink_trade(record)
        if trade["n"] != n + 1:
            raise _engine_invariant("the report sink trade rows are out of report order")
        _validate_report_result({"trades": (trade,)}, validate_summary=False)
        pnl = math.nan if trade["pnl"] is None else trade["pnl"]
        n += 1
        if open_counts or not trade["open_at_end"]:
            best = _extreme(max, best, pnl) if closed else pnl
            worst = _extreme(min, worst, pnl) if closed else pnl
            closed += 1
        cum += pnl
        peak = _extreme(max, peak, cum)
        max_dd = _extreme(min, max_dd, cum - peak)
    return {
        "total_trades": closed,
        "wins": wins,
        "losses": losses,
        "win_rate_pct": round((wins / closed * 100.0) if closed else 0.0, 4),
        "net_pnl": _num(report.net_profit),
        "avg_trade": _num(float(report.net_profit) / closed) if closed else 0.0,
        # Without a closed trade there is no best and no worst one.
        "best_trade": _num(best) if closed else None,
        "worst_trade": _num(worst) if closed else None,
        "max_drawdown": _num(max_dd),
        "bars_processed": int(report.input_bars_processed),
    }


def _build_sink_report(report, ohlcv_path, n_bars, first_ts, last_ts, elapsed,
                       applied_inputs, applied_overrides, applied_runtime, sink,
                       window_anchor=False, initial_capital=None, replay=None, replay_rows=None):
    if report.trades or report.trades_len or report.equity_curve or report.equity_curve_len:
        raise _engine_invariant("a report with a sink must contain summary scalars only")
    if replay is not None or replay_rows is not None:
        return _build_replay_sink_report(
            report, ohlcv_path, n_bars, first_ts, last_ts, elapsed,
            applied_inputs, applied_overrides, applied_runtime, sink,
            window_anchor, initial_capital, replay, replay_rows)
    out = build_report_dict(report, ohlcv_path, n_bars, first_ts, last_ts, elapsed,
                            applied_inputs, applied_overrides, applied_runtime,
                            window_anchor=window_anchor,
                            initial_capital=initial_capital)
    out["summary"] = _sink_summary(report, sink)
    if _rows_elsewhere(sink):
        _validate_report_result(out)  # the engine's summary checked every T
        diagnostics = sink.diagnostics
        endpoints = [
            {"time_ms": int(point.time_ms), "equity": float(point.equity),
             "open_profit": float(point.open_profit)}
            for point in (diagnostics.first, diagnostics.last)
        ] if diagnostics.count_e else ()
        first_bar_trade = ({"entry_bar_index": 0},) if diagnostics.trade_at_start else ()
        out["diagnostics"].update(
            _annualization_block(
                endpoints, out["metrics"], first_bar_trade, window_anchor, initial_capital))
        if getattr(sink, "blocks", False):
            return {
                ("report_sink" if key == "trades" else key):
                    (sink.reference if key == "trades" else value)
                for key, value in out.items() if key != "equity_curve"
            }
        # stdout.json has the small report only. The wrapper/finalizer owns
        # the stream's artifact and receipt; no child-local path names it.
        out.pop("trades")
        out.pop("equity_curve")
        return out
    # verify() already checked E in record/field order and retained only its
    # endpoints. Validate the small fields first, exactly where the old E
    # validation pass began, then surface its first refusal before diagnostics.
    _validate_report_result(out)
    diagnostics = sink.diagnostics
    if diagnostics.equity_failure is not None:
        raise diagnostics.equity_failure
    if getattr(sink, "_fused_pass", False):
        if sink._spool_open_failure:
            raise sink._spool_failure
        first_bar_trade = (
            {"entry_bar_index": 0},) if diagnostics.trade_at_start else ()
        out["diagnostics"].update(
            _annualization_block(
                diagnostics, out["metrics"], first_bar_trade, window_anchor, initial_capital))
        if sink.named:
            reference = {
                "path": sink.path,
                "schema": sink.header["schema"],
                "version": sink.header["version"],
                "run_id": sink.header["run_id"],
                "counts": sink.counts,
                "sha256": sink.sha256,
            }
            return {
                ("report_sink" if key == "trades" else key):
                    (reference if key == "trades" else value)
                for key, value in out.items() if key != "equity_curve"
            }
        out["trades"] = sink._trades_spool
        out["equity_curve"] = sink._equity_spool
        return out
    # Equity count still equals the receipt without the old point_at walk:
    # pf_sink.py's strict reader compares trailer counts with records read
    # ("trailer count mismatch"), and verify() compares receipt counts with
    # those verified trailer counts.
    trades = _JSONRecordArray(
        lambda: (_sink_trade(row) for row in sink.records("T")), sink.counts["T"])
    equity_curve = _JSONRecordArray(
        lambda: (row.as_dict() for row in sink.records("E")), sink.counts["E"])
    if _BULK_E_ENABLED and type(sink) is _ReportSink:
        # Preserve subclass-provided readers and the non-path report routes.
        equity_curve = _JSONEquityArray(sink)
    out["equity_curve"] = equity_curve
    first_bar_trade = ({"entry_bar_index": 0},) if diagnostics.trade_at_start else ()
    out["diagnostics"].update(
        _annualization_block(
            diagnostics, out["metrics"], first_bar_trade, window_anchor, initial_capital))
    if sink.named:
        reference = {
            "path": sink.path,
            "schema": sink.header["schema"],
            "version": sink.header["version"],
            "run_id": sink.header["run_id"],
            "counts": sink.counts,
            "sha256": sink.sha256,
        }
        # Insert the reference at the old trades position; all other small
        # keys retain the frozen producer's order and values.
        return {
            ("report_sink" if key == "trades" else key):
                (reference if key == "trades" else value)
            for key, value in out.items() if key != "equity_curve"
        }
    out["trades"] = trades
    return out


def _report_output_event(event, outputs):
    if not isinstance(event, dict):
        event = {name: getattr(event, name) for name in (
            "sequence", "output_index", "bar_index", "bar_open_ms", "bar_close_ms",
            "ordinal_in_bar", "phase", "value", "message")}
    index = int(event["output_index"])
    if index not in outputs:
        raise _outputs_incompatible(
            f"the outputs manifest lists no output {index}, which an event names", "outputs_manifest_invalid")
    output = outputs[index]
    message = event["message"]
    if isinstance(message, bytes):
        message = message.decode("utf-8", "replace")
    row = {
        "sequence": int(event["sequence"]),
        "output": output.get("id"),
        "bar_index": int(event["bar_index"]),
        "bar_open_ms": None if event["bar_open_ms"] is None else _output_time(event["bar_open_ms"]),
        "bar_close_ms": None if event["bar_close_ms"] is None else _output_time(event["bar_close_ms"]),
        "ordinal_in_bar": int(event["ordinal_in_bar"]),
        "phase": OUTPUT_PHASES.get(int(event["phase"]), str(int(event["phase"]))),
        "value": None if event["value"] is None else _num(event["value"]),
        "message": message,
    }
    if output.get("kind") == "alert":
        row["freq"] = output.get("freq")
    return row


def _outputs_metadata(raw_manifest, slots, constants):
    # Only the fixed metadata is materialized. The same producer validates
    # the manifest, hashes its raw bytes and applies constant/hline encodings.
    return build_outputs_block(types.SimpleNamespace(
        manifest=lambda: raw_manifest, bar_times=lambda: ((), ()),
        series_count=lambda: slots, series=lambda slot: (),
        constants=lambda: constants, events=lambda: ()))


def _legacy_streamed_outputs_block(lib, state, *, validate=False):
    """Bounded C-reader windows, including modules without a report sink."""
    reader = make_outputs_reader(lib, state)
    block = _outputs_metadata(reader.manifest(), reader.series_count(), reader.constants())
    outputs = {entry["index"]: entry for entry in
               _manifest_entries(block["manifest"], "outputs", ("index", "id"))}
    entries = sorted(_manifest_entries(block["manifest"], "series", ("slot", "output")),
                     key=lambda entry: entry["slot"])

    def times(which):
        if hasattr(lib, "strategy_outputs_bar_times_copy"):
            n = max(0, int(lib.strategy_outputs_bars_len(state)))
            for offset in range(0, n, 4096):
                count = min(4096, n - offset)
                opens, closes = (ctypes.c_int64 * count)(), (ctypes.c_int64 * count)()
                copied = ctypes.c_int64()
                if (lib.strategy_outputs_bar_times_copy(state, offset, opens, closes, count,
                                                         ctypes.byref(copied)) != 0
                        or copied.value != count):
                    raise _outputs_incompatible("the bar times could not be read", "outputs_api_mismatch")
                for value in (opens if which == "open" else closes):
                    yield _output_time(value)
            return
        opens, closes = reader.bar_times()
        for value in (opens if which == "open" else closes):
            yield _output_time(value)

    def series(slot, encoding):
        if hasattr(lib, "strategy_outputs_series_copy"):
            n = max(0, int(lib.strategy_outputs_bars_len(state)))
            for offset in range(0, n, 4096):
                count = min(4096, n - offset)
                values, copied = (ctypes.c_double * count)(), ctypes.c_int64()
                if (lib.strategy_outputs_series_copy(state, slot, offset, values, count,
                                                      ctypes.byref(copied)) != 0
                        or copied.value != count):
                    raise _outputs_incompatible(f"series slot {slot} could not be read",
                                                "outputs_api_mismatch")
                for value in values:
                    yield _output_value(value, encoding)
            return
        for value in reader.series(slot):
            yield _output_value(value, encoding)

    # Reader failures and invalid event references still belong to assembly,
    # before entering serialization. A second, bounded walk writes the rows.
    if validate:
        for which in ("open", "close"):
            for _ in times(which):
                pass
        for entry in entries:
            for _ in series(entry["slot"], entry.get("encoding")):
                pass
        for event in reader.events():
            _report_output_event(event, outputs)

    def array(records):
        rows = _JSONRecordArray(records)
        rows.checked = validate
        return rows

    block["bars"] = {"open_ms": array(lambda: times("open")),
                     "close_ms": array(lambda: times("close"))}
    for entry, metadata in zip(block["series"], entries):
        slot, encoding = metadata["slot"], metadata.get("encoding")
        entry["values"] = array(lambda slot=slot, encoding=encoding: series(slot, encoding))
    block["events"] = array(lambda: (
        _report_output_event(event, outputs) for event in reader.events()))
    return block


def _fused_sink_outputs_block(lib, state, sink, *, summary_only=False):
    fused = sink._fused_outputs
    if sink.counts.get("K") != 1:
        raise _engine_invariant(
            "the report sink must contain one output constants record")
    if fused.named:
        descriptor = next(
            entry for entry in sink.header["records"] if entry["type"] == "O")
        slots = len(descriptor["fields"]) - 3
        raw_manifest = _outputs_manifest(lib, state)
        block = _outputs_metadata(raw_manifest, slots, fused.constants)
        if summary_only:
            return {key: block[key] for key in (
                "schema_version", "message_format", "manifest_sha256",
                "manifest", "constants", "hlines")}
        raise _engine_invariant(
            "the named report sink cannot publish output arrays")
    if fused.raw_manifest is None:
        if fused.failure is not None:
            raise fused.failure
        raise _outputs_incompatible(
            "the report sink has no output manifest", "outputs_manifest_invalid")
    if fused.failure is not None and fused.opens is None:
        raise fused.failure
    block = _outputs_metadata(
        fused.raw_manifest, fused.slots, fused.constants)
    if summary_only:
        return {key: block[key] for key in (
            "schema_version", "message_format", "manifest_sha256",
            "manifest", "constants", "hlines")}
    if fused.failure is not None:
        raise fused.failure
    block["bars"] = {"open_ms": fused.opens, "close_ms": fused.closes}
    for entry, column in zip(block["series"], fused.columns):
        entry["values"] = column
    block["events"] = fused.events
    return block


def _sink_outputs_block(lib, state, sink, resources, *, summary_only=False):
    if (getattr(sink, "_fused_pass", False)
            and getattr(sink, "_fused_outputs", None) is not None):
        return _fused_sink_outputs_block(
            lib, state, sink, summary_only=summary_only)
    if _rows_elsewhere(sink):
        if sink.counts.get("K") != 1:
            raise _engine_invariant("the report sink must contain one output constants record")
        slots = int(lib.strategy_outputs_series_count(state))
        count = int(lib.strategy_outputs_constants_copy(state, None, 0))
        if slots < 0 or count < 0:
            raise _outputs_incompatible("the output metadata could not be read",
                                        "outputs_api_mismatch")
        constants = (ctypes.c_double * count)()
        if count and lib.strategy_outputs_constants_copy(state, constants, count) != count:
            raise _outputs_incompatible("the output constants could not be read",
                                        "outputs_api_mismatch")
        block = _outputs_metadata(_outputs_manifest(lib, state), slots, constants)
        return {key: block[key] for key in (
            "schema_version", "message_format", "manifest_sha256", "manifest", "constants", "hlines")}
    # L6b-1 declares O/V/K but L6b-3 writes them. Until that dependency lands,
    # its existing output readers are authoritative. Once K is emitted even
    # an empty output run takes the streamed path below.
    if not any(sink.counts.get(tag, 0) for tag in "OVK"):
        if summary_only:
            raise _engine_invariant("the report sink is missing its output records")
        return _legacy_streamed_outputs_block(lib, state)
    if sink.counts.get("K") != 1:
        raise _engine_invariant("the report sink must contain one output constants record")
    slots = next(len(entry["fields"]) - 3 for entry in sink.header["records"] if entry["type"] == "O")
    constants = ()
    for record in sink.records("K"):
        constants = tuple(float("nan") if value is None else value for value in record.values)
    raw_manifest = _outputs_manifest(lib, state)
    block = _outputs_metadata(raw_manifest, slots, constants)
    if summary_only:
        return {key: block[key] for key in (
            "schema_version", "message_format", "manifest_sha256", "manifest", "constants", "hlines")}
    entries = sorted(_manifest_entries(block["manifest"], "series", ("slot", "output")),
                     key=lambda entry: entry["slot"])
    outputs = {entry["index"]: entry for entry in
               _manifest_entries(block["manifest"], "outputs", ("index", "id"))}
    # After the report reservation: equity/trade spools, then open/close/event
    # columns in creation order, then recorded series in slot order.
    resources._window_budget = _declared_artifact_windows(sink, slots)
    opens, closes, events = (_JSONColumn(resources, sink.directory) for _ in range(3))
    columns = [_JSONColumn(resources, sink.directory) for _ in entries]
    expected_row = 0
    for record in sink.records():
        if record.tag == "O":
            row, open_ms, close_ms, *values = record.values
            if row != expected_row:
                raise _engine_invariant("the report sink output rows are out of order")
            expected_row += 1
            opens.append(None if open_ms is None else _output_time(open_ms))
            closes.append(None if close_ms is None else _output_time(close_ms))
            for entry, column in zip(entries, columns):
                value = values[entry["slot"]]
                column.append(None if value is None else _output_value(value, entry.get("encoding")))
        elif record.tag == "V":
            events.append(_report_output_event(record.as_dict(), outputs))
    block["bars"] = {"open_ms": opens, "close_ms": closes}
    for entry, column in zip(block["series"], columns):
        entry["values"] = column
    block["events"] = events
    return block


def _read_strategy_initial_capital(lib, state):
    accessor = getattr(lib, "strategy_initial_capital", None)
    if accessor is None:
        return None
    accessor.argtypes = [ctypes.c_void_p]
    accessor.restype = ctypes.c_double
    return accessor(state)


_REPORT_OUTPUT = None
_LIBRARY_REPORT_RUN = None
_SUPERVISED_NATIVE_SINK_OWNER = None


class _LibraryReportRun:
    """Scope publication state to one main() call without owning any descriptor."""

    def __enter__(self):
        global _LIBRARY_REPORT_RUN
        self.previous = _LIBRARY_REPORT_RUN
        self.published = False
        _LIBRARY_REPORT_RUN = self
        return self

    def __exit__(self, kind, error, tb):
        global _LIBRARY_REPORT_RUN
        _LIBRARY_REPORT_RUN = self.previous
        if (_REPORT_OUTPUT is None and self.published
                and isinstance(error, Exception)):
            _write_diagnostic(f"run_json: fault after report publication: "
                              f"{type(error).__name__}: {error}\n")
            return True
        return False


class _ReportOutput:
    """Own the caller's report descriptor and route native fd 1 to stderr."""

    def __init__(self):
        if _same_open_file(1, 2):
            _write_diagnostic("report channel not isolated: "
                              "stdout and stderr are the same file\n")
        fd = os.dup(1)
        try:
            if fd == 5:
                replacement = os.dup(1)
                os.close(fd)
                fd = replacement
            os.set_inheritable(fd, False)
            os.dup2(2, 1)
        except BaseException:
            try:
                os.close(fd)
            except OSError:
                pass
            raise
        self.fd = fd
        self._state = "open"

    @property
    def published(self):
        return self._state != "open"

    def write(self, text):
        if self._state == "open":
            self._state = "publishing"
        elif self._state != "publishing":
            raise OSError("the report channel has already been published")
        data = text.encode("utf-8")
        offset = 0
        while offset < len(data):
            try:
                written = os.write(self.fd, data[offset:])
            except InterruptedError:
                continue
            if written <= 0:
                raise OSError("short report write")
            offset += written
        return len(text)

    def flush(self):
        return None

    def finish(self):
        if self._state != "publishing":
            raise OSError("the report channel has already been published")
        self.flush()
        self._state = "published"

    def discard(self):
        self._state = "published"
        if self.fd is None:
            return
        try:
            devnull = os.open(os.devnull, os.O_WRONLY)
            try:
                os.dup2(devnull, self.fd, inheritable=False)
            finally:
                os.close(devnull)
        except OSError:
            pass

    def close(self):
        fd = self.fd
        if fd is None:
            return
        self._state = "published"
        try:
            self.flush()
        finally:
            self.fd = None
            try:
                os.close(fd)
            except OSError as error:
                if error.errno != errno.EBADF:
                    raise


class _CandidateOutput(_ReportOutput):
    """Own only S's private candidate writer; stdio is already isolated by S."""

    def __init__(self, text, *, native_sink=None):
        if (not isinstance(text, str) or re.fullmatch(r"[0-9]{1,10}", text) is None
                or not 3 <= int(text) <= (1 << 31) - 1 or int(text) == 5):
            raise ValueError("invalid private candidate descriptor")
        fd = int(text)
        os.fstat(fd)
        if _same_open_file(fd, 1) or _same_open_file(fd, 2):
            raise ValueError("candidate aliases producer diagnostics")
        os.set_inheritable(fd, False)
        self.fd = fd
        self.native_sink = native_sink
        self._state = "open"

    def write(self, text):
        # Also covers parser/startup failures before a native sink is attached.
        if self.native_sink is not None:
            self.native_sink.close()
        return super().write(text)

    def discard(self):
        if self.native_sink is not None:
            self.native_sink.close()
        self._state = "published"
        fd, self.fd = self.fd, None
        if fd is not None:
            try:
                os.close(fd)
            except OSError:
                pass

    def close(self):
        if self.native_sink is not None:
            self.native_sink.close()
        super().close()


def _report_output(destination=None):
    # Library callers may replace sys.stdout between writes or between runs.
    if destination is not None:
        return destination
    return sys.stdout if _REPORT_OUTPUT is None else _REPORT_OUTPUT


def _report_published(destination=None):
    if destination is not None:
        return destination.published
    if _REPORT_OUTPUT is not None:
        return _REPORT_OUTPUT.published
    return _LIBRARY_REPORT_RUN is not None and _LIBRARY_REPORT_RUN.published


def _begin_report(destination=None):
    if _report_published(destination):
        raise OSError("the report channel has already been published")
    if destination is None and _REPORT_OUTPUT is None and _LIBRARY_REPORT_RUN is not None:
        _LIBRARY_REPORT_RUN.published = True


def _finish_report(destination=None):
    if destination is not None:
        destination.finish()
    elif _REPORT_OUTPUT is None:
        sys.stdout.flush()
    else:
        _REPORT_OUTPUT.finish()


def _same_open_file(left, right):
    if left is None or right is None:
        return False
    if left == right:
        return True
    sameopenfile = getattr(os.path, "sameopenfile", None)
    if sameopenfile is None:
        return False
    try:
        return bool(sameopenfile(left, right))
    except (OSError, TypeError, ValueError):
        return False


def _validate_report_fd_separation(args):
    owner = _REPORT_OUTPUT
    if owner is None or owner.fd is None:
        return None

    def check(fd, label):
        if isinstance(fd, int) and 3 <= fd <= (1 << (ctypes.sizeof(ctypes.c_int) * 8 - 1)) - 1 and (
                fd == owner.fd or _same_open_file(owner.fd, fd)):
            raise _request_invalid(
                f"error: {label} collides with the reserved report descriptor",
                "arguments", exit_status=2)

    sink_fd = getattr(args, "report_sink_fd", None)
    check(sink_fd, "--report-sink-fd")
    phase_fd = getattr(args, "run_phase_fd", None)
    if isinstance(phase_fd, int):
        check(phase_fd, "--run-phase-fd")
    elif (isinstance(phase_fd, str)
          and re.fullmatch(r"[0-9]{1,10}", phase_fd) is not None):
        check(int(phase_fd), "--run-phase-fd")
    check(5, "PF_SCRATCH_ARENA_FD")
    sink_path = getattr(args, "report_sink", None)
    if sink_path is not None:
        try:
            report_target = os.path.realpath(os.fspath(sink_path))
            saved_target = os.path.realpath(f"/proc/self/fd/{owner.fd}")
        except (OSError, TypeError, ValueError):
            report_target = saved_target = None
        if report_target is not None and report_target == saved_target:
            raise _request_invalid(
                "error: --report-sink aliases the reserved report descriptor",
                "arguments", exit_status=2)
    return None


_REPORT_MAIN = main


def _host_main(argv=None) -> int:
    global _REPORT_OUTPUT, _SUPERVISED_NATIVE_SINK_OWNER
    candidate_fd = None
    native_sink = None
    if os.environ.get("PINEFORGE_REPORT_PRODUCER") == "supervised/v1":
        candidate_fd = os.environ.pop("PINEFORGE_REPORT_CANDIDATE_FD", None)
        native_sink_text = os.environ.pop("PINEFORGE_REPORT_NATIVE_SINK_FD", None)
        os.environ.pop("PINEFORGE_REPORT_PRODUCER")
        if candidate_fd is None:
            _write_diagnostic("run_json: missing private candidate destination\n")
            return 1
        if native_sink_text is not None:
            if (re.fullmatch(r"[0-9]{1,10}", native_sink_text) is None
                    or not 3 <= int(native_sink_text) <= (1 << 31) - 1
                    or int(native_sink_text) == 5):
                _write_diagnostic("run_json: invalid private native sink descriptor\n")
                return 1
            native_sink = _InheritedSinkFd(int(native_sink_text))
            tokens = list(sys.argv[1:] if argv is None else argv)
            # S removes external sink options before launching this process.
            # The private descriptor preserves the inherited-sink projection.
            argv = ["--report-sink-fd", native_sink_text, *tokens]
    else:
        # Keep the OFF parser and help bytes untouched.
        # Import the supervisor only when an exact new control is supplied.
        tokens = list(sys.argv[1:] if argv is None else argv)
        if argv is not None:
            argv = tokens
        channel_flags = {
            "--report-channel", "--terminal-status-fd", "--report-max-bytes",
            "--diagnostic-max-bytes", "--channel-wall-ms", "--channel-stall-ms",
            "--post-exit-drain-ms", "--stop-grace-ms", "--planned-sink-bytes",
            "--attempt-id", "--host-attestation-fd",
        }
        channel_environment = {
            "PINEFORGE_REPORT_CHANNEL", "PINEFORGE_TERMINAL_STATUS_FD",
            "PINEFORGE_REPORT_MAX_BYTES", "PINEFORGE_DIAGNOSTIC_MAX_BYTES",
            "PINEFORGE_CHANNEL_WALL_MS", "PINEFORGE_CHANNEL_STALL_MS",
            "PINEFORGE_CHANNEL_POST_EXIT_DRAIN_MS", "PINEFORGE_CHANNEL_STOP_GRACE_MS",
            "PINEFORGE_REPORT_PLANNED_SINK_BYTES",
            "PINEFORGE_REPORT_ATTEMPT_ID", "PINEFORGE_REPORT_HOST_ATTESTATION_FD",
        }
        channel_tokens = _channel_tokens(tokens, channel_flags, channel_environment)
        if (any(token.partition("=")[0] in channel_flags for token in channel_tokens)
                or channel_environment.intersection(os.environ)):
            _say_work_files(channel_tokens)
            import pineforge_report_supervise
            return pineforge_report_supervise.main(
                pineforge_report_supervise.direct_arguments(tokens))
    try:
        output = (_ReportOutput() if candidate_fd is None else
                  _CandidateOutput(candidate_fd, native_sink=native_sink))
        if native_sink is not None:
            os.fstat(native_sink.fd)
            if (native_sink.fd == output.fd or _same_open_file(native_sink.fd, output.fd)
                    or _same_open_file(native_sink.fd, 1) or _same_open_file(native_sink.fd, 2)):
                raise ValueError("native sink aliases another producer channel")
            os.set_inheritable(native_sink.fd, False)
    except Exception as error:
        sys.stderr.write(f"run_json: report channel setup failed: {error}\n")
        sys.stderr.flush()
        return 1
    _REPORT_OUTPUT = output
    _SUPERVISED_NATIVE_SINK_OWNER = native_sink
    status = 1
    try:
        status = _REPORT_MAIN(argv)
    except Exception as error:
        status = 1
        if output.published:
            _write_diagnostic(f"run_json: fault after report publication: "
                              f"{type(error).__name__}: {error}\n")
        else:
            try:
                write_failure(f"harness internal error: {type(error).__name__}: {error}",
                              "harness_internal_error")
            except Exception:
                traceback.print_exc(file=sys.stderr)
    finally:
        try:
            output.close()
        except Exception as error:
            status = 1
            if output.published:
                sys.stderr.write(f"run_json: report channel close failed: {error}\n")
                sys.stderr.flush()
            else:
                try:
                    write_failure(f"harness internal error: {type(error).__name__}: {error}",
                                  "harness_internal_error")
                except Exception:
                    traceback.print_exc(file=sys.stderr)
        _REPORT_OUTPUT = None
        _SUPERVISED_NATIVE_SINK_OWNER = None
    return status


def _write_diagnostic(text):
    sys.stderr.write(text)
    sys.stderr.flush()


def _publish_failure(line, *, destination=None):
    if _report_published(destination):
        _write_diagnostic(f"run_json: fault after report publication: {line}")
        return
    _begin_report(destination)
    if destination is None and _REPORT_OUTPUT is None:
        sys.stdout.write(line)
        sys.stdout.flush()
        return
    try:
        output = _report_output(destination)
        output.write(line)
        output.finish()
    except (OSError, ValueError) as error:
        if destination is None:
            _discard_stdout()
        else:
            _discard_stdout(destination)
        _write_diagnostic(f"run_json: the failure could not be written: {error}\n")


def _discard_stdout(destination=None) -> None:
    """Discard the host's report descriptor, or the library caller's current stdout."""
    if destination is not None:
        destination.discard()
        return
    if _REPORT_OUTPUT is not None:
        _REPORT_OUTPUT.discard()
        return
    try:
        fd = sys.stdout.fileno()
    except (AttributeError, OSError, ValueError):  # not a file: nothing to drop
        return
    devnull = os.open(os.devnull, os.O_WRONLY)
    try:
        os.dup2(devnull, fd)
    finally:
        os.close(devnull)


def read_replay_values(lib, state, initial_capital, pointvalue):
    """Read raw N exactly once; capital/pointvalue are actual engine operands."""
    accessor = lib.strategy_net_profit_sum
    if hasattr(accessor, "argtypes"):
        accessor.argtypes, accessor.restype = [ctypes.c_void_p], ctypes.c_double
    return {"initial_capital": initial_capital, "pointvalue": pointvalue,
            "net_profit_sum": _num(accessor(state))}


def _replay_array_length(array, sink, tag):
    """Length of a report array: resident, or the verified count of a spooled stream."""
    try:
        return len(array)
    except TypeError:
        if sink is None:
            raise
        return sink.counts[tag]


def _annotate_replay_report(out, replay, replay_rows, sink=None):
    """Add the opt-in operands after the canonical POD report is assembled."""
    if replay is not None:
        out["replay"] = {key: _replay_finite(replay[key], "replay." + key) for key in
                         ("initial_capital", "pointvalue", "net_profit_sum")}
    if replay_rows is not None:
        replay_rows.join(out, sink)
    for key, tag in (("trades", "T"), ("equity_curve", "E")):
        if key in out and _replay_array_length(out[key], sink, tag) == 0:
            out[key] = []
    return out


def _build_replay_sink_report(report, ohlcv_path, n_bars, first_ts, last_ts, elapsed,
                              applied_inputs, applied_overrides, applied_runtime, sink,
                              window_anchor, initial_capital, replay, replay_rows):
    out = _build_sink_report(
        report, ohlcv_path, n_bars, first_ts, last_ts, elapsed,
        applied_inputs, applied_overrides, applied_runtime, sink,
        window_anchor=window_anchor, initial_capital=initial_capital)
    if replay_rows is not None and "trades" in out:
        # The fused path hands back already encoded JSON columns, which hold
        # no rows to annotate: replay reads the verified sink records instead.
        if isinstance(out["trades"], _JSONColumn):
            out["trades"] = _JSONRecordArray(
                lambda: (_sink_trade(row) for row in sink.records("T")), sink.counts["T"])
        if isinstance(out.get("equity_curve"), _JSONColumn):
            out["equity_curve"] = _JSONRecordArray(
                lambda: (row.as_dict() for row in sink.records("E")), sink.counts["E"])
    return _annotate_replay_report(
        out, replay, replay_rows if "trades" in out else None, sink)


def _replay_finite(value, field):
    if value is not None and type(value) not in (int, float):
        # Keep the producer's field vocabulary explicit, as for the canonical
        # report guard. The ownership manifest registers this closed domain.
        for operand, owned_field in (
                ("S1", "replay.initial_capital"),
                ("S2", "replay.pointvalue"),
                ("S3", "replay.net_profit_sum"),
                ("R8", "trades.recut.transaction_qty"),
                ("R9", "trades.recut.whole_qty"),
                ("R10", "trades.recut.whole_pnl"),
                ("R11", "trades.recut.whole_commission"),
                ("R12", "trades.recut.whole_max_runup"),
                ("R13", "trades.recut.whole_max_drawdown"),
                ("R14", "trades.recut.whole_exit_fee"),
                ("R15", "trades.recut.transaction_fee"),
                ("Q4", "equity_curve.net_profit_sum"),
                ("Q6", "equity_curve.equity_term"),
                ("Q7", "equity_curve.open_fee_sum")):
            if field == owned_field:
                raise RunFailure(f"the report result {field} is not finite", "report_result_invalid",
                                 {"field": owned_field, "reason": "nonfinite"})
        raise _engine_invariant("unknown replay result field: " + field)
    return _num(value)


def _validate_replay_result(out, *, equity_only=False):
    # Called once only for an annotated report. The old OFF row/point
    # validation loops perform no replay field lookup or extra iteration.
    if not equity_only:
        for key, value in out["replay"].items():
            out["replay"][key] = _replay_finite(value, "replay." + key)
        for trade in out["trades"]:
            marker = trade.get("recut")
            if marker is not None:
                for key in ("transaction_qty", "whole_qty", "whole_pnl", "whole_commission",
                            "whole_max_runup", "whole_max_drawdown", "whole_exit_fee", "transaction_fee"):
                    if marker[key] is not None:
                        marker[key] = _replay_finite(marker[key], "trades.recut." + key)
    for point in out.get("equity_curve", ()):
        for key in ("net_profit_sum", "equity_term", "open_fee_sum"):
            if key in point and point[key] is not None:
                point[key] = _replay_finite(point[key], "equity_curve." + key)


def _replay_record_finite(record):
    return record._replace(values=tuple(_num(v) if type(v) is float else v for v in record.values))


class _ReplayCapture:
    """Run-owned companion; joins re-read verified records in bounded memory.

    Beside a report file of the engine that isn't needed: the library joins the rows of both files
    in one pass over them. Then `reader` is the one of that pass, and only the end is left to it.
    `sums` has the net profit of the closed trades in that pass, added up in both ways of the engine."""

    memory_fd = None  # as in _ReportSink
    reader, text, sums = None, b"", ()

    def __init__(self, lib, state, args, sink):
        if getattr(args, "profile", "unjailed") == "jailed":
            raise _request_invalid("the jailed profile does not admit replay companion paths", "arguments")
        names = ("strategy_net_profit_sum", "strategy_report_pointvalue",
                 "strategy_initial_capital", "strategy_set_report_replay_v1")
        for name in names:
            if not hasattr(lib, name):
                raise StrategyLibraryError("the strategy library has no report replay API",
                                           {"reason": "symbol_missing", "missing": name})
        self.named = getattr(args, "report_replay_sink", None) is not None
        if not self.named and sink is not None and (
                sink.named or getattr(sink, "fd_mode", False)):
            raise _request_invalid(
                "a named or fd primary requires --report-replay-sink PATH for exact replay", "arguments")
        self.run_id = getattr(args, "run_id", "")
        self.closed, self.sha256, self.counts = False, "", {}
        self.scalars = None
        self.primary_path = (sink.path if sink is not None
                             and not getattr(sink, "fd_mode", False) else None)
        if self.named:
            self.path = os.path.abspath(os.fspath(args.report_replay_sink))
        else:
            directory = _disk_report_directory(getattr(args, "spill_dir", None))
            try:
                if directory == _OPEN_FILES:
                    self.memory_fd = _memory_file()
                    self.path = f"{_OPEN_FILES}/{self.memory_fd}"
                else:
                    fd, self.path = tempfile.mkstemp(
                        prefix="pineforge-report-replay-", suffix=".jsonl", dir=directory)
            except OSError as error:
                raise RunFailure("replay companion open failed", "report_sink_failed",
                                 {"reason": "sink_io"}) from error
            if self.memory_fd is None:
                os.close(fd)
        try:
            # Files in memory all resolve to one name, and this one is new.
            if self.primary_path is not None and self.memory_fd is None and (
                    os.path.realpath(self.primary_path) == os.path.realpath(self.path)
                    or (os.path.exists(self.path) and os.path.exists(self.primary_path)
                        and os.path.samefile(self.path, self.primary_path))):
                raise _request_invalid("primary and replay sinks must be separate files", "arguments")
            if lib.strategy_set_report_replay_v1(
                    state, os.fsencode(_own_file(self.path)), self.run_id.encode("utf-8")) != 0:
                _check_bench_run(lib, state)
                raise _engine_invariant("the fresh strategy refused report replay")
        except BaseException:
            self.close()
            raise
        if sink is not None:
            sink.replay = self

    def give(self, rows):
        """Lay the next lines of this file beside those of the report's file."""
        from pf_sink import MAX_LINE_BYTES, ReplaySinkReader
        if self.reader is None:
            self.reader, self.text = ReplaySinkReader(self.path), b""
            if set(self.reader._counts) != {"S", "Q", "R"}:
                raise _engine_invariant("the replay companion has no lines for the rows")
        while b"\n" not in self.text:
            more = self.reader._file.read(64 * 1024)
            if not more or len(self.text) > MAX_LINE_BYTES:
                raise _engine_invariant("the replay companion has no line for the next row")
            self.text += more
        rows.replay, rows.replay_size = ctypes.cast(self.text, ctypes.c_void_p).value, len(self.text)

    def taken(self, rows):
        """What the strict reader does with a row, for all of those that the library has taken."""
        used = rows.replay_used
        self.reader._hash.update(memoryview(self.text)[:used])
        self.reader._counts["R"] += rows.trades_rows
        self.reader._counts["Q"] += rows.equity_rows
        self.text = self.text[used:]
        self.sums = rows.gains + rows.losses, rows.profit

    def restart(self):
        if self.reader is not None:
            self.reader.close()
        self.reader = None

    def _rows_left(self, primary):
        from pf_sink import ReplaySinkReader
        if self.reader is None:
            return ReplaySinkReader(self.path, primary_path=primary)
        self.reader._file.seek(-len(self.text), os.SEEK_CUR)
        return self.reader

    def verify(self, lib, state, sink):
        from pf_sink import ReplaySinkFormatError, _replay_bits
        primary = self.primary_path
        if sink is not None and _rows_elsewhere(sink):
            primary = None
            receipt = ReportSinkReceiptC()
            receipt.struct_size, receipt.version = ctypes.sizeof(receipt), 1
            if lib.strategy_report_sink_receipt_v1(state, ctypes.byref(receipt)) != 0 or receipt.complete != 1:
                raise _engine_invariant("the primary receipt is incomplete for replay binding")
            sink.sha256 = bytes(receipt.sha256_hex).decode("ascii")
        try:
            with self._rows_left(primary) as reader:
                for record in reader:
                    record = _replay_record_finite(record)
                    if record.tag == "S":
                        self.scalars = record.as_dict()
                if self.reader is not None and (
                        _replay_bits(self.scalars["net_profit_sum"]) not in map(_replay_bits, self.sums)):
                    raise _engine_invariant("the closed trades add up to another net profit")
                if reader.header["run_id"] != self.run_id:
                    raise _engine_invariant("the replay run id differs from the request")
                if sink is not None and reader.trailer.get("base_sha256") != sink.sha256:
                    raise _engine_invariant("the replay companion is not bound to the primary")
                if sink is not None and (
                        reader.counts.get("R") != sink.counts["T"]
                        or reader.counts.get("Q") != sink.counts["E"]):
                    raise _engine_invariant("the replay companion does not cover the primary")
                self.sha256, self.counts = reader.sha256, reader.counts
        except ReplaySinkFormatError as error:
            raise _engine_invariant("the engine's replay companion is invalid: " + str(error)) from error
        expected = read_replay_values(
            lib, state, _read_strategy_initial_capital(lib, state),
            float(lib.strategy_report_pointvalue(state)))
        for key, value in expected.items():
            if _replay_bits(_replay_finite(value, "replay." + key)) != _replay_bits(self.scalars[key]):
                raise _engine_invariant("replay S differs from its engine accessor: " + key)

    def records(self, tag):
        from pf_sink import ReplaySinkReader, ReplaySinkFormatError
        try:
            with ReplaySinkReader(self.path) as reader:
                for record in reader:
                    record = _replay_record_finite(record)
                    if record.tag == tag:
                        yield record
                if reader.sha256 != self.sha256:
                    raise _engine_invariant("the replay companion changed after verification")
        except ReplaySinkFormatError as error:
            raise _engine_invariant("the engine's replay companion is invalid: " + str(error)) from error

    def join(self, out, sink=None):
        trades, points = out["trades"], out["equity_curve"]
        trade_count = _replay_array_length(trades, sink, "T")
        point_count = _replay_array_length(points, sink, "E")
        if trade_count != self.counts.get("R") or point_count != self.counts.get("Q"):
            raise _engine_invariant("replay R/Q coverage differs from the JSON arrays")

        def joined_trades():
            annotations = self.records("R")
            try:
                for trade in trades:
                    record = next(annotations, None)
                    if record is None:
                        raise _engine_invariant("replay R coverage is incomplete")
                    row = record.as_dict()
                    if row["n"] != trade["n"] or (row["settlement_index"] is None) != trade["open_at_end"]:
                        raise _engine_invariant("replay R is associated with another trade")
                    yield dict(trade, settlement_index=row["settlement_index"],
                               recut=None if row["parent_id"] is None else
                               {key: row[key] for key in record.fields[2:]})
                if next(annotations, None) is not None:
                    raise _engine_invariant("replay R coverage exceeds the JSON trades")
            finally:
                annotations.close()

        def joined_points():
            annotations = self.records("Q")
            try:
                for index, point in enumerate(points):
                    record = next(annotations, None)
                    if record is None:
                        raise _engine_invariant("replay Q coverage is incomplete")
                    row = record.as_dict()
                    if row["point_index"] != index or row["time_ms"] != point["time_ms"]:
                        raise _engine_invariant("replay Q is associated with another equity point")
                    yield dict(point, **{key: row[key] for key in record.fields[2:]})
                if next(annotations, None) is not None:
                    raise _engine_invariant("replay Q coverage exceeds the JSON points")
            finally:
                annotations.close()
        out["trades"] = _JSONRecordArray(joined_trades, trade_count)
        out["equity_curve"] = _JSONRecordArray(joined_points, point_count)

    def close(self):
        if not self.closed:
            self.closed = True
            if self.memory_fd is not None:
                os.close(self.memory_fd)
            elif not self.named:
                try:
                    os.unlink(self.path)
                except FileNotFoundError:
                    pass

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc_value, traceback):
        self.close()


def _read_report_replay(lib, state, args, sink):
    capture = getattr(args, "_replay_capture", None)
    if capture is None:
        return {}
    if capture.reader is not None:
        return {"replay": capture.scalars}  # the report's rows have the rest
    capture.verify(lib, state, sink)
    return {"replay": capture.scalars, "replay_rows": capture}


def _report_wire(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":"), allow_nan=False).encode("utf-8") + b"\n"


def _report_descriptor(tag, columns):
    return {"type": tag, "fields": [column[0] for column in columns],
            "types": [column[1] for column in columns], "units": [column[2] for column in columns]}


def write_replay_sink(path, *, run_id, initial_capital, pointvalue, net_profit_sum,
                      base_sha256=None, records=None):
    """Serialize supplied replay operands; native runs use their C++ writer."""
    from pf_sink import REPLAY_COLUMNS, _replay_record
    tags = ("S",) if records is None else ("S", "Q", "R")
    counts = {tag: 0 for tag in tags}
    layout = {tag: REPLAY_COLUMNS[tag] for tag in tags}
    header = {"schema": "pf-report-replay", "version": 1, "run_id": run_id,
              "engine": "pineforge",
              "records": [_report_descriptor(tag, columns) for tag, columns in layout.items()]}
    digest = hashlib.sha256()
    with open(path, "wb") as stream:
        def emit(value):
            line = _report_wire(value)
            digest.update(line)
            stream.write(line)
        emit(header)
        scalars = ["S", initial_capital, pointvalue, net_profit_sum]
        _replay_record(scalars, layout)
        emit(scalars)
        counts["S"] = 1
        for row in () if records is None else records:
            record = _replay_record(row, layout)
            if record.tag == "S":
                raise ValueError("supplied records must not repeat S")
            emit(row)
            counts[record.tag] += 1
        trailer = {"trailer": "pf-report-replay", "version": 1, "counts": counts,
                   "sha256": digest.hexdigest()}
        if base_sha256 is not None:
            trailer["base_sha256"] = base_sha256
        stream.write(_report_wire(trailer))


def write_report_sinks(*, primary_path, replay_path, run_id,
                       initial_capital, pointvalue, net_profit_sum,
                       primary_records=(), replay_records=None):
    """Write supplied primary rows, optionally accompanied by replay operands."""
    from pf_sink import _E, _T, RecordParser
    header = {"schema": "pf-report-sink", "version": 1, "run_id": run_id,
              "engine": "pineforge",
              "records": [_report_descriptor("E", _E), _report_descriptor("T", _T)]}
    parser, counts, digest = RecordParser(header), {"E": 0, "T": 0}, hashlib.sha256()
    with open(primary_path, "wb") as stream:
        line = _report_wire(header)
        stream.write(line)
        digest.update(line)
        for row in primary_records:
            line = _report_wire(row)
            record = parser.parse(line)
            counts[record.tag] += 1
            stream.write(line)
            digest.update(line)
        stream.write(_report_wire({"trailer": "pf-report-sink", "version": 1,
                                  "counts": counts, "sha256": digest.hexdigest()}))
    if replay_path is not None:
        write_replay_sink(replay_path, run_id=run_id, initial_capital=initial_capital,
                          pointvalue=pointvalue, net_profit_sum=net_profit_sum,
                          base_sha256=digest.hexdigest(), records=replay_records)


# Keep the canonical builder stable when callers instrument its public seam.
_canonical_report_dict = build_report_dict


class MetricsExtentV1(ctypes.Structure):
    _fields_ = [(name, ctypes.c_int64) for name in
                ("count", "first_time_ms", "last_time_ms")] + [
        ("empty", ctypes.c_uint32), ("reserved", ctypes.c_uint32)]


class MetricsExtentPlanV1(ctypes.Structure):
    _fields_ = [("extent", MetricsExtentV1)] + [
        (name, ctypes.c_uint64) for name in
        ("attempt", "input_generation", "admitted_view", "spec_identity")] + [
        ("present", ctypes.c_uint32), ("reserved", ctypes.c_uint32)]


class MetricsStopBoundaryV1(ctypes.Structure):
    _fields_ = [("completed_marks", ctypes.c_int64), ("input_index", ctypes.c_int64),
                ("kind", ctypes.c_uint32), ("reserved", ctypes.c_uint32)]


class MetricsExtentReceiptV1(ctypes.Structure):
    _fields_ = [("struct_size", ctypes.c_uint32), ("version", ctypes.c_uint32),
                ("extent_plan", MetricsExtentPlanV1), ("actual_extent", MetricsExtentV1)] + [
        (name, ctypes.c_uint64) for name in
        ("actual_attempt", "actual_input_generation", "actual_admitted_view",
         "actual_spec_identity", "eligible_returns", "mismatch_fields",
         "failed_plain_inputs", "metrics_needed")] + [
        ("stop_boundary", MetricsStopBoundaryV1)] + [
        (name, ctypes.c_uint32) for name in
        ("witness", "route", "route_reason", "streaming_sharpe", "plain_subset",
         "replay_attempts")] + [("authoritative_attempt", ctypes.c_uint64),
                               ("actual_last_equity", ctypes.c_double),
                               ("actual_last_equity_valid", ctypes.c_uint32)]


for _pod, _size in ((MetricsExtentV1, 32), (MetricsExtentPlanV1, 72),
                    (MetricsStopBoundaryV1, 24), (MetricsExtentReceiptV1, 248)):
    if ctypes.sizeof(_pod) != _size:
        raise RuntimeError(f"unsupported native metrics layout: {_pod.__name__}")


def _bind_metrics_streaming(lib) -> None:
    signatures = {
        "strategy_set_metrics_streaming_v1": (
            ctypes.c_int32, [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint64]),
        "strategy_metrics_extent_receipt_v1": (
            ctypes.c_int32, [ctypes.c_void_p, ctypes.POINTER(MetricsExtentReceiptV1)]),
    }
    for name, (restype, argtypes) in signatures.items():
        if hasattr(lib, name):
            function = getattr(lib, name)
            function.restype, function.argtypes = restype, argtypes


def _metrics_only_supported(lib) -> bool:
    """The module must certify its run adapter, plain inputs and recovery.

    The module's own capability export answers: Ok (0) only for a host that
    certified itself. Binding the preference/receipt exports alone certifies
    nothing; never declare a module plain from Python. A missing export, any
    other status or a failing call means no.
    """
    try:
        probe = lib.strategy_metrics_only_capability_v1
    except AttributeError:
        return False
    try:
        probe.restype = ctypes.c_int32
        probe.argtypes = []
        return int(probe()) == 0
    except Exception:
        return False


def _validate_metrics_only_options(args) -> None:
    if getattr(args, "metrics_only", None) is None:
        return
    for name in (
            "report_sink", "report_sink_fd", "run_phase_fd", "report_policy",
            "window_start_ms", "window_end_ms", "preroll_bars", "fed_start_ms",
            "request_feed_inventory", "report_shape", "curve_point_budget",
            "results_digest", "symbol_feeds"):
        if getattr(args, name, None) is not None:
            label = "--" + name.replace("_", "-")
            raise _request_invalid(f"error: --metrics-only cannot be combined with {label}",
                                   "arguments", exit_status=2)
    for name in ("outputs", "bench", "validate_window_only", "capabilities_json"):
        if getattr(args, name, False):
            label = "--" + name.replace("_", "-")
            raise _request_invalid(f"error: --metrics-only cannot be combined with {label}",
                                   "arguments", exit_status=2)


def _metrics_only_document(out) -> None:
    # Called once, after the ordinary report's validation and diagnostics.
    for name in ("trades", "equity_curve", "elapsed_seconds"):
        out.pop(name, None)
    for name in ("scratch_arena_high_water_bytes", "scratch_arena_bytes"):
        out["diagnostics"].pop(name, None)


def _metrics_extent_receipt(lib, state):
    getter = getattr(lib, "strategy_metrics_extent_receipt_v1", None)
    if getter is None:
        return None
    # ctypes zero-initializes every reserved word, including nested PODs.
    receipt = MetricsExtentReceiptV1()
    receipt.struct_size, receipt.version = ctypes.sizeof(receipt), 1
    try:
        status = getter(state, ctypes.byref(receipt))
    except Exception:
        return None  # an unobserved speculative report cannot be published
    if status != 0 or receipt.struct_size != 248 or receipt.version != 1:
        return None
    return receipt


def _metrics_streaming_complete(receipt, report, failure, initial_capital=None) -> bool:
    if (failure is not None or receipt.route != 1 or receipt.route_reason != 11
            or receipt.streaming_sharpe != 1 or receipt.metrics_needed != 0x37
            or receipt.plain_subset != 1 or receipt.failed_plain_inputs
            or receipt.witness != 1 or receipt.mismatch_fields
            or receipt.extent_plan.present != 1):
        return False
    plan, actual = receipt.extent_plan, receipt.actual_extent
    for name in ("attempt", "input_generation", "admitted_view", "spec_identity"):
        if getattr(plan, name) != getattr(receipt, "actual_" + name):
            return False
    for name in ("count", "empty", "first_time_ms", "last_time_ms"):
        if getattr(plan.extent, name) != getattr(actual, name):
            return False
    # Validate the fold's final point as a witness. Without the curve only
    # exported capital can establish the starting balance.
    if (actual.count > 0 and (not report.equity_curve or report.equity_curve_len <= 0)
            and math.isfinite(report.metrics.equity.cagr)):
        if (receipt.actual_last_equity_valid != 1
                or not math.isfinite(receipt.actual_last_equity)
                or initial_capital is None or not math.isfinite(initial_capital)
                or initial_capital <= 0):
            return False
    return True


class _MetricsSyminfoSnapshot:
    """Record the setter calls that apply_syminfo makes, for a second state."""
    def __init__(self, lib):
        self.lib, self.calls = lib, []

    def __getattr__(self, name):
        function = getattr(self.lib, name)  # preserve missing-setter refusals

        def record(state, *values):
            self.calls.append((function, values))
            return function(state, *values)  # apply_syminfo stops where the engine refuses
        return record


class _MetricsOnlyRun:
    """Own at most two complete executions; publish only the authoritative one."""
    def __init__(self, lib, args, checked):
        self.lib, self.args, self.checked = lib, args, checked
        self.active = None
        self.streaming = False
        self.failure = None
        self.first_receipt = self.first_failure = self.first_status = None
        self.recovery_receipt = None
        self.annualization_endpoints = None
        self.annualization_capital = None
        self.syminfo = self.syminfo_applied = None
        self.cpp_digest = self.cpp_error = None
        try:
            self.cpp_digest = _generated_cpp_sha256(args.generated_cpp)
        except Exception as error:
            self.cpp_error = error  # preserve best-effort fingerprint handling

    def generated_cpp_sha256(self):
        if self.cpp_error is not None:
            raise self.cpp_error
        return self.cpp_digest

    def apply_syminfo(self, state):
        if self.syminfo is None:
            snapshot = _MetricsSyminfoSnapshot(self.lib)
            self.syminfo_applied = _apply_symbol(snapshot, state, self.args)
            self.syminfo = snapshot
        else:
            for function, values in self.syminfo.calls:
                function(state, *values)
        return self.syminfo_applied

    def configure(self, state, *, legacy=False):
        self.streaming = False
        setter = getattr(self.lib, "strategy_set_metrics_streaming_v1", None)
        if setter is None:
            return  # older modules retain the actual curve under their default mask
        candidate = (not legacy and _metrics_only_supported(self.lib)
                     and hasattr(self.lib, "strategy_metrics_extent_receipt_v1"))
        status = setter(state, 1 if candidate else 0, 0x37 if candidate else 0x7f)
        if status == 0:
            self.streaming = candidate
            return
        if candidate:
            status = setter(state, 0, 0x7f)
        if status not in (0, -1):  # NotImplemented leaves the legacy defaults intact
            _check_bench_run(self.lib, state)  # existing native-failure forwarding
            raise _engine_invariant("the metrics preference could not be configured")

    def own(self, state, sink, report):
        self.active = state, sink, report

    def close(self):
        active, self.active = self.active, None
        if active is not None:
            state, sink, report = active
            _free_sink_run(self.lib, state, report, sink)

    def result(self, settings_receipt):
        state, sink, report = self.active or (None, None, None)
        return state, sink, report, settings_receipt

    def add_annualization(self, out):
        if self.annualization_endpoints is not None:
            out["diagnostics"].update(_annualization_block(
                self.annualization_endpoints, out["metrics"],
                initial_capital=self.annualization_capital))

    def execute(self, run, make_state, settings_receipt, abort):
        state, sink, report = self.active
        run(state, report)
        self.failure = run_failure(self.lib, state)
        if not self.streaming:
            return self.result(settings_receipt)
        failure = self.first_failure = self.failure
        status_getter = getattr(self.lib, "strategy_last_run_status", None)
        self.first_status = status_getter(state) if status_getter is not None else None
        # Do not finalize again through a receipt getter after a latched
        # scratch failure. Cancellation is invocation-wide and stays sticky.
        if failure is not None and failure[1] in ("report_sink_failed", "run_aborted"):
            return self.result(settings_receipt)
        if abort is not None and abort.requested():
            if failure is not None:
                return self.result(settings_receipt)
            raise abort.failure()
        receipt = self.first_receipt = _metrics_extent_receipt(self.lib, state)
        finalized_failure = run_failure(self.lib, state)
        if finalized_failure is not None:
            self.failure = finalized_failure
            if finalized_failure[1] in ("report_sink_failed", "run_aborted"):
                return self.result(settings_receipt)
            failure = self.first_failure = finalized_failure
            self.first_status = status_getter(state) if status_getter is not None else None
        if receipt is not None:
            if receipt.route == 2:  # admission retained the actual curve from bar one
                return self.result(settings_receipt)
            capital = _read_strategy_initial_capital(self.lib, state)
            if _metrics_streaming_complete(receipt, report, failure, capital):
                if (receipt.actual_extent.count > 0
                        and (not report.equity_curve or report.equity_curve_len <= 0)
                        and math.isfinite(report.metrics.equity.cagr)):
                    # The receipt lacks the point's open profit. Start with
                    # the balance after fees so the writer adds open_pl once.
                    self.annualization_endpoints = (
                        {"time_ms": receipt.actual_extent.first_time_ms},
                        {"time_ms": receipt.actual_extent.last_time_ms,
                         "equity": capital + report.net_profit},
                    )
                    self.annualization_capital = capital
                return self.result(settings_receipt)
        # LegacyRerun, an unavailable receipt or an invalid streaming proof:
        # free report before state, then rebuild settings, trades/orders/lots,
        # counters, outputs, caches and scratch regions on a fresh strategy.
        # The loaded module, chart allocation, parsed inputs/overrides and
        # captured syminfo/source values outlive both attempts.
        self.close()
        report = ReportC()
        try:
            state, sink = make_state(body=True, metrics_legacy=True)
            self.own(state, sink, report)
            recovered_settings = _release_settings_receipt(self.lib, state, self.checked)
            if recovered_settings != settings_receipt:
                raise _engine_invariant("the metrics recovery changed effective settings")
            run(state, report)
        except Exception:
            if failure is not None:
                self.failure = failure
                return self.result(settings_receipt)
            raise
        recovered_failure = self.failure = run_failure(self.lib, state)
        if recovered_failure is not None and recovered_failure[1] in ("report_sink_failed", "run_aborted"):
            return self.result(recovered_settings)
        # A failed authoritative attempt follows the ordinary failure writer.
        # A failed speculative attempt may never turn into a successful report.
        if failure is not None:
            recovered_status = status_getter(state) if status_getter is not None else None
            recovered = self.recovery_receipt = _metrics_extent_receipt(self.lib, state)
            boundary = lambda r: (r.stop_boundary.completed_marks,
                                  r.stop_boundary.input_index, r.stop_boundary.kind)
            if (recovered_failure != failure or recovered_status != self.first_status
                    or receipt is None or recovered is None
                    or not receipt.stop_boundary.kind
                    or not recovered.stop_boundary.kind
                    or boundary(receipt) != boundary(recovered)):
                # The current Off receipt cannot independently witness all
                # native stops. Preserve the saved failure if proof is absent.
                self.failure = failure
        elif recovered_failure is None:
            recovered = self.recovery_receipt = _metrics_extent_receipt(self.lib, state)
            self.failure = run_failure(self.lib, state)
            if self.failure is None and recovered is not None and recovered.route == 3:
                raise _engine_invariant("the legacy metrics recovery requested another run")
        return self.result(recovered_settings)


def _trade_start_ms(text):
    try:
        stamp = int(text)
    except ValueError:
        stamp = None
    if stamp is not None and _INT64_MIN <= stamp < 1 << 63:
        return stamp
    raise argparse.ArgumentTypeError(
        f"invalid int value: {text!r} (takes {_INT64_MIN} to {(1 << 63) - 1} milliseconds)")


def _nonnegative_int64(text, description):
    digits = text.lstrip("0") or "0"
    if (not re.fullmatch(r"[0-9]+", text) or len(digits) > 19
            or int(digits) > (1 << 63) - 1):
        raise argparse.ArgumentTypeError("expected a nonnegative int64 " + description)
    return int(digits)


def _output_series_count(text):
    return _nonnegative_int64(text, "series count")


def _array_elements_count(text):
    return _nonnegative_int64(text, "array-element count")


def _matrix_elements_count(text):
    return _nonnegative_int64(text, "matrix-element count")


def _map_pairs_count(text):
    return _nonnegative_int64(text, "map-pair count")


def _live_order_ids_count(text):
    digits = text.lstrip("0") or "0"
    if (not re.fullmatch(r"[0-9]+", text) or len(digits) > 20
            or int(digits) > (1 << 64) - 1):
        raise argparse.ArgumentTypeError("expected a nonnegative uint64 order ID count")
    return int(digits)


def _ta_lookback_count(text):
    return _nonnegative_int64(text, "lookback")


def _memory_bytes(text):
    if not text.isascii() or not text.isdecimal():
        raise argparse.ArgumentTypeError("expected a whole number of bytes")
    digits = text.lstrip("0") or "0"
    if len(digits) > 20 or int(digits) >= 1 << 64:
        raise argparse.ArgumentTypeError("byte count exceeds uint64")
    return int(digits)


def _parse_output_series_limit(parser, argv):
    # The guarded compile path leaves these settings in the inherited environment.
    # argparse converts string defaults with the option's type; explicit flags win.
    parser.set_defaults(
        max_inventory_bytes=os.environ.get("PINEFORGE_MAX_INVENTORY_BYTES"),
    )
    parser.add_argument(
        "--limit-output-series", dest="max_output_series", type=_output_series_count,
        default=None, metavar="N",
        help="Maximum declared output series (N >= 0); 0 or omitted means no limit.")
    parser.add_argument(
        "--limit-map-pairs", dest="max_map_pairs", type=_map_pairs_count,
        default=os.environ.get("PINEFORGE_LIMIT_MAP_PAIRS"), metavar="N",
        help="Maximum distinct pairs per map; 0 means no limit. Defaults to "
             "PINEFORGE_LIMIT_MAP_PAIRS, then 50000 for a converted script and no limit "
             "for a native strategy.")
    parser.add_argument(
        "--limit-ta-lookback", dest="ta_lookback", type=_ta_lookback_count,
        default=os.environ.get("PINEFORGE_LIMIT_TA_LOOKBACK"), metavar="N",
        help="Maximum bars back for series-length TA windows; 0 means unlimited. "
             "Defaults to PINEFORGE_LIMIT_TA_LOOKBACK, then unlimited.")
    parser.add_argument(
        "--limit-array-elements", dest="max_array_elements", type=_array_elements_count,
        default=os.environ.get("PINEFORGE_LIMIT_ARRAY_ELEMENTS"), metavar="N",
        help="Maximum elements per array; 0 means no limit. Defaults to "
             "PINEFORGE_LIMIT_ARRAY_ELEMENTS, then 100000 for a converted script and no limit "
             "for a native strategy.")
    parser.add_argument(
        "--limit-matrix-elements", dest="max_matrix_elements", type=_matrix_elements_count,
        default=os.environ.get("PINEFORGE_LIMIT_MATRIX_ELEMENTS"), metavar="N",
        help="Maximum cells per matrix; 0 means no limit. Defaults to "
             "PINEFORGE_LIMIT_MATRIX_ELEMENTS, then 100000 for a converted script and no limit "
             "for a native strategy.")
    parser.add_argument(
        "--memory-limit", type=_memory_bytes, metavar="BYTES",
        default=os.environ.get("PINEFORGE_MEMORY_LIMIT_BYTES"),
        help="Total run store bytes; overrides PINEFORGE_MEMORY_LIMIT_BYTES.")
    return _parse_process_memory(parser, argv)


def _list_limits(args, receipt):
    """{"list_limits": {...}} with each bound on the run's own lists that is not its default,
    0 for none; {} when all are. The strategy's settings receipt names them. A library
    without a receipt has no defaults, so there it is each number given."""
    limits = receipt.get("list_limits") if receipt is not None else {
        name: getattr(args, "max_" + name)
        for name in ("array_elements", "matrix_elements", "map_pairs")
        if getattr(args, "max_" + name, None)}
    return {"list_limits": limits} if limits else {}


def _output_series_limit_functions(lib, maximum):
    names = ("pf_output_series_limit_set_checked", "pf_output_series_limit_failure")
    present = [hasattr(lib, name) for name in names]
    if not any(present) and maximum is None:
        return None
    for name, found in zip(names, present):
        if not found:
            raise StrategyLibraryError(
                f"the library lacks {name}; rebuild to configure output series",
                {"reason": "symbol_missing", "missing": name})
    setter, failure = (getattr(lib, name) for name in names)
    setter.argtypes = [ctypes.POINTER(ctypes.c_int64), ctypes.c_char_p, ctypes.c_size_t]
    setter.restype = ctypes.c_int
    failure.argtypes = [ctypes.POINTER(ctypes.c_int64)]
    failure.restype = ctypes.c_int
    return setter, failure


def _create_strategy_with_output_limit(lib, checked: bool, max_output_series=None):
    """Apply the checked option before the generated constructor declares."""
    if max_output_series == 0:
        max_output_series = None
    functions = _output_series_limit_functions(lib, max_output_series)
    if functions is None:
        return _create_strategy(lib, checked)
    setter, read_failure = functions
    maximum = None if max_output_series is None else ctypes.c_int64(max_output_series)
    error = ctypes.create_string_buffer(_SETTINGS_ERROR_CAPACITY)
    if setter(None if maximum is None else ctypes.byref(maximum),
              error, len(error)) != PF_SETTINGS_OK:
        raise _request_invalid(
            "error: --limit-output-series: " + _c_text(error.value), "arguments")
    try:
        return _create_strategy(lib, checked)
    except RunFailure as failure:
        refused_max = ctypes.c_int64()
        if (failure.code == "strategy_create_failed"
                and read_failure(ctypes.byref(refused_max)) == 1):
            failure.cause = {
                "code": "outputs_limit",
                "args": {"max": refused_max.value, "reason": "too_many_series"}}
        raise
    finally:
        # Each handle has already snapshotted the option. Keep later creations
        # in this interpreter unlimited unless their caller supplies a limit.
        setter(None, error, len(error))


def create_strategy(lib, checked: bool, max_output_series=None, max_map_pairs=None,
                    max_array_elements=None, max_matrix_elements=None):
    """Install the bounds on the strategy's own lists before construction, then take them back.
    None leaves the default of the kind of strategy, 0 takes the bound away."""
    error = ctypes.create_string_buffer(_SETTINGS_ERROR_CAPACITY)
    setters = []
    for words, name, maximum, missing in (
            ("array elements", "pf_array_elements_limit_set_checked", max_array_elements, {}),
            ("matrix elements", "pf_matrix_elements_limit_set_checked", max_matrix_elements, {}),
            ("map pairs", "pf_map_pairs_limit_set_checked", max_map_pairs,
             {"missing": "pf_map_pairs_limit_set_checked"})):
        if hasattr(lib, name):
            setter = getattr(lib, name)
            setter.argtypes = [ctypes.POINTER(ctypes.c_int64), ctypes.c_char_p, ctypes.c_size_t]
            setter.restype = ctypes.c_int
            setters.append((setter, words, maximum))
        elif maximum or maximum == 0 and words != "map pairs":  # maps have no end without a setter
            raise StrategyLibraryError(
                f"the library lacks {name}; rebuild to configure {words}",
                {"reason": "symbol_missing", **missing})
    try:
        for setter, words, maximum in setters:
            setting = None if maximum is None else ctypes.byref(ctypes.c_int64(maximum))
            if setter(setting, error, len(error)) != PF_SETTINGS_OK:
                option = "--limit-" + words.replace(" ", "-")
                raise _request_invalid(f"error: {option}: " + _c_text(error.value), "arguments")
        return _create_strategy_with_output_limit(lib, checked, max_output_series)
    finally:
        # The run keeps the bounds it took at its birth and puts them in force
        # around each call of the script.
        for setter, _, _ in setters:
            setter(None, error, len(error))


def _create_strategy_with_ta_lookback(lib, checked, args):
    maximum = getattr(args, "ta_lookback", None)
    options = tuple(getattr(args, name, None) for name in (
        "max_output_series", "max_map_pairs", "max_array_elements", "max_matrix_elements"))
    name = "pf_ta_lookback_limit_set_checked"
    setter = getattr(lib, name, None)
    if setter is None:
        if maximum is not None:
            raise StrategyLibraryError(
                f"the library lacks {name}; rebuild to configure TA lookback",
                {"reason": "symbol_missing"})
        # Older modules already use the original fixed series window limit.
        return create_strategy(lib, checked, *options)
    setter.argtypes = [ctypes.POINTER(ctypes.c_int64), ctypes.c_char_p, ctypes.c_size_t]
    setter.restype = ctypes.c_int
    setting = None if maximum is None else ctypes.byref(ctypes.c_int64(maximum))
    error = ctypes.create_string_buffer(_SETTINGS_ERROR_CAPACITY)
    if setter(setting, error, len(error)) != PF_SETTINGS_OK:
        raise _request_invalid(
            "error: --limit-ta-lookback: " + _c_text(error.value), "arguments")
    try:
        return create_strategy(lib, checked, *options)
    finally:
        setter(None, error, len(error))


def _write_run_failure(failure):
    cause = getattr(failure, "cause", None)
    if cause is None:
        write_failure(str(failure), failure.code, failure.code_args)
        if isinstance(failure, ChartBarsError) and failure.code_args.get("reason") == "io":
            _write_diagnostic(f"run_json: {_no_surrogates(str(failure))}\n")
        return
    # This path has the fixed empty strategy_create_failed args and the
    # runtime's scalar series-limit cause; no engine message is parsed.
    document = json.loads(failure_line(str(failure), failure.code, failure.code_args))
    document["cause"] = cause
    _publish_failure(_dump_line(document) + "\n")


def _declared_artifact_windows(owner, series):
    budget = _artifact_windows(owner)
    budget.declare_series(series)
    return budget


def _output_series_resources(sink, series):
    resources = sink._spool_resources
    resources._window_budget = _declared_artifact_windows(sink, series)
    return resources


def _report_series_count(document):
    return len((document.get("outputs") or {}).get("series", ()))


def _strategy_load_path(so_path: Path) -> str:
    """When requested, verify the file before giving its path to the loader."""
    # A bare filename means a loader search, not the file in cwd.
    path, expected = Path(so_path).absolute(), os.environ.get("PINEFORGE_STRATEGY_SO_SHA256")
    if expected is None:
        return str(path)
    if re.fullmatch(r"[0-9a-fA-F]{64}", expected) is None:
        raise _request_invalid("error: PINEFORGE_STRATEGY_SO_SHA256 must be 64 hexadecimal digits",
                               "arguments")
    # The caller keeps this path and its contents stable
    # until the loader opens it.
    digest = hashlib.sha256()
    fd = os.open(path, os.O_RDONLY | getattr(os, "O_NONBLOCK", 0))
    try:
        if not stat.S_ISREG(os.fstat(fd).st_mode):
            raise OSError("SHA-256 verification requires a nonempty regular file")
        chunk = os.read(fd, 64 * 1024)
        if not chunk:
            raise OSError("SHA-256 verification requires a nonempty regular file")
        while chunk:
            digest.update(chunk)
            chunk = os.read(fd, 64 * 1024)
    finally:
        os.close(fd)
    if digest.hexdigest() != expected.lower():
        raise OSError("SHA-256 mismatch")
    return str(path)


def _reading_library(so_path):
    """The strategy library ahead of its turn, for its reader of CSV bars, or None."""
    if so_path is None:
        return None
    try:
        return ctypes.CDLL(_strategy_load_path(so_path))
    except (OSError, RunFailure):
        return None


def _no_open_time(text):
    """Why a cell of a `time` column gives no open time, if it holds a day alone, with its hyphens or without them, or a
    number of eight digits that is no time either (pf_bars.eight_digits). Else nothing."""
    if len(text) == 10 and _TIME_DATE.match(text):
        eight = "date"
    elif len(text) == 8 and text.isascii() and text.isdigit():
        import pf_bars

        eight = pf_bars.eight_digits(int(text))
    else:
        return None
    return ("a date without a time, which does not say when the bar opened" if eight == "date"
            else eight and "no date, and no whole minute either")


def _price_rows(stream, refusal, time_refusal=None, tf=""):
    """The rows of a price file, which hides none of them behind an open quotation mark and has its times in
    milliseconds (pf_bars.price_rows)."""
    import pf_bars

    return pf_bars.price_rows(stream, refusal, time_refusal, tf)


def _feed_refusals(where):
    """For _price_rows: the error of another symbol's file that csv can't take, and that of times in another unit."""
    return [lambda why, reason=reason: SymbolFeedsError(where + why, reason)
            for reason in ("feed_not_utf8_csv", "feed_time_out_of_range")]


class _TimedBars(_Records):
    """The bars of a price file, with an eye on the unit of their times (pf_bars.StampUnits)."""

    def __init__(self, room, tf):
        import pf_bars

        super().__init__(BarC, room)
        self.units, self._times = pf_bars.StampUnits(tf), pf_bars.record_times

    def add(self, data):
        super().add(data)
        self.units.add(self._times(data))


def _read_csv_file(csv_path, file, library, *, auxiliary=False, tf=""):
    """An open CSV file of bars: its source, and (bars, count, digest of the values). The
    library's own reader comes first, and this program's when that one leaves the file."""
    import pf_bars

    memory = _PROCESS_MEMORY
    source = _CsvFile(file, hashlib.sha256() if auxiliary else None)
    found = pf_bars.read_csv_bars(
        library, file, _aux_timestamp if auxiliary else int, whole=source.sha256,
        room=memory.csv_rows.get(os.fspath(csv_path), 0) if memory is not None else 0, tf=tf)
    if found is not None:
        records, digest = found
        count, source.size = len(records) // ctypes.sizeof(BarC), file.tell()
        return source, ((BarC * count).from_buffer(records), count, digest)
    source = _CsvFile(file, hashlib.sha256() if auxiliary else None, tf)
    source.count()
    return source, (_load_bars_bulk(source)
                    or _load_bars_legacy(csv_path, source, auxiliary=auxiliary))


def _bars_to_check(chunk, start, end, previous):
    """Where the bars stand that are checked one by one in a chunk of the chart's binary bars.

    A few steps over whole columns show whether every bar is right and later than the one before
    it. Then it is only the last one, and the next chunk goes on from there. If not, it is all of
    them, and the check of each finds what is wrong."""
    from operator import lt

    # The highest byte of a price that isn't finite is one of these two; no other below 2^1009 has it.
    highest = bytes(chunk)[7::8]
    volumes, times = chunk.cast("d")[4::6].tolist(), chunk.cast("q")[5::6].tolist()
    if previous is not None:
        times.insert(0, previous)
    right = (not any(each in highest[price::6] for price in range(4) for each in (0x7F, 0xFF))
             and not [volume for volume in volumes if volume < 0 or volume == math.inf]
             and all(map(lt, times, times[1:])))
    return range(end - 48 if right else start, end, 48)


# --- The report's rows, as the engine wrote them ------------------------------

_ROWS_OTHER_LINE, _ROWS_NO_ROOM = 1, 2  # what pf_report_rows_take_v1 returns then
_ROWS_ROOM = 128 * 1024  # for the rows of one window of the file


class ReportListC(ctypes.Structure):
    """Exact pf_report_list_v1: one value of every O line, and the place for them."""
    _fields_ = [("value", ctypes.c_uint32), ("whole", ctypes.c_uint32), ("text", ctypes.c_void_p),
                ("text_room", ctypes.c_uint64), ("text_size", ctypes.c_uint64)]


class ReportRowsC(ctypes.Structure):
    """Exact pf_report_rows_v1: lines of a report file, and the place for their rows."""
    _fields_ = [("struct_size", ctypes.c_uint32), ("version", ctypes.c_uint32),
                ("text", ctypes.c_void_p), ("text_size", ctypes.c_uint64),
                ("equity", ctypes.c_void_p), ("equity_room", ctypes.c_uint64),
                ("trades", ctypes.c_void_p), ("trades_room", ctypes.c_uint64),
                ("lists", ctypes.POINTER(ReportListC)), ("list_count", ctypes.c_uint64),
                ("replay", ctypes.c_void_p), ("replay_size", ctypes.c_uint64)] + [
        (name, ctypes.c_uint64) for name in
        ("text_used", "equity_size", "equity_rows", "trades_size", "trades_rows", "list_rows", "replay_used")] + [
        (name, ctypes.c_double) for name in ("gains", "losses", "profit")]


class _EngineRows(_SinkReportDiagnostics):
    """What the strict reader finds in a report file, from the engine that wrote it.

    The engine proved each row while it wrote the file, and it has the digest of all of them. So
    nobody reads a number here: the library hands over the lines as the report's rows, one pass
    over the bytes gives their digest, and the sums and the two end points are the engine's own."""

    fd_mode = True  # _sink_summary takes the sums from .summary, as beside a descriptor

    def __init__(self, take, lib, state, report):
        super().__init__()
        self.take, self.summary, ends = take, ReportSinkSummaryC(), ReportSinkDiagnosticsC()
        for ask, answer in ((lib.strategy_report_sink_summary_v1, self.summary),
                            (lib.strategy_report_sink_diagnostics_v1, ends)):
            answer.struct_size, answer.version = ctypes.sizeof(answer), 1
            if ask(state, ctypes.byref(answer)) != 0 or answer.complete != 1:
                raise _engine_invariant("the engine has no sums of this report")
        # A profit that is missing in its row still counts in these two.
        self.summary.wins = report.metrics.all.num_wins
        self.summary.losses = report.metrics.all.num_losses
        self.counts = {"T": int(report.total_trades)}
        self.count_e, self.trade_at_start = int(ends.count_e), ends.trade_at_start == 1
        if self.count_e:
            self.first, self.last = (
                {"time_ms": int(point.time_ms), "equity": _num(point.equity),
                 "open_profit": _num(point.open_profit)} for point in (ends.first, ends.last))

    def trades(self, reader, sink=None):
        """Take every row of the file. Nothing is left for a fold."""
        if (set(reader._counts) - set("OVK") != {"E", "T"}
                or not isinstance(reader._file, _UncachedSinkFile)):
            raise _engine_invariant("the report file has rows of other kinds")
        return self._take_rows(reader, sink)

    def _take_rows(self, reader, sink):
        import pf_sink
        file, digest, counts = reader._file, reader._hash, reader._counts
        places = [ctypes.create_string_buffer(_ROWS_ROOM) for _ in range(2)]
        rows = ReportRowsC(struct_size=ctypes.sizeof(ReportRowsC), version=1,
                           equity=ctypes.addressof(places[0]), equity_room=_ROWS_ROOM,
                           trades=ctypes.addressof(places[1]), trades_room=_ROWS_ROOM)
        outputs = sink._fused_outputs
        if outputs is not None:
            lists = outputs.lists(places)
            rows.lists, rows.list_count = lists, len(lists)
        rest = b""
        while not reader.complete:
            text = rest + file.read(file.window - file.position % file.window)
            used, result = 0, _ROWS_NO_ROOM
            while result == _ROWS_NO_ROOM:
                rows.text = ctypes.cast(text, ctypes.c_void_p).value + used
                rows.text_size = len(text) - used
                if sink.replay is not None:
                    sink.replay.give(rows)
                result = self.take(ctypes.byref(rows))
                if sink.replay is not None:
                    sink.replay.taken(rows)
                used += rows.text_used
                for tag, name, place, size, count in (
                        ("E", "equity", places[0], rows.equity_size, rows.equity_rows),
                        ("T", "trades", places[1], rows.trades_size, rows.trades_rows)):
                    if count:
                        counts[tag] += count
                        _append_rows(sink, name, ctypes.string_at(place, size - 1), count)
                if rows.list_rows:
                    counts["O"] += rows.list_rows
                    outputs.take(lists, rows.list_rows)
                if result == _ROWS_OTHER_LINE and text[used:used + 3] in (b'["V', b'["K', b'["O'):
                    # A report shows these in other words than the file.
                    end = text.index(b"\n", used) + 1
                    record = reader._parser.parse(text[used:end])
                    counts[record.tag] += 1
                    sink._append_output_record(record)
                    used, result = end, _ROWS_NO_ROOM
            digest.update(memoryview(text)[:used])
            rest = text[used:]
            if result or file.position == file.size or len(rest) > pf_sink.MAX_LINE_BYTES:
                # The strict reader takes the trailer. A row that the library left is not for this way.
                file.position -= len(rest)
                rest = b""
                if next(reader, None) is not None:
                    raise _engine_invariant("the report file has a row that the library doesn't take")
        yield from ()


def _append_rows(sink, name, text, count):
    """Rows for one of the two columns of the report, with the refusals of its other writers."""
    column = getattr(sink, f"_{name}_spool")
    if sink.named or column is None or getattr(sink, f"_{name}_spool_failed"):
        return
    try:
        column.append_ascii(text, row_count=count)
    except Exception as error:
        setattr(sink, f"_{name}_spool_failed", True)
        sink._remember_spool_failure(error)


def _take_engine_rows(sink, lib, state, report):
    """Whether the file is the one that the engine wrote, to the byte, and its rows are taken.

    If not, nothing is taken: the strict reader then goes through the file from its start. It has
    the words for what is wrong, and it reads the rows that are not for this way."""
    take = getattr(lib, "pf_report_rows_take_v1", None)
    if take is None or type(sink) is not _ReportSink:
        return False
    take.restype, take.argtypes = ctypes.c_int, [ctypes.POINTER(ReportRowsC)]
    from pf_sink import ReplaySinkFormatError
    with suppress(OSError, RunFailure, ReplaySinkFormatError):
        sink._verify_fused(lib, state, report, _EngineRows(take, lib, state, report))
        if sink.summary_failure is None:
            if sink.replay is not None:
                sink.replay.verify(lib, state, sink)
            return True
    if sink.replay is not None:
        sink.replay.restart()
    with suppress(Exception):
        sink._close_fused_artifacts()
    vars(sink).pop("_window_budget", None)
    sink._spool_failure = sink._fused_outputs = sink._equity_spool = sink._trades_spool = None
    sink._spool_open_failure = sink._equity_spool_failed = sink._trades_spool_failed = False
    return False


# --- The memory of the whole program ------------------------------------------
#
# --memory-plan prints the most memory a run can need, part by part, and runs nothing.
# The number is a line in the counts of the bars: a fixed size, and so many bytes for
# each bar, symbol and feed. It needs no bar file, and the same command names the same
# number each time. A part may be a little high, never low; what the engine does not count
# in full is named under "open". Two more numbers are for the container around the program:
# one for a machine whose files lie in memory too, one for a machine with a disk.
#
# --process-memory-limit keeps the run inside a limit; "auto" takes the number itself. Only a
# limit without room for the program, its bars and a room to work in is refused. The minimum is
# larger: all that is counted has room there, with the engine's smallest stores. Of what a limit
# leaves above it the stores get half, or all but 16 MiB when that is more; the rest stays free
# for what the script makes while it runs. Where memory can go to files they get 4 MiB in any case.
# The system refuses private memory beyond the limit.
#
# In the closed profile no file may grow. Its work files lie in the scratch area that the
# caller makes, and its report goes out in pieces. So the area is a part of the number, and
# the plan names the size that it should have as scratch_area_bytes.
#
# --work-file-limit hands the engine the most bytes that a run's work files may hold. The engine
# sums only its own files, so this program sums all of them before it writes to one of its own.
# --memory-record leaves one line about the run in a file, with or without a limit.
#
# Closed trades grow in files, not in memory. The plan has room for one on each bar of the chart,
# or for as many as --closed-trades says.
#
# --container-memory-limit is one number for a container whose files lie in its memory, or "auto"
# for the limit that the system has set. The program and all files of the run share it, a report
# that goes into a file among them, and what no run can do without comes first. Where all these files
# lie on a disk they take none of it, and the program has their share too.
#
# --work-files memory makes every work file one without a folder, whose bytes are memory on every
# machine. So nothing of the run goes to a disk, and a container has to have room for all of it.

_CONTAINER_GROUP = "/sys/fs/cgroup"  # where the system shows the limits of this container
_MEBIBYTE = 1024 * 1024
_STACK_BYTES = 8 * _MEBIBYTE  # the usual soft limit, counted whole
# What the program holds at its start beside its files and its stack. Two starts differ by
# some MiB, so this is one size with room; a start that holds more counts with all of it.
_PROGRAM_START_BYTES = 64 * _MEBIBYTE
# What a run has to work in at the least, above the program and its bars. When it is full, the heap
# goes to a work file and the run goes on. The largest matrices take 5 MB of it at once.
_WORK_ROOM_BYTES = 12 * _MEBIBYTE
# So much of that room the engine's stores get above their smallest sizes, also at the smallest limit. With
# those alone they have no memory for the few rows of an open entry and of the waiting orders, and a run reads
# and writes these in its files again, dozens of times for each trade. With 1 MiB a script with eight exits on
# every bar still does so twice for each trade. 4 MiB also hold the names of a short run that gives every entry
# a new one. In a long run no room of this size does, because the run keeps them all.
_LEAST_STORE_ROOM_BYTES = 4 * _MEBIBYTE
_SCRIPT_BYTES = 16 * _MEBIBYTE  # free in the number, for what the script makes up
# What the number adds to the minimum: that, and more for the engine's stores. With the smallest
# stores a run gives the same report, but it can take many times as long.
_FREE_BYTES = _SCRIPT_BYTES + 48 * _MEBIBYTE
_READING_BYTES = _MEBIBYTE  # the text and the batch of rows while one bar file is read
_FAILURE_RESERVE_BYTES = 2 * _MEBIBYTE  # given back first, so that a failure can still be written
# The engine's writers on a report file or descriptor and that file's path, as the engine counts
# them (src/memory_plan.cpp). They are attached only after it has answered.
_REPORT_WRITER_BYTES = 2 * (_MEBIBYTE + 128 * 1024) + 64 * 1024 + 1
# A bar is a row of 48 bytes, in a feed with its close time. The engine copies the chart
# symbol's own feeds. Beside an auxiliary feed it copies the chart instead, so that feed
# counts at least as many bars as the chart.
_BAR_BYTES = 48
_FEED_BAR_BYTES = 48 + 8
_OWN_FEED_BAR_BYTES = 48 + 8 + 48
_AUX_BAR_BYTES = 48 + 48
_AUX_WINDOW_BYTES = 256 * 1024  # the engine's windows beside an auxiliary feed
# The closed profile's tables have two roots of 16 bytes for each bar of the chart, in whole pages
# (docs/pages/scratch-tables.md). The engine counts the rest of them.
_TABLE_BAR_BYTES = 2 * 16
# A symbol of the index: its text, its facts and session days in Python and in the engine.
_SYMBOL_FACTS = 1024
_SYMBOL_BYTES = 384 * 1024
_FEED_BYTES = 64 * 1024  # its names and record, and its two arrays rounded up to pages
_MANY_BARS = 1 << 30  # from far fewer on, the engine's answer stays the same
# What a container holds beside this program: the shell that waits and the system's own pages,
# small files and the rounding of all files, and the second Python of a report channel. The library
# and the generated source lie there too.
_CONTAINER_BYTES = 8 * _MEBIBYTE
_SMALL_FILES_BYTES = 4 * _MEBIBYTE
_CHANNEL_BYTES = 48 * _MEBIBYTE
# This much of the small files is for the orders, lots and exits of a usual script. What a run can
# have above it counts by itself.
_SMALL_LIVE_BYTES = _MEBIBYTE
# The closed profile's scratch area is never smaller. Every work file takes whole MiB of it from
# its first byte on, and the engine can have 30 of its own open at one time.
_LEAST_AREA_BYTES = 128 * _MEBIBYTE
# What a bar of the chart leaves in files, and a closed trade. In work files: the engine's row, and
# its text in the report sink's file, in a list file of the report and in the finished report
# before it goes out. In the report: a point of the equity curve, and the trade. A recorded value
# is a text of up to 24 bytes; the engine keeps no other row of it beside a sink, so a series adds
# one text for each of these files. The engine names what long names, and names that the script
# makes, leave beside a trade, and what of a trade goes back while the run goes on. Up to a MiB of
# its row, and one of its names, waits for that in the small files.
_CHART_BAR_WORK_BYTES = 192
_CHART_BAR_REPORT_BYTES = 64
_TRADE_WORK_BYTES = 1664
_TRADE_REPORT_BYTES = 640
_SERIES_REPORT_BYTES = 24
_SERIES_WORK_BYTES = 3 * _SERIES_REPORT_BYTES
# What a bar of another feed leaves in work files. Beside an auxiliary feed, which counts at least
# as many bars as the chart, the numbers of the first and last row of each chart bar lie there.
_FEED_BAR_ROOM_BYTES = 8
_AUX_BAR_ROOM_BYTES = 2 * 8
_WORK_FILE_VARIABLE = "PINEFORGE_WORK_FILE_LIMIT_BYTES"
_HEAP_FILE_VARIABLE = "PINEFORGE_HEAP_FILES"
_WORK_FILE_STEP_BYTES = 15 * 64 * 1024  # WorkFiles::step in include/pineforge/detail/work_files.hpp
# The bits of open_places in src/memory_plan.hpp: where a run can go above the count.
_OPEN_PLACES = {
    0: "exit names", 1: "exits on open lots", 2: "session texts", 3: "text patterns",
    4: "open lots", 6: "ids or comments", 7: "waiting orders",
    8: "objects of the script's own types, texts in lists", 9: "removed drawings"}
# LiveMemory::names_sentence in include/pineforge/detail/live_memory.hpp.
_NAMES_SENTENCE = re.compile("names and comments of more than [^;]+")
_PLANNED_CHANNEL = frozenset()  # the options of a report channel, when a plan stands beside one
_PROCESS_MEMORY = None


class MemoryPlanInputC(ctypes.Structure):
    """Exact pf_memory_plan_input_v1: what run_backtest_full will be called with."""
    _fields_ = [("struct_size", ctypes.c_uint32), ("version", ctypes.c_uint32),
                ("chart_bars", ctypes.c_int64), ("input_tf", ctypes.c_char_p),
                ("script_tf", ctypes.c_char_p), ("bar_magnifier", ctypes.c_int32),
                ("magnifier_samples", ctypes.c_int32), ("reserved", ctypes.c_uint64 * 4)]


class MemoryPlanC(ctypes.Structure):
    """Exact pf_memory_plan_v1: the engine's own parts in bytes."""
    _fields_ = [("struct_size", ctypes.c_uint32), ("version", ctypes.c_uint32)] + [
        (name, ctypes.c_uint64) for name in
        ("store_minimum_bytes", "store_bytes", "fixed_bytes", "feed_bytes", "request_bytes",
         "position_bytes", "order_bytes", "script_bytes")] + [
        ("open_places", ctypes.c_uint32), ("open_lots", ctypes.c_uint32),
        ("list_bytes", ctypes.c_uint64), ("chart_bar_text_bytes", ctypes.c_uint64),
        ("chart_bar_row_bytes", ctypes.c_uint64), ("live_file_bytes", ctypes.c_uint64),
        ("trade_name_bytes", ctypes.c_uint64), ("trade_returned_bytes", ctypes.c_uint32),
        ("reserved", ctypes.c_uint32)]


class _MemoryPlanned(Exception):
    """The plan is complete: its one line is the answer and nothing runs."""


class _ProcessMemory:
    """The memory parts of one main() call; idle unless an option asks for them."""

    def __enter__(self):
        global _PROCESS_MEMORY, _PLANNED_CHANNEL
        self.previous, _PROCESS_MEMORY = _PROCESS_MEMORY, self
        self.channel, _PLANNED_CHANNEL = _PLANNED_CHANNEL, frozenset()
        self.planning = self.closed = False
        self.limit = self.store_limit = self.number = self.reserve = None
        self.record = self.code = self.trades = None
        self.library, self.moved_before = None, (0, 0)
        self.pages = None  # the count of those that wait for a disk, from the first write on
        self.chart_rows = self.aux_rows = self.own_rows = self.feeds = 0
        self.symbol_rows = []
        self.csv_rows = {}  # of each CSV file, by its path
        self.bar_files = self.series = 0
        self.program = self.outside = self.engine = self.places = 0
        self.store_minimum = self.store_most = self.store_bytes = 0
        self.arena = self.report = self.windows = self.outputs = 0
        self.warning_text = self.warning_rows = 0
        self.live_work = self.live_report = 0
        self.closed_trades = self.trades_made = 0  # that have room in the files, and of this run
        self.trade_work = _TRADE_WORK_BYTES
        self.has_sink = self.rows_returned = self.counts_files = self.makes_no_file = False
        self.contained, self.container, self.file_share, self.channel_share = False, None, None, None
        self.capped = False  # in its container a smaller number of the caller holds the program
        # The disks that hold every file of a run with a limit, and the bytes of the bar files that
        # are memory beside them.
        self.disks, self.memory_files = set(), 0
        self.moves = False  # what has no room under the limit goes to files
        # What a container that the system has limited leaves to this program and the folder for what
        # has no room there, the limit that held the engine, and the words of a run that ends there.
        self.room = self.folder = self.held = self.full = None
        self.sizes_only = False  # reads no CSV file, so that only bar_files is right
        self.longest = 0  # bytes of the longest line that goes on from one piece of a file into the next
        self.keeps_pipes, self.spill_dir = False, None  # whether a file is made of a pipe's bars, and where
        self.usual_container = self.smallest_container = self.command_files = self.wanted_container = 0
        self.bare_container = self.trade_container = self.refused_below = self.taken = 0
        self.made_area = self.named_area = 0
        self.host_limits = []
        self.host_files = {name: os.environ.get(name)
                           for name in (_WORK_FILE_VARIABLE, _WORK_PLACE_VARIABLE, _HEAP_FILE_VARIABLE)}
        self.file_most = self.files_refused = None
        self.named_files, self.files_before = [], {}
        self.files_peak, self.files_unseen = 0, _WORK_FILE_STEP_BYTES  # the engine writes first
        return self

    def __exit__(self, kind, error, tb):
        global _PROCESS_MEMORY
        _PROCESS_MEMORY = self.previous
        if self.previous is None:  # a count inside of another one leaves the bars to the run
            _drop_pipes()
        self.free_reserve()
        if self.host_limits:
            import resource
            for name, values in self.host_limits:
                resource.setrlimit(name, values)
        for name, value in self.host_files.items():
            if value is not None:
                os.environ[name] = value
            else:
                os.environ.pop(name, None)
        if self.record is not None:
            self.write_record()
        return False

    def free_reserve(self):
        reserve, self.reserve = self.reserve, None
        if reserve is not None:
            reserve.close()

    def start_record(self, path):
        """Empty the file now, so that it stays empty when the program dies without a word."""
        try:
            with open(path, "w"):
                self.record = os.path.abspath(path)
        except (OSError, ValueError) as error:
            raise _request_invalid(f"error: --memory-record: {path}: "
                                   f"{getattr(error, 'strerror', None) or error}",
                                   "arguments") from None

    def moved(self):
        """How much of this program's memory has gone to files so far, in bytes and in steps. A
        library that is too old for that has no such function."""
        moved_bytes, moves = ctypes.c_uint64(), ctypes.c_uint64()
        ask = getattr(self.library, "pf_heap_files_v1", None)
        if ask is not None:
            ask(None, ctypes.byref(moved_bytes), ctypes.byref(moves), None)
        return moved_bytes.value, moves.value

    def write_record(self):
        """One line about the call that ends here, after its last byte. The peak is read last."""
        planned = self.number is not None
        line = {"version": 1, "number_bytes": self.number,
                "limit_bytes": self.limit if self.held is None else self.held,
                "peak_bytes": None, "chart_bars": self.chart_rows if planned else None,
                "feed_bars": self.symbol_rows,
                "trades": self.trades if self.code is None else None,
                "open_places": self.places if planned else None, "code": self.code}
        moved_bytes, moves = (now - before for now, before in zip(self.moved(), self.moved_before))
        if moves:  # only a run whose memory went to files says so
            line.update(moved_bytes=moved_bytes, moves=moves)
        try:
            with open(self.record, "w", encoding="ascii") as out:
                with suppress(OSError, KeyError):
                    line["peak_bytes"] = _memory_status()[1]
                out.write(json.dumps(line, separators=(",", ":")) + "\n")
        except OSError as error:
            _write_diagnostic(f"run_json: the memory record could not be written: {error}\n")

    def count_bars(self, rows):
        """Bars that a plan was only told of: their file would be a binary one."""
        self.bar_files += _BAR_BYTES * rows
        return rows

    def count_file(self, path, binary, load):
        """The rows of a bar file, from its size or from its lines as the loader counts them.
        What is wrong with a file that can't be read is left to the loader's own words."""
        try:
            info = os.stat(_bars_at(path))
            if stat.S_ISFIFO(info.st_mode) and not binary:
                if self.sizes_only:
                    return 0  # its size shows only at its end, and its bars are for the loader
                if self.keeps_pipes and _keep_pipe(path, self.spill_dir):
                    info = os.stat(_bars_at(path))
            if not stat.S_ISREG(info.st_mode):
                raise _request_invalid(f"error: a memory plan needs regular bar files, got {path}",
                                       "arguments")
            self.bar_files += info.st_size
            if self.disks and not _lies_on_disk(_bars_at(path), info, self.disks):
                self.memory_files += info.st_size
            if binary or self.sizes_only:
                return info.st_size // ctypes.sizeof(BarC)
            with _open_bars(path) as file:
                source = _CountedLines(file)
                source.count()
                self.longest = max(self.longest, source.longest)
                self.csv_rows[os.fspath(path)] = source.rows
                return source.rows
        except OSError:
            load(path)
            raise

    def count_files(self, args):
        """The bars of every file, also of one that the script never asks for, or the numbers
        that a plan takes in their place. Returns the index's groups without their bars."""
        binary = args.ohlcv_bin is not None
        chart = args.ohlcv_bin if binary else args.ohlcv
        if chart is None:
            self.chart_rows = self.count_bars(args.chart_bars or 0)
        elif args.chart_bars is None:
            self.chart_rows = self.count_file(chart, binary, load_bars_bin if binary else load_bars)
        else:
            raise _request_invalid("error: --chart-bars stands in place of a chart file, not "
                                   "beside one", "arguments", exit_status=2)
        self.closed_trades = self.chart_rows if args.closed_trades is None else args.closed_trades
        if args.aux_security_feed is not None:
            rows = self.count_file(args.aux_security_feed, False, lambda path: _AuxSecurityFeed(
                load_strategy(args.so), path, args.aux_security_input_tf))
            self.aux_rows = max(rows, self.chart_rows)
        elif args.aux_bars:
            self.aux_rows = self.count_bars(max(args.aux_bars, self.chart_rows))
        if args.symbol_feeds is None:
            return []
        bars, closes = (BarC * 0)(), (ctypes.c_int64 * 0)()

        def count(file, symbol, tf):
            if isinstance(file, int):
                rows = self.count_bars(file)
            elif file.suffix == ".bin":
                rows = self.count_file(file, True, lambda path: load_bars_bin(path, feed=True))
            else:
                rows = self.count_file(file, False,
                                       lambda path: _load_symbol_feed(path, symbol, tf))
            return {"timeframe": tf, "bars": bars, "close_ms": closes, "n": 0, "rows": rows}

        groups = _load_index_feeds(args.symbol_feeds, _read_symbol_index(args.symbol_feeds),
                                   None, None, args.max_symbol_feeds, count)
        named, own = _split_feed_groups(groups)
        if sum(len(one["facts"]) for one in named) > _SYMBOL_FACTS * len(named):
            raise _request_invalid(f"error: a memory plan counts {_SYMBOL_FACTS} facts and session "
                                   "days for each symbol of the index, which has more",
                                   "arguments")
        self.symbol_rows = [sum(feed["rows"] for feed in one["feeds"]) for one in named]
        self.own_rows = sum(feed["rows"] for feed in own)
        self.feeds = sum(len(one["feeds"]) for one in groups)
        return groups

    def ask_engine(self, lib, state, magnifier):
        """The engine's own part. It is asked once, before a bar is there: for so many bars that
        more change nothing, and with both timeframes open. What bars and feeds add to it has a
        fixed size for each one in counts(), and an auxiliary feed its windows here."""
        self.library = lib
        self.moved_before = self.moved()
        plan = _engine_memory_plan(lib, state, MemoryPlanInputC(
            ctypes.sizeof(MemoryPlanInputC), 1, _MANY_BARS, None, None, *magnifier))
        self.engine = (plan.fixed_bytes + plan.request_bytes + plan.position_bytes
                       + plan.order_bytes + plan.script_bytes + plan.list_bytes + plan.feed_bytes
                       + _AUX_WINDOW_BYTES)
        self.store_minimum, self.store_most = plan.store_minimum_bytes, plan.store_bytes
        if self.store_limit is not None:  # a smaller total gives way to that one (_apply_memory_limit)
            self.store_limit = max(self.store_limit, self.store_minimum)
        self.places = plan.open_places
        # The run's warnings can hold a list with a row for each bar of the chart.
        self.warning_text, self.warning_rows = plan.chart_bar_text_bytes, plan.chart_bar_row_bytes
        whole_trade = _TRADE_WORK_BYTES + plan.trade_name_bytes
        self.rows_returned = self.has_sink and plan.trade_returned_bytes > 0
        self.trade_work = whole_trade - (plan.trade_returned_bytes if self.rows_returned else 0)
        # The most that waiting orders, open lots and their exits hold in work files, and a row for
        # each lot that is open when the run ends, which then is like a closed trade. The rows of
        # the last fill have not gone back yet, and it can close them all.
        work = plan.live_file_bytes + plan.open_lots * whole_trade
        text = plan.open_lots * self.trade_report()
        room = min(work, _SMALL_LIVE_BYTES)
        self.live_work, self.live_report = work - room, max(0, text - (_SMALL_LIVE_BYTES - room))

    def count_report(self, lib, state, args):
        """The runner's own part of the result: files, text and recorded outputs."""
        if args.outputs:
            self.series = max(0, int(lib.strategy_outputs_series_count(state)))
            # The manifest is held as bytes, parsed and encoded again. Every column
            # is read in blocks of 4,096 rows, times included.
            self.outputs = (12 * len(_outputs_manifest(lib, state))
                            + (3 + self.series) * 128 * 1024 + _MEBIBYTE)
        # Where the run makes no file, the list of the warnings stays in the engine's.
        self.makes_no_file = self.closed or args.report_sink_fd is not None
        if args.report_sink_fd is not None and not self.warning_text:
            self.report = _MEBIBYTE  # a summary; the rows go to the descriptor
        elif self.makes_no_file:
            # The rows stay in the run. One 1 MiB piece on its way out exists as text,
            # encoded and once more as its unsent rest, beside a batch of 256 KiB, joined and in
            # parts, and up to 4,096 short texts.
            self.report = 4 * _MEBIBYTE
        else:
            budget = _ArtifactWindowBudget()
            budget.declare_series(self.series + bool(self.warning_text))
            self.windows = budget.worst_case_bytes
            # One 1 MiB piece on its way out exists as bytes, as text and encoded.
            self.report = self.windows + 3 * _MEBIBYTE
        if self.has_sink:
            self.report += _REPORT_WRITER_BYTES
        with suppress(OSError):  # the converter's list is there as text and as values
            self.report += 20 * os.path.getsize(args.converter_warnings)
        self.count_command_files(args)
        arena = os.environ.get("PF_SCRATCH_ARENA_BYTES", "")
        self.arena = self.made_area = int(arena) if arena.isascii() and arena.isdecimal() else 0
        if self.closed and not self.arena:  # a plan before the caller has made the area
            self.arena = self.scratch_area()

    def count_command_files(self, args):
        for path in filter(None, (args.so, args.generated_cpp)):
            with suppress(OSError):
                self.command_files += os.path.getsize(path)

    def measure_program(self, limited):
        """The program's own files and its stack as far as it may grow, with one fixed size for
        everything else it holds, or the most that it has used by now when that is more: Python
        reads its source at the start."""
        import gc
        import resource  # noqa: F401  (only a limit uses it, but every mode counts its file)
        if limited:
            self.reserve = mmap.mmap(-1, _FAILURE_RESERVE_BYTES,
                                     flags=mmap.MAP_PRIVATE | mmap.MAP_ANONYMOUS)
        gc.collect()
        trim = getattr(ctypes.CDLL(None), "malloc_trim", None)
        if trim is not None:
            trim(ctypes.c_size_t(0))
        held, files, self.outside, highest = _program_bytes()
        held = max(held, highest - files - _STACK_BYTES)
        self.program = files + _STACK_BYTES + max(held, _PROGRAM_START_BYTES)

    def counts(self):
        """(bytes for each one, how many) of everything that the number grows with."""
        tables = _TABLE_BAR_BYTES if self.closed else 0
        return {"chart_bar_bytes": (_BAR_BYTES + tables, self.chart_rows),
                "closed_trade_bytes": (0, self.closed_trades),
                "feed_bar_bytes": (_FEED_BAR_BYTES, sum(self.symbol_rows)),
                "own_feed_bar_bytes": (_OWN_FEED_BAR_BYTES, self.own_rows),
                "aux_bar_bytes": (_AUX_BAR_BYTES, self.aux_rows),
                "symbol_bytes": (_SYMBOL_BYTES, len(self.symbol_rows)),
                "feed_bytes": (_FEED_BYTES, self.feeds)}

    def counted(self):
        """All of these, and the closed profile's scratch area, which grows with the bars too."""
        return (sum(each * many for each, many in self.counts().values())
                + (self.arena if self.closed else 0))

    def parts(self):
        """Everything but the stores, in print order. The spare is 2 MiB and a fiftieth, rounded
        down for the fixed parts and for the counted ones on their own, so that the sum stays
        the line that the formula states. It also raises the fixed bytes of that line, the
        stores among them, to whole MiB."""
        counted = self.counted()
        parts = {"program": self.program, "bars": counted - (self.arena if self.closed else 0),
                 "reading": _READING_BYTES + 8 * max(0, self.longest - _CSV_PIECE),
                 "engine": self.engine, "arena": self.arena,
                 "report": self.report, "outputs": self.outputs}
        fixed = sum(parts.values()) - counted
        spare = 2 * _MEBIBYTE + fixed // 50
        stores = self.store_minimum if self.store_limit is None else self.store_limit
        parts["spare"] = _whole_mebibytes(fixed + spare + stores) - fixed - stores + counted // 50
        return parts

    def minimum(self):
        """The size from which on all that is counted has room in memory, with the smallest stores."""
        return sum(self.parts().values()) + self.store_minimum

    def floor_parts(self):
        """What no run can do without: the program, its bars and a room to work in, with the scratch
        area that a closed run was given. Python makes the report, so its part of it stays too."""
        parts = self.parts()
        kept = ("program", "bars", "reading", "arena", "report", "outputs")
        return {**{name: parts[name] for name in kept}, "room to work": _WORK_ROOM_BYTES}

    def floor(self):
        """Below this size no run starts. What finds no room there goes to a disk, so nobody is
        refused for what a run could need at the worst."""
        return min(self.minimum(), sum(self.floor_parts().values()))

    def total(self):
        """What the run may use at most: the minimum and what it leaves free, or the stores' own
        limit and what stays free for the script."""
        if self.store_limit is None:
            return self.minimum() + _FREE_BYTES
        return self.minimum() - self.store_minimum + self.store_limit + _SCRIPT_BYTES

    def work_bar(self):
        """What a bar of the chart leaves in the run's own files. The list of the warnings lies
        there as the engine's rows and text and, where the run makes files for its report, in a
        list file and in the finished report."""
        return (_CHART_BAR_WORK_BYTES + _SERIES_WORK_BYTES * self.series
                + self.warning_rows + (0 if self.makes_no_file else 2 * self.warning_text))

    def work_files(self):
        """What the run's own files may hold while it goes on."""
        return (_FEED_BAR_ROOM_BYTES * (sum(self.symbol_rows) + self.own_rows)
                + _AUX_BAR_ROOM_BYTES * self.aux_rows
                + self.work_bar() * self.chart_rows + self.trade_work * self.closed_trades
                + self.live_work)

    def report_text(self):
        """The text of the report where it is held as a whole."""
        return (self.report_bar() * self.chart_rows + self.trade_report() * self.closed_trades
                + self.live_report)

    def file_limit(self):
        """All room for the run's own files. The report is written when the engine's files are
        gone, so until then they can have its room too. Beside a list that stays with the engine
        both are there at once, each in its own room."""
        return _SMALL_FILES_BYTES + self.work_files() + self.report_text()

    def scratch_area(self):
        """The size that the closed profile's scratch area should have, for these files."""
        return max(_LEAST_AREA_BYTES, _whole_mebibytes(_SMALL_FILES_BYTES + self.work_files()))

    def report_bar(self):
        """What a bar of the chart adds to the text of the report. The closed profile never holds
        that text as a whole: it writes the report from the run's rows, in pieces. Only a report
        channel keeps a copy of it. Rows that go to a descriptor in its place are shorter."""
        if self.closed and not self.channel:
            return 0
        return _CHART_BAR_REPORT_BYTES + _SERIES_REPORT_BYTES * self.series + self.warning_text

    def trade_report(self):
        """The same for a closed trade."""
        return 0 if self.closed and not self.channel else _TRADE_REPORT_BYTES

    def files(self):
        """All files of the run: the bars, its own files and the report. In the closed profile
        only the bars are files, and the copy of the report that a report channel keeps."""
        own = 0 if self.closed else self.work_files()
        return self.bar_files + own + self.report_text()

    def trade_files(self):
        """What a closed trade adds to them."""
        return self.trade_report() + (0 if self.closed else self.trade_work)

    def beside_program(self):
        """What the container holds beside this program."""
        return (_CONTAINER_BYTES + _SMALL_FILES_BYTES + self.command_files
                + (_CHANNEL_BYTES if self.channel else 0))

    def count_containers(self):
        """For a container whose files lie in memory: the size with room for all closed trades that
        are counted, the one with room for none, what each of them adds, and the size below which
        nothing starts."""
        def with_room():
            return _whole_mebibytes(self.total() + self.beside_program() + self.files())

        self.usual_container = with_room()
        # What neither the program nor the run's own files get, with what lifts this size to whole
        # MiB, so that there both shares are the usual numbers.
        self.taken = self.usual_container - self.number - self.files() + self.bar_files
        # An area of the size that a plan names follows the counts. One of another size stays as it is.
        area, trades = self.arena, self.closed_trades
        follows = self.closed and area == self.scratch_area()
        memory = self.trade_work if follows else 0
        self.trade_container = self.trade_files() + memory - (-memory // 50)
        if follows:
            self.arena = _LEAST_AREA_BYTES
        self.refused_below = _whole_mebibytes(self.taken + self.floor())
        self.closed_trades = 0
        if follows:
            self.arena = self.scratch_area()
        self.bare_container = with_room()
        self.arena, self.closed_trades = area, trades
        self.wanted_container = self.usual_container
        if self.disks:  # of all files only the bars that are memory take room there
            self.wanted_container = _whole_mebibytes(self.number + self.beside_program() + self.memory_files)
            self.taken = self.wanted_container - self.number

    def share_container(self):
        """First come the program with its smallest stores, the bar files and the small files, and
        what lies beside the program. The program and the files share the rest, each with the room
        that a plan names for it. In a container that is too small for the first part the program
        gets what is left. Beside a report channel the files share theirs once more: the program
        that watches the run keeps a copy of the report until it is whole. That copy has a report's
        room and half of the small files. Files on a disk take no memory of the container, because
        the system can write their pages back at any time: there the program has all of the rest."""
        if self.disks:
            self.limit = max(0, self.container - self.taken)
            self.smallest_container = _whole_mebibytes(self.taken + self.floor())
            return
        asked = self.limit  # by the caller, for the program alone
        least, trades = self.minimum(), self.files() - self.bar_files
        room = max(0, self.number - least)
        if self.closed:  # its work files lie in the area, which is a part of its number
            self.arena = _LEAST_AREA_BYTES
            trades, least = trades + least - self.minimum(), self.minimum()
        left = max(0, self.container - self.taken)
        rest = max(0, left - least)
        files_get = rest - _part(rest, room, trades)
        copy = self.report_text()
        copy_gets = _part(files_get, copy, trades - copy) if self.channel else 0
        run_gets = files_get - copy_gets
        if self.closed:
            # The largest area, in whole MiB, that fits with its spare.
            self.arena += (run_gets * 50 // 51 // _MEBIBYTE + 1) * _MEBIBYTE
            while self.arena > _LEAST_AREA_BYTES and self.minimum() > least + run_gets:
                self.arena -= _MEBIBYTE
            self.named_area, self.arena = self.arena, self.made_area or self.arena
            self.number, least = self.total(), self.minimum()
            # A larger area than that one takes from the copy.
            copy_gets = min(copy_gets, max(0, left - least))
            files_get, run_gets = copy_gets, 0
        small = _SMALL_FILES_BYTES // 2 if self.channel else 0
        self.limit = left - files_get
        self.file_share, self.channel_share = _SMALL_FILES_BYTES - small + run_gets, small + copy_gets
        self.smallest_container = _whole_mebibytes(self.taken + self.floor())
        # What the program may not have the files get. A container that is too small is refused as such.
        self.capped = asked is not None and asked < self.limit and self.container >= self.smallest_container
        if self.capped:
            self.file_share += self.limit - asked
            self.limit = asked

    def tell_channel(self):
        """The program that watches the run holds its copy of the report to that share. The size of
        the container is for its own sentence. It reads both before the first byte of a report."""
        fd = int(os.environ.pop("PINEFORGE_REPORT_SHARE_FD"))
        os.write(fd, f"{self.channel_share} {self.container}".encode("ascii"))
        os.close(fd)

    def limit_work_files(self, most):
        """The engine finds its limit as a plain number in the environment, where a run starts. It
        finds none where the plan's own number stands here only to be compared. The files of a closed
        run lie in its area. A file without a name that is open by now is the host's."""
        if not self.closed and not self.counts_files:
            os.environ[_WORK_FILE_VARIABLE] = str(most)
        if self.file_most is None:
            self.files_before = self.open_files()
        self.file_most = most

    def open_files(self):
        """The bytes in use of each work file: those open here that have no name any more, and the
        sinks by their name. Another file in memory is none, it holds rows that count with the
        stores."""
        found = []
        for path in self.named_files:
            with suppress(OSError):
                found.append(os.stat(path))
        for number in os.listdir("/dev/fd"):
            with suppress(OSError):  # the one that the listing itself had open
                file, name = os.fstat(int(number)), os.path.realpath(f"/dev/fd/{number}")
                if not file.st_nlink and (not name.startswith("/memfd:")
                                          or name.startswith("/memfd:" + _MEMORY_FILE)):
                    found.append(file)
        return {(file.st_dev, file.st_ino): file.st_blocks * 512
                for file in found if stat.S_ISREG(file.st_mode)}

    def admit(self, count, **where):
        """How much of a write to a file of this program may go in one piece. The run's files are
        summed again before more than one step could have been added to them. where: the stage and the
        artifact of the write, for sum_files()."""
        count = min(count, _WORK_FILE_STEP_BYTES)
        if self.files_refused is None and self.files_unseen + count > _WORK_FILE_STEP_BYTES:
            self.sum_files(count, **where)
        self.refuse_files()
        self.files_unseen += count
        return count

    def sum_files(self, requested, more=0, stage="assembly", artifact="json"):
        """All files of the run as they stand, and what comes with them."""
        used = more + sum(size for file, size in self.open_files().items() if file not in self.files_before)
        self.files_peak, self.files_unseen = max(self.files_peak, used), 0
        if used > self.file_most and not self.counts_files:
            self.files_refused = {
                "resource": "scratch_bytes", "stage": stage, "artifact": artifact,
                "limit": self.file_most, "used": used, "requested": requested, "peak": self.files_peak}

    def compare_with_plan(self):
        """A run that has more in its files than its plan had room for goes on, and says so in one line."""
        if self.counts_files and self.files_peak > self.file_most:
            counted, made = self.closed_trades, self.trades_made
            print(f"run_json: the files of this run take {_in_mebibytes(self.files_peak)}, and its plan had "
                  f"room for {_in_mebibytes(self.file_most)}."
                  + (f" The plan reckoned with {counted} closed trades, and the run made {made}: "
                     "name their number with --closed-trades." if made > counted else ""), file=sys.stderr)

    def run_without_plan(self, why):
        """It goes on as well when nobody can count it ahead: with bars from a pipe where its files are
        memory, or with an older library."""
        self.counts_files, self.file_most = False, None
        print("run_json: the files of this run can't be compared with a plan, because "
              + str(why).removeprefix("error: "), file=sys.stderr)

    def refuse_files(self):
        if self.files_refused is not None:  # it stays: no later write of the run goes through
            raise RunFailure(f"the run's work files need more than their limit of {self.file_most} bytes; "
                             "raise --work-file-limit", "run_resource_quota_exceeded", self.files_refused)

    def admit_report(self, report):
        """Whether a report that goes into a file fits beside the files that still stand. Its size
        is known before its first byte, and this program's own copy is one of those files."""
        output = _report_file()
        if output is None:
            return
        size, held = _report_size(report), os.fstat(output).st_blocks * 512
        self.sum_files(size, held + -(-size // 4096) * 4096, "publication", "stdout")
        self.refuse_files()

    def can_move(self, args):
        """Whether what has no room under the limit goes to files, and the caller has set no number for
        them. The engine reads both variables in the same way."""
        ask = getattr(self.library, "pf_heap_files_v1", None)
        if not self.disks or ask is None or (os.environ.get(_WORK_FILE_VARIABLE)
                                             and os.environ.get(_HEAP_FILE_VARIABLE) != "on"):
            return False
        return ask(os.fsencode(_disk_report_directory(args.spill_dir)), None, None, None) == 1

    def share_out(self, args):
        """Give the stores half of what the limit leaves above the minimum, or all but the
        script's 16 MiB when that is more, and their least room where memory can go to files.
        Refuse a limit below the floor, or a container."""
        if self.container is not None and self.container < self.smallest_container and not self.planning:
            # The size to order comes first. Between the last size here and that one a run starts, but
            # it ends when its files or its orders need more than their share. Beside a disk closed
            # trades take nothing of a container.
            bare = _in_mebibytes(max(self.bare_container, self.smallest_container))
            trades = "" if self.disks else (
                f": without one it takes {bare}, and each adds up to {self.trade_container} bytes")
            raise RunFailure(
                f"the container has {_in_mebibytes(self.container)}. One{self.enough()}{trades}. Below "
                f"{_in_mebibytes(self.smallest_container)} the run does not start: "
                f"{self.named_floor()}, "
                f"bar files {self.memory_files if self.disks else self.bar_files}, small files "
                f"{_SMALL_FILES_BYTES}, beside the program {self.beside_program() - _SMALL_FILES_BYTES}; "
                f"{self.advice()}", "setting_rejected",
                {"input": "container_memory_limit", "reason": "value_below_minimum",
                 "minimum_bytes": str(self.smallest_container)})
        limit = self.number if self.limit is None else self.limit
        minimum, floor = self.minimum(), self.floor()
        if limit < floor and not self.planning:
            raise RunFailure(
                f"--process-memory-limit: {limit} bytes are too few, this run needs at least "
                f"{floor}: {self.named_floor()}; {self.advice()}",
                "setting_rejected",
                {"input": "process_memory_limit", "reason": "value_below_minimum",
                 "minimum_bytes": str(floor)})
        most = self.store_most if self.store_limit is None else self.store_limit
        above = limit - minimum
        more = max(max(0, above) // 2, above - _SCRIPT_BYTES, _LEAST_STORE_ROOM_BYTES if self.moves else 0)
        self.store_bytes = min(most, self.store_minimum + more)
        if self.limit is not None:
            args.memory_limit = self.store_bytes

    def stop_at_limit(self):
        """From here on the system refuses private memory beyond the limit. The program's files,
        the stack, the scratch arena and the shared report windows are not private and are taken
        off first. The host's own limits are only ever lowered, until this call ends."""
        import resource
        private = self.limit - self.outside - _STACK_BYTES - self.arena - self.windows
        for name, most in ((resource.RLIMIT_STACK, _STACK_BYTES), (resource.RLIMIT_DATA, private)):
            soft, hard = resource.getrlimit(name)
            if soft != resource.RLIM_INFINITY and soft <= most:
                continue
            try:
                resource.setrlimit(name, (most, hard))
            except (OSError, ValueError) as error:
                option = "--container-memory-limit" if self.contained else "--process-memory-limit"
                raise _request_invalid(f"error: {option}: the system does not let "
                                       f"this process limit itself: {error}", "arguments") from None
            self.host_limits.append((name, (soft, hard)))

    def hold_engine(self, lib):
        """From here on the system refuses private memory beyond what the container leaves to this
        program, and what the engine has no room for goes to files. Returns the former limit. A smaller
        one of the user stays, and then it is None. A binary bar file counts as private memory, although
        the system can take its pages back at any time, so those come on top."""
        import resource
        bars, outside = _copied_bars(), _program_bytes()[2] + _STACK_BYTES
        # In a container that is too small for this the engine gets 12 MiB for its next steps.
        private = max(self.room - outside, _memory_status()[0] - bars + _WORK_ROOM_BYTES)
        soft, hard = resource.getrlimit(resource.RLIMIT_DATA)
        if soft != resource.RLIM_INFINITY and soft <= private + bars:
            return None
        try:
            resource.setrlimit(resource.RLIMIT_DATA, (private + bars, hard))
        except (OSError, ValueError):  # the system does not let it
            return None
        lib.pf_heap_files_own_limit_v1(ctypes.c_uint64(soft))
        self.held = private + outside
        self.full = (f"the run needed more memory than its container of {_in_mebibytes(_found_limit())} has, and "
                     f"no more of it could go to files in {self.folder}; give the run a larger container, or "
                     "this disk more room")
        return soft, hard

    def let_go(self, lib):
        """Behind the engine's run. When nothing could go to files, and not for a full disk, the engine
        went on under the former limit, and the container's words are not for it."""
        lifted = ctypes.c_int()
        lib.pf_heap_files_v1(None, None, None, ctypes.byref(lifted))
        if lifted.value:
            self.full = None

    def named_parts(self, stores):
        return ", ".join(f"{name} {size}" for name, size in
                         {**self.parts(), "stores": stores}.items() if size)

    def named_floor(self):
        """The parts of the smallest size, as both refusals name them."""
        if self.floor() == self.minimum():
            return self.named_parts(self.store_minimum)
        return ", ".join(f"{name} {size}" for name, size in self.floor_parts().items() if size)

    def not_in_full(self):
        """The places where this run can go above the engine's count."""
        return ", ".join(_OPEN_PLACES.get(bit, f"bit {bit}")
                         for bit in range(self.places.bit_length()) if self.places >> bit & 1)

    def advice(self):
        places = self.not_in_full()
        return (("give the run a larger container" if self.contained and not self.capped
                 else "raise --process-memory-limit")
                + (f"; not counted in full: {places}" if places else ""))

    def enough(self):
        """What has room in a container of the size to order."""
        size = max(self.wanted_container, self.smallest_container)
        held = "all that is counted of this run" if self.places else "this run whatever its orders do"
        trades = "" if self.disks else f", with up to {self.closed_trades} closed trades"
        return f" of {_in_mebibytes(size)} has room for {held}{trades}"

    def larger(self):
        """The same for a run that has ended in a smaller one. A closed run also needs an area of the
        right size, and only the plan names that."""
        if self.contained and self.closed:
            return "; run the same command with --memory-plan: it names the size that holds this run"
        small = self.contained and not self.capped and self.container < self.wanted_container
        return f"; one{self.enough()}" if small else ""

    def out_of_memory(self, told=""):
        """The sentence of a limited run whose memory ran out. told: the engine's own words. Its
        sentence about names that found no room comes first."""
        names = _NAMES_SENTENCE.search(told)
        its = (f"share of {_in_mebibytes(self.limit)} in a container of {_in_mebibytes(self.container)}"
               if self.contained and not self.capped else f"limit of {self.limit} bytes")
        return (f"{names[0] + '; ' if names else ''}the run needed more memory than its {its}, "
                f"shared out as {self.named_parts(self.store_bytes)}; {self.advice()}{self.larger()}")

    def share_advice(self, told):
        """The sentence about the limit for work files, for a run that has it from its container."""
        option = "; raise --work-file-limit"  # nobody has set this one here
        if not self.contained or self.disks or option not in told:
            return told
        container, share = _in_mebibytes(self.container), _in_mebibytes(self.file_share)
        return told.replace(option, (
            f"; in a container of {container} a closed run has only {share} for files outside its area: "
            "send its report into a pipe" if self.closed else
            f"; their share of a container of {container} is {share}: give the run a larger container"
            f"{self.larger()}"))

    def trades_advice(self, told, code, args):
        """The sentence of a run that needed more than the plan has for its files."""
        full = ((args or {}).get("reason") == "arena_exhausted" if self.closed
                else self.contained and code == "run_resource_quota_exceeded")
        return told if self.number is None or not full or "--closed-trades" in told else told + self.trades_room()

    def trades_room(self):
        """What a run adds that has made more closed trades than have room in its files."""
        if self.trades_made <= self.closed_trades:
            return ""
        return (f"; there is room for {self.closed_trades} closed trades, and the run had made "
                f"{self.trades_made}: say with --closed-trades how many it can make")

    def line(self):
        """The plan. Its formula gives the numbers for any counts of bars, closed trades, symbols
        and feeds: the fixed bytes, the counted ones and a fiftieth of these, and for a container
        whose files lie in memory the bytes of the files, with the live ones once in work files and
        once in the report. In the closed profile the scratch area is one more count, and one
        number is for both kinds of container: only the bars are files there, and the copy of a
        report channel, which can stay in memory. Nobody knows before a run how many trades it will
        close, so the files and that container have two more numbers: without one, and for each."""
        around, places = self.beside_program(), self.not_in_full()
        document = {"program_name": "run_json.py", **self.parts(), "stores": self.store_bytes,
                    "minimum_bytes": self.floor(), "total_bytes": self.number,
                    "files_bytes": self.files(),
                    "files_bytes_without_trades": self.files() - self.trade_files() * self.closed_trades,
                    "files_bytes_per_trade": self.trade_files(),
                    "closed_trades": self.closed_trades,
                    "trade_rows_returned": self.rows_returned,
                    "container_bytes": self.usual_container,
                    "container_bytes_without_trades": self.bare_container,
                    "container_bytes_per_trade": self.trade_container,
                    "container_refused_below_bytes": self.refused_below,
                    "container_disk_bytes": self.usual_container
                    if self.closed or _keeps_files_in_memory()
                    else _whole_mebibytes(self.number + around)}
        if self.closed:
            document["scratch_area_bytes"] = self.named_area or self.scratch_area()
        # What a container of this size leaves to its files and to the program. Files on a disk have no
        # share, and null says so.
        if self.contained:
            document["container_memory_limit"] = self.container
            if not self.closed:
                document["work_file_limit"] = self.file_share
            if self.channel:
                document["report_channel_limit"] = self.channel_share
        if self.contained or self.limit is not None:
            document["process_memory_limit"] = self.limit
        document["open"] = {"engine": places} if places else {}
        fixed = self.number - self.counted() - self.counted() // 50
        document["formula"] = {
            "version": 1, "fixed_bytes": fixed, "container_fixed_bytes": fixed + around,
            "bar_file_bytes": _BAR_BYTES, "work_file_fixed_bytes": _SMALL_FILES_BYTES,
            **({"scratch_area_least_bytes": _LEAST_AREA_BYTES} if self.closed else {}),
            "chart_bar_work_bytes": self.work_bar(),
            "chart_bar_report_bytes": self.report_bar(),
            "closed_trade_work_bytes": self.trade_work,
            "closed_trade_report_bytes": self.trade_report(),
            "feed_bar_room_bytes": _FEED_BAR_ROOM_BYTES, "aux_bar_room_bytes": _AUX_BAR_ROOM_BYTES,
            "live_work_bytes": self.live_work, "live_report_bytes": self.live_report,
            **{name: each for name, (each, _) in self.counts().items()}, "spare_divisor": 50}
        return json.dumps(document, separators=(",", ":")) + "\n"


def _whole_mebibytes(size):
    return -(-size // _MEBIBYTE) * _MEBIBYTE


def _part(rest, needs, others):
    """What one of two gets of the rest that they share, when it has use for `needs` and the other
    for `others`. With enough for both, each has that and half of what is left over. Without, each
    has half of the rest, and what one of them has no use for goes to the other."""
    both = needs + others
    return needs + (rest - both) // 2 if rest >= both else min(needs, rest - min(others, rest // 2))


def _in_mebibytes(size):
    """For a sentence: a container is ordered in MiB."""
    return f"{size // _MEBIBYTE} MiB ({size} bytes)"


def _container_limit(root):
    """The memory that the system gives this container, from the files under `root`, or None when
    it has set no limit."""
    for name in ("memory.max", "memory/memory.limit_in_bytes"):
        try:
            with open(os.path.join(root, name), encoding="ascii", errors="replace") as file:
                text = file.readline().rstrip("\n")
        except OSError:
            continue
        # The older file writes that there is no limit as the most whole pages that its number can hold.
        most = ((1 << 63) - 1) // mmap.PAGESIZE * mmap.PAGESIZE
        return int(text) if text.isdecimal() and int(text) < most else None
    return None


def _found_limit():
    """The same for this program. A size that the machine doesn't have is no limit."""
    size = _container_limit(_CONTAINER_GROUP)
    return size if size is not None and size < os.sysconf("SC_PHYS_PAGES") * mmap.PAGESIZE else None


class _WaitingPages:
    """What goes into a file waits in memory until the disk has it, and in a container with a limit that
    counts like the program. Where it came faster than the disk takes it, the system would end the
    program. So the file goes to the disk each time that an eighth of the room beside the programs was
    written. The memory of the container is looked at only behind that, because the system holds a writer
    by what it sees then. include/pineforge/detail/waiting_pages.hpp does the same for the library. The
    files of _BoundedJSONFile need none of it, because they pass by these pages."""

    def __init__(self):
        self.limit, self.since, self.room = _found_limit(), 0, 0
        if self.limit is not None:
            self.look()

    def look(self):
        """The room beside the programs. Where nobody tells, they count with half of the container."""
        held = self.limit // 2
        for name, programs in (("memory.stat", ("anon", "shmem", "kernel")),
                               ("memory/memory.stat", ("rss", "shmem"))):
            with suppress(OSError, ValueError), open(os.path.join(_CONTAINER_GROUP, name), encoding="ascii") as file:
                sizes = {word: int(size) for word, size in map(str.split, file)}
                held = sum(sizes.get(word, 0) for word in programs)
                break
        self.room = max(0, self.limit - held)

    def wrote(self, file, count, flush=None):
        """So many bytes more went into this open file, or into the buffer in front of it that `flush` empties.
        A page that is lost ends the run like a failed write."""
        self.since += count
        if self.since < max(self.room // 8, _MEBIBYTE):
            return
        self.since = 0
        if self.room < 2 << 30:  # with more of it the system itself is in time
            if flush is not None:
                flush()
            try:
                os.fdatasync(file)
            except OSError as error:
                if error.errno in (errno.EIO, errno.ENOSPC, errno.EDQUOT):
                    raise
        self.look()


def _waiting_pages():
    """The one of this call. None without a limit for the container: then nobody has to wait."""
    memory = _PROCESS_MEMORY
    if memory is not None and memory.pages is None:
        memory.pages = _WaitingPages()
    return None if memory is None or memory.pages.limit is None else memory.pages


def _write_in_time(file, data):
    """os.write(), whose pages don't wait without an end where they go into a file."""
    written, pages = os.write(file, data), _waiting_pages()
    if pages is not None and stat.S_ISREG(os.fstat(file).st_mode):
        pages.wrote(file, written)
    return written


def _send_report(destination, chunk):
    """The same for a piece of the report on its way out."""
    output, pages = _report_output(destination), _waiting_pages()
    written = output.write(chunk)
    file = _report_file() if destination is None and pages is not None else None
    if file is not None:
        pages.wrote(file, len(chunk), output.flush)
    return written


def _pages_in_memory(file, grow=lambda: None):
    """Whether the pages of this open file are memory, or can go back to a disk. Below an overlay the
    folder of a file does not say so, but its mapped pages do: Linux counts them as RssShmem then, and
    as RssFile on a disk. It can show them late, so up to 8 MiB are mapped until it does. `grow` gives
    the file one MiB more. An error, or a file with less than 1 MiB, leaves the question open: None."""
    names, views = (b"RssShmem:", b"RssFile:"), []

    def pages():
        with open("/proc/self/status", "rb") as source:
            sizes = {line.split()[0]: int(line.split()[1]) * 1024 for line in source
                     if line.startswith(names)}
        return [sizes[name] for name in names]

    with suppress(Exception):
        before = pages()
        for size in range(_MEBIBYTE, 8 * _MEBIBYTE + 1, _MEBIBYTE):
            grow()  # first, so that a full disk is an error and no signal
            views.append(mmap.mmap(file.fileno(), _MEBIBYTE, prot=mmap.PROT_READ,
                                   offset=size - _MEBIBYTE))
            views[-1][::mmap.PAGESIZE]  # one byte of every page
            grown = [now - then for now, then in zip(pages(), before)]
            # Less than half can be the program's own files, which are mapped too.
            if 2 * max(grown) >= size:
                return grown[0] > grown[1]
    return None


def _files_in_memory(directory):
    """Whether files in this folder are memory, or None when nothing tells. Without a folder it is the
    one that a run takes by itself."""
    with suppress(Exception), tempfile.TemporaryFile(
            dir=_disk_report_directory(directory), buffering=0) as file:
        return _pages_in_memory(file, lambda: file.write(bytes(_MEBIBYTE)))
    return None


def _lies_on_disk(path, info, disks):
    """Whether a bar file lies on one of these disks, or on another one as its pages say. A file of
    less than 1 MiB can't tell, and that counts as no."""
    if info.st_dev in disks:
        return True
    with suppress(OSError), open(path, "rb", buffering=0) as file:
        return _pages_in_memory(file) is False
    return False


def _report_file():
    """The open file that the report goes into, or None when it goes into something else."""
    with suppress(AttributeError, OSError, TypeError, ValueError):  # no file of the system
        number = sys.stdout.fileno() if _REPORT_OUTPUT is None else _REPORT_OUTPUT.fd
        if stat.S_ISREG(os.fstat(number).st_mode):
            return number
    return None


def _disks_of(args, memory):
    """The disks that hold every file of a run with a memory limit. No file there takes memory of its
    container. None of them when one file is memory, or when nothing tells and the user has not said
    that it is a disk either: then all files count in the container."""
    if memory.closed or _keeps_files_in_memory() or "PF_SCRATCH_ARENA_FD" in os.environ:
        return set()
    said, disks = os.environ.get(_WORK_PLACE_VARIABLE) == "disk", set()

    def on_disk(folder):
        in_memory = _files_in_memory(folder)
        if in_memory is None and not said and memory.contained and not memory.planning:
            print(f"run_json: nothing tells whether files in {folder} lie on a disk, so the files of this "
                  "run count in the container; if it is a disk, say so with --work-files disk, or "
                  f"{_WORK_PLACE_VARIABLE}=disk", file=sys.stderr)
        with suppress(OSError), tempfile.TemporaryFile(dir=folder) as file:
            disks.add(os.fstat(file.fileno()).st_dev)
        return said if in_memory is None else not in_memory

    folders = {os.path.dirname(os.path.abspath(path)) for path in (
        args.report_sink, getattr(args, "report_replay_sink", None)) if path is not None}
    folders.update(filter(None, [os.environ.get("PINEFORGE_COMMAND_SCRATCH_DIR")]))
    try:
        folders.add(_disk_report_directory(args.spill_dir))
        if args.report_sink_fd is not None:  # the engine takes a folder by itself
            folders.add(_disk_report_directory())
        if memory.channel:  # the program that watches it keeps its copy there
            folders.add(tempfile.gettempdir())
    except (OSError, RunFailure):  # there is none, and the run says so itself
        return set()
    if not all(on_disk(folder) for folder in sorted(folders)):
        return set()
    # The report can go into a file too. What a plan prints is no report.
    report = None if memory.planning else _report_file()
    if report is not None and os.fstat(report).st_dev not in disks:
        folder = os.path.dirname(os.path.realpath(f"/proc/self/fd/{report}"))
        if not on_disk(folder) or not (said or os.fstat(report).st_dev in disks):
            return set()
    return disks


class _CountedText:
    """Take the text of a document and keep only its size. No _DroppedText, for which lists that
    were read before are not written at all."""
    size = 0

    def write(self, text):
        self.size += len(text)
        return len(text)


def _report_size(report):
    """The bytes of a finished report, whose text is ASCII."""
    if isinstance(report, _DirectReport):
        text = _CountedText()
        _stream_json(report.document, text)
        return text.size + 1  # with the end of its line
    if isinstance(report, io.TextIOWrapper):
        return report.buffer.getbuffer().nbytes
    return report.size


def _fits_container(report):
    """A finished report on its way out. In a container whose files are memory it first has to fit into
    the share for files. A run that only compares its files with their plan says here what it has found."""
    if _PROCESS_MEMORY is not None and _PROCESS_MEMORY.contained and not _PROCESS_MEMORY.disks:
        _PROCESS_MEMORY.admit_report(report)
    if _PROCESS_MEMORY is not None:
        _PROCESS_MEMORY.compare_with_plan()
    return report


def _memory_status():
    """(private writable, most used so far) bytes of this process, from the system."""
    with open("/proc/self/status", "rb") as source:
        sizes = {line.split()[0]: int(line.split()[1]) * 1024 for line in source
                 if line.startswith((b"VmData:", b"VmHWM:"))}
    return sizes[b"VmData:"], sizes[b"VmHWM:"]


def _program_bytes():
    """What this process holds, from the system: private memory beside its own files, these
    files, the part of them that is not private, and the most it has used so far. Its files
    are the program and its libraries, the mapped files with code in them: they have one size
    for the same binaries, whatever else a host maps (locales, windows of a scratch arena)."""
    try:
        private, highest = _memory_status()
        files = _mapped_files()
    except (OSError, KeyError):
        raise _request_invalid("error: the program's memory can be counted only where "
                               "/proc/self shows it", "arguments") from None
    read_only = sum(size for size, _, code in files if code)
    written = sum(size for _, size, code in files if code)
    return private - written, read_only + written, read_only, highest


def _mapped_files():
    """Of each mapped file: the bytes that are not private memory, those that are, and whether it has code."""
    files = {}
    with open("/proc/self/maps", "rb") as source:
        for line in source:
            span, access, _, device, inode = line.split(None, 5)[:5]
            if inode == b"0" or not access.startswith(b"r"):
                continue
            first, last = (int(end, 16) for end in span.split(b"-"))
            others, private, code = files.get((device, inode), (0, 0, False))
            if access[1:2] == b"w" and access[3:4] == b"p":
                private += last - first
            else:
                others += last - first
            files[device, inode] = others, private, code or access[2:3] == b"x"
    return files.values()


def _copied_bars():
    """The bytes of the binary bar files that load_bars_bin() has mapped."""
    return sum(size for _, size, code in _mapped_files() if not code)


class _CountedLines(_CsvFile):
    """A CSV whose lines are counted ahead of its loader, with the length of the longest one that goes on
    from one piece into the next. Any other line is shorter than a piece, and the usual room for reading a
    file holds that."""
    begun = longest = 0  # bytes: of the line that goes on so far, and of the longest one

    def read(self, size=-1):
        piece = super().read(size)
        ends = [at for at in map(piece.find, (b"\n", b"\r")) if at >= 0]
        self.begun += min(ends, default=len(piece))
        self.longest = max(self.longest, self.begun)
        if ends:
            self.begun = len(piece) - 1 - max(map(piece.rfind, (b"\n", b"\r")))
        return piece


# A pipe can be read only once, and a run whose memory is counted reads its bars twice: for the count, and
# when they are loaded. So its bytes go into a work file without a name first, where the run has a disk for
# its files. By the path of the pipe: the open file, or the error that kept the bytes from being complete.
_PIPES = {}


def _bars_at(path):
    """Where the bytes of a bar file are: the file itself, or the one that keeps those of a pipe."""
    kept = _PIPES.get(os.fspath(path))
    if isinstance(kept, OSError):
        raise OSError(*kept.args)
    return path if kept is None else f"{_OPEN_FILES}/{kept.fileno()}"


def _open_bars(path):
    return open(_bars_at(path), "rb", buffering=0)


def _keep_pipe(path, directory):
    """Whether the bars of this pipe are in a file of the run from now on. Where the files of a run lie on
    no disk they are not, and nobody has touched the pipe. Every other error is told where the bars are used,
    so that half of them can never pass for all."""
    if _PROCESS_MEMORY.closed or _keeps_files_in_memory() or "PF_SCRATCH_ARENA_FD" in os.environ:
        return False
    in_memory = _files_in_memory(directory)
    if in_memory or in_memory is None and os.environ.get(_WORK_PLACE_VARIABLE) != "disk":
        return False
    try:  # before the pipe is open: one that is opened and closed again ends the program that writes to it
        folder = _disk_report_directory(directory)
        kept = tempfile.TemporaryFile(dir=folder, buffering=0)
    except (OSError, RunFailure):
        return False
    words = ""
    try:
        if not os.path.exists(f"{_OPEN_FILES}/{kept.fileno()}"):  # the only way to read it twice
            kept.close()
            return False
        with open(path, "rb", buffering=0) as pipe:
            while piece := pipe.read(_CSV_PIECE):
                words = f"its bars can't be kept in a file in {folder}: "
                while piece:
                    most = _may_write(len(piece), stage="admission", artifact="spool")
                    piece = piece[_write_in_time(kept.fileno(), piece[:most]):]
                words = ""
    except OSError as error:
        kept.close()
        kept = OSError(error.errno, words + (error.strerror or str(error)))
    except BaseException:
        kept.close()
        raise
    _PIPES[os.fspath(path)] = kept
    return True


def _drop_pipes():
    """Give the disk its room back. The next file can get the number of one of these, and so it no longer
    stands among those that were open before the run."""
    for kept in _PIPES.values():
        if not isinstance(kept, OSError):
            info = os.fstat(kept.fileno())
            if _PROCESS_MEMORY is not None:
                _PROCESS_MEMORY.files_before.pop((info.st_dev, info.st_ino), None)
            kept.close()
    _PIPES.clear()


def _count_in_index(file):
    """Whether an index names a number of bars in place of a file, which only a plan takes."""
    return (_PROCESS_MEMORY is not None and _PROCESS_MEMORY.planning
            and type(file) is int and 0 <= file < 1 << 63)


def _limit_stores(lib, state, limit):
    """Set the total for the engine's stores, and return the one that they got. One that is too small
    never stops a run: they get the smallest total, which the engine names in its refusal, and the
    program says so once."""
    try:
        _send_cache_policy(lib, state, 32, limit, "memory limit")
        return limit
    except RunFailure as refused:
        least = str(refused.code_args.get("minimum_bytes", ""))
        if refused.code_args.get("reason") != "value_below_minimum" or not least.isdecimal():
            raise
    _send_cache_policy(lib, state, 32, int(least), "memory limit")
    _write_diagnostic(f"run_json: the memory limit of {limit} bytes for the engine's stores is below "
                      f"the smallest one; they get {least} bytes\n")
    return int(least)


def _engine_memory_plan(lib, state, question):
    ask = getattr(lib, "strategy_memory_plan_v1", None)
    if ask is None:
        raise StrategyLibraryError("a memory plan requires strategy_memory_plan_v1; "
                                   "rebuild the strategy library", {"reason": "setter_missing"})
    ask.argtypes = [ctypes.c_void_p, ctypes.POINTER(MemoryPlanInputC), ctypes.POINTER(MemoryPlanC)]
    ask.restype = ctypes.c_int
    plan = MemoryPlanC(struct_size=ctypes.sizeof(MemoryPlanC), version=1)
    if ask(state, ctypes.byref(question), ctypes.byref(plan)) != 0:
        text = (_c_text(lib.strategy_get_last_error(state))
                if hasattr(lib, "strategy_get_last_error") else "")
        error = _engine_invariant("the engine gave no memory plan" + (f": {text}" if text else ""))
        engine = engine_failure_code(lib, state)
        if engine and engine[0]:
            error.code, error.code_args = engine
        raise error
    return plan


def _load_late_parts(args, limited):
    """Load what a run loads on its way, so that the program's files are complete when they
    are measured, and fix the allocator of a limited run."""
    mallopt = getattr(ctypes.CDLL(None), "mallopt", None)
    if limited and mallopt is not None:
        # glibc's M_ARENA_MAX, M_MMAP_THRESHOLD and M_TRIM_THRESHOLD: one arena, and a
        # freed block of 128 KiB or more goes back to the system at once.
        for option, value in ((-8, 1), (-3, 128 * 1024), (-1, 128 * 1024)):
            mallopt(option, value)
    import codecs
    import fcntl  # noqa: F401
    import pf_bars  # noqa: F401
    import pf_sink  # noqa: F401
    codecs.lookup("utf-8-sig")
    hashlib.sha256()  # its library sets itself up at the first use
    _codegen_version()
    if getattr(args, "report_replay", False) or getattr(args, "report_replay_sink", None):
        import sqlite3  # noqa: F401  (the replay reader's tables on disk)
    selected = _selected_requested(args)
    if selected or args.run_phase_fd is not None:
        import run_execution_observer  # noqa: F401
        import run_phase_transport  # noqa: F401
    if selected:
        import selected_window_plan
        selected_window_plan.SelectedPrimaryPlanner(trusted_planner_path())


def _memory_probe(lib, args, inputs, overrides, volume_weighted, groups=()):
    """A strategy configured like the run's own, without bars. The index comes in only to be
    checked: the plan counts its symbols and feeds, not the length of its texts."""
    checked = uses_checked_settings(lib)
    if args.outputs:
        require_outputs(lib)
    state = _create_strategy_with_ta_lookback(lib, checked, args)
    try:
        _apply_memory_limit(lib, state, args)
        apply_settings(lib, state, inputs, overrides, checked)
        if args.syminfo:
            _apply_symbol(lib, state, args)
        if groups:
            install_symbol_feeds(lib, state, groups)
        if args.chart_tz and hasattr(lib, "strategy_set_chart_timezone"):
            lib.strategy_set_chart_timezone(state, args.chart_tz.encode())
        if volume_weighted and hasattr(lib, "strategy_set_magnifier_volume_weighted"):
            lib.strategy_set_magnifier_volume_weighted(state, 1)
        if args.outputs:
            enable_outputs(lib, state)
        if args.profile == "jailed":
            # Every bar of the chart pays for its own roots. One page of them here covers the last
            # page, which they don't fill.
            apply_scratch_tables(lib, state, default_scratch_manifest(4096 // _TABLE_BAR_BYTES),
                                 args.live_order_ids_limit)
            if not _PROCESS_MEMORY.planning:  # a plan names the size of an area that is yet to be made
                _require_jailed_arena(lib, state)
    except BaseException:
        lib.strategy_free(state)
        raise
    return state


def _given_container(args, planning):
    """The memory of the container that --container-memory-limit names. A plan goes on where the
    system has set no limit. A run is refused there, and where not all of its files would count."""
    option = "--container-memory-limit"
    for beside, reason in (
            (args.process_memory_limit is not None or args.work_file_limit is not None,
             "--process-memory-limit or --work-file-limit: it sets both"),
            (not planning and args.profile != "jailed" and "PF_SCRATCH_ARENA_FD" in os.environ,
             "a scratch area without --profile jailed: the engine does not count its files beside it"),
            (not planning and os.environ.get("PF_RUN_QUOTA_MODE") == "managed",
             "a quota of the host: the engine does not count its files beside it")):
        if beside:
            raise _request_invalid(f"error: {option} cannot be combined with {reason}",
                                   "arguments", exit_status=2)
    given = args.container_memory_limit
    if given == "auto":
        given = _container_limit(_CONTAINER_GROUP)
        if given is None and not planning:
            raise _request_invalid(
                f"error: {option} auto: the system has set no memory limit for this container; write "
                "its memory in bytes in place of auto", "arguments", exit_status=2)
    return given


def _takes_no_container(args):
    """Whether this is no run that could take the limit of a container."""
    return (args.validate_window_only or args.profile == "jailed" or "PF_SCRATCH_ARENA_FD" in os.environ
            or os.environ.get("PF_RUN_QUOTA_MODE") == "managed")


def _look_at_files(args, limit):
    """Where the files of a run are memory, a limit for the program alone doesn't hold them. The run goes
    on, and one line says so. A container that the system has limited would end it without a word. So
    there the container holds both, as if the caller had named it: this returns its memory, and the
    caller's number stays the most that the program gets. A run without a limit only gets a line about
    its container."""
    if _takes_no_container(args):
        return None
    size = _container_limit(_CONTAINER_GROUP) if limit is None else _found_limit()
    asked = _keeps_files_in_memory()
    if limit is None and size is None or not (asked or _files_in_memory(args.spill_dir)):
        return None
    if limit is not None:
        place = "with --work-files memory" if asked else f"in {_disk_report_directory(args.spill_dir)}"
        holds = ("they come on top of it; --container-memory-limit in its place holds both"
                 if size is None else f"its container of {_in_mebibytes(size)} holds both")
        print(f"run_json: --process-memory-limit holds the program alone, and {place} the files of this "
              f"run are memory too, so {holds}", file=sys.stderr)
        return size
    print(f"run_json: the container has {_in_mebibytes(size)}, and the files of this run count in it, "
          "because they are memory too; --container-memory-limit auto, or "
          "PINEFORGE_CONTAINER_MEMORY_LIMIT_BYTES=auto, keeps the run and its files inside",
          file=sys.stderr)
    return None


def _plan_memory(args, *run):
    """What a run has to know of its memory before a bar is read. `run`: its inputs, its overrides, its
    magnifier and the samples of that."""
    _limit_memory(args, *run)
    if not _stays_inside(args):
        _fit_stores(args, *run)


def _stays_inside(args):
    """Whether the engine of this run is held inside a container that the system has limited. It is where
    its memory can go to files on a disk, and then its stores keep their usual sizes. Nobody has asked for
    this, so nothing ends or refuses a run for it: elsewhere the run goes on as it is, and what is wrong
    with it shows in its usual place. A size that the machine doesn't have is no limit."""
    memory, size = _PROCESS_MEMORY, _found_limit()
    if (memory is None or size is None or getattr(args, "memory_plan", False) or getattr(args, "bench", False)
            or _takes_no_container(args) or not _has_process()):
        return False
    with suppress(Exception), _ProcessMemory() as files:
        files.channel, files.sizes_only = isinstance(_REPORT_OUTPUT, _CandidateOutput), True
        # For a limit of the user somebody has asked for the disks already.
        files.disks = _disks_of(args, files) if memory.limit is None else memory.disks
        folder = _disk_report_directory(args.spill_dir)
        if files.disks and load_strategy(args.so).pf_heap_files_v1(os.fsencode(folder), None, None, None) == 1:
            files.count_files(args)
            files.count_command_files(args)
            memory.room, memory.folder = size - files.beside_program() - files.memory_files, folder
    return memory.room is not None


def _has_process():
    """Whether this process runs this program alone. Another one that calls main() can start children with
    fork() later, and those would share with it what lies in files by then."""
    return getattr(sys.modules.get("__main__"), "_host_main", None) is _host_main


def _in_container(lib):
    """run_backtest_full, for a run that stays inside its container. All of its memory can go to files,
    but only the engine sends it there when there is no more, so the limit holds while the engine runs."""
    memory = _PROCESS_MEMORY
    _drop_pipes()  # here all bars are loaded, in a run without such a limit too
    if memory is None or memory.room is None:
        return lib.run_backtest_full

    def run(*given):
        import resource
        former = memory.hold_engine(lib)
        try:
            lib.run_backtest_full(*given)
        finally:
            given = None  # behind an error nothing here keeps a mapped bar file open
            if former is not None:
                resource.setrlimit(resource.RLIMIT_DATA, former)
                memory.let_go(lib)

    return run


def _fit_stores(args, *run):
    """In a container that the system has limited, and where nothing holds the engine inside, a run whose
    caller has set no limit gives the engine's stores the sizes that fit into it. It holds nothing else,
    so nothing ends or refuses the run for this. Where its memory can't be counted it goes on as it is,
    and what is wrong with it shows in its usual place."""
    limits = ("process_memory_limit", "container_memory_limit", "memory_limit")
    if (any(getattr(args, name, None) is not None for name in limits) or getattr(args, "memory_plan", False)
            or getattr(args, "bench", False) or _takes_no_container(args)):
        return
    size = _found_limit()
    if size is None:
        return
    with suppress(Exception), _ProcessMemory() as memory:
        if _has_room(args, size):
            return
        memory.container, memory.channel = size, isinstance(_REPORT_OUTPUT, _CandidateOutput)
        memory.disks = _disks_of(args, memory)
        _count_run(memory, args, *run)
        memory.share_container()
        memory.limit, memory.container = max(memory.limit, memory.minimum()), None
        memory.share_out(args)


def _has_room(args, size):
    """Whether the usual sizes of the engine's stores fit into this container whatever the script does:
    from 2 GiB and twice the size of the bar files on. Then nobody has to count the memory of the run."""
    with _ProcessMemory() as memory:
        memory.sizes_only = True
        memory.count_files(args)
    return size >= 2 * (1024 * _MEBIBYTE + memory.bar_files)


def _count_run(memory, args, inputs, overrides, bar_magnifier, magnifier_samples, limited=False,
               work_files=None):
    """Count every part of a run, and the containers for it."""
    memory.has_sink = (args.report_sink_fd is not None
                       or not memory.closed and args.metrics_only is None)
    _load_late_parts(args, limited)
    groups = memory.count_files(args)
    if work_files == "auto":
        memory.limit_work_files(memory.file_limit())
    lib = load_strategy(args.so)
    # The number is asked for the run as it will be: the declaration counts here too.
    bar_magnifier, weighted = _magnifier_settings(lib, bar_magnifier, args.magnifier_volume_weighted)
    settings = (lib, args, inputs, overrides, weighted)
    if memory.planning and groups:  # an index that the engine refuses in a run has no plan either
        lib.strategy_free(_memory_probe(*settings, groups))
    state = _memory_probe(*settings)
    try:
        memory.ask_engine(lib, state, (bar_magnifier, magnifier_samples))
        memory.count_report(lib, state, args)
    finally:
        lib.strategy_free(state)
    if work_files == "auto":  # once more: only the library names its recorded series
        memory.limit_work_files(memory.file_limit())
    memory.measure_program(limited)
    if memory.contained and memory.closed:  # its area follows from the container, not from what is there
        memory.arena = memory.scratch_area()
    memory.number = memory.total()
    memory.count_containers()


def _limit_memory(args, *run):
    """Count every part before a bar is read. A plan is complete here. A limit below the
    floor is refused, a sufficient one is in force from here on. Returns at once when no
    option asks for the number."""
    planning = getattr(args, "memory_plan", False)
    limit = getattr(args, "process_memory_limit", None)
    contained = getattr(args, "container_memory_limit", None) is not None
    work_files = getattr(args, "work_file_limit", None)
    memory = _PROCESS_MEMORY
    recorded = memory is not None and memory.record is not None
    if work_files is not None and args.profile == "jailed":
        raise _request_invalid("error: --work-file-limit is not for --profile jailed, whose scratch "
                               "area has a size of its own", "arguments", exit_status=2)
    if work_files not in (None, "auto"):
        memory.limit_work_files(work_files)
    found = None
    if not (planning or contained or work_files not in (None, "auto")):
        found = _look_at_files(args, limit)
    if found is not None:  # the files have a limit then, so nobody compares them with their plan
        contained, work_files = True, None
    counted = limit is not None or contained or work_files == "auto" or recorded
    if not planning and (not counted or args.validate_window_only):
        return  # a validation runs no strategy
    for name in ("validate_window_only", "run_phase_fd"):
        if planning and getattr(args, name) not in (None, False):
            raise _request_invalid("error: --memory-plan cannot be combined with --"
                                   + name.replace("_", "-"), "arguments", exit_status=2)
    limited = (limit is not None or contained) and not planning
    memory.planning, memory.store_limit = planning, args.memory_limit
    memory.limit = None if limit == "auto" else limit
    memory.closed, memory.contained = args.profile == "jailed", contained
    memory.counts_files = work_files == "auto"  # so it ends no run, and is only compared behind it
    memory.channel = memory.channel or isinstance(_REPORT_OUTPUT, _CandidateOutput)
    if contained:  # nobody has set the share of its files, so it stops no memory on its way to the disk
        os.environ.setdefault(_HEAP_FILE_VARIABLE, "on")
        memory.container = _given_container(args, planning) if found is None else found
    if limit is not None or memory.container is not None:
        memory.disks = _disks_of(args, memory)
    memory.keeps_pipes, memory.spill_dir = True, args.spill_dir  # the user has asked for this count
    try:
        _count_run(memory, args, *run, limited, work_files)
    except RunFailure as why:  # what the run refuses too is left to its words
        uncounted = why.code == "run_request_invalid" or why.code_args.get("reason") == "setter_missing"
        if planning or limited or recorded or not uncounted:
            raise
        memory.run_without_plan(why)
        return
    if memory.container is not None:
        memory.share_container()
    elif limit == "auto":
        memory.limit = memory.number
    memory.moves = memory.can_move(args)
    memory.share_out(args)
    if planning:
        raise _MemoryPlanned(memory.line())
    if contained and not memory.disks:  # on a disk no file has a share
        memory.limit_work_files(memory.file_share)
        if memory.channel:
            memory.tell_channel()
    if limited:
        memory.stop_at_limit()


def _noted_code(code):
    """The code of a failure line, which the memory record repeats."""
    if _PROCESS_MEMORY is not None:
        _PROCESS_MEMORY.code = code
    return code


def _noted_trades(document):
    """The report, whose number of closed trades the memory record repeats."""
    if _PROCESS_MEMORY is not None and _PROCESS_MEMORY.record is not None:
        _PROCESS_MEMORY.trades = document["summary"]["total_trades"]
    return document


def _noted_failure(lib, state, report, metrics=None):
    """The failure of a run that has ended, or None. The closed trades that it had made are noted for
    the sentence about its files: from its metrics, or where it ended early from its report or from
    the rows that it had published."""
    failure = metrics.failure if metrics is not None else run_failure(lib, state)
    memory = _PROCESS_MEMORY
    if memory is not None and failure is None:
        memory.full = None  # the engine had room, so no later failure is for want of it in the container
    if memory is not None and memory.number is not None:
        rows = ReportSinkReceiptC(struct_size=ctypes.sizeof(ReportSinkReceiptC), version=1)
        ask = getattr(lib, "strategy_report_sink_receipt_v1", None)
        if failure is not None and memory.has_sink and ask is not None:
            ask(state, ctypes.byref(rows))
        memory.trades_made = (report.metrics.all.num_trades if failure is None
                              else max(rows.count_t, report.total_trades))
        if memory.counts_files:
            memory.sum_files(0)  # those of the engine are gone before the report goes out
    return failure


def _own_file(path):
    """The path of a report file, which counts with the run's work files."""
    if _PROCESS_MEMORY is not None:
        _PROCESS_MEMORY.named_files.append(path)
    return path


def _may_write(count, **where):
    """How many of these bytes may go into a work file in one piece."""
    if _PROCESS_MEMORY is None or _PROCESS_MEMORY.file_most is None:
        return count
    return _PROCESS_MEMORY.admit(count, **where)


def _memory_limited():
    return _PROCESS_MEMORY is not None and _PROCESS_MEMORY.limit is not None


def _memory_ran_out(error):
    """Whether a refused allocation is behind this error, also under a loader's own words."""
    seen = []
    while error is not None and error not in seen:
        if (isinstance(error, MemoryError) or getattr(error, "code", None) == "out_of_memory"
                or isinstance(error, OSError) and error.errno == errno.ENOMEM):
            return True
        seen.append(error)
        error = error.__cause__ or error.__context__
    return False


def _unless_memory(error, value):
    """What stands in for a failed part of the report. A limited run without memory ends
    instead, so a limit never changes a report."""
    if _memory_limited() and _memory_ran_out(error):
        raise error
    return value


def _memory_failure(failure):
    """An engine failure (text, code, args); a limited run names its limit and the parts, and
    after a full scratch area the size that this run's plan has for it. Files that are full name
    the closed trades when there are more than were counted."""
    if _PROCESS_MEMORY is None:
        return failure
    memory, (text, code, args) = _PROCESS_MEMORY, failure
    if code == "out_of_memory" and memory.full is not None:  # the container was the smaller limit
        return memory.full, code, {}
    if not _memory_limited():
        return memory.trades_advice(text, code, args), code, args
    if code == "out_of_memory":
        memory.free_reserve()
        return memory.out_of_memory(text), code, {}
    if (args or {}).get("reason") == "arena_exhausted":
        text += (f": the scratch area has {memory.arena} bytes, the memory plan of this run asks for "
                 f"{memory.named_area or memory.scratch_area()} (scratch_area_bytes)")
        if memory.contained:
            text += (f" in a container of {_in_mebibytes(memory.container)}: "
                     f"give the run a larger container{memory.larger()}")
    return memory.trades_advice(memory.share_advice(text), code, args), code, args


def _memory_main(argv, binary_inputs):
    """_main, where a complete memory plan is the answer in place of a report and a limited
    run without memory ends as out_of_memory. That is raised outside the handler: the frames
    of the failed run are gone by then, and the rows they held with them."""
    line, told = None, ""
    try:
        return _main(argv, binary_inputs)
    except _MemoryPlanned as planned:
        line = str(planned)
    except Exception as error:
        memory, limited = _PROCESS_MEMORY, _memory_limited()
        if limited:
            memory.free_reserve()
        if not limited or not _memory_ran_out(error):
            if isinstance(error, RunFailure):  # its text is all that it has in args
                error.args = (memory.trades_advice(memory.share_advice(str(error)),
                                                   error.code, error.code_args),)
            raise
        told = str(error)
    if line is not None:
        return _write_report(line)
    raise RunFailure(_PROCESS_MEMORY.out_of_memory(told), "out_of_memory")


def _parse_process_memory(parser, argv):
    """Parse with the program's own memory options."""
    parser.add_argument(
        "--memory-plan", action="store_true",
        help="Print the most memory this run can need, part by part, as one JSON line and run "
             "nothing. It needs no bar file: see --chart-bars.")
    parser.add_argument(
        "--process-memory-limit", type=_process_memory_limit, metavar="BYTES",
        default=os.environ.get("PINEFORGE_PROCESS_MEMORY_LIMIT_BYTES"),
        help="Most bytes the whole program may use, or auto for the total_bytes of "
             "--memory-plan. Its minimum_bytes are possible, but slow. Overrides "
             "PINEFORGE_PROCESS_MEMORY_LIMIT_BYTES.")
    parser.add_argument(
        "--memory-record", metavar="FILE",
        default=os.environ.get("PINEFORGE_MEMORY_RECORD") or None,
        help="Write one JSON line about the finished run to FILE: its number, limit and peak in "
             "bytes, its bars, trades and error code; overrides PINEFORGE_MEMORY_RECORD.")
    parser.add_argument(
        "--chart-bars", type=_bar_count, metavar="N", default=None,
        help="With --memory-plan, in place of the chart file: its number of bars. In the index "
             "of --symbol-feeds a number can stand in place of a file's name.")
    parser.add_argument(
        "--aux-bars", type=_bar_count, metavar="N", default=None,
        help="With --memory-plan, in place of --aux-security-feed: its number of bars.")
    parser.add_argument(
        "--closed-trades", type=_trade_count, metavar="N",
        default=os.environ.get("PINEFORGE_CLOSED_TRADES"),
        help="How many closed trades have room in the files that --memory-plan counts, and so in a "
             "limit that is auto. Without it there is room for one on every bar of the chart. "
             "Overrides PINEFORGE_CLOSED_TRADES.")
    parser.add_argument(
        "--work-file-limit", type=_process_memory_limit, metavar="BYTES",
        default=os.environ.pop(_WORK_FILE_VARIABLE, None),  # the engine finds a number there, or nothing
        help="Most bytes that the run's work files may hold. With auto nothing is limited: the run "
             "says when they take more than --memory-plan counts for them and for the report. Not "
             "for --profile jailed; overrides PINEFORGE_WORK_FILE_LIMIT_BYTES.")
    parser.add_argument(
        "--container-memory-limit", type=_process_memory_limit, metavar="BYTES",
        default=os.environ.get("PINEFORGE_CONTAINER_MEMORY_LIMIT_BYTES"),
        help="The memory of the container that the run is in, or auto for the limit that the system "
             "has set. The program has it alone when its files lie on a disk, else both share it. So "
             "this stands in place of --process-memory-limit and --work-file-limit. Overrides "
             "PINEFORGE_CONTAINER_MEMORY_LIMIT_BYTES.")
    parser.add_argument(
        "--work-files", type=_work_place, metavar="PLACE",
        default=os.environ.get(_WORK_PLACE_VARIABLE) or None,
        help="Where the files lie that the run makes for itself: disk, as without this option, or "
             "memory. In memory they are in no folder and nothing of them goes to a disk, so the "
             "container needs the container_bytes of --memory-plan. Overrides PINEFORGE_WORK_FILES.")
    if _PROCESS_MEMORY is not None and _PROCESS_MEMORY.channel:
        argv = _without_options(argv, _PROCESS_MEMORY.channel)
    args = parser.parse_args(argv)
    if args.memory_record is not None and _PROCESS_MEMORY is not None:
        _PROCESS_MEMORY.start_record(args.memory_record)
    if args.work_files is not None:
        os.environ[_WORK_PLACE_VARIABLE] = args.work_files  # where the engine finds it
    for name in ("chart_bars", "aux_bars"):
        if getattr(args, name) is not None and not args.memory_plan:
            raise _request_invalid(f"error: --{name.replace('_', '-')} is only for --memory-plan",
                                   "arguments", exit_status=2)
    if args.aux_bars is not None:
        if args.aux_security_feed is not None:
            raise _request_invalid("error: --aux-bars stands in place of --aux-security-feed, not "
                                   "beside it", "arguments", exit_status=2)
        args.aux_security_input_tf = None  # the bars count alike in every timeframe
    return args


def _channel_tokens(tokens, flags, environment):
    """Where the host frame looks for the options of a report channel. A memory plan opens no
    channel, it only counts one that is asked for: its line goes to the program's own output."""
    global _PLANNED_CHANNEL
    head = tokens[:tokens.index("--")] if "--" in tokens else tokens
    if "--memory-plan" not in head:
        return head
    if environment.intersection(os.environ) or any(one.partition("=")[0] in flags for one in head):
        _PLANNED_CHANNEL = frozenset(flags)
    environment.clear()
    return []


def _without_options(argv, names):
    """The arguments without these options, each of which takes one value."""
    kept, rest = [], iter(argv)
    for token in rest:
        name, equals, _ = token.partition("=")
        if name not in names:
            kept.append(token)
        elif not equals:
            next(rest, None)
    return kept


def _process_memory_limit(text):
    return text if text == "auto" else _memory_bytes(text)


def _work_place(text):
    if text not in ("disk", "memory"):
        raise argparse.ArgumentTypeError("expected disk or memory")
    return text


def _say_work_files(tokens):
    """The program that watches a report channel has a file of its own. It reads the variable, as the
    engine does, and the option wins over it."""
    for token, following in zip(tokens, [*tokens[1:], ""]):
        name, equals, value = token.partition("=")
        if name == "--work-files":
            os.environ[_WORK_PLACE_VARIABLE] = value if equals else following


def _refuse_memory_files(args):
    """What cannot go together with work files in memory. A closed run has its files in its area,
    wherever that lies."""
    if not _keeps_files_in_memory() or args.profile == "jailed":
        return
    refused = ("cannot be combined with --spill-dir: files in memory are in no folder"
               if args.spill_dir is not None else
               "cannot be combined with a quota of the host: it counts the files on its disk"
               if os.environ.get("PF_RUN_QUOTA_MODE") == "managed" else None)
    if refused is None and not (args.memory_plan or args.validate_window_only):
        try:
            os.close(_memory_file())
        except OSError as error:
            refused = f"is refused by the system: {error.strerror}"
    if refused is not None:
        raise _request_invalid("error: --work-files memory " + refused, "arguments", exit_status=2)


def _bar_count(text):
    return _nonnegative_int64(text, "bar count")


def _trade_count(text):
    return _nonnegative_int64(text, "number of closed trades")


def _magnifier_settings(lib, given: int | None, weighted: bool) -> tuple[int, bool]:
    """This run's magnifier switch and volume weighting.

    The caller's 0 or 1 decides. Without one, the script's declaration does."""
    if given is None:
        declares = getattr(lib, "strategy_declares_bar_magnifier", None)
        given = int(declares is not None and declares() == 1)
    return given, bool(weighted) and given == 1


def _days_beside_hours(bars, n, hours, zone) -> int:
    """How many of these days aren't stamped when the hours of their symbol open, by its clock.
    The hours end the others in the engine (closes_by_hours)."""
    from zoneinfo import ZoneInfo  # here, because pages name lines of this file by their numbers
    try:
        clock = ZoneInfo(zone or "")
    except (KeyError, ValueError, OSError):  # an unknown zone is a KeyError
        return n
    opens = {window[:4] for window in hours.split(",")}
    return sum(datetime.fromtimestamp(bars[at].timestamp // 1000, clock).strftime("%H%M") not in opens
               for at in range(n))


def _tell_long_bars(symbols):
    """Name on standard error each file of another symbol's days, weeks or months that gives no
    closes of its own (_bar_close_ms), although this market closes earlier. Returns the symbols."""
    for one in symbols or ():
        facts = dict(one["facts"])
        # The regular hours end a day that has early and late trading as well.
        regular = facts.get("session_kind") == "extended" and facts.get("regular_hours")
        hours = str(regular or facts.get("session") or "")
        all_day = hours.startswith(("24x7", "0000-2400")) or (hours and hours[:4] == hours[5:9])
        # The run knows the hours of the chart's own bars.
        for feed in () if all_day or one["symbol"] is None else one["feeds"]:
            tf, bars, closes, n = feed["timeframe"], feed["bars"], feed["close_ms"], feed["n"]
            if not n or tf[-1] not in "DWM" or (not hours and tf[-1] != "D"):
                continue
            if any(closes[at] != _bar_close_ms(bars[at].timestamp, tf) for at in range(n)):
                continue
            if hours:
                late = _days_beside_hours(bars, n, hours, facts.get("timezone")) if tf == "1D" else n
            else:  # the days tell whether this market closes at all: it has none on weekends
                late = sum(bars[at].timestamp - closes[at - 1] >= 86_400_000 for at in range(1, n))
            if late * 10 < n:
                continue
            held = int(tf[:-1])
            name = {"D": "day", "W": "week", "M": "month"}[tf[-1]] if held == 1 else "bar"
            length = {"D": f"{held * 24} hours", "W": f"{held * 7} days",
                      "M": "a whole month" if held == 1 else f"{held} whole months"}[tf[-1]]
            print(f"run_json: {one['symbol']} {tf}: the file gives no earlier close, so each {name} counts "
                  f"as {length} long and can show a {name} late. Put the time at which each bar closes "
                  "into a column time_close, in Unix milliseconds.", file=sys.stderr)
    return symbols


def _with_at_zero(record, whose=""):
    """A symbol's record with trades_at_zero as a number (pf_bars.read_trades_at_zero). The checks of price files go by
    it, and the engine gets no such number. whose: what stands in front of a refusal."""
    import pf_bars

    pf_bars.read_trades_at_zero(record, lambda why: _syminfo_unreadable(whose + why, "value_type"))
    return record


def _says_at_zero(doc):
    """Whether a symbol's record says that its market can trade at 0 or below."""
    import pf_bars

    record = doc.get("syminfo", doc) if isinstance(doc, dict) else None
    return isinstance(record, dict) and pf_bars.read_trades_at_zero(record, ValueError)


def _chart_at_zero(args):
    """The same for the chart's market."""
    syminfo = getattr(args, "syminfo", None)
    return bool(syminfo) and _says_at_zero(_symbol_record(syminfo))


def _judged_chart(args, loaded):
    """What _load_chart has loaded, unless a row of it can't be right (pf_bars.OddRows)."""
    import pf_bars

    odd, binary = pf_bars.OddRows(loaded[0]["bars"]), args.ohlcv_bin is not None
    if odd:
        where = f"binary bars: {args.ohlcv_bin}" if binary else f"--ohlcv: {args.ohlcv}"
        odd.judge(_bars_at(args.ohlcv), lambda why: _bars_unreadable(where + why, "value"), whose="chart",
                  binary=binary, at_zero=lambda: _chart_at_zero(args))
    return loaded


def _judged_feeds(args, symbols):
    """The same symbols, unless a row of a file can't be right (pf_bars.OddRows). What only stands out goes into the
    report (_add_notes). The exchange's own days come first, and their market is the chart's."""
    import pf_bars

    args._feed_notes = []
    for one in sorted(symbols or (), key=lambda one: one["symbol"] is not None):
        own = one["symbol"] is None
        name = "own_feeds" if own else one["symbol"]
        for feed, path in zip(one["feeds"], one["files"].values()):
            odd, binary, tf = pf_bars.OddRows(feed["bars"]), path.suffix == ".bin", feed["timeframe"]
            if not odd:
                continue
            where = f"binary bars: {path}" if binary else f"--symbol-feeds: feed {name}@{tf} ({path})"
            args._feed_notes += odd.judge(
                path, lambda why: SymbolFeedsError(where + why, "feed_value_invalid"), whose="own" if own else "other",
                name=f"{name} {tf}", binary=binary,
                at_zero=lambda: _chart_at_zero(args) if own else _says_at_zero(one["syminfo"]))
    return symbols


def _named_price_step(record, table):
    """How a symbol file names the price step: its key there, the prices at which the next step begins,
    and the steps, one more than those. None without one. The engine takes the table of steps first,
    then pricescale with minmove, which count in syminfo_metadata as well, and then the mintick."""
    if table is not None:
        return ("variable_tick_size", *table[:2])
    more = record.get("syminfo_metadata")

    def whole(key):  # or 0
        own, later = record.get(key), more.get(key) if isinstance(more, dict) else None
        value = later if _in_table(key, later) else own if type(own) in (int, float) else None
        return float(value) if _in_table(key, value) and float(value).is_integer() else 0.0

    scale, move = whole("pricescale"), whole("minmove")
    if scale >= 1 and move >= 1:
        return "pricescale", [], [move / scale]
    return ("mintick", [], [float(record["mintick"])]) if "mintick" in record else None


def _written_out(number):
    """The shortest digits of a number without an exponent, and how many of them stand behind the point."""
    digits, _, power = repr(number).partition("e")
    places = max(len(digits.removesuffix(".0").partition(".")[2]) - int(power or 0), 0)
    return f"{number:.{places}f}", places


def _price_step_words(price, step, named):
    """What the screen says of prices between two steps, such as this one (_price_step_note)."""
    shown, places = _written_out(price)
    key = named[0] if named else "mintick"
    advice = {"mintick": 'for example {"mintick": ' + ("0." + "0" * (places - 1) if places else "") + "1}",
              "pricescale": 'for example {"pricescale": 1' + "0" * places + ', "minmove": 1}',
              "variable_tick_size": "in variable_tick_size"}[key]
    if named:
        given = f"The price step was given as {_written_out(step)[0]}."
        right = "If that is not the market's own step, name the right one" + "s" * (key == "variable_tick_size")
        also = " Prices adjusted for splits or dividends lie between steps as well; then the step is right."
    else:
        given = "No price step was given, so this run counts in steps of 0.01."
        right, also = "Name the step", ""
    return (f"{given} More than two thirds of the newest prices lie between two steps, such as {shown}, and "
            f"fills are rounded. {right} in the file for PINEFORGE_SYMINFO, {advice}.{also}\n")


def _apply_symbol(lib, strat, args):
    """apply_syminfo for this run's symbol. Where the days off of its market profile count, the engine is told
    up to which day they go, too. It doesn't know the profile, and up to that day it warns of none. That is no fact
    of the symbol, so the record doesn't have it: the report says it of the profile."""
    applied = apply_syminfo(lib, strat, args.syminfo)
    market = getattr(args, "_market", None)
    if market and market["days_off"] == "profile" and hasattr(lib, "strategy_set_syminfo_metadata"):
        until = (market["days_off_until"] or "0").replace("-", "")
        lib.strategy_set_syminfo_metadata(strat, b"days_off_until", float(until))
    return applied


if __name__ == "__main__":
    sys.exit(_host_main())
